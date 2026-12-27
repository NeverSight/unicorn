/* Original tests of the translation of addresses, for programs and for the
 * API, NeverD contributors, 2026-12-27. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

enum { Page = 0x1000 };

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_reg(uc_engine *uc, int reg, uint64_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

/* What the API finds at an address, for an access of each kind. */
static void check_address(uc_engine *uc, const char *name, uint64_t address,
                          uc_prot prot, uint64_t expected)
{
    uint64_t physical = 0;
    uint8_t byte = 0, want = 0;
    uc_err err = uc_vmem_translate(uc, address, prot, &physical);

    TEST_CHECK(err == UC_ERR_OK && physical == expected);
    TEST_MSG("%s, access %d: %s, %llx, not %llx", name, prot, uc_strerror(err),
             (unsigned long long)physical, (unsigned long long)expected);
    OK(uc_mem_read(uc, expected, &want, 1));
    err = uc_vmem_read(uc, address, prot, &byte, 1);
    TEST_CHECK(err == UC_ERR_OK && byte == want);
    TEST_MSG("%s, access %d: %s, a byte %02x, not %02x", name, prot,
             uc_strerror(err), byte, want);
}

/* The API reads the bytes of a page for the kinds of access that it permits,
 * whether or not the program has stored to it. */
static void test_read_for_each_access(void)
{
    static const struct {
        const char *name;
        uc_arch arch;
        int mode;
    } targets[] = {
        {"x86-32", UC_ARCH_X86, UC_MODE_32},
        {"x86-64", UC_ARCH_X86, UC_MODE_64},
        {"ARM", UC_ARCH_ARM, UC_MODE_ARM},
        {"ARM64", UC_ARCH_ARM64, UC_MODE_ARM},
        {"MIPS", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN},
        {"RISC-V 64", UC_ARCH_RISCV, UC_MODE_RISCV64},
        {"PowerPC", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN},
        {"s390x", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN},
        {"m68k", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN},
        {"TriCore", UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN},
    };
    static const uc_prot kinds[] = {UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC,
                                    UC_PROT_ALL};
    enum { Address = 0x100000, Size = 0x4000 };

    for (size_t i = 0; i < sizeof(targets) / sizeof(*targets); i++) {
        if (!uc_arch_supported(targets[i].arch)) {
            continue;
        }
        for (int permitted = 0; permitted < 4; permitted++) {
            uc_engine *uc;

            OK(uc_open(targets[i].arch, targets[i].mode, &uc));
            OK(uc_mem_map(uc, Address, Size, kinds[permitted]));
            OK(uc_mem_write(uc, Address, "bytes", 5));
            for (int asked = 0; asked < 3; asked++) {
                char bytes[5] = "";
                uc_err err = uc_vmem_read(uc, Address, kinds[asked], bytes, 5);
                const bool same = !memcmp(bytes, "bytes", 5);

                TEST_CHECK(kinds[asked] & kinds[permitted]
                               ? err == UC_ERR_OK && same
                               : err == UC_ERR_READ_PROT && !same);
                TEST_MSG("%s, a page for access %d, read for %d: %s, %.5s",
                         targets[i].name, kinds[permitted], kinds[asked],
                         uc_strerror(err), bytes);
            }
            OK(uc_close(uc));
        }
    }
}

enum { Wide = 0x40000000 };
static const uint64_t behind_4g = 0x300000000;

static bool map_behind_4g(uc_engine *uc, uint64_t address, uc_mem_type type,
                          uc_tlb_entry *entry, void *user_data)
{
    entry->paddr = address < Wide ? address : address - Wide + behind_4g;
    entry->perms = UC_PROT_ALL;
    return true;
}

struct told {
    unsigned calls;
    uint64_t address;
};

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    struct told *told = user_data;

    told->calls++;
    told->address = address;
}

/* A physical address can be wider than the registers. */
static void test_wide_physical_address(void)
{
    static const struct {
        const char *name;
        uc_arch arch;
        int mode, base;
        unsigned size;
        const char *load, *store;
    } targets[] = {
        {"x86-32", UC_ARCH_X86, UC_MODE_32, UC_X86_REG_EBX, 2, "\x8b\x0b",
         "\x89\x0b"},
        {"ARM", UC_ARCH_ARM, UC_MODE_ARM, UC_ARM_REG_R3, 4, "\x00\x10\x93\xe5",
         "\x00\x10\x83\xe5"},
        {"MIPS", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
         UC_MIPS_REG_4, 4, "\x8c\x85\x00\x00", "\xac\x85\x00\x00"},
        {"RISC-V 32", UC_ARCH_RISCV, UC_MODE_RISCV32, UC_RISCV_REG_A2, 4,
         "\x83\x25\x06\x00", "\x23\x20\xb6\x00"},
        {"PowerPC", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN,
         UC_PPC_REG_4, 4, "\x80\xa4\x00\x00", "\x90\xa4\x00\x00"},
        {"SPARC", UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN,
         UC_SPARC_REG_O1, 4, "\xd4\x02\x40\x00", "\xd4\x22\x40\x00"},
    };
    enum { Size = 0x4000, Run = 0x2000, At = 0x120 };

    for (size_t i = 0; i < sizeof(targets) / sizeof(*targets); i++) {
        char low[4] = "", bytes[4] = "";
        const unsigned size = targets[i].size;
        struct told told = {0};
        uint64_t physical = 0;
        uc_engine *uc;
        uc_hook hook;

        if (!uc_arch_supported(targets[i].arch)) {
            continue;
        }
        OK(uc_open(targets[i].arch, targets[i].mode, &uc));
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, map_behind_4g, NULL, 1, 0));
        OK(uc_mem_map(uc, 0, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, behind_4g, Size, UC_PROT_ALL));

        OK(uc_vmem_translate(uc, Wide + At, UC_PROT_READ, &physical));
        TEST_CHECK(physical == behind_4g + At);
        TEST_MSG("%s: %llx", targets[i].name, (unsigned long long)physical);
        OK(uc_vmem_write(uc, Wide + At, UC_PROT_WRITE, "wide", 4));
        OK(uc_mem_read(uc, At, low, 4));
        OK(uc_mem_read(uc, behind_4g + At, bytes, 4));
        TEST_CHECK(!memcmp(low, "\0\0\0", 4) && !memcmp(bytes, "wide", 4));
        TEST_MSG("%s: wrote %.4s to %x, %.4s to %llx", targets[i].name, low, At,
                 bytes, (unsigned long long)behind_4g + At);
        for (int written = 0; written < 2; written++) {
            memset(bytes, 0, sizeof(bytes));
            OK(uc_vmem_read(uc, Wide + At,
                            written ? UC_PROT_WRITE : UC_PROT_READ, bytes, 4));
            TEST_CHECK(!memcmp(bytes, "wide", 4));
            TEST_MSG("%s: read %.4s", targets[i].name, bytes);
        }

        /* The program loads the bytes and stores them over others. */
        OK(uc_mem_write(uc, Run, targets[i].load, size));
        OK(uc_mem_write(uc, Run + size, targets[i].store, size));
        write_reg(uc, targets[i].base, Wide + At);
        OK(uc_emu_start(uc, Run, Run + size, 0, 0));
        OK(uc_mem_write(uc, behind_4g + At, "????", 4));
        OK(uc_emu_start(uc, Run + size, Run + 2 * size, 0, 0));
        OK(uc_mem_read(uc, At, low, 4));
        OK(uc_mem_read(uc, behind_4g + At, bytes, 4));
        TEST_CHECK(!memcmp(low, "\0\0\0", 4) && !memcmp(bytes, "wide", 4));
        TEST_MSG("%s: stored %.4s to %x, %.4s to %llx", targets[i].name, low,
                 At, bytes, (unsigned long long)behind_4g + At);
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       on_access, &told, 1, 0));
        for (unsigned access = 1; access <= 2; access++) {
            OK(uc_emu_start(uc, Run + size * (access - 1), Run + size * access,
                            0, 0));
            TEST_CHECK(told.calls == access && told.address == behind_4g + At);
            TEST_MSG("%s: access %u, a hook told %u times, of %llx",
                     targets[i].name, access, told.calls,
                     (unsigned long long)told.address);
        }
        OK(uc_close(uc));
    }
}

static void put32(uc_engine *uc, uint64_t address, uint32_t value,
                  bool big_endian)
{
    uint8_t bytes[4];

    for (int i = 0; i < 4; i++) {
        bytes[i] = (uint8_t)(value >> (big_endian ? 24 - 8 * i : 8 * i));
    }
    OK(uc_mem_write(uc, address, bytes, sizeof(bytes)));
}

/* The page tables of RISC-V 32 and SPARC V8 have wider addresses in them, and
 * can be there themselves. */
static void test_page_tables_behind_4g(void)
{
    enum { Run = 0x10000, Size = 0x4000, At = 0x120, Value = 0x01020304 };
    const uint64_t tables = behind_4g + 0x1000000;
    uint64_t result;
    uint8_t bytes[4];
    uc_engine *uc;

    if (uc_arch_supported(UC_ARCH_RISCV)) {
        /* lw a1, 0(a2); addi a1, a1, 1; sw a1, 4(a2) */
        static const char code[] = "\x83\x25\x06\x00\x93\x85\x15\x00"
                                   "\x23\x22\xb6\x00";

        OK(uc_open(UC_ARCH_RISCV, UC_MODE_RISCV32, &uc));
        OK(uc_mem_map(uc, 0, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Run, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, behind_4g, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, tables, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Run, code, sizeof(code) - 1));
        put32(uc, behind_4g + At, Value, false);
        /* one page of 4 MB, valid, for reads and writes, used and written */
        put32(uc, tables + (Wide >> 22) * 4, (uint32_t)(behind_4g >> 2) | 0xc7,
              false);
        write_reg(uc, UC_RISCV_REG_SATP, 0x80000000 | tables >> 12);
        /* data accesses of the machine mode are made as in supervisor mode */
        write_reg(uc, UC_RISCV_REG_MSTATUS, 1 << 17 | 1 << 11);
        write_reg(uc, UC_RISCV_REG_A2, Wide + At);
        OK(uc_emu_start(uc, Run, Run + sizeof(code) - 1, 0, 0));
        result = read_reg(uc, UC_RISCV_REG_A1);
        TEST_CHECK(result == Value + 1);
        TEST_MSG("RISC-V: %llx", (unsigned long long)result);
        OK(uc_mem_read(uc, behind_4g + At + 4, bytes, 4));
        TEST_CHECK(!memcmp(bytes, "\5\3\2\1", 4));
        TEST_MSG("RISC-V: stored %02x%02x%02x%02x", bytes[0], bytes[1],
                 bytes[2], bytes[3]);
        OK(uc_close(uc));
    }
    if (uc_arch_supported(UC_ARCH_SPARC)) {
        /* sta %o0, [%g1] 4; sta %o3, [%g0] 4; ld [%o1], %o2; add %o2, 1, %o2;
         * st %o2, [%o1 + 4]: the table of the contexts, translation on */
        static const char code[] = "\xd0\xa0\x40\x80"
                                   "\xd6\xa0\x00\x80"
                                   "\xd4\x02\x40\x00\x94\x02\xa0\x01"
                                   "\xd4\x22\x60\x04";
        const uint64_t level1 = tables + 0x400;

        OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_SPARC32_TI_SUPERSPARC_II));
        OK(uc_mem_map(uc, 0, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Run, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, behind_4g, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, tables, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Run, code, sizeof(code) - 1));
        put32(uc, behind_4g + At, Value, true);
        put32(uc, tables, (uint32_t)(level1 >> 4) | 1, true);
        /* pages of 16 MB, for all accesses: the code, and the data */
        put32(uc, level1, 0x6e, true);
        put32(uc, level1 + (Wide >> 24) * 4, (uint32_t)(behind_4g >> 4) | 0x6e,
              true);
        write_reg(uc, UC_SPARC_REG_PSR, 0x80); /* supervisor mode */
        write_reg(uc, UC_SPARC_REG_G1, 0x100);
        write_reg(uc, UC_SPARC_REG_O0, tables >> 4);
        write_reg(uc, UC_SPARC_REG_O3, 1);
        write_reg(uc, UC_SPARC_REG_O1, Wide + At);
        OK(uc_emu_start(uc, Run, Run + sizeof(code) - 1, 0, 0));
        result = read_reg(uc, UC_SPARC_REG_O2);
        TEST_CHECK(result == Value + 1);
        TEST_MSG("SPARC: %llx", (unsigned long long)result);
        OK(uc_mem_read(uc, behind_4g + At + 4, bytes, 4));
        TEST_CHECK(!memcmp(bytes, "\1\2\3\5", 4));
        TEST_MSG("SPARC: stored %02x%02x%02x%02x", bytes[0], bytes[1], bytes[2],
                 bytes[3]);
        OK(uc_close(uc));
    }
}

/* Instructions are translated by a block of the memory management unit, data
 * is not translated. */
static void test_ppc_fetch_translation(void)
{
    enum { Code = 0x10000, Virtual = 0x40000000, Physical = 0x100000 };
    /* mtspr IBAT0U, r3; mtspr IBAT0L, r4 */
    static const char code[] = "\x7c\x70\x83\xa6\x7c\x91\x83\xa6";
    uc_engine *uc;

    if (!uc_arch_supported(UC_ARCH_PPC)) {
        return;
    }
    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Physical, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Virtual, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code) - 1));
    OK(uc_mem_write(uc, Physical, "\x11", 1));
    OK(uc_mem_write(uc, Virtual, "\x22", 1));
    write_reg(uc, UC_PPC_REG_3, Virtual | 3);  /* 128 KB, valid */
    write_reg(uc, UC_PPC_REG_4, Physical | 2); /* read and write */
    OK(uc_emu_start(uc, Code, Code + sizeof(code) - 1, 0, 0));
    write_reg(uc, UC_PPC_REG_MSR, 0x20); /* IR */

    check_address(uc, "PowerPC", Virtual, UC_PROT_EXEC, Physical);
    check_address(uc, "PowerPC", Virtual, UC_PROT_READ, Virtual);
    check_address(uc, "PowerPC", Virtual, UC_PROT_WRITE, Virtual);
    OK(uc_close(uc));
}

/* The address spaces of s390x: the page at Virtual is that at Primary, or that
 * at Secondary. The code is where its address says in both. */
enum {
    Code = 0x10000,
    Virtual = 0x20000,
    Tables = 0x30000, /* one segment and one page table for each space */
    Primary = 0x40000,
    Secondary = 0x50000,
};

enum { Real = 0, Dat = 1 };
enum { PrimaryMode = 0, AccessRegisterMode = 1, SecondaryMode = 2 };

static const char in_primary[] = "a word in the primary space";
static const char in_secondary[] = "a word in the secondary one";

static uint64_t psw_mask(int dat, int mode)
{
    return (uint64_t)dat << 58 | (uint64_t)mode << 46 | (uint64_t)3 << 31;
}

static void put64(uc_engine *uc, uint64_t address, uint64_t value)
{
    uint8_t bytes[8];

    for (int i = 0; i < 8; i++) {
        bytes[i] = (uint8_t)(value >> (56 - 8 * i));
    }
    OK(uc_mem_write(uc, address, bytes, sizeof(bytes)));
}

static uint64_t loaded(const char *bytes)
{
    uint64_t value = 0;

    for (int i = 0; i < 8; i++) {
        value = value << 8 | (uint8_t)bytes[i];
    }
    return value;
}

static uc_engine *open_s390x(const char *code, size_t size)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, 0, 2 * Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Tables, 4 * Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Primary, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Secondary, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Virtual, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, size));
    OK(uc_mem_write(uc, Primary, in_primary, sizeof(in_primary)));
    OK(uc_mem_write(uc, Secondary, in_secondary, sizeof(in_secondary)));
    for (int space = 0; space < 2; space++) {
        const uint64_t segments = Tables + space * 2 * Page;
        const uint64_t pages = segments + Page;

        put64(uc, segments, pages);
        put64(uc, pages + Code / Page * 8, Code);
        put64(uc, pages + Virtual / Page * 8, space ? Secondary : Primary);
        write_reg(uc, space ? UC_S390X_REG_CR7 : UC_S390X_REG_CR1, segments);
    }
    write_reg(uc, UC_S390X_REG_R3, Virtual);
    return uc;
}

static void test_s390x_fetch_translation(void)
{
    /* lg %r2, 0(%r3) */
    static const char code[] = "\xe3\x20\x30\x00\x00\x04";
    uc_engine *uc;

    if (!uc_arch_supported(UC_ARCH_S390X)) {
        return;
    }
    uc = open_s390x(code, sizeof(code) - 1);
    write_reg(uc, UC_S390X_REG_PSWM, psw_mask(Dat, SecondaryMode));
    check_address(uc, "s390x, secondary", Virtual, UC_PROT_EXEC, Primary);
    check_address(uc, "s390x, secondary", Virtual, UC_PROT_READ, Secondary);
    check_address(uc, "s390x, secondary", Virtual, UC_PROT_WRITE, Secondary);
    OK(uc_emu_start(uc, Code, Code + sizeof(code) - 1, 0, 0));
    TEST_CHECK(read_reg(uc, UC_S390X_REG_R2) == loaded(in_secondary));
    write_reg(uc, UC_S390X_REG_PSWM, psw_mask(Dat, PrimaryMode));
    check_address(uc, "s390x, primary", Virtual, UC_PROT_EXEC, Primary);
    check_address(uc, "s390x, primary", Virtual, UC_PROT_READ, Primary);
    OK(uc_emu_start(uc, Code, Code + sizeof(code) - 1, 0, 0));
    TEST_CHECK(read_reg(uc, UC_S390X_REG_R2) == loaded(in_primary));
    OK(uc_close(uc));
}

static void on_interrupt(uc_engine *uc, uint32_t number, void *user_data)
{
    ++*(unsigned *)user_data;
    OK(uc_emu_stop(uc)); /* and is not raised again for ever */
}

/* What an instruction finds through the access registers is not implemented:
 * the run says so, in front of the first instruction in that mode, whichever
 * way led into it. */
static void test_s390x_access_register_mode(void)
{
    /* sacf 0x200; lg %r2, 0(%r3) */
    static const char code[] = "\xb2\x79\x02\x00\xe3\x20\x30\x00\x00\x04";
    enum { Load = Code + 4, End = Load + 6 };
    uint64_t physical, mask, pc, value;
    unsigned interrupts;
    uint8_t byte = 0;
    uc_engine *uc;
    uc_hook hook;
    uc_err err;

    if (!uc_arch_supported(UC_ARCH_S390X)) {
        return;
    }
    for (int way = 0; way < 2; way++) {
        const uint64_t begin = way ? Load : Code;

        uc = open_s390x(code, sizeof(code) - 1);
        interrupts = 0;
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &interrupts, 1,
                       0));
        write_reg(uc, UC_S390X_REG_R2, 1);
        write_reg(uc, UC_S390X_REG_PSWM,
                  psw_mask(Dat, way ? AccessRegisterMode : PrimaryMode));
        err = uc_emu_start(uc, begin, Load, 0, 0);
        mask = read_reg(uc, UC_S390X_REG_PSWM);
        TEST_CHECK(err == UC_ERR_OK && (mask >> 46 & 3) == AccessRegisterMode);
        TEST_MSG("way %d, into the mode: %s, PSW mask %llx", way,
                 uc_strerror(err), (unsigned long long)mask);
        for (int counted = 0; counted < 2; counted++) {
            err = uc_emu_start(uc, Load, End, 0, counted);
            pc = read_reg(uc, UC_S390X_REG_PC);
            value = read_reg(uc, UC_S390X_REG_R2);
            TEST_CHECK(err == UC_ERR_EXCEPTION && !interrupts && pc == Load &&
                       value == 1);
            TEST_MSG("way %d: %s, PC %llx, register %llx, %u interrupts", way,
                     uc_strerror(err), (unsigned long long)pc,
                     (unsigned long long)value, interrupts);
        }

        /* Nor has the API an answer, but for a fetch. */
        uc_assert_err(UC_ERR_READ_PROT,
                      uc_vmem_translate(uc, Virtual, UC_PROT_READ, &physical));
        uc_assert_err(UC_ERR_WRITE_PROT,
                      uc_vmem_translate(uc, Virtual, UC_PROT_WRITE, &physical));
        uc_assert_err(UC_ERR_READ_PROT,
                      uc_vmem_read(uc, Virtual, UC_PROT_READ, &byte, 1));
        uc_assert_err(UC_ERR_WRITE_PROT,
                      uc_vmem_write(uc, Virtual, UC_PROT_WRITE, &byte, 1));
        check_address(uc, "s390x, access registers", Virtual, UC_PROT_EXEC,
                      Primary);

        /* Without translation there is nothing to look up. */
        write_reg(uc, UC_S390X_REG_PSWM, psw_mask(Real, AccessRegisterMode));
        OK(uc_mem_write(uc, Virtual, in_primary, sizeof(in_primary)));
        OK(uc_emu_start(uc, Load, End, 0, 0));
        TEST_CHECK(read_reg(uc, UC_S390X_REG_R2) == loaded(in_primary));
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_read_for_each_access", test_read_for_each_access},
    {"test_wide_physical_address", test_wide_physical_address},
    {"test_page_tables_behind_4g", test_page_tables_behind_4g},
    {"test_ppc_fetch_translation", test_ppc_fetch_translation},
    {"test_s390x_fetch_translation", test_s390x_fetch_translation},
    {"test_s390x_access_register_mode", test_s390x_access_register_mode},
    {NULL, NULL}};
