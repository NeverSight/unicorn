/* Original tests of instructions with two operands in memory, one of which goes
 * away while the other one is accessed, NeverD contributors, 2026-12-27.
 * Licensed under the same terms as the Unicorn unit tests. */
#define TEST_CASE_MAXSIZE 160
#include "unicorn_test.h"

/* A callback is called for the first operand, and takes the memory of the
 * second one away. The instruction accesses what is there from then on. */
enum {
    Code = 0x10000,
    Watched = 0x400000,
    Other = 0x500000,
    Size = 0x4000,
    Length = 32,
    Calls = 5,
    Registers = 7,
};

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum { Unmapped, OtherRam, Device, Ways };
static const char *const ways[] = {"unmapped", "other RAM", "a device"};

enum { ByDevice, ByHook, Callers };

struct insn {
    const char *name;
    uc_arch arch;
    int mode;
    unsigned size;
    const char *code;
    int watched, other;               /* registers with addresses */
    int watched_length, other_length; /* registers, or 0 */
};

#define S390X UC_ARCH_S390X, UC_MODE_BIG_ENDIAN
#define X86 UC_ARCH_X86, UC_MODE_64
#define R(n) UC_S390X_REG_R##n

static const struct insn insns[] = {
    {"mvc other, watched", S390X, 6, "\xd2\x1f\x30\x08\x20\x08", R(2), R(3)},
    {"mvc watched, other", S390X, 6, "\xd2\x1f\x20\x08\x30\x08", R(2), R(3)},
    {"xc other, watched", S390X, 6, "\xd7\x1f\x30\x08\x20\x08", R(2), R(3)},
    {"xc watched, other", S390X, 6, "\xd7\x1f\x20\x08\x30\x08", R(2), R(3)},
    {"nc other, watched", S390X, 6, "\xd4\x1f\x30\x08\x20\x08", R(2), R(3)},
    {"oc watched, other", S390X, 6, "\xd6\x1f\x20\x08\x30\x08", R(2), R(3)},
    {"clc other, watched", S390X, 6, "\xd5\x1f\x30\x08\x20\x08", R(2), R(3)},
    {"mvcin other, watched", S390X, 6, "\xe8\x07\x30\x08\x20\x0f", R(2), R(3)},
    {"mvcin watched, other", S390X, 6, "\xe8\x07\x20\x08\x30\x0f", R(2), R(3)},
    {"mvn other, watched", S390X, 6, "\xd1\x07\x30\x08\x20\x08", R(2), R(3)},
    {"mvz other, watched", S390X, 6, "\xd3\x07\x30\x08\x20\x08", R(2), R(3)},
    {"mvo other, watched", S390X, 6, "\xf1\x77\x30\x08\x20\x08", R(2), R(3)},
    {"pack other, watched", S390X, 6, "\xf2\x77\x30\x08\x20\x08", R(2), R(3)},
    {"unpk other, watched", S390X, 6, "\xf3\x77\x30\x08\x20\x08", R(2), R(3)},
    {"tr other, watched", S390X, 6, "\xdc\x07\x30\x08\x20\x00", R(2), R(3)},
    {"mvcl other, watched", S390X, 2, "\x0e\x42", R(2), R(4), R(3), R(5)},
    {"mvcl watched, other", S390X, 2, "\x0e\x24", R(2), R(4), R(3), R(5)},
    {"mvcle other, watched", S390X, 4, "\xa8\x42\x00\x00", R(2), R(4), R(3),
     R(5)},
    {"clcl other, watched", S390X, 2, "\x0f\x42", R(2), R(4), R(3), R(5)},
    {"mvst other, watched", S390X, 4, "\xb2\x55\x00\x32", R(2), R(3)},
    {"mvpg other, watched", S390X, 4, "\xb2\x54\x00\x32", R(2), R(3)},
    {"rep movsb", X86, 2, "\xf3\xa4", UC_X86_REG_RSI, UC_X86_REG_RDI,
     UC_X86_REG_RCX},
    {"rep movsb to watched", X86, 2, "\xf3\xa4", UC_X86_REG_RDI, UC_X86_REG_RSI,
     UC_X86_REG_RCX},
    {"rep movsq", X86, 3, "\xf3\x48\xa5", UC_X86_REG_RSI, UC_X86_REG_RDI,
     UC_X86_REG_RCX},
    {"repe cmpsb", X86, 2, "\xf3\xa6", UC_X86_REG_RSI, UC_X86_REG_RDI,
     UC_X86_REG_RCX},
    {"push [watched]", X86, 2, "\xff\x36", UC_X86_REG_RSI, UC_X86_REG_RSP},
    {"pop [watched]", X86, 2, "\x8f\x06", UC_X86_REG_RSI, UC_X86_REG_RSP},
};

struct result {
    uc_err err;
    unsigned calls;
    uint64_t registers[Registers], stored;
    bool mapped;
    uint8_t bytes[Size];
};

static struct {
    unsigned take_at, calls;
    int way;
    uint64_t stored; /* to devices: a sum that depends on the order */
} state;

static uint64_t read_device(uc_engine *uc, uint64_t offset, unsigned size,
                            void *user_data)
{
    return 0x0c0c0c0c0c0c0c0cull;
}

static void write_device(uc_engine *uc, uint64_t offset, unsigned size,
                         uint64_t value, void *user_data)
{
    state.stored = state.stored * 31 + offset * 7 + value + size;
}

static void access_watched(uc_engine *uc)
{
    if (++state.calls != state.take_at) {
        return;
    }
    OK(uc_mem_unmap(uc, Other, Size));
    if (state.way == OtherRam) {
        OK(uc_mem_map(uc, Other, Size, UC_PROT_ALL));
    } else if (state.way == Device) {
        OK(uc_mmio_map(uc, Other, Size, read_device, NULL, write_device, NULL));
    }
}

static uint64_t read_watched(uc_engine *uc, uint64_t offset, unsigned size,
                             void *user_data)
{
    access_watched(uc);
    return 0x0c0c0c0c0c0c0c0cull;
}

static void write_watched(uc_engine *uc, uint64_t offset, unsigned size,
                          uint64_t value, void *user_data)
{
    write_device(uc, offset, size, value, NULL);
    access_watched(uc);
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    if (address - Watched < Size) {
        access_watched(uc);
    }
}

static void on_any_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                          int size, int64_t value, void *user_data)
{
}

/* With EACH, no access goes to the memory of the host at once. */
static void run_insn(const struct insn *insn, int caller, uint64_t offset,
                     bool each, struct result *r)
{
    static const int s390x[] = {
        R(0), R(1), R(2), R(3), R(4), R(5), UC_S390X_REG_PSWM};
    static const int x86[] = {UC_X86_REG_RSI, UC_X86_REG_RDI, UC_X86_REG_RCX,
                              UC_X86_REG_RSP, UC_X86_REG_RIP, UC_X86_REG_EFLAGS,
                              UC_X86_REG_RAX};
    const bool is_s390x = insn->arch == UC_ARCH_S390X;
    const int *registers = is_s390x ? s390x : x86;
    uint64_t value;
    uc_engine *uc;
    uc_hook hook;

    memset(r, 0, sizeof(*r));
    state.calls = 0;
    state.stored = 0;
    OK(uc_open(insn->arch, insn->mode, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, insn->code, insn->size));
    memset(r->bytes, 0x0c, Size);
    OK(uc_mem_map(uc, Other, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Other, r->bytes, Size));
    if (caller == ByDevice) {
        OK(uc_mmio_map(uc, Watched, Size, read_watched, NULL, write_watched,
                       NULL));
    } else {
        OK(uc_mem_map(uc, Watched, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Watched, r->bytes, Size));
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       on_access, NULL, each ? 1 : Watched,
                       each ? 0 : Watched + Size - 1));
    }
    if (each && caller == ByDevice) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       on_any_access, NULL, 1, 0));
    }
    if (is_s390x) {
        value = (uint64_t)3 << 31;
        OK(uc_reg_write(uc, UC_S390X_REG_PSWM, &value));
    }
    value = Watched + offset;
    OK(uc_reg_write(uc, insn->watched, &value));
    value = Other + offset;
    OK(uc_reg_write(uc, insn->other, &value));
    value = Length;
    if (insn->watched_length) {
        OK(uc_reg_write(uc, insn->watched_length, &value));
    }
    if (insn->other_length) {
        OK(uc_reg_write(uc, insn->other_length, &value));
    }
    r->err = uc_emu_start(uc, Code, Code + insn->size, 0, 0);
    r->calls = state.calls;
    r->stored = state.stored;
    for (unsigned i = 0; i < Registers; i++) {
        OK(uc_reg_read(uc, registers[i], &r->registers[i]));
    }
    memset(r->bytes, 0, Size);
    r->mapped = uc_mem_read(uc, Other, r->bytes, Size) == UC_ERR_OK;
    OK(uc_close(uc));
}

static void test_operand_taken_away(void)
{
    /* in a page, and across the end of one */
    static const uint64_t offsets[] = {0x800, 0xff0};
    static struct result at_once, one_by_one;

    for (const struct insn *insn = insns; insn < insns + LENGTH(insns);
         insn++) {
        if (!uc_arch_supported(insn->arch)) {
            continue;
        }
        for (unsigned i = 0; i < Callers * Ways * LENGTH(offsets) * Calls;
             i++) {
            const int caller = i % Callers;
            const uint64_t offset = offsets[i / Callers / Ways % 2];
            bool same;

            state.way = i / Callers % Ways;
            state.take_at = i / Callers / Ways / 2 + 1;
            run_insn(insn, caller, offset, false, &at_once);
            run_insn(insn, caller, offset, true, &one_by_one);
            same = at_once.err == one_by_one.err &&
                   at_once.calls == one_by_one.calls &&
                   at_once.stored == one_by_one.stored &&
                   at_once.mapped == one_by_one.mapped &&
                   !memcmp(at_once.registers, one_by_one.registers,
                           sizeof(at_once.registers)) &&
                   !memcmp(at_once.bytes, one_by_one.bytes, Size);
            TEST_CHECK(same);
            TEST_MSG("%s at %x, call %u of a %s, then %s: %s, %u calls, not "
                     "%s, %u calls",
                     insn->name, (unsigned)offset, state.take_at,
                     caller == ByDevice ? "device" : "hook", ways[state.way],
                     uc_strerror(at_once.err), at_once.calls,
                     uc_strerror(one_by_one.err), one_by_one.calls);
        }
    }
}

/* Another way: the look-up of a page asks a callback, which moves the other
 * pages to other memory of the host. All of them always hold the same bytes,
 * and so they do behind an instruction that moves some of these. The memory
 * where a page was is empty from then on. */
struct mover {
    const char *name;
    uc_arch arch;
    int mode;
    unsigned size;
    const char *code;
    int first, second;               /* registers with addresses, or 0 */
    int first_length, second_length; /* registers, or 0 */
    int loaded, loaded_count;        /* registers of the result */
};

#define PPC32 UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN
#define PPC64 UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN

static const struct mover movers[] = {
    {"mvc", S390X, 6, "\xd2\x1f\x30\x08\x20\x08", R(2), R(3)},
    {"nc", S390X, 6, "\xd4\x1f\x30\x08\x20\x08", R(2), R(3)},
    {"oc", S390X, 6, "\xd6\x1f\x30\x08\x20\x08", R(2), R(3)},
    {"mvn", S390X, 6, "\xd1\x1f\x30\x08\x20\x08", R(2), R(3)},
    {"mvz", S390X, 6, "\xd3\x1f\x30\x08\x20\x08", R(2), R(3)},
    {"mvcin", S390X, 6, "\xe8\x1f\x30\x08\x20\x28", R(2), R(3)},
    {"mvcl", S390X, 2, "\x0e\x42", R(2), R(4), R(3), R(5)},
    {"mvcle", S390X, 4, "\xa8\x42\x00\x00", R(2), R(4), R(3), R(5)},
    {"mvpg", S390X, 4, "\xb2\x54\x00\x32", R(2), R(3)},
    {"rep movsb", X86, 2, "\xf3\xa4", UC_X86_REG_RSI, UC_X86_REG_RDI,
     UC_X86_REG_RCX},
    {"stmw", PPC32, 4, "\xbf\x23\x00\x08", UC_PPC_REG_3},
    {"lmw", PPC32, 4, "\xbb\x23\x00\x08", UC_PPC_REG_3, 0, 0, 0, UC_PPC_REG_25,
     7},
    {"stswi", PPC64, 4, "\x7c\xa3\xe5\xaa", UC_PPC_REG_3},
    {"lswi", PPC64, 4, "\x7c\xa3\xe4\xaa", UC_PPC_REG_3, 0, 0, 0, UC_PPC_REG_5,
     7},
};

enum { PageSize = 0x1000, Byte = 0x0c, MostMoves = 12, Places = MostMoves + 1 };

static struct {
    unsigned calls, from, until; /* the calls that move the pages */
    unsigned places[4];          /* that each page has had */
    uint8_t memory[Places][4][PageSize];
} moves;

/* The first two pages are the ones of the first operand. */
static uint64_t address_of(unsigned page)
{
    return (page < 2 ? Watched : Other) + page % 2 * PageSize;
}

/* The pages of an operand that have moved equally often are neighbours in the
 * memory of the host, too: it may be accessed at once then. */
static void place_page(uc_engine *uc, unsigned page)
{
    uint8_t *memory = moves.memory[moves.places[page]++][page];

    memset(memory, Byte, PageSize);
    OK(uc_mem_map_ptr(uc, address_of(page), PageSize,
                      UC_PROT_READ | UC_PROT_WRITE, memory));
}

static bool on_fill(uc_engine *uc, uint64_t address, uc_mem_type type,
                    uc_tlb_entry *result, void *user_data)
{
    const uint64_t asked = address & ~(uint64_t)(PageSize - 1);
    const unsigned call = moves.calls;

    result->paddr = asked;
    result->perms = asked == Code ? UC_PROT_ALL : UC_PROT_READ | UC_PROT_WRITE;
    if (asked == Code) {
        return true;
    }
    moves.calls++;
    for (unsigned page = 0; page < 4; page++) {
        if (call >= moves.from && call < moves.until &&
            address_of(page) != asked) {
            OK(uc_mem_unmap(uc, address_of(page), PageSize));
            memset(moves.memory[moves.places[page] - 1][page], 0, PageSize);
            place_page(uc, page);
        }
    }
    return true;
}

static void test_look_up_moves_others(void)
{
    static const uint64_t offsets[] = {0x800, 0xfe8, 0xff0};

    for (unsigned n = 0; n < LENGTH(movers) * LENGTH(offsets) * 6 * 4; n++) {
        static const unsigned most[] = {1, 2, 3, MostMoves};
        const struct mover *insn = &movers[n / (LENGTH(offsets) * 6 * 4)];
        const uint64_t offset = offsets[n / 24 % LENGTH(offsets)];
        const int addresses[] = {insn->first, insn->second};
        const int lengths[] = {insn->first_length, insn->second_length};
        unsigned wrong = 0;
        uint64_t value;
        uc_engine *uc;
        uc_hook hook;
        uc_err err;

        if (!uc_arch_supported(insn->arch)) {
            continue;
        }
        memset(&moves, 0, sizeof(moves));
        moves.from = n / 4 % 6;
        moves.until = moves.from + most[n % 4];
        OK(uc_open(insn->arch, insn->mode, &uc));
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, NULL, 1, 0));
        OK(uc_mem_map(uc, Code, PageSize, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, insn->code, insn->size));
        for (unsigned page = 0; page < 4; page++) {
            place_page(uc, page);
        }
        if (insn->arch == UC_ARCH_S390X) {
            value = (uint64_t)3 << 31;
            OK(uc_reg_write(uc, UC_S390X_REG_PSWM, &value));
        }
        for (unsigned i = 0; i < 2; i++) {
            value = (i ? Other : Watched) + offset;
            if (addresses[i]) {
                OK(uc_reg_write(uc, addresses[i], &value));
            }
            value = Length;
            if (lengths[i]) {
                OK(uc_reg_write(uc, lengths[i], &value));
            }
        }
        for (int i = 0; insn->arch == UC_ARCH_PPC && i < 28; i++) {
            value = Byte * 0x01010101u;
            OK(uc_reg_write(uc, UC_PPC_REG_4 + i, &value));
        }
        for (int i = 0; i < insn->loaded_count; i++) {
            value = 0;
            OK(uc_reg_write(uc, insn->loaded + i, &value));
        }
        err = uc_emu_start(uc, Code, Code + insn->size, 0, 0);
        for (unsigned i = 0; i < sizeof(moves.memory); i++) {
            const unsigned page = i / PageSize % 4;
            const bool used = i / PageSize / 4 + 1 == moves.places[page];

            wrong += (&moves.memory[0][0][0])[i] != (used ? Byte : 0);
        }
        for (int i = 0; i < insn->loaded_count; i++) {
            value = 0;
            OK(uc_reg_read(uc, insn->loaded + i, &value));
            wrong += value != Byte * 0x01010101u;
        }
        TEST_CHECK(err == UC_ERR_OK && !wrong);
        TEST_MSG("%s at %x, look-ups %u to %u move the others: %s, %u bytes or "
                 "registers wrong",
                 insn->name, (unsigned)offset, moves.from, moves.until - 1,
                 uc_strerror(err), wrong);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_operand_taken_away", test_operand_taken_away},
             {"test_look_up_moves_others", test_look_up_moves_others},
             {NULL, NULL}};
