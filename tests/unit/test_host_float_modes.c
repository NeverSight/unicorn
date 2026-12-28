/* Original tests of guest floating-point arithmetic that the host's unit does,
 * NeverD contributors, 2026-12-27.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <fenv.h>
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
#include <xmmintrin.h>
#define HAVE_MXCSR
#endif

/* The program that runs an engine can have changed the rounding of its thread,
 * or have asked for a signal at an exception. Neither is the guest's. */
enum { Code = 0x10000, Data = 0x20000, Size = 0x2000 };

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum { ADD, MUL, DIV, SQRT, FMA, Operations };
static const char *const operations[] = {"add", "mul", "div", "sqrt", "fma"};

struct target {
    const char *name;
    uc_arch arch;
    int mode;
    int address; /* register */
    /* loads A, B and C from the address, 8 bytes each */
    const char *load;
    unsigned load_size;
    const char *operation[Operations];
    unsigned size[Operations];
    /* stores the result behind them */
    const char *store;
    unsigned store_size;
};

#define X86_LOAD                                                               \
    "\xf2\x0f\x10\x07\xf2\x0f\x10\x4f\x08\xf2\x0f\x10\x57\x10", 14
#define X86_STORE "\xf2\x0f\x11\x5f\x18", 5
/* movaps xmm3, xmm0; addsd, mulsd, divsd xmm3, xmm1; sqrtsd xmm3, xmm0 */
#define X86_OPERATIONS                                                         \
    {"\x0f\x28\xd8\xf2\x0f\x58\xd9", "\x0f\x28\xd8\xf2\x0f\x59\xd9",           \
     "\x0f\x28\xd8\xf2\x0f\x5e\xd9", "\xf2\x0f\x51\xd8"},                      \
    {                                                                          \
        7, 7, 7, 4                                                             \
    }

static const struct target targets[] = {
    {"x86-64", UC_ARCH_X86, UC_MODE_64, UC_X86_REG_RDI, X86_LOAD,
     X86_OPERATIONS, X86_STORE},
    {"x86-32", UC_ARCH_X86, UC_MODE_32, UC_X86_REG_EDI, X86_LOAD,
     X86_OPERATIONS, X86_STORE},
    {"arm64", UC_ARCH_ARM64, UC_MODE_ARM, UC_ARM64_REG_X0,
     "\x00\x00\x40\xfd\x01\x04\x40\xfd\x02\x08\x40\xfd", 12,
     {"\x03\x28\x61\x1e", "\x03\x08\x61\x1e", "\x03\x18\x61\x1e",
      "\x03\xc0\x61\x1e", "\x03\x08\x41\x1f"},
     {4, 4, 4, 4, 4},
     "\x03\x0c\x00\xfd", 4},
    {"arm", UC_ARCH_ARM, UC_MODE_ARM, UC_ARM_REG_R0,
     "\x00\x0b\x90\xed\x02\x1b\x90\xed\x04\x2b\x90\xed", 12,
     {"\x01\x3b\x30\xee", "\x01\x3b\x20\xee", "\x01\x3b\x80\xee",
      "\xc0\x3b\xb1\xee", "\x42\x3b\xb0\xee\x01\x3b\xa0\xee"},
     {4, 4, 4, 4, 8},
     "\x06\x3b\x80\xed", 4},
    {"riscv64", UC_ARCH_RISCV, UC_MODE_RISCV64, UC_RISCV_REG_X10,
     "\x07\x30\x05\x00\x87\x30\x85\x00\x07\x31\x05\x01", 12,
     {"\xd3\x01\x10\x02", "\xd3\x01\x10\x12", "\xd3\x01\x10\x1a",
      "\xd3\x01\x00\x5a", "\xc3\x01\x10\x12"},
     {4, 4, 4, 4, 4},
     "\x27\x3c\x35\x00", 4},
    {"riscv32", UC_ARCH_RISCV, UC_MODE_RISCV32, UC_RISCV_REG_X10,
     "\x07\x30\x05\x00\x87\x30\x85\x00\x07\x31\x05\x01", 12,
     {"\xd3\x01\x10\x02", "\xd3\x01\x10\x12", "\xd3\x01\x10\x1a",
      "\xd3\x01\x00\x5a", "\xc3\x01\x10\x12"},
     {4, 4, 4, 4, 4},
     "\x27\x3c\x35\x00", 4},
    {"mips", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
     UC_MIPS_REG_A0, "\xd4\x80\x00\x00\xd4\x82\x00\x08\xd4\x84\x00\x10", 12,
     {"\x46\x22\x01\x80", "\x46\x22\x01\x82", "\x46\x22\x01\x83",
      "\x46\x20\x01\x84"},
     {4, 4, 4, 4},
     "\xf4\x86\x00\x18", 4},
    {"s390x", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, UC_S390X_REG_R2,
     "\x68\x00\x20\x00\x68\x20\x20\x08\x68\x40\x20\x10", 12,
     {"\x28\x60\xb3\x1a\x00\x62", "\x28\x60\xb3\x1c\x00\x62",
      "\x28\x60\xb3\x1d\x00\x62", "\xb3\x15\x00\x60",
      "\x28\x64\xb3\x1e\x60\x02"},
     {6, 6, 6, 4, 6},
     "\x60\x60\x20\x18", 4},
    {"sparc64", UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN,
     UC_SPARC_REG_O0, "\xc1\x1a\x20\x00\xc5\x1a\x20\x08\xc9\x1a\x20\x10", 12,
     {"\x8d\xa0\x08\x42", "\x8d\xa0\x09\x42", "\x8d\xa0\x09\xc2",
      "\x8d\xa0\x05\x40"},
     {4, 4, 4, 4},
     "\xcd\x3a\x20\x18", 4},
};

/* RESULT is A op B, for FMA A * B + C, rounded to the nearest number. One of
 * the two results for an operation is the next number above the exact one, and
 * one the next below. A number of 64 bits, as the x87 keeps it, that is rounded
 * again to 53 gives something else for each. */
static const struct {
    int operation;
    uint64_t a, b, c, result;
} cases[] = {
    {ADD, 0x3f715b37cb1c1001, 0x4048de88d1ee539e, 0, 0x4048df13abacac7f},
    {ADD, 0x3f717c39261d5ffe, 0x405ff0b11958f36c, 0, 0x405ff0f70a3d8be1},
    {MUL, 0x3feb51f69a9bd982, 0x3fdd10611caf8634, 0, 0x3fd8d043605ba24b},
    {MUL, 0x4010b6e1c16bc595, 0x40300a4bb03a7d18, 0, 0x4050c1a31fdfb089},
    {DIV, 0x3ffd8dfd42d43bee, 0x405b8ae513990b4c, 0, 0x3f912b3a6ee131a7},
    {DIV, 0x3ffe8f8921b93475, 0x3f8dcc4d8439344d, 0, 0x406068d4711900e7},
    {SQRT, 0x400c50a4e987f6e4, 0, 0, 0x3ffe19e65f846321},
    {SQRT, 0x4072ab80689ecee7, 0, 0, 0x4031489277267251},
    {FMA, 0x3f967027c9409084, 0x3fcf94791c28f5f4, 0x3fcc72d50208f5a0,
     0x3fcd23fb137f6ab9},
    {FMA, 0x3ffce6bc93d24053, 0x406aeb283e8e0610, 0x40329ada6d58099f,
     0x40797989b0b8f069},
};

static uint64_t in_order(const struct target *t, uint64_t value)
{
    uint8_t bytes[8];

    for (int i = 0; i < 8; i++) {
        bytes[i] = (uint8_t)(value >> (t->mode & UC_MODE_BIG_ENDIAN ? 56 - 8 * i
                                                                    : 8 * i));
    }
    memcpy(&value, bytes, 8);
    return value;
}

static uc_engine *open_target(const struct target *t)
{
    const uint64_t address = Data;
    uc_engine *uc;

    OK(uc_open(t->arch, t->mode, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    OK(uc_reg_write(uc, t->address, &address));
    if (t->arch == UC_ARCH_ARM) {
        const uint32_t access = 0xf << 20, enable = 1u << 30;

        OK(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &access));
        OK(uc_reg_write(uc, UC_ARM_REG_FPEXC, &enable));
    } else if (t->arch == UC_ARCH_RISCV) {
        const uint64_t dirty = 0x6000;

        OK(uc_reg_write(uc, UC_RISCV_REG_MSTATUS, &dirty));
    } else if (t->arch == UC_ARCH_S390X) {
        const uint64_t cr0 = 0x40000;

        OK(uc_reg_write(uc, UC_S390X_REG_CR0, &cr0));
    } else if (t->arch == UC_ARCH_SPARC) {
        const uint64_t fprs = 4;
        uint64_t pstate = 0;

        OK(uc_reg_read(uc, UC_SPARC_REG_PSTATE, &pstate));
        pstate |= 0x10;
        OK(uc_reg_write(uc, UC_SPARC_REG_PSTATE, &pstate));
        OK(uc_reg_write(uc, UC_SPARC_REG_FPRS, &fprs));
    }
    return uc;
}

/* The result of OPERATION. It is the second run's: the engine leaves the first
 * inexact result of a guest to its own arithmetic. */
static uint64_t compute(uc_engine *uc, const struct target *t, int operation,
                        const uint64_t *operands)
{
    uint8_t code[64];
    uint64_t data[4] = {0};
    unsigned length = 0;

    memcpy(code, t->load, t->load_size);
    length += t->load_size;
    memcpy(code + length, t->operation[operation], t->size[operation]);
    length += t->size[operation];
    memcpy(code + length, t->store, t->store_size);
    length += t->store_size;
    OK(uc_mem_write(uc, Code, code, length));
    OK(uc_ctl_remove_cache(uc, Code, Code + sizeof(code)));
    for (int i = 0; i < 3; i++) {
        data[i] = in_order(t, operands[i]);
    }
    OK(uc_mem_write(uc, Data, data, sizeof(data)));
    for (int run = 0; run < 2; run++) {
        OK(uc_emu_start(uc, Code, Code + length, 0, 0));
    }
    OK(uc_mem_read(uc, Data, data, sizeof(data)));
    return in_order(t, data[3]);
}

static void check_target(const struct target *t, const char *modes)
{
    uc_engine *uc = open_target(t);

    for (size_t i = 0; i < LENGTH(cases); i++) {
        uint64_t result;

        if (!t->size[cases[i].operation]) {
            continue;
        }
        result = compute(uc, t, cases[i].operation, &cases[i].a);
        TEST_CHECK_(result == cases[i].result, "%s, %s: %s", modes, t->name,
                    operations[cases[i].operation]);
        TEST_MSG("%016" PRIx64 ", expected %016" PRIx64, result,
                 cases[i].result);
    }
    OK(uc_close(uc));
}

static void test_rounding_of_caller(void)
{
    static const struct {
        const char *name;
        int mode;
    } rounding[] = {{"nearest", FE_TONEAREST},
                    {"upward", FE_UPWARD},
                    {"downward", FE_DOWNWARD},
                    {"to zero", FE_TOWARDZERO}};

    for (size_t r = 0; r < LENGTH(rounding); r++) {
        TEST_ASSERT(fesetround(rounding[r].mode) == 0);
        for (size_t i = 0; i < LENGTH(targets); i++) {
            if (!uc_arch_supported(targets[i].arch)) {
                continue;
            }
            check_target(&targets[i], rounding[r].name);
            TEST_CHECK(fegetround() == rounding[r].mode);
        }
    }
    fesetround(FE_TONEAREST);
}

/* A run that ends with an error gives the caller's modes back, too. */
static void test_modes_behind_error(void)
{
    for (size_t i = 0; i < LENGTH(targets); i++) {
        const uint64_t nowhere = 0x7000000;
        volatile double one = 1, three = 3;
        double third;
        uc_engine *uc;

        if (!uc_arch_supported(targets[i].arch)) {
            continue;
        }
        uc = open_target(&targets[i]);
        OK(uc_mem_write(uc, Code, targets[i].load, targets[i].load_size));
        OK(uc_reg_write(uc, targets[i].address, &nowhere));
        fesetround(FE_UPWARD);
        TEST_CHECK(uc_emu_start(uc, Code, Code + targets[i].load_size, 0, 0) ==
                   UC_ERR_READ_UNMAPPED);
        third = one / three;
        TEST_CHECK_(fegetround() == FE_UPWARD && third * 3 > 1, "%s",
                    targets[i].name);
        fesetround(FE_TONEAREST);
        OK(uc_close(uc));
    }
}

/* Callbacks run in the modes of a program's start, and can begin a run. */
static uint64_t in_callback;

static bool on_unmapped(uc_engine *uc, uc_mem_type type, uint64_t address,
                        int size, int64_t value, void *opaque)
{
    const struct target *t = opaque;
    volatile double one = 1, three = 3;
    double third = one / three;
    uc_engine *other = open_target(t);

    memcpy(&in_callback, &third, 8);
    TEST_CHECK(compute(other, t, cases[0].operation, &cases[0].a) ==
               cases[0].result);
    OK(uc_close(other));
    OK(uc_mem_map(uc, address & ~(uint64_t)(Size - 1), Size, UC_PROT_ALL));
    return true;
}

static void test_modes_in_callback(void)
{
    static const uint64_t start = Data + Size;

    for (size_t i = 0; i < LENGTH(targets); i++) {
        const struct target *t = &targets[i];
        uc_engine *uc;
        uc_hook hook;

        if (!uc_arch_supported(t->arch)) {
            continue;
        }
        uc = open_target(t);
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_UNMAPPED, on_unmapped, (void *)t,
                       1, 0));
        OK(uc_mem_write(uc, Code, t->load, t->load_size));
        OK(uc_reg_write(uc, t->address, &start));
        in_callback = 0;
        fesetround(FE_UPWARD);
        OK(uc_emu_start(uc, Code, Code + t->load_size, 0, 0));
        TEST_CHECK(fegetround() == FE_UPWARD);
        fesetround(FE_TONEAREST);
        TEST_CHECK_(in_callback == 0x3fd5555555555555, "%s", t->name);
        TEST_MSG("%016" PRIx64, in_callback);
        OK(uc_close(uc));
    }
}

/* A program that wants a signal for exceptions of its own gets none for those
 * of the guest: the overflow of 2^1000 * 2^1000, and inexact results. */
static void test_signals_of_caller(void)
{
#ifdef HAVE_MXCSR
    static const uint64_t large[3] = {0x7e70000000000000, 0x7e70000000000000};
    const unsigned saved = _mm_getcsr();

    for (size_t i = 0; i < LENGTH(targets); i++) {
        const struct target *t = &targets[i];
        uc_engine *uc;
        uint64_t result;

        if (!uc_arch_supported(t->arch)) {
            continue;
        }
        uc = open_target(t);
        for (int flush = 0; flush < 2; flush++) {
            const unsigned modes = flush ? 0x8040 : 0;

            _mm_setcsr(modes);
            result = compute(uc, t, MUL, large);
            TEST_CHECK(_mm_getcsr() == modes);
            _mm_setcsr(saved);
            TEST_CHECK_(result == 0x7ff0000000000000, "%s", t->name);
            TEST_MSG("%016" PRIx64, result);
            _mm_setcsr(modes);
            result = compute(uc, t, cases[0].operation, &cases[0].a);
            _mm_setcsr(saved);
            TEST_CHECK_(result == cases[0].result, "%s", t->name);
        }
        OK(uc_close(uc));
    }
#endif
}

/* The engine's own arithmetic computes while no inexact result has been noted,
 * the host's behind one. A guest sees no difference. That holds for a fused
 * multiply-add, too, which C libraries need not round once. */
struct fused {
    uint64_t a, b, c, result;
    uint32_t a32, b32, c32, result32;
};

enum { Fused = 0x40000, FusedSize = 0x20000, FusedCount = 2048 };

/* a number whose exponent is within RANGE of that of 1 */
static uint64_t fused_operand(uint64_t *state, int fraction, int bias,
                              int range)
{
    uint64_t exponent, sign;

    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    exponent = bias - range + (*state >> 32) % (2 * range + 1);
    sign = *state >> 63;
    return (sign << (fraction == 52 ? 63 : 31)) | (exponent << fraction) |
           (*state * UINT64_C(0x2545f4914f6cdd1d) >> (64 - fraction));
}

static void test_fused_by_host(void)
{
    /* The loops write their third argument to the exception flags, and compute
     * RESULT and RESULT32 of a record. The second argument counts. */
    static const uint32_t arm64[] = {
        0xd51b4422, /* msr fpsr, x2 */
        0x6d400400, /* ldp d0, d1, [x0] */
        0xfd400802, /* ldr d2, [x0, #16] */
        0x1f410803, /* fmadd d3, d0, d1, d2 */
        0xfd000c03, /* str d3, [x0, #24] */
        0xd51b4422, /* msr fpsr, x2 */
        0x2d440400, /* ldp s0, s1, [x0, #32] */
        0xbd402802, /* ldr s2, [x0, #40] */
        0x1f010803, /* fmadd s3, s0, s1, s2 */
        0xbd002c03, /* str s3, [x0, #44] */
        0x9100c000, /* add x0, x0, #48 */
        0xf1000421, /* subs x1, x1, #1 */
        0x54fffe81, /* b.ne the first */
    };
    static const uint32_t riscv64[] = {
        0x00161073, /* fsflags a2 */
        0x00053507, /* fld fa0, 0(a0) */
        0x00853587, /* fld fa1, 8(a0) */
        0x01053607, /* fld fa2, 16(a0) */
        0x62b576c3, /* fmadd.d fa3, fa0, fa1, fa2 */
        0x00d53c27, /* fsd fa3, 24(a0) */
        0x00161073, /* fsflags a2 */
        0x02052507, /* flw fa0, 32(a0) */
        0x02452587, /* flw fa1, 36(a0) */
        0x02852607, /* flw fa2, 40(a0) */
        0x60b576c3, /* fmadd.s fa3, fa0, fa1, fa2 */
        0x02d52627, /* fsw fa3, 44(a0) */
        0x03050513, /* addi a0, a0, 48 */
        0xfff58593, /* addi a1, a1, -1 */
        0xfc0594e3, /* bnez a1, the first */
    };
    static const struct {
        const char *name; /* in targets */
        const uint32_t *code;
        size_t size;
        int registers[3];
        uint64_t inexact;
    } loops[] = {
        {"arm64",
         arm64,
         sizeof(arm64),
         {UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2},
         0x10},
        {"riscv64",
         riscv64,
         sizeof(riscv64),
         {UC_RISCV_REG_X10, UC_RISCV_REG_X11, UC_RISCV_REG_X12},
         1},
    };
    static struct fused records[2][FusedCount];
    uint64_t state = 20261227;

    for (int i = 0; i < FusedCount; i++) {
        struct fused *r = &records[0][i];

        r->a = fused_operand(&state, 52, 1023, 20);
        r->b = fused_operand(&state, 52, 1023, 20);
        r->c = fused_operand(&state, 52, 1023, 45);
        r->a32 = (uint32_t)fused_operand(&state, 23, 127, 12);
        r->b32 = (uint32_t)fused_operand(&state, 23, 127, 12);
        r->c32 = (uint32_t)fused_operand(&state, 23, 127, 30);
    }
    for (size_t l = 0; l < LENGTH(loops); l++) {
        const struct target *t = targets;
        int wrong = 0, wrong32 = 0;
        uc_engine *uc;

        while (strcmp(t->name, loops[l].name)) {
            t++;
        }
        if (!uc_arch_supported(t->arch)) {
            continue;
        }
        uc = open_target(t);
        OK(uc_mem_map(uc, Fused, FusedSize, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, loops[l].code, loops[l].size));
        memcpy(records[1], records[0], sizeof(records[1]));
        for (int by_host = 0; by_host < 2; by_host++) {
            const uint64_t values[3] = {Fused, FusedCount,
                                        by_host ? loops[l].inexact : 0};

            for (int i = 0; i < 3; i++) {
                OK(uc_reg_write(uc, loops[l].registers[i], &values[i]));
            }
            OK(uc_mem_write(uc, Fused, records[by_host], sizeof(records[0])));
            OK(uc_emu_start(uc, Code, Code + loops[l].size, 0, 0));
            OK(uc_mem_read(uc, Fused, records[by_host], sizeof(records[0])));
        }
        for (int i = 0; i < FusedCount; i++) {
            wrong += records[0][i].result != records[1][i].result;
            wrong32 += records[0][i].result32 != records[1][i].result32;
        }
        TEST_CHECK_(wrong == 0, "%s, double precision", t->name);
        TEST_MSG("%d of %d differ", wrong, FusedCount);
        TEST_CHECK_(wrong32 == 0, "%s, single precision", t->name);
        TEST_MSG("%d of %d differ", wrong32, FusedCount);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_rounding_of_caller", test_rounding_of_caller},
             {"test_fused_by_host", test_fused_by_host},
             {"test_modes_behind_error", test_modes_behind_error},
             {"test_modes_in_callback", test_modes_in_callback},
             {"test_signals_of_caller", test_signals_of_caller},
             {NULL, NULL}};
