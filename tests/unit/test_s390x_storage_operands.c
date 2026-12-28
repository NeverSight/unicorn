/* Original tests of s390x instructions with operands in storage, NeverD
 * contributors, 2026-12-27. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

/* Random operands of every length, near each other and near the ends of pages,
 * in memory that is and that is not in one piece on the host: the result is
 * that of the bytes one by one, which is also how the engine processes them
 * when a hook watches each access. */
enum {
    Code = 0x10000,
    Data = 0x100000,
    PageSize = 0x1000,
    Pages = 8, /* the first half is one piece, what follows is missing */
    Size = Pages * PageSize,
    Programs = 12000,
    Registers = 7,
};

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum format { TwoLengths, OneLength, StringRegisters, Long, LongExtended };

struct insn {
    const char *name;
    enum format format;
    uint16_t opcode;
};

static const struct insn insns[] = {
    {"mvn", OneLength, 0xd1},      {"mvc", OneLength, 0xd2},
    {"mvz", OneLength, 0xd3},      {"nc", OneLength, 0xd4},
    {"clc", OneLength, 0xd5},      {"oc", OneLength, 0xd6},
    {"xc", OneLength, 0xd7},       {"tr", OneLength, 0xdc},
    {"trt", OneLength, 0xdd},      {"trtr", OneLength, 0xd0},
    {"mvcin", OneLength, 0xe8},    {"unpka", OneLength, 0xea},
    {"mvo", TwoLengths, 0xf1},     {"pack", TwoLengths, 0xf2},
    {"unpk", TwoLengths, 0xf3},    {"mvst", StringRegisters, 0xb255},
    {"clst", StringRegisters, 0xb25d}, {"srst", StringRegisters, 0xb25e},
    {"mvcl", Long, 0x0e},          {"clcl", Long, 0x0f},
    {"mvcle", LongExtended, 0xa8}, {"clcle", LongExtended, 0xa9},
};

static uint32_t seed;

static uint32_t rnd(uint32_t n)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed % n;
}

struct engine {
    uc_engine *uc;
    uint8_t *memory; /* of the host, page I of the guest is at place(I) */
    uc_err err;
    uint64_t registers[Registers];
    unsigned cc;
};

static unsigned place(unsigned page)
{
    return page < Pages / 2 ? page : Pages + Pages / 2 - 1 - page;
}

static uint8_t *byte_of(uint8_t *memory, uint64_t address)
{
    const uint64_t offset = address - Data;

    return memory + place(offset / PageSize) * PageSize + offset % PageSize;
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
}

static void open_engine(struct engine *e, uint8_t *memory, bool hooked)
{
    uint64_t mask = (uint64_t)3 << 31;
    uc_hook hook;

    e->memory = memory;
    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &e->uc));
    OK(uc_mem_map(e->uc, Code, PageSize, UC_PROT_ALL));
    OK(uc_mem_map_ptr(e->uc, Data, Size / 2, UC_PROT_ALL, memory));
    for (unsigned page = Pages / 2; page < Pages; page++) {
        OK(uc_mem_map_ptr(e->uc, Data + page * PageSize, PageSize, UC_PROT_ALL,
                          memory + place(page) * PageSize));
    }
    OK(uc_reg_write(e->uc, UC_S390X_REG_PSWM, &mask));
    if (hooked) {
        OK(uc_hook_add(e->uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       on_access, NULL, 1, 0));
    }
}

static void run(struct engine *e, const uint8_t *code, unsigned size,
                const uint64_t *registers)
{
    uint64_t mask;

    OK(uc_mem_write(e->uc, Code, code, size));
    for (int i = 0; i < Registers; i++) {
        OK(uc_reg_write(e->uc, UC_S390X_REG_R0 + i, &registers[i]));
    }
    e->err = uc_emu_start(e->uc, Code, Code + size, 0, 0);
    for (int i = 0; i < Registers; i++) {
        OK(uc_reg_read(e->uc, UC_S390X_REG_R0 + i, &e->registers[i]));
    }
    OK(uc_reg_read(e->uc, UC_S390X_REG_PSWM, &mask));
    e->cc = mask >> 44 & 3;
}

/* What the instruction makes of the bytes, taken one by one. Returns false if
 * there is no model of the instruction. */
static bool model(const struct insn *insn, uint8_t *memory, uint64_t to,
                  uint64_t from, unsigned length, uint64_t *registers,
                  unsigned *cc)
{
    bool any = false;

    for (unsigned i = 0; i < length; i++) {
        uint8_t *x = byte_of(memory, to + i);
        const uint8_t y =
            insn->opcode == 0xdc || insn->opcode == 0xdd
                ? *byte_of(memory, from + *x)
                : *byte_of(memory, insn->opcode == 0xe8 ? from - i : from + i);

        switch (insn->opcode) {
        case 0xd1:
            *x = (*x & 0xf0) | (y & 0x0f);
            break;
        case 0xd3:
            *x = (*x & 0x0f) | (y & 0xf0);
            break;
        case 0xd2:
        case 0xdc:
        case 0xe8:
            *x = y;
            break;
        case 0xd4:
            *x &= y;
            any |= *x != 0;
            break;
        case 0xd6:
            *x |= y;
            any |= *x != 0;
            break;
        case 0xd7:
            *x ^= y;
            any |= *x != 0;
            break;
        case 0xd5:
            if (*x != y) {
                *cc = *x < y ? 1 : 2;
                return true;
            }
            break;
        case 0xdd:
            if (y) {
                registers[1] = to + i;
                registers[2] = (registers[2] & ~(uint64_t)0xff) | y;
                *cc = i + 1 < length ? 1 : 2;
                return true;
            }
            break;
        default:
            return false;
        }
    }
    if ((insn->opcode >= 0xd4 && insn->opcode <= 0xd7) ||
        insn->opcode == 0xdd) {
        *cc = any;
    }
    return true;
}

static void test_random_operands(void)
{
    static uint8_t start[Size], memory[3][Size];
    struct engine plain, hooked;
    unsigned modelled = 0, failed = 0;

    seed = 1227;
    open_engine(&plain, memory[0], false);
    open_engine(&hooked, memory[1], true);
    for (unsigned n = 0; n < Programs && failed < 10; n++) {
        const struct insn *insn = &insns[rnd(LENGTH(insns))];
        const unsigned length = 1 + (rnd(2) ? rnd(256) : rnd(20));
        const unsigned other_length = 1 + (rnd(2) ? length - 1 : rnd(256));
        /* near the end of a page, or anywhere; the last one has no next */
        uint64_t to = Data + (rnd(3) ? (1 + rnd(Pages)) * PageSize - rnd(270)
                                     : rnd(Size));
        uint64_t from = rnd(3) ? to + rnd(rnd(2) ? 40 : 600) : Data + rnd(Size);
        uint64_t registers[Registers], *was = registers;
        uint8_t code[6];
        unsigned size, cc;
        bool same;

        from = rnd(2) ? from : 2 * to - from;
        if (from < Data + 256) {
            from = Data + 256;
        }
        /* Few values, so that strings are equal for a while. */
        for (unsigned i = 0; i < Size; i += 4) {
            const uint32_t r = rnd(UINT32_MAX) >> 8;

            start[i] = r & (n & 1 ? 1 : 0xff);
            start[i + 1] = r >> 8 & (n & 1 ? 1 : 0xff);
            start[i + 2] = r >> 16 & (n & 1 ? 0 : 0xff);
            start[i + 3] = r >> 4 & (n & 1 ? 1 : 0xff);
        }
        for (int i = 0; i < 3; i++) {
            memcpy(memory[i], start, Size);
        }
        for (int i = 0; i < Registers; i++) {
            registers[i] = 0x1111111111111111ull * (i + 1);
        }
        registers[0] = insn->format == StringRegisters ? rnd(3) : 0;
        registers[2] = to;
        registers[3] = from;
        code[0] = insn->opcode >> 8 ? insn->opcode >> 8 : insn->opcode;
        switch (insn->format) {
        case OneLength:
        case TwoLengths:
            code[1] = length - 1;
            code[2] = 0x20;
            code[4] = 0x30;
            code[3] = code[5] = 0;
            size = 6;
            break;
        case StringRegisters:
            code[1] = insn->opcode;
            code[2] = 0;
            code[3] = 0x23;
            size = 4;
            break;
        default:
            registers[3] = length;
            registers[4] = from;
            registers[5] = other_length | rnd(2) << 24;
            code[1] = 0x24;
            code[2] = 0;
            code[3] = rnd(2);
            size = insn->format == Long ? 2 : 4;
            break;
        }
        run(&plain, code, size, registers);
        run(&hooked, code, size, registers);
        same = plain.err == hooked.err && plain.cc == hooked.cc &&
               !memcmp(plain.registers, hooked.registers,
                       sizeof(plain.registers)) &&
               !memcmp(memory[0], memory[1], Size);
        TEST_CHECK(same);
        TEST_MSG("program %u, %s %u, %u bytes from %x to %x: %s, cc %u, not "
                 "%s, cc %u as with a hook",
                 n, insn->name, length, other_length, (unsigned)from,
                 (unsigned)to, uc_strerror(plain.err), plain.cc,
                 uc_strerror(hooked.err), hooked.cc);
        failed += !same;
        cc = plain.cc;
        if (plain.err == UC_ERR_OK && insn->format == OneLength &&
            model(insn, memory[2], to, from, length, was, &cc)) {
            same = plain.cc == cc &&
                   !memcmp(plain.registers, was, sizeof(plain.registers)) &&
                   !memcmp(memory[0], memory[2], Size);
            TEST_CHECK(same);
            TEST_MSG("program %u, %s of %u bytes from %x to %x: cc %u, not %u",
                     n, insn->name, length, (unsigned)from, (unsigned)to,
                     plain.cc, cc);
            failed += !same;
            modelled++;
        }
    }
    TEST_CHECK(modelled > Programs / 4);
    TEST_MSG("%u programs were compared with the model", modelled);
    OK(uc_close(plain.uc));
    OK(uc_close(hooked.uc));
}

TEST_LIST = {{"test_random_operands", test_random_operands}, {NULL, NULL}};
