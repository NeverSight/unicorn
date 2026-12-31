/* Modified by NeverD contributors, 2026-12-30: register and data widths. */
/* RISC-V: which accesses the memory protection permits, with the privilege in
 * MPP too, and the exceptions of the others. The rules are those of "The RISC-V
 * Instruction Set Manual, Volume II: Privileged Architecture", chapters
 * "Machine-Level ISA" (Physical Memory Protection, mstatus) and
 * "Supervisor-Level ISA" (Sv32, Sv39). */
#include "test_guest_values.h"
#include "test_word.h"

enum {
    Code = 0x1000,
    Data = 0x10000,
    DataSize = 0x4000,
    Page = 0x1000,
    Entries = 16,
    /* the bits of a configuration */
    Read = 1,
    Write = 2,
    Execute = 4,
    Tor = 1 << 3,
    Na4 = 2 << 3,
    Napot = 3 << 3,
    Lock = 0x80,
    /* privileges */
    User = 0,
    Supervisor = 1,
    Machine = 3,
    /* causes */
    FetchAccess = 1,
    LoadMisaligned = 4,
    LoadAccess = 5,
    StoreMisaligned = 6,
    StoreAccess = 7,
    LoadPage = 13,
    StorePage = 15,
    None = -1,
    /* registers */
    Mstatus = 0x300,
    Satp = 0x180,
    Pmpcfg0 = 0x3a0,
    Pmpaddr0 = 0x3b0
};

static uint64_t rng;

static uint32_t next_random(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 11);
}

/* An engine, and the protection registers as the guest should read them. */
typedef struct {
    uc_engine *uc;
    bool wide;
    int cause;
    uint64_t addr[Entries];
    uint8_t cfg[Entries];
} Hart;

static void on_exception(uc_engine *uc, uint32_t intno, void *user_data)
{
    ((Hart *)user_data)->cause = (int)intno;
    uc_emu_stop(uc);
}

static void open_hart(Hart *h, bool wide)
{
    uc_hook hook;

    memset(h, 0, sizeof(*h));
    h->wide = wide;
    rng = 0x9e3779b97f4a7c15ull + wide;
    OK(uc_open(UC_ARCH_RISCV, wide ? UC_MODE_RISCV64 : UC_MODE_RISCV32,
               &h->uc));
    OK(uc_mem_map(h->uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(h->uc, Data, DataSize, UC_PROT_ALL));
    OK(uc_hook_add(h->uc, &hook, UC_HOOK_INTR, on_exception, h, 1, 0));
}

static void set_reg(Hart *h, int reg, uint64_t value)
{
    write_word(h->uc, reg, value, h->wide);
}

static uint64_t get_reg(Hart *h, int reg)
{
    return read_word(h->uc, reg);
}

/* Runs one instruction of the code page with a privilege. Returns the cause of
 * its exception, or None. */
static int run(Hart *h, uint32_t insn, int priv)
{
    h->cause = None;
    guest_write_le32(h->uc, Code, insn);
    if (get_reg(h, UC_RISCV_REG_PRIV) != (uint64_t)priv) {
        /* which takes a reservation away */
        set_reg(h, UC_RISCV_REG_PRIV, priv);
    }
    OK(uc_emu_start(h->uc, Code, Code + 4, 0, 0));
    return h->cause;
}

static int write_csr(Hart *h, int csr, uint64_t value)
{
    set_reg(h, UC_RISCV_REG_T0, value);
    return run(h, (uint32_t)csr << 20 | 5 << 15 | 1 << 12 | 0x73, Machine);
}

static uint64_t read_csr(Hart *h, int csr)
{
    TEST_CHECK(run(h, (uint32_t)csr << 20 | 2 << 12 | 6 << 7 | 0x73, Machine) ==
               None);
    return get_reg(h, UC_RISCV_REG_T1);
}

/* a load or store of 1 << BITS bytes with t0 as address and t1 as data */
static uint32_t access_insn(int bits, bool store)
{
    return store ? 6 << 20 | 5 << 15 | (uint32_t)bits << 12 | 0x23
                 : 5 << 15 | (uint32_t)bits << 12 | 6 << 7 | 0x03;
}

static int cfg_csr(const Hart *h, int entry)
{
    return Pmpcfg0 + (h->wide ? entry / 8 * 2 : entry / 4);
}

/* what an entry makes of a write, by the specification */
static bool addr_is_locked(const Hart *h, int entry)
{
    return (h->cfg[entry] & Lock) ||
           (entry + 1 < Entries && (h->cfg[entry + 1] & Lock) &&
            (h->cfg[entry + 1] & Napot) == Tor);
}

static void write_entry_addr(Hart *h, int entry, uint64_t value)
{
    TEST_CHECK(write_csr(h, Pmpaddr0 + entry, value) == None);
    if (!addr_is_locked(h, entry)) {
        h->addr[entry] =
            h->wide ? value & (~(uint64_t)0 >> 10) : (uint32_t)value;
    }
}

/* Writes the register that holds the configuration of the entry. */
static void write_entry_cfg(Hart *h, int entry, uint8_t value)
{
    const int fields = h->wide ? 8 : 4, first = entry / fields * fields;
    uint64_t reg = 0;
    int i;

    for (i = 0; i < fields; i++) {
        reg |= (uint64_t)(first + i == entry ? value : h->cfg[first + i])
               << 8 * i;
    }
    TEST_CHECK(write_csr(h, cfg_csr(h, entry), reg) == None);
    if (!(h->cfg[entry] & Lock)) {
        h->cfg[entry] = value & 0x9f;
        if (!(value & Read)) {
            h->cfg[entry] &= ~Write;
        }
    }
}

/* The code page is open to all, whatever the entries behind the first. */
static void open_code_page(Hart *h)
{
    write_entry_addr(h, 0, (Code >> 2) | (Page / 8 - 1));
    write_entry_cfg(h, 0, Napot | Read | Write | Execute);
}

/* Whether an entry matches a byte, by the specification. */
static bool matches(const Hart *h, int entry, uint64_t byte)
{
    const uint64_t word = byte >> 2, addr = h->addr[entry];

    switch (h->cfg[entry] & Napot) {
    case Tor:
        return (entry == 0 || word >= h->addr[entry - 1]) && word < addr;
    case Na4:
        return word == addr;
    case Napot: {
        const uint64_t low = addr ^ (addr + 1); /* the ones and the zero */

        return (word | low) == (addr | low);
    }
    default:
        return false;
    }
}

/* Whether an access that is not split is permitted. */
static bool permits(const Hart *h, uint64_t address, int size, int what,
                    int priv)
{
    int entry, i;

    for (entry = 0; entry < Entries; entry++) {
        int matched = 0;

        for (i = 0; i < size; i++) {
            matched += matches(h, entry, address + i);
        }
        if (matched == 0) {
            continue;
        }
        if (matched < size) {
            return false;
        }
        return (priv == Machine && !(h->cfg[entry] & Lock)) ||
               (h->cfg[entry] & what);
    }
    return priv == Machine;
}

static void show_entries(const Hart *h)
{
    int i;

    for (i = 0; i < Entries; i++) {
        if (h->cfg[i]) {
            TEST_MSG("  entry %d: %02x, address %llx", i, h->cfg[i],
                     (unsigned long long)h->addr[i] << 2);
        }
    }
}

static uint64_t random_data_address(void)
{
    /* often near the edge of a page */
    return Data + (next_random() % 2 ? next_random() % (DataSize - 16)
                                     : next_random() % 3 * Page + Page - 16 +
                                           next_random() % 32);
}

static void write_random_entry(Hart *h, bool may_lock)
{
    const int entry = 1 + next_random() % (Entries - 1);
    uint8_t cfg = next_random() % 128;
    uint64_t addr = random_data_address() >> 2;

    if ((cfg & Napot) == Napot) {
        addr |= ((uint64_t)1 << next_random() % 12) - 1;
    }
    if (may_lock && next_random() % 4 == 0) {
        cfg |= Lock;
    }
    write_entry_addr(h, entry, addr);
    write_entry_cfg(h, entry, cfg);
}

/* One access of any kind against the model. */
static bool check_random_access(Hart *h, int number)
{
    static const uint8_t nops[8] = {1, 0, 1, 0, 1, 0, 1, 0}; /* c.nop */
    const int priv = next_random() % 3 == 0 ? Machine : next_random() % 2;
    const int kind = next_random() % 5;
    const uint64_t address = random_data_address();
    int expected, got;

    if (kind == 0) {
        const uint64_t pc = address & ~(uint64_t)1;

        expected = permits(h, pc, 2, Execute, priv) ? None : FetchAccess;
        h->cause = None;
        set_reg(h, UC_RISCV_REG_PRIV, priv);
        OK(uc_emu_start(h->uc, pc, Data + DataSize, 0, 1));
        got = h->cause;
        TEST_CHECK(got == expected &&
                   get_reg(h, UC_RISCV_REG_PC) == pc + (got == None ? 2 : 0));
        TEST_MSG("rv%d, access %d: fetch at %llx with privilege %d: %d, not %d",
                 h->wide ? 64 : 32, number, (unsigned long long)pc, priv, got,
                 expected);
    } else {
        const bool store = kind > 2;
        const int what = store ? Write : Read;
        const int bits = next_random() % (h->wide ? 4 : 3), size = 1 << bits;
        const uint64_t next_page = (address | (Page - 1)) + 1;
        const int here =
            address + size > next_page ? (int)(next_page - address) : size;

        expected = permits(h, address, here, what, priv) &&
                           (here == size ||
                            permits(h, next_page, size - here, what, priv))
                       ? None
                   : store ? StoreAccess
                           : LoadAccess;
        set_reg(h, UC_RISCV_REG_T0, address);
        set_reg(h, UC_RISCV_REG_T1, 0);
        got = run(h, access_insn(bits, store), priv);
        TEST_CHECK(got == expected);
        TEST_MSG("rv%d, access %d: %s of %d bytes at %llx with privilege %d: "
                 "%d, not %d",
                 h->wide ? 64 : 32, number, store ? "store" : "load", size,
                 (unsigned long long)address, priv, got, expected);
        if (store) {
            uint8_t now[8];

            OK(uc_mem_read(h->uc, address, now, size));
            /* all of it, or nothing */
            TEST_CHECK(!memcmp(now,
                               got == None ? "\0\0\0\0\0\0\0"
                                           : (const char *)nops + (address & 1),
                               got == None || !(address & 1) ? size : 1));
            OK(uc_mem_write(h->uc, address & ~(uint64_t)1, nops, 8));
            OK(uc_mem_write(h->uc, (address & ~(uint64_t)1) + 8, nops, 8));
        }
    }
    if (got != expected) {
        show_entries(h);
    }
    return got == expected;
}

static void test_random_entries(void)
{
    int round, i;

    for (round = 0; round < 240; round++) {
        uint8_t code[Page];
        Hart h;
        bool good = true;

        open_hart(&h, round & 1);
        for (i = 0; i < Page; i += 2) {
            code[i] = 1;
            code[i + 1] = 0;
        }
        for (i = 0; i < DataSize; i += Page) {
            OK(uc_mem_write(h.uc, Data + i, code, Page));
        }
        open_code_page(&h);
        for (i = next_random() % 8; i >= 0; i--) {
            write_random_entry(&h, round % 4 == 3);
        }
        for (i = 0; i < 120 && good; i++) {
            if (next_random() % 16 == 0) {
                write_random_entry(&h, round % 4 == 3);
            }
            good = check_random_access(&h, round * 1000 + i);
        }
        OK(uc_close(h.uc));
    }
}

/* What the registers keep of what is written. */
static void test_registers(void)
{
    int wide, i;

    for (wide = 0; wide < 2; wide++) {
        Hart h;

        open_hart(&h, wide);
        open_code_page(&h);
        for (i = 0; i < 3000; i++) {
            const int entry = 1 + next_random() % (Entries - 1);
            const uint64_t value =
                (uint64_t)next_random() << 40 ^ next_random();

            if (next_random() % 2) {
                write_entry_addr(&h, entry, value);
            } else {
                write_entry_cfg(&h, entry,
                                i > 2900 ? value : value & ~(uint64_t)Lock);
            }
            if (i % 100 == 99 || i > 2900) {
                const uint64_t cfg = read_csr(&h, cfg_csr(&h, entry));
                const uint64_t addr = read_csr(&h, Pmpaddr0 + entry);
                const uint8_t field = cfg >> 8 * (entry % (wide ? 8 : 4));

                TEST_CHECK(addr == h.addr[entry] && field == h.cfg[entry]);
                TEST_MSG("rv%d, write %d, entry %d: %02x at %llx, not %02x "
                         "at %llx",
                         wide ? 64 : 32, i, entry, field,
                         (unsigned long long)addr, h.cfg[entry],
                         (unsigned long long)h.addr[entry]);
            }
        }
        /* RV64 has no pmpcfg1 and pmpcfg3. */
        TEST_CHECK(write_csr(&h, Pmpcfg0 + 1, 0) == (wide ? 2 : None));
        TEST_CHECK(write_csr(&h, Pmpcfg0 + 3, 0) == (wide ? 2 : None));
        OK(uc_close(h.uc));
    }
}

enum {
    Valid = 1,
    PageR = 2,
    PageW = 4,
    PageX = 8,
    PageU = 16,
    Accessed = 64,
    Dirty = 128,
    /* A virtual page. Its number is that of a page of memory too, which code
     * runs from where nothing is translated. */
    Virtual = Data,
    Physical = Data + 2 * Page,
    Tables = Data + 3 * Page,
    /* in mstatus */
    Mprv = 1 << 17,
    MppSupervisor = 1 << 11
};

static void put_entry(Hart *h, uint64_t at, uint64_t value)
{
    if (h->wide) {
        guest_write_le64(h->uc, at, value);
    } else {
        guest_write_le32(h->uc, at, (uint32_t)value);
    }
}

/* The address of the entry of the last table that maps the virtual page. */
static uint64_t map_page(Hart *h, uint64_t entry_bits)
{
    uint64_t last, entry;

    /* The tables of the lower levels are in one page: Sv39 has the entry 0 of
     * the first two levels, Sv32 that of the first one. */
    last = Tables + (Virtual >> 12) * (h->wide ? 8 : 4);
    entry = (uint64_t)Tables >> 12 << 10 | Valid;
    put_entry(h, Tables, entry);
    entry = (uint64_t)Physical >> 12 << 10 | Valid | entry_bits;
    put_entry(h, last, entry);
    TEST_CHECK(write_csr(h, Satp,
                         (h->wide ? (uint64_t)8 << 60 : (uint64_t)1 << 31) |
                             Tables >> 12) == None);
    return last;
}

static void put_word(Hart *h, uint64_t address, uint32_t value)
{
    guest_write_le32(h->uc, address, value);
}

/* Loads and stores of M mode with the privilege in MPP, which are translated,
 * beside its code, which is not. */
static void test_previous_privilege(void)
{
    int wide, i;

    for (wide = 0; wide < 2; wide++) {
        const uint32_t load = access_insn(2, false);
        Hart h;

        open_hart(&h, wide);
        map_page(&h, PageR | PageW | Accessed | Dirty);
        put_word(&h, Virtual, load);
        put_word(&h, Virtual + 0x800, 1);
        put_word(&h, Physical, 0);
        put_word(&h, Physical + 0x800, 2);
        TEST_CHECK(write_csr(&h, Mstatus, Mprv | MppSupervisor) == None);
        for (i = 0; i < 8; i++) {
            const bool same_page = i & 1;

            if (i & 2) {
                OK(uc_ctl_flush_tlb(h.uc));
            }
            set_reg(&h, UC_RISCV_REG_T0, Virtual + 0x800);
            set_reg(&h, UC_RISCV_REG_T1, 0);
            if (same_page) {
                h.cause = None;
                OK(uc_emu_start(h.uc, Virtual, Virtual + 4, 0, 0));
            } else {
                run(&h, load, Machine);
            }
            TEST_CHECK(h.cause == None && get_reg(&h, UC_RISCV_REG_T1) == 2);
            TEST_MSG("rv%d, load %d: %d, exception %d", wide ? 64 : 32, i,
                     (int)get_reg(&h, UC_RISCV_REG_T1), h.cause);
        }
        /* MRET leaves U in MPP. The page is one of S. */
        set_reg(&h, UC_RISCV_REG_MEPC, Code + 4);
        TEST_CHECK(run(&h, 0x30200073, Machine) == None);
        set_reg(&h, UC_RISCV_REG_T0, Virtual + 0x800);
        TEST_CHECK(run(&h, load, Machine) == LoadPage);
        /* Without MPRV nothing is translated. */
        TEST_CHECK(write_csr(&h, Mstatus, MppSupervisor) == None);
        set_reg(&h, UC_RISCV_REG_T0, Virtual + 0x800);
        TEST_CHECK(run(&h, load, Machine) == None &&
                   get_reg(&h, UC_RISCV_REG_T1) == 1);
        OK(uc_close(h.uc));
    }
}

/* Makes a load, a store and a fetch in the virtual page with the privilege of
 * S. The first two are instructions of M mode, whose code needs no table. */
static void check_kinds(Hart *h, const char *what, uint64_t address, int load,
                        int store, int fetch)
{
    const int expected[3] = {load, store, fetch};
    int got[3];

    TEST_CHECK(write_csr(h, Mstatus, Mprv | MppSupervisor) == None);
    set_reg(h, UC_RISCV_REG_T0, address);
    got[0] = run(h, access_insn(2, false), Machine);
    got[1] = run(h, access_insn(2, true), Machine);
    h->cause = None;
    set_reg(h, UC_RISCV_REG_PRIV, Supervisor);
    OK(uc_emu_start(h->uc, address, 0xf0000000, 0, 1));
    got[2] = h->cause;
    TEST_CHECK(!memcmp(got, expected, sizeof(got)));
    TEST_MSG("rv%d, %s: load %d, store %d, fetch %d instead of %d, %d, %d",
             h->wide ? 64 : 32, what, got[0], got[1], got[2], load, store,
             fetch);
}

/* The protection of the page tables, and of the parts of a page that they
 * map. */
static void test_page_tables(void)
{
    const int rwx = PageR | PageW | PageX;
    int wide;

    for (wide = 0; wide < 2; wide++) {
        uint64_t last;
        Hart h;

        open_hart(&h, wide);
        set_reg(&h, UC_RISCV_REG_T1, 0x13); /* nop */
        put_word(&h, Physical, 0x13);
        put_word(&h, Physical + 0x800, 0x13);
        last = map_page(&h, rwx | Accessed | Dirty);
        check_kinds(&h, "mapped", Virtual, None, None, None);

        /* the first half of the page only */
        write_entry_addr(&h, 0, (Code >> 2) | (Page / 8 - 1));
        write_entry_cfg(&h, 0, Napot | Read | Write | Execute);
        write_entry_addr(&h, 1, Physical >> 2);
        write_entry_addr(&h, 2, (Physical + 0x800) >> 2);
        write_entry_addr(&h, 3, Tables >> 2);
        write_entry_addr(&h, 4, (Tables + Page) >> 2);
        write_entry_cfg(&h, 2, Tor | Read | Write | Execute);
        write_entry_cfg(&h, 4, Tor | Read | Write);
        check_kinds(&h, "the half with an entry", Virtual, None, None, None);
        check_kinds(&h, "the other half", Virtual + 0x800, LoadAccess,
                    StoreAccess, FetchAccess);
        check_kinds(&h, "a page without mapping", Virtual + Page, LoadPage,
                    StorePage, 12);

        /* tables that S mode may read, and not write */
        write_entry_cfg(&h, 4, Tor | Read);
        check_kinds(&h, "tables to be read", Virtual, None, None, None);
        map_page(&h, rwx | Accessed);
        check_kinds(&h, "no dirty bit", Virtual, None, StoreAccess, None);
        map_page(&h, rwx);
        check_kinds(&h, "no accessed bit", Virtual, LoadAccess, StoreAccess,
                    FetchAccess);
        /* and that it may not read */
        map_page(&h, rwx | Accessed | Dirty);
        write_entry_cfg(&h, 4, Tor);
        check_kinds(&h, "tables without access", Virtual, LoadAccess,
                    StoreAccess, FetchAccess);
        write_entry_cfg(&h, 4, Tor | Read | Write);
        check_kinds(&h, "tables with access", Virtual, None, None, None);
        if (wide) {
            uint64_t entry = 0;

            /* bits that are reserved, and no part of the address */
            entry = guest_read_le64(h.uc, last);
            entry |= (uint64_t)1 << 58;
            guest_write_le64(h.uc, last, entry);
            OK(uc_ctl_flush_tlb(h.uc));
            check_kinds(&h, "a reserved bit", Virtual, LoadPage, StorePage, 12);
        }
        OK(uc_close(h.uc));
    }
}

/* An atomic instruction that may not access memory raises the exception of a
 * store. LR is a load. */
static void test_atomics(void)
{
    static const struct {
        const char *name;
        uint32_t insn;
        bool load;
    } insns[] = {
        /* with t0 as address, t1 as operand and result */
        {"amoadd", 0x00000000},  {"amoswap", 0x08000000},
        {"amoxor", 0x20000000},  {"amomax", 0xa0000000},
        {"amominu", 0xc0000000}, {"lr", 0x10000000, true},
    };
    int wide, i, bits;

    for (wide = 0; wide < 2; wide++) {
        Hart h;

        open_hart(&h, wide);
        write_entry_addr(&h, 0, (Code >> 2) | (Page / 8 - 1));
        write_entry_cfg(&h, 0, Napot | Read | Write | Execute);
        write_entry_addr(&h, 1, (Data >> 2) | (Page / 8 - 1));
        write_entry_cfg(&h, 1, Napot | Read);
        write_entry_addr(&h, 2, ((Data + Page) >> 2) | (Page / 8 - 1));
        write_entry_cfg(&h, 2, Napot | Read | Write);
        for (bits = 2; bits < 3 + wide; bits++) {
            for (i = 0; i < (int)(sizeof(insns) / sizeof(insns[0])); i++) {
                const bool load = insns[i].load;
                const uint32_t insn = insns[i].insn | (load ? 0 : 6 << 20) |
                                      5 << 15 | (uint32_t)bits << 12 | 6 << 7 |
                                      0x2f;
                /* permitted, read only, without access, not aligned */
                static const uint64_t at[4] = {
                    Data + Page, Data, Data + 2 * Page, Data + Page + 2};
                const int expected[4] = {None, load ? None : StoreAccess,
                                         load ? LoadAccess : StoreAccess,
                                         load ? LoadMisaligned
                                              : StoreMisaligned};
                int k;

                for (k = 0; k < 4; k++) {
                    int got;

                    set_reg(&h, UC_RISCV_REG_T0, at[k]);
                    got = run(&h, insn, User);
                    TEST_CHECK(got == expected[k]);
                    TEST_MSG("rv%d, %s of %d bytes at %llx: %d, not %d",
                             wide ? 64 : 32, insns[i].name, 1 << bits,
                             (unsigned long long)at[k], got, expected[k]);
                }
            }
        }
        OK(uc_close(h.uc));
    }
}

/* SC accesses memory if there is a reservation. The page is protected behind
 * the LR that makes it, for M mode too. */
static void test_store_conditional(void)
{
    static const uint8_t cfg[3] = {Read | Write, Read, 0};
    int wide, bits, i;

    for (wide = 0; wide < 2; wide++) {
        for (bits = 2; bits < 3 + wide; bits++) {
            for (i = 0; i < 3; i++) {
                const uint32_t insn = 0x2f | (uint32_t)bits << 12 | 5 << 15;
                const int expected = i ? StoreAccess : None;
                Hart h;
                int got;

                open_hart(&h, wide);
                write_entry_addr(&h, 1, (Data >> 2) | (Page / 8 - 1));
                set_reg(&h, UC_RISCV_REG_T0, Data);
                TEST_CHECK(run(&h, insn | 0x10000000 | 7 << 7, Machine) ==
                           None);
                write_entry_cfg(&h, 1, Napot | Lock | cfg[i]);
                set_reg(&h, UC_RISCV_REG_T0, Data);
                set_reg(&h, UC_RISCV_REG_T1, 5);
                got = run(&h, insn | 0x18000000 | 6 << 20 | 6 << 7, Machine);
                TEST_CHECK(got == expected &&
                           get_reg(&h, UC_RISCV_REG_T1) == (i ? 5 : 0));
                TEST_MSG("rv%d, sc of %d bytes, page with %x: %d, not %d",
                         wide ? 64 : 32, 1 << bits, cfg[i], got, expected);
                OK(uc_close(h.uc));
            }
        }
    }
}

TEST_LIST = {
    {"test_random_entries", test_random_entries},
    {"test_registers", test_registers},
    {"test_previous_privilege", test_previous_privilege},
    {"test_page_tables", test_page_tables},
    {"test_atomics", test_atomics},
    {"test_store_conditional", test_store_conditional},
    {NULL, NULL},
};
