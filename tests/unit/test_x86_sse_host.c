/* SSE and AVX arithmetic compared with the host's processor, NeverD
 * contributors, 2026-12-27. Licensed under the same terms as the Unicorn unit
 * tests. */

/* On an x86-64 host translated code lets the processor do the floating-point
 * arithmetic of the guest, and looks at the flags it raises. The guest must
 * see exactly what its own processor would have done: results, MXCSR, EFLAGS,
 * the bits of a register that an instruction leaves alone, whatever flags and
 * modes the host program has. So these tests run one loop of machine code
 * twice, in an engine and on the processor, over the same rows of operands. */
#include "unicorn_test.h"
#include <math.h>
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#ifdef _WIN32
#include <intrin.h>
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#define LENGTH(array) (sizeof(array) / sizeof(*(array)))

enum {
    Code = 0x10000,
    Rows = 0x20000,
    RowsSize = 0x40000,
    Stack = 0x70000,
    Count = 1024
};

/* One turn of the loop, 256 bytes. */
typedef struct {
    uint32_t MxcsrIn;
    uint32_t MxcsrOut;
    uint64_t Flags;
    uint64_t IntegerIn;
    uint64_t IntegerOut;
    uint64_t A[4];    /* xmm1 or ymm1 */
    uint64_t B[4];    /* xmm2 or ymm2 */
    uint64_t C[4];    /* xmm3 or ymm3 */
    uint64_t R[3][4]; /* the three behind the instruction */
    uint64_t Unused[4];
} Row;

static bool host_has_avx(void)
{
#ifdef _MSC_VER
    int Registers[4];

    __cpuid(Registers, 1);
    /* OSXSAVE and AVX, and the system keeps the YMM registers. */
    return (Registers[2] >> 27 & 3) == 3 && (_xgetbv(0) & 6) == 6;
#else
    return __builtin_cpu_supports("avx");
#endif
}

static uint64_t Seed;

static uint64_t next_random(void)
{
    Seed ^= Seed << 13;
    Seed ^= Seed >> 7;
    Seed ^= Seed << 17;
    return Seed;
}

/* Values that meet every rule: zeros, denormals, the ends of the range, NaNs
 * of both kinds, small integers, the ends of the integers, and pairs that
 * differ little. */
static uint64_t random_double(void)
{
    static const uint64_t Special[] = {
        0,
        0x3ff0000000000000,
        0x4000000000000000,
        0x4008000000000000,
        0x7ff0000000000000,
        0x7ff8000000000000,
        0x7ff8000000000123,
        0x7ff0000000000001,
        0x7ff4000000000000,
        1,
        0x000fffffffffffff,
        0x0010000000000000,
        0x7fefffffffffffff,
        0x3fe0000000000000,
        0x3ff0000000000001,
        0x4330000000000000,
        0x41dfffffffc00000,
        0x41e0000000000000,
        0x43e0000000000000,
        0x43dfffffffffffff,
        0x47efffffe0000000,
        0x47effffff0000000,
        0x3810000000000000,
        0x3690000000000000,
    };
    const uint64_t R = next_random();
    const uint64_t Sign = R << 63;

    switch ((R >> 8) & 7) {
    case 0:
    case 1:
        return Special[(R >> 16) % LENGTH(Special)] | Sign;
    case 2: /* near 1 */
        return ((next_random() >> 12) | 0x3ff0000000000000) | Sign;
    case 3: /* few bits: exact results */
        return ((next_random() & 0x000f000000000000) |
                ((uint64_t)(0x3f8 + (R >> 20) % 16) << 52)) |
               Sign;
    case 4: /* small ones, down to the denormals */
        return (next_random() >> 6) | Sign;
    case 5: /* in the range of the integers and of the singles */
        return ((next_random() >> 12) |
                ((uint64_t)(0x3ff + (R >> 20) % 80) << 52)) |
               Sign;
    case 6: /* around the ends of the singles */
        return ((next_random() >> 12) |
                (((R >> 30 & 1) ? 0x47dull : 0x36aull) + (R >> 20) % 32)
                    << 52) |
               Sign;
    default:
        return next_random();
    }
}

static uint32_t random_float(void)
{
    static const uint32_t Special[] = {
        0,          0x3f800000, 0x40000000, 0x40400000, 0x7f800000,
        0x7fc00000, 0x7fc00123, 0x7f800001, 0x7fa00000, 1,
        0x007fffff, 0x00800000, 0x7f7fffff, 0x3f000000, 0x3f800001,
        0x4b000000, 0x4effffff, 0x4f000000, 0x5f000000, 0x5effffff,
    };
    const uint64_t R = next_random();
    const uint32_t Sign = (uint32_t)R << 31;

    switch ((R >> 8) & 7) {
    case 0:
    case 1:
        return Special[(R >> 16) % LENGTH(Special)] | Sign;
    case 2:
        return ((uint32_t)(next_random() >> 41) | 0x3f800000) | Sign;
    case 3:
        return ((uint32_t)next_random() & 0x00780000) |
               ((uint32_t)(0x78 + (R >> 20) % 16) << 23) | Sign;
    case 4:
        return ((uint32_t)next_random() >> 6) | Sign;
    case 5:
        return ((uint32_t)next_random() & 0x007fffff) |
               ((uint32_t)(0x7f + (R >> 20) % 70) << 23) | Sign;
    default:
        return (uint32_t)next_random();
    }
}

static uint64_t random_integer(void)
{
    const uint64_t R = next_random();
    const uint64_t Value = next_random() >> (R & 63);

    return R >> 6 & 1 ? 0 - Value : Value;
}

typedef enum { Single, Double, Integer } Element;

static void random_vector(uint64_t *Vector, Element E)
{
    for (int I = 0; I < 4; I++) {
        switch (E) {
        case Single:
            Vector[I] = random_float() | (uint64_t)random_float() << 32;
            break;
        case Double:
            Vector[I] = random_double();
            break;
        default:
            Vector[I] = (uint32_t)random_integer() | random_integer() << 32;
            break;
        }
    }
}

/* The operands of an instruction. */
typedef enum {
    One,     /* xmm1, xmm2 */
    Two,     /* xmm1, xmm2; VEX puts another source before the second */
    FromInt, /* xmm1, rax; the same with VEX */
    ToInt,   /* rax, xmm2 */
    Compare  /* xmm1, xmm2, which gives flags */
} Shape;

typedef struct {
    const char *Name;
    uint8_t Prefix; /* 0 for none, 1 for 66, 2 for F3, 3 for F2 */
    uint8_t Map;    /* 1 for 0F, 3 for 0F 3A */
    uint8_t Opcode;
    Shape Operands;
    Element Source;
    int Immediates; /* how many values the byte behind it has */
} Instruction;

#define ARITHMETIC(Name, Opcode, Form)                                         \
    {Name "ps", 0, 1, Opcode, Form, Single, 0},                                \
        {Name "pd", 1, 1, Opcode, Form, Double, 0},                            \
        {Name "ss", 2, 1, Opcode, Two, Single, 0},                             \
        {Name "sd", 3, 1, Opcode, Two, Double, 0}

static const Instruction Arithmetic[] = {
    ARITHMETIC("sqrt", 0x51, One),
    ARITHMETIC("add", 0x58, Two),
    ARITHMETIC("mul", 0x59, Two),
    ARITHMETIC("sub", 0x5c, Two),
    ARITHMETIC("min", 0x5d, Two),
    ARITHMETIC("div", 0x5e, Two),
    ARITHMETIC("max", 0x5f, Two),
};

static const Instruction Conversions[] = {
    {"cvtps2pd", 0, 1, 0x5a, One, Single, 0},
    {"cvtpd2ps", 1, 1, 0x5a, One, Double, 0},
    {"cvtss2sd", 2, 1, 0x5a, Two, Single, 0},
    {"cvtsd2ss", 3, 1, 0x5a, Two, Double, 0},
    {"cvtdq2ps", 0, 1, 0x5b, One, Integer, 0},
    {"cvtps2dq", 1, 1, 0x5b, One, Single, 0},
    {"cvttps2dq", 2, 1, 0x5b, One, Single, 0},
    {"cvttpd2dq", 1, 1, 0xe6, One, Double, 0},
    {"cvtdq2pd", 2, 1, 0xe6, One, Integer, 0},
    {"cvtpd2dq", 3, 1, 0xe6, One, Double, 0},
    {"cvtsi2ss", 2, 1, 0x2a, FromInt, Single, 0},
    {"cvtsi2sd", 3, 1, 0x2a, FromInt, Double, 0},
    {"cvttss2si", 2, 1, 0x2c, ToInt, Single, 0},
    {"cvttsd2si", 3, 1, 0x2c, ToInt, Double, 0},
    {"cvtss2si", 2, 1, 0x2d, ToInt, Single, 0},
    {"cvtsd2si", 3, 1, 0x2d, ToInt, Double, 0},
};

static const Instruction Comparisons[] = {
    {"ucomiss", 0, 1, 0x2e, Compare, Single, 0},
    {"ucomisd", 1, 1, 0x2e, Compare, Double, 0},
    {"comiss", 0, 1, 0x2f, Compare, Single, 0},
    {"comisd", 1, 1, 0x2f, Compare, Double, 0},
    {"cmpps", 0, 1, 0xc2, Two, Single, 8},
    {"cmppd", 1, 1, 0xc2, Two, Double, 8},
    {"cmpss", 2, 1, 0xc2, Two, Single, 8},
    {"cmpsd", 3, 1, 0xc2, Two, Double, 8},
};

static const Instruction Rounding[] = {
    {"roundps", 1, 3, 0x08, One, Single, 16},
    {"roundpd", 1, 3, 0x09, One, Double, 16},
    {"roundss", 1, 3, 0x0a, Two, Single, 16},
    {"roundsd", 1, 3, 0x0b, Two, Double, 16},
};

typedef enum {
    Register, /* op xmm1, xmm2 */
    Memory,   /* op xmm1, [rdi + 0x40] or [rdi + 0x10] */
    Same,     /* op xmm1, xmm1 */
    Vex,      /* vop xmm3, xmm1, xmm2 */
    VexMemory,
    VexFirst,  /* vop xmm1, xmm1, xmm2 */
    VexSecond, /* vop xmm2, xmm1, xmm2 */
    Forms
} Form;

typedef struct {
    uint8_t Bytes[160];
    size_t Size;
} Loop;

static void emit(Loop *L, const void *Bytes, size_t Size)
{
    memcpy(L->Bytes + L->Size, Bytes, Size);
    L->Size += Size;
}

#define EMIT(L, ...)                                                           \
    do {                                                                       \
        const uint8_t Insn_[] = {__VA_ARGS__};                                 \
        emit(L, Insn_, sizeof(Insn_));                                         \
    } while (0)

static void emit_insn(Loop *L, const Instruction *I, Form F, bool Wide,
                      uint8_t Immediate)
{
    static const uint8_t Prefixes[] = {0, 0x66, 0xf3, 0xf2};
    const bool Memory_ = F == Memory || F == VexMemory;
    /* the numbers of the result and of the second operand */
    int R = F == Vex || F == VexMemory ? 3 : F == VexSecond ? 2 : 1;
    int Second = F == Same ? 1 : 2, Offset = 0x40, First = 1;

    if (I->Operands == ToInt) {
        R = 0;
        First = 0;
    } else if (I->Operands == FromInt) {
        Second = 0;
        Offset = 0x10;
    } else if (I->Operands != Two) {
        First = 0;
    }
    if (I->Operands == Compare) {
        R = 1;
    }
    if (F >= Vex) {
        if (I->Map == 1 && !Wide) {
            EMIT(L, 0xc5, 0x80 | (~First & 15) << 3 | I->Prefix);
        } else {
            EMIT(L, 0xc4, 0xe0 | I->Map,
                 Wide << 7 | (~First & 15) << 3 | I->Prefix);
        }
    } else {
        if (I->Prefix) {
            EMIT(L, Prefixes[I->Prefix]);
        }
        if (Wide) {
            EMIT(L, 0x48);
        }
        EMIT(L, 0x0f);
        if (I->Map == 3) {
            EMIT(L, 0x3a);
        }
    }
    EMIT(L, I->Opcode);
    if (Memory_) {
        EMIT(L, 0x40 | R << 3 | 7, Offset);
    } else {
        EMIT(L, 0xc0 | R << 3 | Second);
    }
    if (I->Immediates) {
        EMIT(L, Immediate);
    }
}

/* The loop over ECX rows at RDI. With LOAD each has an MXCSR of its own. */
static void write_loop(Loop *L, const Instruction *I, Form F, bool Wide,
                       uint8_t Immediate, bool Load, bool Avx)
{
    int Offset;

    L->Size = 0;
    EMIT(L, 0x31, 0xc0); /* xor eax, eax, for the flags */
    if (Load) {
        EMIT(L, 0x0f, 0xae, 0x17); /* ldmxcsr [rdi] */
    }
    for (int Which = 0; Which < 3; Which++) {
        /* vmovups ymm1..3, or movups xmm1..3, [rdi + ...] */
        if (Avx) {
            EMIT(L, 0xc5, 0xfc);
        } else {
            EMIT(L, 0x0f);
        }
        EMIT(L, 0x10, 0x47 | (Which + 1) << 3, 0x20 + 0x20 * Which);
    }
    EMIT(L, 0x48, 0x8b, 0x47, 0x10); /* mov rax, [rdi + 0x10] */
    emit_insn(L, I, F, Wide, Immediate);
    for (int Which = 0; Which < 3; Which++) {
        if (Avx) {
            EMIT(L, 0xc5, 0xfc);
        } else {
            EMIT(L, 0x0f);
        }
        EMIT(L, 0x11, 0x87 | (Which + 1) << 3, 0x80 + 0x20 * Which, 0, 0, 0);
    }
    EMIT(L, 0x48, 0x89, 0x47, 0x18);          /* mov [rdi + 0x18], rax */
    EMIT(L, 0x9c, 0x58);                      /* pushfq; pop rax */
    EMIT(L, 0x48, 0x89, 0x47, 0x08);          /* mov [rdi + 8], rax */
    EMIT(L, 0x0f, 0xae, 0x5f, 0x04);          /* stmxcsr [rdi + 4] */
    EMIT(L, 0x48, 0x81, 0xc7, 0, 1, 0, 0);    /* add rdi, 0x100 */
    EMIT(L, 0xff, 0xc9);                      /* dec ecx */
    Offset = -(int)L->Size - 6;
    EMIT(L, 0x0f, 0x85);                      /* jnz */
    emit(L, &Offset, 4);
}

/* The host's side. It is nothing where a program may not write code. */
static uint8_t *HostCode;

static void open_host(void)
{
    uint8_t *Page;

#ifdef _WIN32
    Page = VirtualAlloc(NULL, 0x1000, MEM_COMMIT | MEM_RESERVE,
                        PAGE_EXECUTE_READWRITE);
#else
    Page = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (Page == MAP_FAILED) {
        Page = NULL;
    }
#endif
    /* A sanitizer that checks the type of a function reads the bytes in front
     * of it. */
    HostCode = Page ? Page + 64 : NULL;
}

static void run_on_host(const Loop *L, Row *Values, uint32_t Mxcsr, bool Avx)
{
    typedef void Function(Row *Values, unsigned Turns);
    const uint32_t Old = _mm_getcsr();
    Loop Whole = {{0}, 0};
    Function *Run;

#ifdef _WIN32
    /* push rdi; mov rdi, rcx; mov ecx, edx */
    EMIT(&Whole, 0x57, 0x48, 0x89, 0xcf, 0x89, 0xd1);
#else
    EMIT(&Whole, 0x89, 0xf1); /* mov ecx, esi */
#endif
    emit(&Whole, L->Bytes, L->Size);
    if (Avx) {
        EMIT(&Whole, 0xc5, 0xf8, 0x77); /* vzeroupper */
    }
#ifdef _WIN32
    EMIT(&Whole, 0x5f);
#endif
    EMIT(&Whole, 0xc3);
    memcpy(HostCode, Whole.Bytes, Whole.Size);
    memcpy(&Run, &HostCode, sizeof(Run));
    _mm_setcsr(Mxcsr);
    Run(Values, Count);
    _mm_setcsr(Old);
}

static uc_engine *open_engine(void)
{
    uc_engine *UC;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Rows, RowsSize, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(UC, Stack, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    return UC;
}

static void run_in_engine(uc_engine *UC, const Loop *L, Row *Values,
                          uint32_t Mxcsr)
{
    uint64_t First = Rows, Turns = Count, Top = Stack + 0x800;
    uint64_t End = Code + L->Size;

    OK(uc_mem_write(UC, Code, L->Bytes, L->Size));
    OK(uc_mem_write(UC, Rows, Values, sizeof(Row) * Count));
    OK(uc_reg_write(UC, UC_X86_REG_RDI, &First));
    OK(uc_reg_write(UC, UC_X86_REG_RCX, &Turns));
    OK(uc_reg_write(UC, UC_X86_REG_RSP, &Top));
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(uc_emu_start(UC, Code, End, 0, 0));
    OK(uc_mem_read(UC, Rows, Values, sizeof(Row) * Count));
}

typedef enum {
    Gather, /* the flags of all rows gather in MXCSR */
    Fresh,  /* each row begins with other flags */
    Modes   /* and with other modes */
} Kind;

static void show_vector(const char *What, const uint64_t Vector[4])
{
    TEST_MSG("%-9s %016llx %016llx %016llx %016llx", What,
             (unsigned long long)Vector[3], (unsigned long long)Vector[2],
             (unsigned long long)Vector[1], (unsigned long long)Vector[0]);
}

static bool compare_loop(uc_engine *UC, const Instruction *I, Form F,
                         bool Wide, uint8_t Immediate, Kind K)
{
    static Row Space[2 * Count + 1];
    const uint64_t Arithmetic_ = 0x8d5;
    const bool Avx = host_has_avx();
    /* The legacy forms want aligned operands. */
    Row *Host = (Row *)(((uintptr_t)Space + 31) & ~(uintptr_t)31);
    Row *Engine = Host + Count;
    Loop L;

    for (int N = 0; N < Count; N++) {
        Row *R = &Host[N];

        memset(R, 0, sizeof(*R));
        random_vector(R->A, I->Source);
        random_vector(R->B, I->Source);
        random_vector(R->C, I->Source);
        R->IntegerIn = random_integer();
        R->MxcsrIn = 0x1f80 | (next_random() & 0x3f);
        if (K == Modes) {
            R->MxcsrIn |= next_random() & 0xe040;
        }
    }
    memcpy(Engine, Host, sizeof(Row) * Count);
    write_loop(&L, I, F, Wide, Immediate, K != Gather, Avx);
    run_on_host(&L, Host, 0x1f80, Avx);
    run_in_engine(UC, &L, Engine, 0x1f80);
    for (int N = 0; N < Count; N++) {
        Row *H = &Host[N], *E = &Engine[N];

        H->Flags &= Arithmetic_;
        E->Flags &= Arithmetic_;
        if (!TEST_CHECK(memcmp(H, E, sizeof(*H)) == 0)) {
            TEST_MSG("%s, form %d, %d bits, immediate %d, row %d", I->Name, F,
                     Wide ? 64 : 32, Immediate, N);
            TEST_MSG("MXCSR 0x%x, then 0x%x on the host, 0x%x here",
                     H->MxcsrIn, H->MxcsrOut, E->MxcsrOut);
            TEST_MSG("flags 0x%x on the host, 0x%x here", (unsigned)H->Flags,
                     (unsigned)E->Flags);
            TEST_MSG("integer 0x%llx, then 0x%llx on the host, 0x%llx here",
                     (unsigned long long)H->IntegerIn,
                     (unsigned long long)H->IntegerOut,
                     (unsigned long long)E->IntegerOut);
            show_vector("1", H->A);
            show_vector("2", H->B);
            show_vector("3", H->C);
            for (int Which = 0; Which < 3; Which++) {
                show_vector("on host", H->R[Which]);
                show_vector("here", E->R[Which]);
            }
            return false;
        }
    }
    return true;
}

static void compare_with_host(const Instruction *Table, size_t Size, Kind K)
{
    const bool Avx = host_has_avx();
    uc_engine *UC = open_engine();

    TEST_CHECK(sizeof(Row) == 0x100);
    Seed = 0x9e3779b97f4a7c15;
    open_host();
    for (size_t N = 0; N < Size && HostCode; N++) {
        const Instruction *I = &Table[N];
        const bool Integers = I->Operands == FromInt || I->Operands == ToInt;

        for (int F = 0; F < Forms; F++) {
            const int Immediates =
                !I->Immediates ? 1
                : F >= Vex && I->Opcode == 0xc2 ? 32
                                                : I->Immediates;

            if ((F >= Vex && !Avx) ||
                (F >= VexFirst && I->Operands >= ToInt)) {
                continue;
            }
            for (int Wide = 0; Wide <= (int)Integers; Wide++) {
                for (int Immediate = 0; Immediate < Immediates; Immediate++) {
                    if (!compare_loop(UC, I, (Form)F, Wide != 0,
                                      (uint8_t)Immediate, K)) {
                        break;
                    }
                }
            }
        }
    }
    OK(uc_close(UC));
}

#define COMPARISON_TESTS(Name, Table)                                          \
    static void test_x86_sse_host_##Name(void)                                 \
    {                                                                          \
        compare_with_host(Table, LENGTH(Table), Gather);                       \
    }                                                                          \
    static void test_x86_sse_host_##Name##_flags(void)                         \
    {                                                                          \
        compare_with_host(Table, LENGTH(Table), Fresh);                        \
    }                                                                          \
    static void test_x86_sse_host_##Name##_modes(void)                         \
    {                                                                          \
        compare_with_host(Table, LENGTH(Table), Modes);                        \
    }

COMPARISON_TESTS(arithmetic, Arithmetic)
COMPARISON_TESTS(conversions, Conversions)
COMPARISON_TESTS(comparisons, Comparisons)
COMPARISON_TESTS(rounding, Rounding)

/* mulsd xmm0, xmm1; addsd xmm0, xmm2 */
static const uint8_t Pair[] = {0xf2, 0x0f, 0x59, 0xc1, 0xf2, 0x0f, 0x58, 0xc2};

static void run_pair(uc_engine *UC, const double Values[3], uint32_t *Mxcsr,
                     double *Result)
{
    uint64_t End = Code + sizeof(Pair);
    uint8_t Bytes[16] = {0};

    OK(uc_mem_write(UC, Code, Pair, sizeof(Pair)));
    /* Exits: not for the interpreter of short runs. */
    OK(uc_ctl_exits_enable(UC));
    OK(uc_ctl_set_exits(UC, &End, 1));
    for (int I = 0; I < 3; I++) {
        memcpy(Bytes, &Values[I], 8);
        OK(uc_reg_write(UC, UC_X86_REG_XMM0 + I, Bytes));
    }
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, Mxcsr));
    OK(uc_emu_start(UC, Code, 0, 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_XMM0, Bytes));
    memcpy(Result, Bytes, 8);
    OK(uc_reg_read(UC, UC_X86_REG_MXCSR, Mxcsr));
}

/* The host program's own flags are not the guest's, and its modes are not
 * used for the guest, nor lost. */
static void test_x86_sse_host_program_state(void)
{
    static const double Exact[3] = {3, 5, 7}, Rounded[3] = {1.1, 0.9, 0.3};
    static const uint32_t Host[] = {0x1f80, 0x1fbf, 0x3f80, 0x5f80,
                                    0x7f80, 0x9f80, 0x1fc0, 0xffff,
                                    /* invalid operations trap */
                                    0x1f00, 0x0000};
    const uint32_t Old = _mm_getcsr();
    uc_engine *UC = open_engine();

    for (size_t I = 0; I < LENGTH(Host); I++) {
        for (int Turn = 0; Turn < 3; Turn++) {
            /* The last begins with a flag that the program sees already. */
            static const double Invalid[3] = {0, INFINITY, 1};
            uint32_t First = Turn == 2 ? 0x1fa0 : 0x1f80, Second = 0x1f80;
            uint32_t Third = 0x1f80, After;
            double Sum, Other, Nan;

            _mm_setcsr(Host[I]);
            run_pair(UC, Exact, &First, &Sum);
            run_pair(UC, Rounded, &Second, &Other);
            run_pair(UC, Invalid, &Third, &Nan);
            After = _mm_getcsr();
            _mm_setcsr(Old);
            TEST_CHECK(Sum == 22 && First == (Turn == 2 ? 0x1fa0 : 0x1f80));
            TEST_MSG("host 0x%x: %g, MXCSR 0x%x", Host[I], Sum, First);
            TEST_CHECK(Other == 1.1 * 0.9 + 0.3 && Second == 0x1fa0);
            TEST_MSG("host 0x%x: %.17g, MXCSR 0x%x", Host[I], Other, Second);
            TEST_CHECK(Nan != Nan && Third == 0x1f81);
            TEST_MSG("host 0x%x: %g, MXCSR 0x%x", Host[I], Nan, Third);
            TEST_CHECK((After & 0xffc0) == (Host[I] & 0xffc0));
            TEST_MSG("host 0x%x: 0x%x behind the run", Host[I], After);
        }
    }
    OK(uc_close(UC));
}

/* A hook writes MXCSR in front of the second instruction. */
static void on_second(uc_engine *UC, uint64_t Address, uint32_t Size,
                      void *Data)
{
    if (Address == Code + 4) {
        OK(uc_reg_write(UC, UC_X86_REG_MXCSR, Data));
    }
}

static void test_x86_sse_host_mode_in_block(void)
{
    /* exact, then inexact: 1 + 2^-60, down to 1 or up to the next */
    static const double Values[3] = {1, 1, 1.0 / (1ull << 60)};
    static const struct {
        uint32_t Written;
        uint32_t After;
        bool Up;
    } Rows[] = {
        {0x1f80, 0x1fa0, false}, {0x5f80, 0x5fa0, true},
        {0x3f80, 0x3fa0, false}, {0x5fa0, 0x5fa0, true},
        {0x1fa0, 0x1fa0, false},
    };

    for (size_t I = 0; I < LENGTH(Rows); I++) {
        for (int Warm = 0; Warm < 2; Warm++) {
            uc_engine *UC = open_engine();
            uint32_t Mxcsr = 0x1f80, New = Rows[I].Written;
            uc_hook Hook;
            double Sum;

            if (Warm) {
                run_pair(UC, Values, &Mxcsr, &Sum);
                TEST_CHECK(Sum == 1 && Mxcsr == 0x1fa0);
                Mxcsr = 0x1f80;
            }
            OK(uc_hook_add(UC, &Hook, UC_HOOK_CODE, (void *)on_second, &New, 1,
                           0));
            run_pair(UC, Values, &Mxcsr, &Sum);
            TEST_CHECK((Sum > 1) == Rows[I].Up && Mxcsr == Rows[I].After);
            TEST_MSG("row %d: %.17g, MXCSR 0x%x", (int)I, Sum, Mxcsr);
            OK(uc_close(UC));
        }
    }
}

TEST_LIST = {
    {"test_x86_sse_host_arithmetic", test_x86_sse_host_arithmetic},
    {"test_x86_sse_host_arithmetic_flags", test_x86_sse_host_arithmetic_flags},
    {"test_x86_sse_host_arithmetic_modes", test_x86_sse_host_arithmetic_modes},
    {"test_x86_sse_host_conversions", test_x86_sse_host_conversions},
    {"test_x86_sse_host_conversions_flags",
     test_x86_sse_host_conversions_flags},
    {"test_x86_sse_host_conversions_modes",
     test_x86_sse_host_conversions_modes},
    {"test_x86_sse_host_comparisons", test_x86_sse_host_comparisons},
    {"test_x86_sse_host_comparisons_flags",
     test_x86_sse_host_comparisons_flags},
    {"test_x86_sse_host_comparisons_modes",
     test_x86_sse_host_comparisons_modes},
    {"test_x86_sse_host_rounding", test_x86_sse_host_rounding},
    {"test_x86_sse_host_rounding_flags", test_x86_sse_host_rounding_flags},
    {"test_x86_sse_host_rounding_modes", test_x86_sse_host_rounding_modes},
    {"test_x86_sse_host_program_state", test_x86_sse_host_program_state},
    {"test_x86_sse_host_mode_in_block", test_x86_sse_host_mode_in_block},
    {NULL, NULL}};
#else
static void test_x86_sse_host_other(void) {}

TEST_LIST = {{"test_x86_sse_host_other", test_x86_sse_host_other},
             {NULL, NULL}};
#endif
