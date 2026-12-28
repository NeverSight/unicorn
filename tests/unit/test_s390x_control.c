/* Original tests of what a control program of s390x does and of what goes
 * with it: status words and condition codes, the prefix, real addresses,
 * storage keys. NeverD contributors, 2026-12-27.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum {
    Page = 0x1000,
    Code = 0x2000,
    Data = 0x3000, /* what R4 has */
    Next = 0x2040, /* where status words that are loaded go on */
    Spare = 0x8000,
    Segments = 0x10000,
    Table = 0x14000, /* the page table of the first MB */
    Memory = 0x40000,

    Any = -1, /* condition code */
};

#define AMODE64 UINT64_C(0x180000000)
#define AMODE31 UINT64_C(0x080000000)
#define PROBLEM UINT64_C(0x0001000000000000)
#define DAT UINT64_C(0x0400000000000000)
#define SPACE(N) ((uint64_t)(N) << 46) /* 2: the secondary, 3: the home one */
#define KEY(N) ((uint64_t)(N) << 52)
#define CC(N) ((uint64_t)(N) << 44)
#define SMALLEST (UINT64_C(1) << 63)

struct program {
    const char *name;
    int length;
    uint8_t code[32];
    uint64_t before[4]; /* R0 to R3 */
    uint64_t after[4];
    int cc;            /* at the end, or Any */
    uint8_t data[16];  /* at Data */
    uint64_t mask;     /* of the status word, 0 for AMODE64 */
    uint64_t end_mask; /* without the condition code, 0: the same */
    uint64_t end;      /* 0: behind the program, or anywhere */
    uint64_t until;    /* where the run would stop, 0: at END */
    uint64_t cr0, cr3;
    bool exception;
};

static void write_word(uc_engine *UC, uint64_t Address, uint64_t Value)
{
    Value = BEINT64(Value);
    OK(uc_mem_write(UC, Address, &Value, sizeof(Value)));
}

/* Memory whose virtual addresses are its real ones in all address spaces, and
 * a program with R4 at its data. */
static uc_engine *start(const uint8_t *Program, size_t Length)
{
    static const int Spaces[] = {UC_S390X_REG_CR1, UC_S390X_REG_CR7,
                                 UC_S390X_REG_CR13};
    const uint64_t Origin = Segments, R4 = Data, Mask = AMODE64;
    uc_engine *UC;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &UC));
    OK(uc_ctl_set_cpu_model(UC, UC_CPU_S390X_MAX));
    OK(uc_mem_map(UC, 0, Memory, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Program, Length));
    for (unsigned I = 0; I < 512; I++) {
        write_word(UC, Segments + I * 8, I ? 0x20 : Table);
    }
    for (unsigned I = 0; I < 256; I++) {
        write_word(UC, Table + I * 8,
                   I * Page < Memory ? I * Page : I * Page | 0x400);
    }
    for (unsigned I = 0; I < sizeof(Spaces) / sizeof(*Spaces); I++) {
        OK(uc_reg_write(UC, Spaces[I], &Origin));
    }
    OK(uc_reg_write(UC, UC_S390X_REG_R4, &R4));
    OK(uc_reg_write(UC, UC_S390X_REG_PSWM, &Mask));
    return UC;
}

static void run_programs(const struct program *Programs, size_t Count)
{
    for (const struct program *P = Programs; P < Programs + Count; P++) {
        uc_engine *UC = start(P->code, P->length);
        const uint64_t Behind = Code + P->length;
        const uint64_t End = P->end ? P->end : Behind;
        const uint64_t Until = P->until       ? P->until
                               : P->exception ? Behind
                                              : End;
        const uint64_t Mask = P->mask ? P->mask : AMODE64;
        uint64_t Value;
        uc_err Err;

        OK(uc_mem_write(UC, Data, P->data, sizeof(P->data)));
        for (int I = 0; I < 4; I++) {
            OK(uc_reg_write(UC, UC_S390X_REG_R0 + I, &P->before[I]));
        }
        OK(uc_reg_write(UC, UC_S390X_REG_CR0, &P->cr0));
        OK(uc_reg_write(UC, UC_S390X_REG_CR3, &P->cr3));
        OK(uc_reg_write(UC, UC_S390X_REG_PSWM, &Mask));
        Err = uc_emu_start(UC, Code, Until, 0, 0);
        TEST_CHECK(Err == (P->exception ? UC_ERR_EXCEPTION : UC_ERR_OK));
        TEST_MSG("%s: %s", P->name, uc_strerror(Err));
        for (int I = 0; I < 4; I++) {
            OK(uc_reg_read(UC, UC_S390X_REG_R0 + I, &Value));
            TEST_CHECK(Value == P->after[I]);
            TEST_MSG("%s: R%d is %016" PRIx64 ", not %016" PRIx64, P->name, I,
                     Value, P->after[I]);
        }
        OK(uc_reg_read(UC, UC_S390X_REG_PSWM, &Value));
        TEST_CHECK((Value & ~CC(3)) ==
                   ((P->end_mask ? P->end_mask : Mask) & ~CC(3)));
        TEST_MSG("%s: the mask is %016" PRIx64, P->name, Value);
        TEST_CHECK(P->cc == Any || (Value & CC(3)) == CC(P->cc));
        TEST_MSG("%s: condition code %d", P->name, (int)(Value >> 44) & 3);
        OK(uc_reg_read(UC, UC_S390X_REG_PC, &Value));
        TEST_CHECK(Value == End || (P->exception && !P->end));
        TEST_MSG("%s: at %" PRIx64, P->name, Value);
        OK(uc_close(UC));
    }
}

#define RUN(PROGRAMS)                                                          \
    run_programs(PROGRAMS, sizeof(PROGRAMS) / sizeof(*PROGRAMS))

/* The condition codes of sums and differences, all pairs of the values around
 * the ends of the numbers. */
static void test_s390x_overflow(void)
{
    static const uint64_t Values[] = {
        0,
        1,
        2,
        UINT64_C(0x7fffffff),
        UINT64_C(0x80000000),
        UINT64_C(0x80000001),
        UINT64_C(0xffffffff),
        SMALLEST - 1,
        SMALLEST,
        SMALLEST + 1,
        UINT64_MAX - 1,
        UINT64_MAX,
    };
    /* AR, SR, AGR, SGR %r1,%r2 */
    static const uint8_t Programs[4][4] = {{0x1a, 0x12},
                                           {0x1b, 0x12},
                                           {0xb9, 0x08, 0x00, 0x12},
                                           {0xb9, 0x09, 0x00, 0x12}};
    const unsigned Count = sizeof(Values) / sizeof(*Values);

    for (unsigned Kind = 0; Kind < 4; Kind++) {
        const unsigned Length = Kind < 2 ? 2 : 4;
        const uint64_t Low = Kind < 2 ? UINT32_MAX : UINT64_MAX;
        const uint64_t Sign = Low ^ (Low >> 1);
        uc_engine *UC = start(Programs[Kind], Length);

        for (unsigned I = 0; I < Count * Count; I++) {
            const uint64_t A = Values[I / Count], B = Values[I % Count];
            const uint64_t Sum = (Kind & 1 ? A - B : A + B) & Low;
            /* the operands have one sign and the result has the other */
            const bool Over =
                ((Kind & 1 ? A ^ B : ~(A ^ B)) & (A ^ Sum) & Sign) != 0;
            const int Expected = Over ? 3 : !Sum ? 0 : Sum & Sign ? 1 : 2;
            uint64_t Result = A, Mask;

            OK(uc_reg_write(UC, UC_S390X_REG_R1, &Result));
            OK(uc_reg_write(UC, UC_S390X_REG_R2, &B));
            OK(uc_emu_start(UC, Code, Code + Length, 0, 0));
            OK(uc_reg_read(UC, UC_S390X_REG_R1, &Result));
            OK(uc_reg_read(UC, UC_S390X_REG_PSWM, &Mask));
            TEST_CHECK(Result == ((A & ~Low) | Sum));
            TEST_CHECK((int)(Mask >> 44 & 3) == Expected);
            TEST_MSG("%u: %" PRIx64 ", %" PRIx64 ": %d instead of %d", Kind, A,
                     B, (int)(Mask >> 44 & 3), Expected);
        }
        OK(uc_close(UC));
    }
}

/* CR %r2,%r3 and EPSW %r1,%r2 or EPSW %r1,%r0, which stores one word */
static void test_s390x_extract_psw(void)
{
    static const struct program Programs[] = {
        {"a high one",
         6,
         {0x19, 0x23, 0xb9, 0x8d, 0x00, 0x12},
         {7, UINT64_MAX, UINT64_C(0x500000002), 1},
         {7, UINT64_C(0xffffffff00002001), UINT64_C(0x580000000), 1},
         2},
        {"a low one",
         6,
         {0x19, 0x23, 0xb9, 0x8d, 0x00, 0x10},
         {7, UINT64_MAX, 1, 2},
         {7, UINT64_C(0xffffffff00001001), 1, 2},
         1},
        {"an equal one, 31 bits",
         6,
         {0x19, 0x23, 0xb9, 0x8d, 0x00, 0x12},
         {7, 0, 2, 2},
         {7, UINT64_C(0x04000000), UINT64_C(0x80000000), 2},
         0,
         {0},
         DAT | AMODE31},
    };

    RUN(Programs);
}

/* What EXECUTE makes of base registers and addresses, and instructions at odd
 * addresses, which there are none of. */
static void test_s390x_execute_operands(void)
{
    static const struct program Programs[] = {
        /* EX %r0,0(%r4): MVC 0x900(8),8(%r4), and LG %r1,0x900 */
        {.name = "a first operand without a base",
         .length = 10,
         .code = {0x44, 0x00, 0x40, 0x00, 0xe3, 0x10, 0x09, 0x00, 0x00, 0x04},
         .before = {0x100},
         .after = {0x100, UINT64_C(0x1122334455667788)},
         .data = {0xd2, 0x07, 0x09, 0x00, 0x40, 0x08, 0, 0, 0x11, 0x22, 0x33,
                  0x44, 0x55, 0x66, 0x77, 0x88}},
        /* EX %r0,0(%r4): MVC 8(8,%r4),0x900, and LG %r1,8(%r4) */
        {.name = "a second operand without a base",
         .length = 10,
         .code = {0x44, 0x00, 0x40, 0x00, 0xe3, 0x10, 0x40, 0x08, 0x00, 0x04},
         .before = {Data - 0x900},
         .after = {Data - 0x900},
         .data = {0xd2, 0x07, 0x40, 0x08, 0x09, 0x00, 0, 0, 0x11, 0x22}},
        /* EX %r0,1(%r4) */
        {.name = "a target at an odd address",
         .length = 4,
         .code = {0x44, 0x00, 0x40, 0x01},
         .data = {0x00, 0x07, 0x07, 0x07, 0x07},
         .end = Code,
         .exception = true},
        /* BR %r2 */
        {.name = "a branch to an odd address",
         .length = 2,
         .code = {0x07, 0xf2},
         .before = {0, 0, Data + 1},
         .after = {0, 0, Data + 1},
         .data = {0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07},
         .end = Data + 1,
         .until = Data + 5,
         .exception = true},
    };

    RUN(Programs);
}

/* EX %r0,0(%r4) of what is counted from the address of the instruction: that
 * of the target, not of the EXECUTE. */
static void test_s390x_execute_relative(void)
{
    static const struct program Programs[] = {
        {.name = "BRC",
         .length = 4,
         .code = {0x44, 0x00, 0x40, 0x00},
         .data = {0xa7, 0xf4, 0x00, 0x08},
         .end = Data + 16},
        {.name = "BRC, not taken",
         .length = 4,
         .code = {0x44, 0x00, 0x40, 0x00},
         .data = {0xa7, 0x74, 0x00, 0x08}},
        {.name = "BRAS",
         .length = 4,
         .code = {0x44, 0x00, 0x40, 0x00},
         .after = {0, Code + 4},
         .data = {0xa7, 0x15, 0x00, 0x08},
         .end = Data + 16},
        {.name = "BRCT",
         .length = 4,
         .code = {0x44, 0x00, 0x40, 0x00},
         .before = {0, 5},
         .after = {0, 4},
         .data = {0xa7, 0x16, 0x00, 0x08},
         .end = Data + 16},
        {.name = "CGIJ",
         .length = 4,
         .code = {0x44, 0x00, 0x40, 0x00},
         .before = {0, 5},
         .after = {0, 5},
         .data = {0xec, 0x18, 0x00, 0x08, 0x05, 0x7c},
         .end = Data + 16},
        {.name = "LARL",
         .length = 4,
         .code = {0x44, 0x00, 0x40, 0x00},
         .after = {0, Data - 2},
         .data = {0xc0, 0x10, 0xff, 0xff, 0xff, 0xff}},
        {.name = "LGRL",
         .length = 4,
         .code = {0x44, 0x00, 0x40, 0x00},
         .after = {0, UINT64_C(0x1122334455667788)},
         .data = {0xc4, 0x18, 0, 0, 0, 4, 0, 0, 0x11, 0x22, 0x33, 0x44, 0x55,
                  0x66, 0x77, 0x88}},
    };

    RUN(Programs);
}

/* Addresses of 24 and 31 bits: branches ignore what is in front of them, and
 * the instructions that put one into a register leave bits 0 to 31 of it. */
static void test_s390x_addressing_modes(void)
{
    static const struct program Programs[] = {
        /* LA %r1,8(%r2); LAY %r3,-8(%r2) */
        {.name = "LA and LAY, 31 bits",
         .length = 10,
         .code = {0x41, 0x10, 0x20, 0x08, 0xe3, 0x30, 0x2f, 0xf8, 0xff, 0x71},
         .before = {0, UINT64_MAX, UINT64_C(0x8888888880003000),
                    UINT64_C(0x9999999999999999)},
         .after = {0, UINT64_C(0xffffffff00003008),
                   UINT64_C(0x8888888880003000), UINT64_C(0x9999999900002ff8)},
         .mask = AMODE31},
        {.name = "LA and LAY, 24 bits",
         .length = 10,
         .code = {0x41, 0x10, 0x20, 0x08, 0xe3, 0x30, 0x2f, 0xf8, 0xff, 0x71},
         .before = {0, UINT64_MAX, UINT64_C(0x8888888881003000),
                    UINT64_C(0x9999999999999999)},
         .after = {0, UINT64_C(0xffffffff00003008),
                   UINT64_C(0x8888888881003000), UINT64_C(0x9999999900002ff8)},
         .mask = CC(3),
         .cc = 3},
        {.name = "LA and LAY, 64 bits",
         .length = 10,
         .code = {0x41, 0x10, 0x20, 0x08, 0xe3, 0x30, 0x2f, 0xf8, 0xff, 0x71},
         .before = {0, UINT64_MAX, UINT64_C(0x0888888880003000),
                    UINT64_C(0x9999999999999999)},
         .after = {0, UINT64_C(0x0888888880003008),
                   UINT64_C(0x0888888880003000), UINT64_C(0x0888888880002ff8)}},
        /* LAE %r1,8(%r2); LAEY %r3,-8(%r2) */
        {.name = "LAE and LAEY, 31 bits",
         .length = 10,
         .code = {0x51, 0x10, 0x20, 0x08, 0xe3, 0x30, 0x2f, 0xf8, 0xff, 0x75},
         .before = {0, UINT64_MAX, 0x3000, UINT64_C(0x9999999999999999)},
         .after = {0, UINT64_C(0xffffffff00003008), 0x3000,
                   UINT64_C(0x9999999900002ff8)},
         .mask = AMODE31},
        {.name = "LARL, 31 bits",
         .length = 6,
         .code = {0xc0, 0x10, 0x00, 0x00, 0x00, 0x80},
         .before = {0, UINT64_MAX},
         .after = {0, UINT64_C(0xffffffff00002100)},
         .mask = AMODE31},
        {.name = "BR, 31 bits",
         .length = 2,
         .code = {0x07, 0xf2},
         .before = {0, 0, UINT64_C(0x8888888880000000) | Next},
         .after = {0, 0, UINT64_C(0x8888888880000000) | Next},
         .mask = AMODE31,
         .end = Next},
        {.name = "BASR, 24 bits",
         .length = 2,
         .code = {0x0d, 0x12},
         .before = {0, UINT64_MAX, UINT64_C(0x8888888801000000) | Next},
         .after = {0, UINT64_C(0xffffffff00002002),
                   UINT64_C(0x8888888801000000) | Next},
         .mask = CC(3),
         .cc = 3,
         .end = Next},
        /* BRC and BRAS 0x2100 bytes back */
        {.name = "BRC over zero, 31 bits",
         .length = 4,
         .code = {0xa7, 0xf4, 0xef, 0x80},
         .mask = AMODE31,
         .end = 0x7fffff00},
        {.name = "BRAS over zero, 24 bits",
         .length = 4,
         .code = {0xa7, 0x15, 0xef, 0x80},
         .after = {0, 0x2004},
         .mask = CC(3),
         .cc = 3,
         .end = 0xffff00},
    };

    RUN(Programs);
}

/* Long operands: how long they are, and what is a character */
static void test_s390x_long_operands(void)
{
    static const struct program Programs[] = {
        /* CU12 %r0,%r2,1; LLGH %r0,8(%r4): U+0905 */
        {.name = "CU12, a character of three bytes",
         .length = 10,
         .code = {0xb2, 0xa7, 0x10, 0x02, 0xe3, 0x00, 0x40, 0x08, 0x00, 0x91},
         .before = {Data + 8, 8, Data, 3},
         .after = {0x0905, 6, Data + 3, 0},
         .data = {0xe0, 0xa4, 0x85}},
        {.name = "CU12, one of two bytes in three",
         .length = 4,
         .code = {0xb2, 0xa7, 0x10, 0x02},
         .before = {Data + 8, 8, Data, 3},
         .after = {Data + 8, 8, Data, 3},
         .cc = 2,
         .data = {0xe0, 0x9f, 0xbf}},
        /* CU14 %r0,%r2,1; LLGF %r0,8(%r4): U+0800 */
        {.name = "CU14, a character of three bytes",
         .length = 10,
         .code = {0xb9, 0xb0, 0x10, 0x02, 0xe3, 0x00, 0x40, 0x08, 0x00, 0x16},
         .before = {Data + 8, 8, Data, 3},
         .after = {0x0800, 4, Data + 3, 0},
         .data = {0xe0, 0xa0, 0x80}},
        /* CU41 %r0,%r2 */
        {.name = "CU41, a length of 32 bits",
         .length = 4,
         .code = {0xb9, 0xb2, 0x00, 0x02},
         .before = {Data + 8, 1, Data, UINT64_C(0x5555555580000008)},
         .after = {Data + 9, 0, Data + 4, UINT64_C(0x5555555580000004)},
         .cc = 1,
         .data = {0, 0, 0, 0x41, 0, 0, 0, 0x42},
         .mask = AMODE31},
        /* CLST %r1,%r2: of register 0, bits 32 to 55 must be zero */
        {.name = "CLST",
         .length = 4,
         .code = {0xb2, 0x5d, 0x00, 0x12},
         .before = {UINT64_C(0x5555555500000000), Data, Data + 4},
         .after = {UINT64_C(0x5555555500000000), Data, Data + 4},
         .data = {1, 2, 3, 0, 1, 2, 3, 0}},
        {.name = "CLST, more than a character",
         .length = 4,
         .code = {0xb2, 0x5d, 0x00, 0x12},
         .before = {0x100, Data, Data + 4},
         .after = {0x100, Data, Data + 4},
         .data = {1, 2, 3, 0, 1, 2, 3, 0},
         .exception = true},
        /* TROO %r2,%r4; LG %r1,8(%r4) or -1(%r2) */
        {.name = "TROO, nothing",
         .length = 10,
         .code = {0xb9, 0x93, 0x00, 0x24, 0xe3, 0x10, 0x40, 0x08, 0x00, 0x04},
         .before = {0xff, Data, Data + 8, 0},
         .after = {0xff, UINT64_C(0x1112131415161718), Data + 8, 0},
         .data = {1, 2, 3, 4, 5, 6, 7, 8, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16,
                  0x17, 0x18}},
        {.name = "TROO, a byte",
         .length = 10,
         .code = {0xb9, 0x93, 0x00, 0x24, 0xe3, 0x10, 0x2f, 0xff, 0xff, 0x04},
         .before = {0xff, Data, Data + 8, 1},
         .after = {0xff, UINT64_C(0x0212131415161718), Data + 9, 0},
         .data = {1, 2, 3, 4, 5, 6, 7, 8, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16,
                  0x17, 0x18}},
    };

    RUN(Programs);
}

/* LPSW 0(%r4): a status word of 8 bytes, in which bit 12 is one */
static void test_s390x_load_psw(void)
{
    static const struct program Programs[] = {
        {.name = "64 bits",
         .length = 4,
         .code = {0x82, 0x00, 0x40, 0x00},
         .data = {0x00, 0x08, 0x00, 0x01, 0x80, 0x00, 0x20, 0x40},
         .end = Next},
        {.name = "31 bits, a condition code",
         .length = 4,
         .code = {0x82, 0x00, 0x40, 0x00},
         .data = {0x00, 0x08, 0x20, 0x00, 0x80, 0x00, 0x20, 0x40},
         .cc = 2,
         .end_mask = AMODE31,
         .end = Next},
        {.name = "24 bits, the problem state",
         .length = 4,
         .code = {0x82, 0x00, 0x40, 0x00},
         .data = {0x00, 0x09, 0x10, 0x00, 0x00, 0x00, 0x20, 0x40},
         .cc = 1,
         .end_mask = PROBLEM,
         .end = Next},
        {.name = "bit 12 is zero",
         .length = 4,
         .code = {0x82, 0x00, 0x40, 0x00},
         .data = {0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x20, 0x40},
         .end_mask = UINT64_C(0x0008000000000000) | AMODE64,
         .end = Next,
         .until = Next,
         .exception = true},
        {.name = "no addressing mode",
         .length = 4,
         .code = {0x82, 0x00, 0x40, 0x00},
         .data = {0x00, 0x08, 0x00, 0x01, 0x00, 0x00, 0x20, 0x40},
         .end_mask = AMODE64 ^ AMODE31,
         .end = Next,
         .until = Next,
         .exception = true},
        {.name = "24 bits, an address of 25",
         .length = 4,
         .code = {0x82, 0x00, 0x40, 0x00},
         .data = {0x00, 0x09, 0x00, 0x00, 0x01, 0x00, 0x20, 0x40},
         .end_mask = PROBLEM,
         .end = 0x1000000 + Next,
         .until = 0x1000000 + Next,
         .exception = true},
        {.name = "a bit without a meaning",
         .length = 4,
         .code = {0x82, 0x00, 0x40, 0x00},
         .data = {0x80, 0x08, 0x00, 0x01, 0x80, 0x00, 0x20, 0x40},
         .end_mask = SMALLEST | AMODE64,
         .end = Next,
         .until = Next,
         .exception = true},
    };

    RUN(Programs);
}

/* LPSWE 0(%r4), and the instructions that change the first byte, the system
 * mask: SSM 0(%r4), STNSM and STOSM */
static void test_s390x_invalid_psw(void)
{
    static const struct program Programs[] = {
        {.name = "LPSWE",
         .length = 4,
         .code = {0xb2, 0xb2, 0x40, 0x00},
         .data = {0x04, 0, 0x30, 0x01, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x20,
                  0x40},
         .cc = 3,
         .end_mask = DAT | AMODE64,
         .end = Next},
        {.name = "LPSWE, the last bit",
         .length = 4,
         .code = {0xb2, 0xb2, 0x40, 0x00},
         .data = {0, 0, 0, 0x01, 0x80, 0, 0, 0x01, 0, 0, 0, 0, 0, 0, 0x20,
                  0x40},
         .end_mask = AMODE64 | 1,
         .end = Next,
         .until = Next,
         .exception = true},
        {.name = "LPSWE, 31 bits, an address of 32",
         .length = 4,
         .code = {0xb2, 0xb2, 0x40, 0x00},
         .data = {0, 0, 0, 0, 0x80, 0, 0, 0, 0, 0, 0, 0, 0x80, 0, 0x20, 0x40},
         .end_mask = AMODE31,
         .end = 0x80000000u + Next,
         .until = 0x80000000u + Next,
         .exception = true},
        {.name = "SSM",
         .length = 4,
         .code = {0x80, 0x00, 0x40, 0x00},
         .data = {0x04},
         .end_mask = DAT | AMODE64},
        {.name = "SSM, a bit without a meaning",
         .length = 4,
         .code = {0x80, 0x00, 0x40, 0x00},
         .data = {0x80},
         .end_mask = SMALLEST | AMODE64,
         .end = Code,
         .exception = true},
        {.name = "SSM, suppressed",
         .length = 4,
         .code = {0x80, 0x00, 0x40, 0x00},
         .data = {0x04},
         .end = Code,
         .cr0 = 0x40000000,
         .exception = true},
        {.name = "STOSM",
         .length = 4,
         .code = {0xad, 0x04, 0x40, 0x00},
         .end_mask = DAT | AMODE64},
        {.name = "STOSM, a bit without a meaning",
         .length = 4,
         .code = {0xad, 0x10, 0x40, 0x00},
         .end_mask = UINT64_C(0x1000000000000000) | AMODE64,
         .end = Code,
         .exception = true},
        {.name = "STNSM",
         .length = 4,
         .code = {0xac, 0x00, 0x40, 0x00},
         .mask = DAT | AMODE64,
         .end_mask = AMODE64},
    };

    RUN(Programs);
}

/* A status word with the wait bit: no instruction runs until there is an
 * interruption, and here is none. */
static void test_s390x_wait(void)
{
    static const struct program Programs[] = {
        {.name = "LPSWE",
         .length = 4,
         .code = {0xb2, 0xb2, 0x40, 0x00},
         .data = {0, 0x02, 0, 0x01, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x20,
                  0x40},
         .end_mask = UINT64_C(0x0002000000000000) | AMODE64,
         .end = Next,
         .until = Next + 2},
        {.name = "LPSW",
         .length = 4,
         .code = {0x82, 0x00, 0x40, 0x00},
         .data = {0, 0x0a, 0, 0, 0x80, 0, 0x20, 0x40},
         .end_mask = UINT64_C(0x0002000000000000) | AMODE31,
         .end = Next,
         .until = Next + 2},
    };

    RUN(Programs);
}

/* LURA, LURAG, STURA and STURG %r1,%r0: R0 has an address like any other
 * register, one of a whole word */
static void test_s390x_real_address(void)
{
    static const struct program Programs[] = {
        {.name = "LURA",
         .length = 4,
         .code = {0xb2, 0x4b, 0x00, 0x10},
         .before = {Data, UINT64_MAX},
         .after = {Data, UINT64_C(0xffffffff01020304)},
         .data = {1, 2, 3, 4, 5, 6, 7, 8}},
        {.name = "LURAG",
         .length = 4,
         .code = {0xb9, 0x05, 0x00, 0x10},
         .before = {Data, UINT64_MAX},
         .after = {Data, UINT64_C(0x0102030405060708)},
         .data = {1, 2, 3, 4, 5, 6, 7, 8}},
        /* and LG %r2,0(%r4) */
        {.name = "STURA",
         .length = 10,
         .code = {0xb2, 0x46, 0x00, 0x10, 0xe3, 0x20, 0x40, 0x00, 0x00, 0x04},
         .before = {Data, UINT64_MAX},
         .after = {Data, UINT64_MAX, UINT64_C(0xffffffff05060708)},
         .data = {1, 2, 3, 4, 5, 6, 7, 8}},
        {.name = "STURG",
         .length = 10,
         .code = {0xb9, 0x25, 0x00, 0x10, 0xe3, 0x20, 0x40, 0x00, 0x00, 0x04},
         .before = {Data, UINT64_MAX},
         .after = {Data, UINT64_MAX, UINT64_MAX},
         .data = {1, 2, 3, 4, 5, 6, 7, 8}},
        {.name = "LURA, half a word",
         .length = 4,
         .code = {0xb2, 0x4b, 0x00, 0x10},
         .before = {Data + 2},
         .after = {Data + 2},
         .exception = true},
        {.name = "LURAG, a word",
         .length = 4,
         .code = {0xb9, 0x05, 0x00, 0x10},
         .before = {Data + 4},
         .after = {Data + 4},
         .exception = true},
        {.name = "STURA, half a word",
         .length = 4,
         .code = {0xb2, 0x46, 0x00, 0x10},
         .before = {Data + 2},
         .after = {Data + 2},
         .exception = true},
        {.name = "STURG, a word",
         .length = 4,
         .code = {0xb9, 0x25, 0x00, 0x10},
         .before = {Data + 4},
         .after = {Data + 4},
         .exception = true},
    };

    RUN(Programs);
}

/* SPX: the pages at zero and those at the prefix change places */
static void test_s390x_prefix(void)
{
    static const struct program Programs[] = {
        /* STG %r1,0(%r2); SPX 0(%r4); LG %r3,0(%r2); SPX 8(%r4);
         * LG %r0,0(%r2) */
        {.name = "a prefix and none again",
         .length = 26,
         .code = {0xe3, 0x10, 0x20, 0x00, 0x00, 0x24, 0xb2, 0x10, 0x40,
                  0x00, 0xe3, 0x30, 0x20, 0x00, 0x00, 0x04, 0xb2, 0x10,
                  0x40, 0x08, 0xe3, 0x00, 0x20, 0x00, 0x00, 0x04},
         .before = {0, 0x1234, Spare, 7},
         .after = {0x1234, 0x1234, Spare, 0},
         .data = {0, 0, Spare >> 8}},
        {.name = "a prefix without memory",
         .length = 4,
         .code = {0xb2, 0x10, 0x40, 0x00},
         .data = {0, Memory >> 16},
         .exception = true},
    };

    RUN(Programs);
}

/* SSKE %r1,%r2 and ISKE %r3,%r2 */
static void test_s390x_storage_keys(void)
{
    static const struct program Programs[] = {
        {.name = "a key has seven bits",
         .length = 8,
         .code = {0xb2, 0x2b, 0x00, 0x12, 0xb2, 0x29, 0x00, 0x32},
         .before = {0, 0xff, Spare, 0x5555},
         .after = {0, 0xff, Spare, 0x55fe}},
        /* RRBE %r0,%r2 between them */
        {.name = "an address of 31 bits",
         .length = 12,
         .code = {0xb2, 0x2b, 0x00, 0x12, 0xb2, 0x2a, 0x00, 0x02, 0xb2, 0x29,
                  0x00, 0x32},
         .before = {0, 0x06, UINT64_C(0xffffffff80000000) | Spare},
         .after = {0, 0x06, UINT64_C(0xffffffff80000000) | Spare, 0x02},
         .cc = 3,
         .mask = AMODE31},
        /* SPX 0(%r4); SSKE %r1,%r0; SPX 8(%r4); ISKE %r3,%r2 */
        {.name = "real addresses",
         .length = 16,
         .code = {0xb2, 0x10, 0x40, 0x00, 0xb2, 0x2b, 0x00, 0x10, 0xb2, 0x10,
                  0x40, 0x08, 0xb2, 0x29, 0x00, 0x32},
         .before = {0, 0x16, Spare},
         .after = {0, 0x16, Spare, 0x16},
         .data = {0, 0, Spare >> 8}},
        {.name = "ISKE without memory",
         .length = 4,
         .code = {0xb2, 0x29, 0x00, 0x32},
         .before = {0, 0, Memory},
         .after = {0, 0, Memory},
         .exception = true},
        {.name = "SSKE without memory",
         .length = 4,
         .code = {0xb2, 0x2b, 0x00, 0x12},
         .before = {0, 0, Memory},
         .after = {0, 0, Memory},
         .exception = true},
        {.name = "RRBE without memory",
         .length = 4,
         .code = {0xb2, 0x2a, 0x00, 0x02},
         .before = {0, 0, Memory},
         .after = {0, 0, Memory},
         .exception = true},
    };

    RUN(Programs);
}

/* What LOAD REAL ADDRESS answers with, by the table at the end of its
 * description: with DAT on or off, in the modes of 31 and 64 bits. */
static void test_s390x_load_real_address(void)
{
    /* LRA %r1,0(%r2) and LRAG %r1,0(%r2) */
    static const uint8_t Codes[2][6] = {{0xb1, 0x10, 0x20, 0x00},
                                        {0xe3, 0x10, 0x20, 0x00, 0x00, 0x03}};
    const uint64_t Far = UINT64_C(0x100000000), High = UINT64_C(5) << 32;
    enum { Exception = -2 };
    const struct {
        const char *name;
        uint64_t tables, address;
        struct {
            uint64_t result;
            int cc;
        } wide, narrow; /* LRAG, or 64 bits, and LRA with 31 */
    } Cases[] = {
        {"a page", Segments, 0x41123, {0x7123, 0}, {High | 0x7123, 0}},
        {"a protected one", Segments, 0x43123, {0x9123, 0}, {High | 0x9123, 0}},
        {"a real address behind 2 GB",
         Segments,
         0x42123,
         {0x80000123u, 0},
         {0, Exception}},
        {"no page",
         Segments,
         0x50123,
         {Table + 0x50 * 8, 2},
         {High | (Table + 0x50 * 8), 2}},
        {"no segment",
         Segments,
         0x500123,
         {Segments + 5 * 8, 1},
         {High | (Segments + 5 * 8), 1}},
        {"no segment in the table",
         Segments,
         0x20000000,
         {High | (Segments + 0x1000), 3},
         {High | (Segments + 0x1000), 3}},
        {"an entry with a bit set that must be zero",
         Segments,
         0x44123,
         {0, Exception},
         {0, Exception}},
        {"a table without memory",
         Segments,
         0x600123,
         {0, Exception},
         {0, Exception}},
        {"no segment, a table behind 2 GB",
         Far,
         0x100123,
         {Far + 8, 1},
         {High | 0x80000010u, 3}},
        {"no segment in a table behind 2 GB",
         Far,
         0x20000000,
         {High | 0x80000010u, 3},
         {High | 0x80000010u, 3}},
        {"no page, a table behind 2 GB",
         Far,
         0x200123,
         {Far + 0x2000, 2},
         {High | 0x80000011u, 3}},
    };

    /* LRA and LRAG in both modes with DAT on and off */
    for (unsigned I = 0; I < 8 * sizeof(Cases) / sizeof(*Cases); I++) {
        const bool Long = I & 1, Mode64 = I & 2, Dat = I & 4;
        const bool Wide = Long || Mode64;
        const uint64_t Expected =
            Wide ? Cases[I / 8].wide.result : Cases[I / 8].narrow.result;
        const int Expected_cc =
            Wide ? Cases[I / 8].wide.cc : Cases[I / 8].narrow.cc;
        const uint64_t Mask = (Mode64 ? AMODE64 : AMODE31) | (Dat ? DAT : 0) |
                              CC(Expected_cc ^ 1);
        const uint64_t R2 = Cases[I / 8].address, Before = High | 0x1234;
        const uint64_t Tables = Cases[I / 8].tables;
        const size_t Length = Long ? 6 : 4;
        uc_engine *UC = start(Codes[Long], Length);
        uint64_t R1 = Before, After;
        uc_err Err;

        write_word(UC, Table + 0x41 * 8, 0x7000);
        write_word(UC, Table + 0x42 * 8, 0x80000000);
        write_word(UC, Table + 0x43 * 8, 0x9200);
        write_word(UC, Table + 0x44 * 8, 0x9800);
        write_word(UC, Segments + 6 * 8, 0x1000000);
        OK(uc_mem_map(UC, Far, 0x4000, UC_PROT_ALL));
        write_word(UC, Far, Table);
        write_word(UC, Far + 8, 0x20);
        write_word(UC, Far + 16, Far + 0x2000);
        write_word(UC, Far + 0x2000, 0x400);
        OK(uc_reg_write(UC, UC_S390X_REG_CR1, &Tables));
        OK(uc_reg_write(UC, UC_S390X_REG_R1, &R1));
        OK(uc_reg_write(UC, UC_S390X_REG_R2, &R2));
        OK(uc_reg_write(UC, UC_S390X_REG_PSWM, &Mask));
        Err = uc_emu_start(UC, Code, Code + Length, 0, 0);
        TEST_CHECK(Err ==
                   (Expected_cc == Exception ? UC_ERR_EXCEPTION : UC_ERR_OK));
        TEST_MSG("%s, %u: %s", Cases[I / 8].name, I % 8, uc_strerror(Err));
        OK(uc_reg_read(UC, UC_S390X_REG_R1, &R1));
        OK(uc_reg_read(UC, UC_S390X_REG_PSWM, &After));
        if (Expected_cc == Exception) {
            TEST_CHECK(R1 == Before && After == Mask);
        } else {
            TEST_CHECK(R1 == Expected && (After & CC(3)) == CC(Expected_cc));
        }
        TEST_MSG("%s, %u: %" PRIx64 ", condition code %d", Cases[I / 8].name,
                 I % 8, R1, (int)(After >> 44) & 3);
        OK(uc_close(UC));
    }
}

/* What the problem state may do, and with which access keys: bit 32 + N of
 * control register 3 allows it key N. */
static void test_s390x_problem_state(void)
{
    static const struct program Programs[] = {
        /* SACF */
        {.name = "SACF without DAT",
         .length = 4,
         .code = {0xb2, 0x79, 0x01, 0x00},
         .exception = true},
        {.name = "SACF, the secondary space",
         .length = 4,
         .code = {0xb2, 0x79, 0x01, 0x00},
         .mask = DAT | PROBLEM | AMODE64,
         .end_mask = DAT | PROBLEM | SPACE(2) | AMODE64},
        {.name = "SACF, the home space",
         .length = 4,
         .code = {0xb2, 0x79, 0x03, 0x00},
         .mask = DAT | AMODE64,
         .end_mask = DAT | SPACE(3) | AMODE64},
        {.name = "SACF, the home space in the problem state",
         .length = 4,
         .code = {0xb2, 0x79, 0x03, 0x00},
         .mask = DAT | PROBLEM | AMODE64,
         .exception = true},
        {.name = "SACF, no space",
         .length = 4,
         .code = {0xb2, 0x79, 0x04, 0x00},
         .mask = DAT | AMODE64,
         .exception = true},
        /* SPKA 0x50 */
        {.name = "SPKA",
         .length = 4,
         .code = {0xb2, 0x0a, 0x00, 0x50},
         .end_mask = KEY(5) | AMODE64},
        {.name = "SPKA, a key of the program",
         .length = 4,
         .code = {0xb2, 0x0a, 0x00, 0x50},
         .mask = PROBLEM | AMODE64,
         .end_mask = PROBLEM | KEY(5) | AMODE64,
         .cr3 = 0x04000000},
        {.name = "SPKA, another key",
         .length = 4,
         .code = {0xb2, 0x0a, 0x00, 0x50},
         .mask = PROBLEM | AMODE64,
         .cr3 = 0xfbff0000u,
         .exception = true},
        /* MVCP 0(%r1,%r4),8(%r4),%r3 or MVCS, and LG %r2,0(%r4) */
        {.name = "MVCP, a key of the program",
         .length = 12,
         .code = {0xda, 0x13, 0x40, 0x00, 0x40, 0x08, 0xe3, 0x20, 0x40, 0x00,
                  0x00, 0x04},
         .before = {0, 8, 0, 0x50},
         .after = {0, 8, 0x1122334455667788, 0x50},
         .data = {1, 2, 3, 4, 5, 6, 7, 8, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
                  0x77, 0x88},
         .mask = DAT | PROBLEM | AMODE64,
         .cr0 = 0x04000000,
         .cr3 = 0x04000000},
        {.name = "MVCS, a key of the program",
         .length = 12,
         .code = {0xdb, 0x13, 0x40, 0x00, 0x40, 0x08, 0xe3, 0x20, 0x40, 0x00,
                  0x00, 0x04},
         .before = {0, 8, 0, 0x50},
         .after = {0, 8, 0x1122334455667788, 0x50},
         .data = {1, 2, 3, 4, 5, 6, 7, 8, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
                  0x77, 0x88},
         .mask = DAT | PROBLEM | AMODE64,
         .cr0 = 0x04000000,
         .cr3 = 0x04000000},
        {.name = "MVCP, another key",
         .length = 6,
         .code = {0xda, 0x13, 0x40, 0x00, 0x40, 0x08},
         .before = {0, 0, 0, 0x50},
         .after = {0, 0, 0, 0x50},
         .mask = DAT | PROBLEM | AMODE64,
         .cr0 = 0x04000000,
         .cr3 = 0xfbff0000u,
         .exception = true},
        {.name = "MVCP in the supervisor state",
         .length = 6,
         .code = {0xda, 0x13, 0x40, 0x00, 0x40, 0x08},
         .before = {0, 8, 0, 0x50},
         .after = {0, 8, 0, 0x50},
         .mask = DAT | AMODE64,
         .cr0 = 0x04000000},
        /* TPROT 0(%r4),0 and PCKMO */
        {.name = "TPROT",
         .length = 6,
         .code = {0xe5, 0x01, 0x40, 0x00, 0x00, 0x00},
         .mask = PROBLEM | AMODE64,
         .exception = true},
        {.name = "PCKMO",
         .length = 4,
         .code = {0xb9, 0x28, 0x00, 0x00},
         .mask = PROBLEM | AMODE64,
         .exception = true},
    };

    RUN(Programs);
}

/* TEST PROTECTION only asks: no page has changed for it, and no translation
 * exception is recorded. */
static void test_s390x_test_protection(void)
{
    static const struct program Programs[] = {
        /* SSKE %r0,%r2; TPROT 0(%r2),0; ISKE %r3,%r2 */
        {.name = "the change bit",
         .length = 14,
         .code = {0xb2, 0x2b, 0x00, 0x02, 0xe5, 0x01, 0x20, 0x00, 0x00, 0x00,
                  0xb2, 0x29, 0x00, 0x32},
         .before = {0, 0, Spare, 0xff},
         .after = {0, 0, Spare, 0}},
        /* TPROT 0(%r2),0; LG %r1,0xa8 */
        {.name = "no page",
         .length = 12,
         .code = {0xe5, 0x01, 0x20, 0x00, 0x00, 0x00, 0xe3, 0x10, 0x00, 0xa8,
                  0x00, 0x04},
         .before = {0, 1, Memory},
         .after = {0, 0, Memory},
         .cc = 3,
         .mask = DAT | AMODE64},
        {.name = "no memory",
         .length = 6,
         .code = {0xe5, 0x01, 0x20, 0x00, 0x00, 0x00},
         .before = {0, 0, Memory},
         .after = {0, 0, Memory},
         .exception = true},
        /* the first 512 bytes, with their protection on */
        {.name = "low addresses",
         .length = 6,
         .code = {0xe5, 0x01, 0x20, 0x00, 0x00, 0x00},
         .before = {0, 0, 0x100},
         .after = {0, 0, 0x100},
         .cc = 1,
         .cr0 = 0x10000000},
    };

    RUN(Programs);
}

/* A comparison without its second operand leaves the condition code of what was
 * in front of it. */
static void test_s390x_compare_fault(void)
{
    /* CGR %r1,%r2; CLC 0(LENGTH,%r4),0(%r3) */
    static const uint8_t Program[] = {0xb9, 0x20, 0x00, 0x12, 0xd5,
                                      0x00, 0x40, 0x00, 0x30, 0x00};
    static const int Lengths[] = {1, 2, 3, 4, 8, 9};

    for (unsigned I = 0; I < 3 * sizeof(Lengths) / sizeof(*Lengths); I++) {
        const uint8_t Last = Lengths[I / 3] - 1;
        const uint64_t R1 = I % 3, R2 = 1, R3 = Memory;
        const int Expected = R1 < R2 ? 1 : R1 > R2 ? 2 : 0;
        uc_engine *UC = start(Program, sizeof(Program));
        uint64_t Mask;

        OK(uc_mem_write(UC, Code + 5, &Last, 1));
        OK(uc_reg_write(UC, UC_S390X_REG_R1, &R1));
        OK(uc_reg_write(UC, UC_S390X_REG_R2, &R2));
        OK(uc_reg_write(UC, UC_S390X_REG_R3, &R3));
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_emu_start(UC, Code, Code + sizeof(Program), 0, 0));
        OK(uc_reg_read(UC, UC_S390X_REG_PSWM, &Mask));
        TEST_CHECK((int)(Mask >> 44 & 3) == Expected);
        TEST_MSG("%d bytes: condition code %d, not %d", Last + 1,
                 (int)(Mask >> 44) & 3, Expected);
        OK(uc_close(UC));
    }
}

TEST_LIST = {{"test_s390x_overflow", test_s390x_overflow},
             {"test_s390x_extract_psw", test_s390x_extract_psw},
             {"test_s390x_execute_operands", test_s390x_execute_operands},
             {"test_s390x_execute_relative", test_s390x_execute_relative},
             {"test_s390x_addressing_modes", test_s390x_addressing_modes},
             {"test_s390x_long_operands", test_s390x_long_operands},
             {"test_s390x_load_psw", test_s390x_load_psw},
             {"test_s390x_invalid_psw", test_s390x_invalid_psw},
             {"test_s390x_wait", test_s390x_wait},
             {"test_s390x_real_address", test_s390x_real_address},
             {"test_s390x_prefix", test_s390x_prefix},
             {"test_s390x_storage_keys", test_s390x_storage_keys},
             {"test_s390x_load_real_address", test_s390x_load_real_address},
             {"test_s390x_problem_state", test_s390x_problem_state},
             {"test_s390x_test_protection", test_s390x_test_protection},
             {"test_s390x_compare_fault", test_s390x_compare_fault},
             {NULL, NULL}};
