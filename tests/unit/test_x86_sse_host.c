/* SSE and AVX instructions compared with the host's processor, NeverD
 * contributors, 2026-12-27. Licensed under the same terms as the Unicorn unit
 * tests. */

/* On an x86-64 host translated code lets the processor execute most of the
 * guest's SSE and AVX instructions, and looks at the exceptions that the
 * arithmetic raises. The guest must see exactly what its own processor would
 * have done: results, MXCSR, EFLAGS, the bits of a register that an
 * instruction leaves alone, whatever flags and modes the host program has. So
 * these tests run one loop of machine code twice, in an engine and on the
 * processor, over the same rows of operands. On other processors, and where
 * the host lacks an instruction, they test the helpers. */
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
#ifndef _MSC_VER
#include <cpuid.h>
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

/* What an instruction needs, and which forms it has. */
enum {
    NoMemory = 1 << 0,
    NoRegister = 1 << 1,
    NoLegacy = 1 << 2,
    NoVex = 1 << 3,
    Lanes = 1 << 4,    /* AVX has a form of 256 bits, */
    Lanes2 = 1 << 5,   /* or AVX2, */
    OnlyLong = 1 << 6, /* and none of 128 */
    Wide = 1 << 7,     /* another one with REX.W or VEX.W, */
    OnlyWide = 1 << 8, /* or it always has VEX.W */
    AnyNan = 1 << 9,   /* it gives one of several NaNs */
    Avx = 1 << 10,
    Avx2 = 1 << 11,
    Sse3 = 1 << 12,
    Ssse3 = 1 << 13,
    Sse41 = 1 << 14,
    Sse42 = 1 << 15,
    Aes = 1 << 16,
    Clmul = 1 << 17,
    F16c = 1 << 18,
    Fma = 1 << 19,
    Vaes = 1 << 20,
    Vclmul = 1 << 21,
    Processor = (1 << 22) - Avx
};

/* What the host's processor has of that. */
static int host_features(void)
{
    static const struct {
        int Bit, Feature;
    } First[] = {{0, Sse3},   {1, Clmul}, {9, Ssse3}, {19, Sse41}, {12, Fma},
                 {20, Sse42}, {25, Aes},  {28, Avx},  {29, F16c}};
    unsigned Ecx = 0, Ebx = 0, Third = 0;
    int Features = 0;
    bool Ymm = false;
#ifdef _MSC_VER
    int Registers[4];

    __cpuid(Registers, 1);
    Ecx = Registers[2];
    __cpuidex(Registers, 7, 0);
    Ebx = Registers[1];
    Third = Registers[2];
    if (Ecx >> 27 & 1) {
        Ymm = (_xgetbv(0) & 6) == 6;
    }
#else
    unsigned Eax, Edx, Low, High;

    /* __cpuid is a function of two arguments behind MinGW's intrin.h. */
    __get_cpuid(1, &Eax, &Ebx, &Ecx, &Edx);
    __get_cpuid_count(7, 0, &Eax, &Ebx, &Third, &Edx);
    if (Ecx >> 27 & 1) {
        __asm__(".byte 0x0f, 0x01, 0xd0" : "=a"(Low), "=d"(High) : "c"(0));
        Ymm = (Low & 6) == 6;
    }
#endif
    for (size_t I = 0; I < LENGTH(First); I++) {
        if (Ecx >> First[I].Bit & 1) {
            Features |= First[I].Feature;
        }
    }
    if (Ebx >> 5 & 1) {
        Features |= Avx2;
    }
    if (Third >> 9 & 1) {
        Features |= Vaes;
    }
    if (Third >> 10 & 1) {
        Features |= Vclmul;
    }
    /* The system has to keep the YMM registers. */
    return Ymm ? Features
               : Features & ~(Avx | Avx2 | F16c | Fma | Vaes | Vclmul);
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

typedef enum {
    Single,
    Double,
    Integer,
    Bytes, /* of any width: the ends of every range, and equal ones */
    Counts /* the same, and small numbers in the second operand */
} Element;

static uint64_t random_bytes(void)
{
    static const uint8_t Special[] = {0, 1, 0x7f, 0x80, 0x81, 0xff, 0xfe, 0x40};
    uint64_t Value = next_random();
    const uint64_t R = next_random();

    for (int I = 0; I < 8; I++) {
        if (R >> (I * 4) & 1) {
            Value &= ~((uint64_t)0xff << (I * 8));
            Value |= (uint64_t)Special[R >> (I * 4 + 1) & 7] << (I * 8);
        }
    }
    return Value;
}

static uint64_t random_count(void)
{
    const uint64_t R = next_random();

    switch (R & 3) {
    case 0:
        return R >> 8 & 0x7f;
    case 1:
        return (R >> 8 & 0x3f) | (R >> 16 & 0x3f) << 32;
    case 2:
        return R >> 8 & 0x1f;
    default:
        return random_bytes();
    }
}

/* PREVIOUS is the vector before it, if any. */
static void random_vector(uint64_t *Vector, const uint64_t *Previous, Element E)
{
    for (int I = 0; I < 4; I++) {
        switch (E) {
        case Single:
            Vector[I] = random_float() | (uint64_t)random_float() << 32;
            break;
        case Double:
            Vector[I] = random_double();
            break;
        case Integer:
            Vector[I] = (uint32_t)random_integer() | random_integer() << 32;
            break;
        case Counts:
            Vector[I] = Previous ? random_count() : random_bytes();
            break;
        default:
            Vector[I] = random_bytes();
            if (Previous && next_random() % 4 == 0) {
                Vector[I] = Previous[I] + (next_random() % 8 == 0);
            }
            break;
        }
    }
}

/* The operands of an instruction. "=" is the result. */
typedef enum {
    One,     /* =xmm1, xmm2 */
    Two,     /* =xmm1, xmm2; VEX puts another source before the second */
    Back,    /* =xmm1, xmm2 where ModRM has them the other way around, */
    BackTwo, /* the same with VEX's other source, */
    Shift,   /* =xmm2, and an immediate; VEX has another destination */
    FromInt, /* =xmm1, rax; VEX puts another source before that, */
    MoveInt, /* or not */
    ToInt,   /* =rax, xmm2 */
    IntBack, /* =rax, xmm2 the other way around */
    Compare, /* xmm1, xmm2, which gives flags */
    Store    /* =memory, xmm2 */
} Shape;

typedef struct {
    const char *Name;
    uint8_t Prefix; /* 0 for none, 1 for 66, 2 for F3, 3 for F2 */
    uint8_t Map;    /* 1 for 0F, 2 for 0F 38, 3 for 0F 3A */
    uint8_t Opcode;
    Shape Operands;
    Element Source;
    int Immediates; /* how many values the byte behind it has */
    int Needs;
    uint8_t Group; /* of a shift: the rest of its opcode */
} Instruction;

#define ARITHMETIC(Name, Opcode, Form)                                         \
    {Name "ps", 0, 1, Opcode, Form, Single, 0, Lanes},                         \
        {Name "pd", 1, 1, Opcode, Form, Double, 0, Lanes},                     \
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
    {"haddpd", 1, 1, 0x7c, Two, Double, 0, Lanes | Sse3},
    {"haddps", 3, 1, 0x7c, Two, Single, 0, Lanes | Sse3},
    {"hsubpd", 1, 1, 0x7d, Two, Double, 0, Lanes | Sse3},
    {"hsubps", 3, 1, 0x7d, Two, Single, 0, Lanes | Sse3},
    {"addsubpd", 1, 1, 0xd0, Two, Double, 0, Lanes | Sse3},
    {"addsubps", 3, 1, 0xd0, Two, Single, 0, Lanes | Sse3},
    {"dpps", 1, 3, 0x40, Two, Single, 256, Lanes | AnyNan | Sse41},
    {"dppd", 1, 3, 0x41, Two, Double, 256, AnyNan | Sse41},
};

static const Instruction Conversions[] = {
    {"cvtps2pd", 0, 1, 0x5a, One, Single, 0, Lanes},
    {"cvtpd2ps", 1, 1, 0x5a, One, Double, 0, Lanes},
    {"cvtss2sd", 2, 1, 0x5a, Two, Single, 0},
    {"cvtsd2ss", 3, 1, 0x5a, Two, Double, 0},
    {"cvtdq2ps", 0, 1, 0x5b, One, Integer, 0, Lanes},
    {"cvtps2dq", 1, 1, 0x5b, One, Single, 0, Lanes},
    {"cvttps2dq", 2, 1, 0x5b, One, Single, 0, Lanes},
    {"cvttpd2dq", 1, 1, 0xe6, One, Double, 0, Lanes},
    {"cvtdq2pd", 2, 1, 0xe6, One, Integer, 0, Lanes},
    {"cvtpd2dq", 3, 1, 0xe6, One, Double, 0, Lanes},
    {"cvtsi2ss", 2, 1, 0x2a, FromInt, Single, 0, Wide},
    {"cvtsi2sd", 3, 1, 0x2a, FromInt, Double, 0, Wide},
    {"cvttss2si", 2, 1, 0x2c, ToInt, Single, 0, Wide},
    {"cvttsd2si", 3, 1, 0x2c, ToInt, Double, 0, Wide},
    {"cvtss2si", 2, 1, 0x2d, ToInt, Single, 0, Wide},
    {"cvtsd2si", 3, 1, 0x2d, ToInt, Double, 0, Wide},
    {"cvtph2ps", 1, 2, 0x13, One, Bytes, 0, Lanes | NoLegacy | F16c},
    {"cvtps2ph", 1, 3, 0x1d, Back, Single, 256,
     Lanes | NoLegacy | NoMemory | F16c},
    {"cvtps2ph store", 1, 3, 0x1d, Store, Single, 256,
     Lanes | NoLegacy | NoRegister | F16c},
};

static const Instruction Comparisons[] = {
    {"ucomiss", 0, 1, 0x2e, Compare, Single, 0},
    {"ucomisd", 1, 1, 0x2e, Compare, Double, 0},
    {"comiss", 0, 1, 0x2f, Compare, Single, 0},
    {"comisd", 1, 1, 0x2f, Compare, Double, 0},
    {"cmpps", 0, 1, 0xc2, Two, Single, 8, Lanes},
    {"cmppd", 1, 1, 0xc2, Two, Double, 8, Lanes},
    {"cmpss", 2, 1, 0xc2, Two, Single, 8},
    {"cmpsd", 3, 1, 0xc2, Two, Double, 8},
};

static const Instruction Rounding[] = {
    {"roundps", 1, 3, 0x08, One, Single, 16, Lanes | Sse41},
    {"roundpd", 1, 3, 0x09, One, Double, 16, Lanes | Sse41},
    {"roundss", 1, 3, 0x0a, Two, Single, 16, Sse41},
    {"roundsd", 1, 3, 0x0b, Two, Double, 16, Sse41},
};

static const Instruction Integers[] = {
    {"punpcklbw", 1, 1, 0x60, Two, Bytes, 0, Lanes2},
    {"punpcklwd", 1, 1, 0x61, Two, Bytes, 0, Lanes2},
    {"punpckldq", 1, 1, 0x62, Two, Bytes, 0, Lanes2},
    {"packsswb", 1, 1, 0x63, Two, Bytes, 0, Lanes2},
    {"pcmpgtb", 1, 1, 0x64, Two, Bytes, 0, Lanes2},
    {"pcmpgtw", 1, 1, 0x65, Two, Bytes, 0, Lanes2},
    {"pcmpgtd", 1, 1, 0x66, Two, Bytes, 0, Lanes2},
    {"packuswb", 1, 1, 0x67, Two, Bytes, 0, Lanes2},
    {"punpckhbw", 1, 1, 0x68, Two, Bytes, 0, Lanes2},
    {"punpckhwd", 1, 1, 0x69, Two, Bytes, 0, Lanes2},
    {"punpckhdq", 1, 1, 0x6a, Two, Bytes, 0, Lanes2},
    {"packssdw", 1, 1, 0x6b, Two, Bytes, 0, Lanes2},
    {"punpcklqdq", 1, 1, 0x6c, Two, Bytes, 0, Lanes2},
    {"punpckhqdq", 1, 1, 0x6d, Two, Bytes, 0, Lanes2},
    {"pcmpeqb", 1, 1, 0x74, Two, Bytes, 0, Lanes2},
    {"pcmpeqw", 1, 1, 0x75, Two, Bytes, 0, Lanes2},
    {"pcmpeqd", 1, 1, 0x76, Two, Bytes, 0, Lanes2},
    {"paddq", 1, 1, 0xd4, Two, Bytes, 0, Lanes2},
    {"pmullw", 1, 1, 0xd5, Two, Bytes, 0, Lanes2},
    {"psubusb", 1, 1, 0xd8, Two, Bytes, 0, Lanes2},
    {"psubusw", 1, 1, 0xd9, Two, Bytes, 0, Lanes2},
    {"pminub", 1, 1, 0xda, Two, Bytes, 0, Lanes2},
    {"pand", 1, 1, 0xdb, Two, Bytes, 0, Lanes2},
    {"paddusb", 1, 1, 0xdc, Two, Bytes, 0, Lanes2},
    {"paddusw", 1, 1, 0xdd, Two, Bytes, 0, Lanes2},
    {"pmaxub", 1, 1, 0xde, Two, Bytes, 0, Lanes2},
    {"pandn", 1, 1, 0xdf, Two, Bytes, 0, Lanes2},
    {"pavgb", 1, 1, 0xe0, Two, Bytes, 0, Lanes2},
    {"pavgw", 1, 1, 0xe3, Two, Bytes, 0, Lanes2},
    {"pmulhuw", 1, 1, 0xe4, Two, Bytes, 0, Lanes2},
    {"pmulhw", 1, 1, 0xe5, Two, Bytes, 0, Lanes2},
    {"psubsb", 1, 1, 0xe8, Two, Bytes, 0, Lanes2},
    {"psubsw", 1, 1, 0xe9, Two, Bytes, 0, Lanes2},
    {"pminsw", 1, 1, 0xea, Two, Bytes, 0, Lanes2},
    {"por", 1, 1, 0xeb, Two, Bytes, 0, Lanes2},
    {"paddsb", 1, 1, 0xec, Two, Bytes, 0, Lanes2},
    {"paddsw", 1, 1, 0xed, Two, Bytes, 0, Lanes2},
    {"pmaxsw", 1, 1, 0xee, Two, Bytes, 0, Lanes2},
    {"pxor", 1, 1, 0xef, Two, Bytes, 0, Lanes2},
    {"pmuludq", 1, 1, 0xf4, Two, Bytes, 0, Lanes2},
    {"pmaddwd", 1, 1, 0xf5, Two, Bytes, 0, Lanes2},
    {"psadbw", 1, 1, 0xf6, Two, Bytes, 0, Lanes2},
    {"psubb", 1, 1, 0xf8, Two, Bytes, 0, Lanes2},
    {"psubw", 1, 1, 0xf9, Two, Bytes, 0, Lanes2},
    {"psubd", 1, 1, 0xfa, Two, Bytes, 0, Lanes2},
    {"psubq", 1, 1, 0xfb, Two, Bytes, 0, Lanes2},
    {"paddb", 1, 1, 0xfc, Two, Bytes, 0, Lanes2},
    {"paddw", 1, 1, 0xfd, Two, Bytes, 0, Lanes2},
    {"paddd", 1, 1, 0xfe, Two, Bytes, 0, Lanes2},
    {"pshufb", 1, 2, 0x00, Two, Bytes, 0, Lanes2 | Ssse3},
    {"phaddw", 1, 2, 0x01, Two, Bytes, 0, Lanes2 | Ssse3},
    {"phaddd", 1, 2, 0x02, Two, Bytes, 0, Lanes2 | Ssse3},
    {"phaddsw", 1, 2, 0x03, Two, Bytes, 0, Lanes2 | Ssse3},
    {"pmaddubsw", 1, 2, 0x04, Two, Bytes, 0, Lanes2 | Ssse3},
    {"phsubw", 1, 2, 0x05, Two, Bytes, 0, Lanes2 | Ssse3},
    {"phsubd", 1, 2, 0x06, Two, Bytes, 0, Lanes2 | Ssse3},
    {"phsubsw", 1, 2, 0x07, Two, Bytes, 0, Lanes2 | Ssse3},
    {"psignb", 1, 2, 0x08, Two, Bytes, 0, Lanes2 | Ssse3},
    {"psignw", 1, 2, 0x09, Two, Bytes, 0, Lanes2 | Ssse3},
    {"psignd", 1, 2, 0x0a, Two, Bytes, 0, Lanes2 | Ssse3},
    {"pmulhrsw", 1, 2, 0x0b, Two, Bytes, 0, Lanes2 | Ssse3},
    {"pabsb", 1, 2, 0x1c, One, Bytes, 0, Lanes2 | Ssse3},
    {"pabsw", 1, 2, 0x1d, One, Bytes, 0, Lanes2 | Ssse3},
    {"pabsd", 1, 2, 0x1e, One, Bytes, 0, Lanes2 | Ssse3},
    {"pmuldq", 1, 2, 0x28, Two, Bytes, 0, Lanes2 | Sse41},
    {"pcmpeqq", 1, 2, 0x29, Two, Bytes, 0, Lanes2 | Sse41},
    {"packusdw", 1, 2, 0x2b, Two, Bytes, 0, Lanes2 | Sse41},
    {"pminsb", 1, 2, 0x38, Two, Bytes, 0, Lanes2 | Sse41},
    {"pminsd", 1, 2, 0x39, Two, Bytes, 0, Lanes2 | Sse41},
    {"pminuw", 1, 2, 0x3a, Two, Bytes, 0, Lanes2 | Sse41},
    {"pminud", 1, 2, 0x3b, Two, Bytes, 0, Lanes2 | Sse41},
    {"pmaxsb", 1, 2, 0x3c, Two, Bytes, 0, Lanes2 | Sse41},
    {"pmaxsd", 1, 2, 0x3d, Two, Bytes, 0, Lanes2 | Sse41},
    {"pmaxuw", 1, 2, 0x3e, Two, Bytes, 0, Lanes2 | Sse41},
    {"pmaxud", 1, 2, 0x3f, Two, Bytes, 0, Lanes2 | Sse41},
    {"pmulld", 1, 2, 0x40, Two, Bytes, 0, Lanes2 | Sse41},
    {"pcmpgtq", 1, 2, 0x37, Two, Bytes, 0, Lanes2 | Sse42},
    {"phminposuw", 1, 2, 0x41, One, Bytes, 0, Sse41},
    {"ptest", 1, 2, 0x17, Compare, Bytes, 0, Lanes | Sse41},
    {"mpsadbw", 1, 3, 0x42, Two, Bytes, 8, Lanes2 | Sse41},
    {"pclmulqdq", 1, 3, 0x44, Two, Bytes, 32, Clmul},
    {"aesimc", 1, 2, 0xdb, One, Bytes, 0, Aes},
    {"aesenc", 1, 2, 0xdc, Two, Bytes, 0, Aes},
    {"aesenclast", 1, 2, 0xdd, Two, Bytes, 0, Aes},
    {"aesdec", 1, 2, 0xde, Two, Bytes, 0, Aes},
    {"aesdeclast", 1, 2, 0xdf, Two, Bytes, 0, Aes},
    {"aeskeygenassist", 1, 3, 0xdf, One, Bytes, 256, Aes},
};

static const Instruction Shifts[] = {
    {"psrlw", 1, 1, 0xd1, Two, Counts, 0, Lanes2},
    {"psrld", 1, 1, 0xd2, Two, Counts, 0, Lanes2},
    {"psrlq", 1, 1, 0xd3, Two, Counts, 0, Lanes2},
    {"psraw", 1, 1, 0xe1, Two, Counts, 0, Lanes2},
    {"psrad", 1, 1, 0xe2, Two, Counts, 0, Lanes2},
    {"psllw", 1, 1, 0xf1, Two, Counts, 0, Lanes2},
    {"pslld", 1, 1, 0xf2, Two, Counts, 0, Lanes2},
    {"psllq", 1, 1, 0xf3, Two, Counts, 0, Lanes2},
    {"psrlw imm", 1, 1, 0x71, Shift, Bytes, 256, NoMemory | Lanes2, 2},
    {"psraw imm", 1, 1, 0x71, Shift, Bytes, 256, NoMemory | Lanes2, 4},
    {"psllw imm", 1, 1, 0x71, Shift, Bytes, 256, NoMemory | Lanes2, 6},
    {"psrld imm", 1, 1, 0x72, Shift, Bytes, 256, NoMemory | Lanes2, 2},
    {"psrad imm", 1, 1, 0x72, Shift, Bytes, 256, NoMemory | Lanes2, 4},
    {"pslld imm", 1, 1, 0x72, Shift, Bytes, 256, NoMemory | Lanes2, 6},
    {"psrlq imm", 1, 1, 0x73, Shift, Bytes, 256, NoMemory | Lanes2, 2},
    {"psrldq imm", 1, 1, 0x73, Shift, Bytes, 256, NoMemory | Lanes2, 3},
    {"psllq imm", 1, 1, 0x73, Shift, Bytes, 256, NoMemory | Lanes2, 6},
    {"pslldq imm", 1, 1, 0x73, Shift, Bytes, 256, NoMemory | Lanes2, 7},
    {"vpsrlv", 1, 2, 0x45, Two, Counts, 0, NoLegacy | Avx2 | Lanes2 | Wide},
    {"vpsravd", 1, 2, 0x46, Two, Counts, 0, NoLegacy | Avx2 | Lanes2},
    {"vpsllv", 1, 2, 0x47, Two, Counts, 0, NoLegacy | Avx2 | Lanes2 | Wide},
};

static const Instruction Shuffles[] = {
    {"unpcklps", 0, 1, 0x14, Two, Bytes, 0, Lanes},
    {"unpcklpd", 1, 1, 0x14, Two, Bytes, 0, Lanes},
    {"unpckhps", 0, 1, 0x15, Two, Bytes, 0, Lanes},
    {"unpckhpd", 1, 1, 0x15, Two, Bytes, 0, Lanes},
    {"andps", 0, 1, 0x54, Two, Bytes, 0, Lanes},
    {"andpd", 1, 1, 0x54, Two, Bytes, 0, Lanes},
    {"andnps", 0, 1, 0x55, Two, Bytes, 0, Lanes},
    {"andnpd", 1, 1, 0x55, Two, Bytes, 0, Lanes},
    {"orps", 0, 1, 0x56, Two, Bytes, 0, Lanes},
    {"orpd", 1, 1, 0x56, Two, Bytes, 0, Lanes},
    {"xorps", 0, 1, 0x57, Two, Bytes, 0, Lanes},
    {"xorpd", 1, 1, 0x57, Two, Bytes, 0, Lanes},
    {"shufps", 0, 1, 0xc6, Two, Bytes, 256, Lanes},
    {"shufpd", 1, 1, 0xc6, Two, Bytes, 16, Lanes},
    {"pshufd", 1, 1, 0x70, One, Bytes, 256, Lanes2},
    {"pshufhw", 2, 1, 0x70, One, Bytes, 256, Lanes2},
    {"pshuflw", 3, 1, 0x70, One, Bytes, 256, Lanes2},
    {"pmovsxbw", 1, 2, 0x20, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovsxbd", 1, 2, 0x21, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovsxbq", 1, 2, 0x22, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovsxwd", 1, 2, 0x23, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovsxwq", 1, 2, 0x24, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovsxdq", 1, 2, 0x25, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovzxbw", 1, 2, 0x30, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovzxbd", 1, 2, 0x31, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovzxbq", 1, 2, 0x32, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovzxwd", 1, 2, 0x33, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovzxwq", 1, 2, 0x34, One, Bytes, 0, Lanes2 | Sse41},
    {"pmovzxdq", 1, 2, 0x35, One, Bytes, 0, Lanes2 | Sse41},
    {"pblendvb", 1, 2, 0x10, Two, Bytes, 0, NoVex | Sse41},
    {"blendvps", 1, 2, 0x14, Two, Bytes, 0, NoVex | Sse41},
    {"blendvpd", 1, 2, 0x15, Two, Bytes, 0, NoVex | Sse41},
    {"blendps", 1, 3, 0x0c, Two, Bytes, 256, Lanes | Sse41},
    {"blendpd", 1, 3, 0x0d, Two, Bytes, 16, Lanes | Sse41},
    {"pblendw", 1, 3, 0x0e, Two, Bytes, 256, Lanes2 | Sse41},
    {"palignr", 1, 3, 0x0f, Two, Bytes, 256, Lanes2 | Ssse3},
    {"insertps", 1, 3, 0x21, Two, Bytes, 256, Sse41},
    {"vpermilps", 1, 2, 0x0c, Two, Bytes, 0, NoLegacy | Avx | Lanes},
    {"vpermilpd", 1, 2, 0x0d, Two, Bytes, 0, NoLegacy | Avx | Lanes},
    {"vpermilps imm", 1, 3, 0x04, One, Bytes, 256, NoLegacy | Avx | Lanes},
    {"vpermilpd imm", 1, 3, 0x05, One, Bytes, 256, NoLegacy | Avx | Lanes},
    {"vpblendd", 1, 3, 0x02, Two, Bytes, 256, NoLegacy | Avx2 | Lanes2},
    {"vblendvps", 1, 3, 0x4a, Two, Bytes, -1, NoLegacy | Avx | Lanes},
    {"vblendvpd", 1, 3, 0x4b, Two, Bytes, -1, NoLegacy | Avx | Lanes},
    {"vpblendvb", 1, 3, 0x4c, Two, Bytes, -1, NoLegacy | Avx | Lanes2},
    {"vbroadcastss", 1, 2, 0x18, One, Bytes, 0, NoLegacy | Avx2 | Lanes2},
    {"vpbroadcastd", 1, 2, 0x58, One, Bytes, 0, NoLegacy | Avx2 | Lanes2},
    {"vpbroadcastq", 1, 2, 0x59, One, Bytes, 0, NoLegacy | Avx2 | Lanes2},
    {"vpbroadcastb", 1, 2, 0x78, One, Bytes, 0, NoLegacy | Avx2 | Lanes2},
    {"vpbroadcastw", 1, 2, 0x79, One, Bytes, 0, NoLegacy | Avx2 | Lanes2},
};

static const Instruction Moves[] = {
    {"movups", 0, 1, 0x10, One, Bytes, 0, Lanes},
    {"movups back", 0, 1, 0x11, Back, Bytes, 0, NoMemory | Lanes},
    {"movups store", 0, 1, 0x11, Store, Bytes, 0, NoRegister | Lanes},
    {"movupd", 1, 1, 0x10, One, Bytes, 0, Lanes},
    {"movupd back", 1, 1, 0x11, Back, Bytes, 0, NoMemory | Lanes},
    {"movupd store", 1, 1, 0x11, Store, Bytes, 0, NoRegister | Lanes},
    {"movaps", 0, 1, 0x28, One, Bytes, 0, Lanes},
    {"movaps back", 0, 1, 0x29, Back, Bytes, 0, NoMemory | Lanes},
    {"movaps store", 0, 1, 0x29, Store, Bytes, 0, NoRegister | Lanes},
    {"movapd", 1, 1, 0x28, One, Bytes, 0, Lanes},
    {"movapd back", 1, 1, 0x29, Back, Bytes, 0, NoMemory | Lanes},
    {"movapd store", 1, 1, 0x29, Store, Bytes, 0, NoRegister | Lanes},
    {"movdqa", 1, 1, 0x6f, One, Bytes, 0, Lanes},
    {"movdqa back", 1, 1, 0x7f, Back, Bytes, 0, NoMemory | Lanes},
    {"movdqa store", 1, 1, 0x7f, Store, Bytes, 0, NoRegister | Lanes},
    {"movdqu", 2, 1, 0x6f, One, Bytes, 0, Lanes},
    {"movdqu back", 2, 1, 0x7f, Back, Bytes, 0, NoMemory | Lanes},
    {"movdqu store", 2, 1, 0x7f, Store, Bytes, 0, NoRegister | Lanes},
    {"movntps", 0, 1, 0x2b, Store, Bytes, 0, NoRegister | Lanes},
    {"movntpd", 1, 1, 0x2b, Store, Bytes, 0, NoRegister | Lanes},
    {"movntdq", 1, 1, 0xe7, Store, Bytes, 0, NoRegister | Lanes},
    {"lddqu", 3, 1, 0xf0, One, Bytes, 0, NoRegister | Sse3 | Lanes},
    {"movntdqa", 1, 2, 0x2a, One, Bytes, 0, NoRegister | Sse41 | Lanes2},
    {"movss", 2, 1, 0x10, Two, Bytes, 0, NoMemory},
    {"movss load", 2, 1, 0x10, One, Bytes, 0, NoRegister},
    {"movss back", 2, 1, 0x11, BackTwo, Bytes, 0, NoMemory},
    {"movss store", 2, 1, 0x11, Store, Bytes, 0, NoRegister},
    {"movsd", 3, 1, 0x10, Two, Bytes, 0, NoMemory},
    {"movsd load", 3, 1, 0x10, One, Bytes, 0, NoRegister},
    {"movsd back", 3, 1, 0x11, BackTwo, Bytes, 0, NoMemory},
    {"movsd store", 3, 1, 0x11, Store, Bytes, 0, NoRegister},
    {"movhlps", 0, 1, 0x12, Two, Bytes, 0, NoMemory},
    {"movlhps", 0, 1, 0x16, Two, Bytes, 0, NoMemory},
    {"movlps", 0, 1, 0x12, Two, Bytes, 0, NoRegister},
    {"movlps store", 0, 1, 0x13, Store, Bytes, 0, NoRegister},
    {"movlpd", 1, 1, 0x12, Two, Bytes, 0, NoRegister},
    {"movlpd store", 1, 1, 0x13, Store, Bytes, 0, NoRegister},
    {"movhps", 0, 1, 0x16, Two, Bytes, 0, NoRegister},
    {"movhps store", 0, 1, 0x17, Store, Bytes, 0, NoRegister},
    {"movhpd", 1, 1, 0x16, Two, Bytes, 0, NoRegister},
    {"movhpd store", 1, 1, 0x17, Store, Bytes, 0, NoRegister},
    {"movsldup", 2, 1, 0x12, One, Bytes, 0, Sse3 | Lanes},
    {"movshdup", 2, 1, 0x16, One, Bytes, 0, Sse3 | Lanes},
    {"movddup", 3, 1, 0x12, One, Bytes, 0, Sse3 | Lanes},
    {"movq", 2, 1, 0x7e, One, Bytes, 0},
    {"movq back", 1, 1, 0xd6, Back, Bytes, 0, NoMemory},
    {"movq store", 1, 1, 0xd6, Store, Bytes, 0, NoRegister},
    {"movd", 1, 1, 0x6e, MoveInt, Bytes, 0, Wide},
    {"movd back", 1, 1, 0x7e, IntBack, Bytes, 0, Wide},
    {"pinsrw", 1, 1, 0xc4, FromInt, Bytes, 8},
    {"pinsrb", 1, 3, 0x20, FromInt, Bytes, 16, Sse41},
    {"pinsrd", 1, 3, 0x22, FromInt, Bytes, 4, Sse41 | Wide},
    {"pextrw", 1, 1, 0xc5, ToInt, Bytes, 8, NoMemory},
    {"pextrb", 1, 3, 0x14, IntBack, Bytes, 16, Sse41},
    {"pextrw to memory", 1, 3, 0x15, IntBack, Bytes, 8, Sse41},
    {"pextrd", 1, 3, 0x16, IntBack, Bytes, 4, Sse41 | Wide},
    {"extractps", 1, 3, 0x17, IntBack, Bytes, 4, Sse41},
    {"movmskps", 0, 1, 0x50, ToInt, Bytes, 0, NoMemory | Lanes},
    {"movmskpd", 1, 1, 0x50, ToInt, Bytes, 0, NoMemory | Lanes},
    {"pmovmskb", 1, 1, 0xd7, ToInt, Bytes, 0, NoMemory | Lanes2},
};

/* The destination is a source as well. */
static const Instruction Fused[] = {
    {"vfmaddsub132ps", 1, 2, 0x96, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmaddsub132pd", 1, 2, 0x96, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmsubadd132ps", 1, 2, 0x97, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmsubadd132pd", 1, 2, 0x97, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmadd132ps", 1, 2, 0x98, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmadd132pd", 1, 2, 0x98, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmadd132ss", 1, 2, 0x99, Two, Single, 0, NoLegacy | Fma},
    {"vfmadd132sd", 1, 2, 0x99, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfmsub132ps", 1, 2, 0x9a, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmsub132pd", 1, 2, 0x9a, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmsub132ss", 1, 2, 0x9b, Two, Single, 0, NoLegacy | Fma},
    {"vfmsub132sd", 1, 2, 0x9b, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfnmadd132ps", 1, 2, 0x9c, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfnmadd132pd", 1, 2, 0x9c, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfnmadd132ss", 1, 2, 0x9d, Two, Single, 0, NoLegacy | Fma},
    {"vfnmadd132sd", 1, 2, 0x9d, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfnmsub132ps", 1, 2, 0x9e, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfnmsub132pd", 1, 2, 0x9e, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfnmsub132ss", 1, 2, 0x9f, Two, Single, 0, NoLegacy | Fma},
    {"vfnmsub132sd", 1, 2, 0x9f, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfmaddsub213ps", 1, 2, 0xa6, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmaddsub213pd", 1, 2, 0xa6, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmsubadd213ps", 1, 2, 0xa7, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmsubadd213pd", 1, 2, 0xa7, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmadd213ps", 1, 2, 0xa8, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmadd213pd", 1, 2, 0xa8, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmadd213ss", 1, 2, 0xa9, Two, Single, 0, NoLegacy | Fma},
    {"vfmadd213sd", 1, 2, 0xa9, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfmsub213ps", 1, 2, 0xaa, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmsub213pd", 1, 2, 0xaa, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmsub213ss", 1, 2, 0xab, Two, Single, 0, NoLegacy | Fma},
    {"vfmsub213sd", 1, 2, 0xab, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfnmadd213ps", 1, 2, 0xac, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfnmadd213pd", 1, 2, 0xac, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfnmadd213ss", 1, 2, 0xad, Two, Single, 0, NoLegacy | Fma},
    {"vfnmadd213sd", 1, 2, 0xad, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfnmsub213ps", 1, 2, 0xae, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfnmsub213pd", 1, 2, 0xae, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfnmsub213ss", 1, 2, 0xaf, Two, Single, 0, NoLegacy | Fma},
    {"vfnmsub213sd", 1, 2, 0xaf, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfmaddsub231ps", 1, 2, 0xb6, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmaddsub231pd", 1, 2, 0xb6, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmsubadd231ps", 1, 2, 0xb7, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmsubadd231pd", 1, 2, 0xb7, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmadd231ps", 1, 2, 0xb8, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmadd231pd", 1, 2, 0xb8, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmadd231ss", 1, 2, 0xb9, Two, Single, 0, NoLegacy | Fma},
    {"vfmadd231sd", 1, 2, 0xb9, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfmsub231ps", 1, 2, 0xba, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfmsub231pd", 1, 2, 0xba, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfmsub231ss", 1, 2, 0xbb, Two, Single, 0, NoLegacy | Fma},
    {"vfmsub231sd", 1, 2, 0xbb, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfnmadd231ps", 1, 2, 0xbc, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfnmadd231pd", 1, 2, 0xbc, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfnmadd231ss", 1, 2, 0xbd, Two, Single, 0, NoLegacy | Fma},
    {"vfnmadd231sd", 1, 2, 0xbd, Two, Double, 0, NoLegacy | Fma | OnlyWide},
    {"vfnmsub231ps", 1, 2, 0xbe, Two, Single, 0, NoLegacy | Fma | Lanes},
    {"vfnmsub231pd", 1, 2, 0xbe, Two, Double, 0,
     NoLegacy | Fma | Lanes | OnlyWide},
    {"vfnmsub231ss", 1, 2, 0xbf, Two, Single, 0, NoLegacy | Fma},
    {"vfnmsub231sd", 1, 2, 0xbf, Two, Double, 0, NoLegacy | Fma | OnlyWide},
};

static const Instruction Lanes256[] = {
    {"vpermq", 1, 3, 0x00, One, Bytes, 256,
     NoLegacy | OnlyLong | OnlyWide | Lanes2 | Avx2},
    {"vpermpd", 1, 3, 0x01, One, Bytes, 256,
     NoLegacy | OnlyLong | OnlyWide | Lanes2 | Avx2},
    {"vperm2f128", 1, 3, 0x06, Two, Bytes, 256,
     NoLegacy | OnlyLong | Lanes | Avx},
    {"vperm2i128", 1, 3, 0x46, Two, Bytes, 256,
     NoLegacy | OnlyLong | Lanes2 | Avx2},
    {"vinsertf128", 1, 3, 0x18, Two, Bytes, 2,
     NoLegacy | OnlyLong | Lanes | Avx},
    {"vinserti128", 1, 3, 0x38, Two, Bytes, 2,
     NoLegacy | OnlyLong | Lanes2 | Avx2},
    {"vextractf128", 1, 3, 0x19, Back, Bytes, 2,
     NoLegacy | OnlyLong | NoMemory | Lanes | Avx},
    {"vextractf128 store", 1, 3, 0x19, Store, Bytes, 2,
     NoLegacy | OnlyLong | NoRegister | Lanes | Avx},
    {"vextracti128", 1, 3, 0x39, Back, Bytes, 2,
     NoLegacy | OnlyLong | NoMemory | Lanes2 | Avx2},
    {"vextracti128 store", 1, 3, 0x39, Store, Bytes, 2,
     NoLegacy | OnlyLong | NoRegister | Lanes2 | Avx2},
    {"vpermps", 1, 2, 0x16, Two, Bytes, 0, NoLegacy | OnlyLong | Lanes2 | Avx2},
    {"vpermd", 1, 2, 0x36, Two, Bytes, 0, NoLegacy | OnlyLong | Lanes2 | Avx2},
    {"vbroadcastsd", 1, 2, 0x19, One, Bytes, 0,
     NoLegacy | OnlyLong | Lanes2 | Avx2},
    {"vbroadcastf128", 1, 2, 0x1a, One, Bytes, 0,
     NoLegacy | OnlyLong | NoRegister | Lanes | Avx},
    {"vbroadcasti128", 1, 2, 0x5a, One, Bytes, 0,
     NoLegacy | OnlyLong | NoRegister | Lanes2 | Avx2},
    {"vtestps", 1, 2, 0x0e, Compare, Bytes, 0, NoLegacy | Lanes | Avx},
    {"vtestpd", 1, 2, 0x0f, Compare, Bytes, 0, NoLegacy | Lanes | Avx},
    {"vaesenc of 256 bits", 1, 2, 0xdc, Two, Bytes, 0,
     NoLegacy | OnlyLong | Lanes | Vaes},
    {"vaesenclast of 256 bits", 1, 2, 0xdd, Two, Bytes, 0,
     NoLegacy | OnlyLong | Lanes | Vaes},
    {"vaesdec of 256 bits", 1, 2, 0xde, Two, Bytes, 0,
     NoLegacy | OnlyLong | Lanes | Vaes},
    {"vaesdeclast of 256 bits", 1, 2, 0xdf, Two, Bytes, 0,
     NoLegacy | OnlyLong | Lanes | Vaes},
    {"vpclmulqdq of 256 bits", 1, 3, 0x44, Two, Bytes, 32,
     NoLegacy | OnlyLong | Lanes | Vclmul},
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

/* How an instruction is encoded, beside its form. */
typedef struct {
    bool Wide; /* W is set */
    bool Long; /* the form of 256 bits */
    uint8_t Immediate;
} Encoding;

static void emit_insn(Loop *L, const Instruction *I, Form F, Encoding E)
{
    static const uint8_t Prefixes[] = {0, 0x66, 0xf3, 0xf2};
    /* the numbers of the result, of VEX's source and of the last operand */
    const int Result = F == Vex || F == VexMemory ? 3 : F == VexSecond ? 2 : 1;
    int First = 0, Last = F == Same ? 1 : 2;
    int Reg = Result, Offset = 0x40; /* in the row */

    switch (I->Operands) {
    case Two:
        First = 1;
        break;
    case BackTwo:
        First = 1;
        /* fall through */
    case Back:
        Reg = Last;
        Last = Result;
        break;
    case Shift:
        Reg = I->Group;
        First = Result;
        break;
    case FromInt:
        First = 1;
        /* fall through */
    case MoveInt:
        Last = 0;
        Offset = 0x10;
        break;
    case ToInt:
        Reg = 0;
        break;
    case IntBack:
        Reg = Last;
        Last = 0;
        Offset = 0x20;
        break;
    case Compare:
        Reg = 1;
        break;
    case Store:
        Reg = 2;
        Offset = 0x20;
        break;
    default:
        break;
    }
    if (F >= Vex) {
        const uint8_t Rest = (~First & 15) << 3 | E.Long << 2 | I->Prefix;

        if (I->Map == 1 && !E.Wide) {
            EMIT(L, 0xc5, 0x80 | Rest);
        } else {
            EMIT(L, 0xc4, 0xe0 | I->Map, E.Wide << 7 | Rest);
        }
    } else {
        if (I->Prefix) {
            EMIT(L, Prefixes[I->Prefix]);
        }
        if (E.Wide) {
            EMIT(L, 0x48);
        }
        EMIT(L, 0x0f);
        if (I->Map > 1) {
            EMIT(L, I->Map == 2 ? 0x38 : 0x3a);
        }
    }
    EMIT(L, I->Opcode);
    if (F == Memory || F == VexMemory) {
        EMIT(L, 0x40 | Reg << 3 | 7, Offset);
    } else {
        EMIT(L, 0xc0 | Reg << 3 | Last);
    }
    if (I->Immediates) {
        EMIT(L, E.Immediate);
    }
}

/* The loop over ECX rows at RDI, or at EDI in 32-bit code. With LOAD each has
 * an MXCSR of its own. */
static void write_loop(Loop *L, const Instruction *I, Form F, Encoding E,
                       bool Load, bool Ymm, int Bits)
{
    const uint8_t Rex[] = {0x48};
    const size_t Rexes = Bits == 64;
    int Offset;

    L->Size = 0;
    EMIT(L, 0x31, 0xc0); /* xor eax, eax, for the flags */
    if (Load) {
        EMIT(L, 0x0f, 0xae, 0x17); /* ldmxcsr [rdi] */
    }
    for (int Which = 0; Which < 4; Which++) {
        /* vmovups ymm0..3, or movups xmm0..3, [rdi + ...] */
        if (Ymm) {
            EMIT(L, 0xc5, 0xfc);
        } else {
            EMIT(L, 0x0f);
        }
        /* The first is the mask of the legacy blends. */
        EMIT(L, 0x10, 0x47 | Which << 3, Which ? 0x20 * Which : 0x60);
    }
    emit(L, Rex, Rexes);
    EMIT(L, 0x8b, 0x47, 0x10); /* mov rax, [rdi + 0x10] */
    emit_insn(L, I, F, E);
    for (int Which = 0; Which < 3; Which++) {
        if (Ymm) {
            EMIT(L, 0xc5, 0xfc);
        } else {
            EMIT(L, 0x0f);
        }
        EMIT(L, 0x11, 0x87 | (Which + 1) << 3, 0x80 + 0x20 * Which, 0, 0, 0);
    }
    emit(L, Rex, Rexes);
    EMIT(L, 0x89, 0x47, 0x18); /* mov [rdi + 0x18], rax */
    EMIT(L, 0x9c, 0x58);       /* pushfq; pop rax */
    emit(L, Rex, Rexes);
    EMIT(L, 0x89, 0x47, 0x08);       /* mov [rdi + 8], rax */
    EMIT(L, 0x0f, 0xae, 0x5f, 0x04); /* stmxcsr [rdi + 4] */
    emit(L, Rex, Rexes);
    EMIT(L, 0x81, 0xc7, 0, 1, 0, 0); /* add rdi, 0x100 */
    EMIT(L, 0x83, 0xe9, 1);          /* sub ecx, 1 */
    Offset = -(int)L->Size - 6;
    EMIT(L, 0x0f, 0x85); /* jnz */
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

static void run_on_host(const Loop *L, Row *Values, int Turns, uint32_t Mxcsr,
                        bool Ymm)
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
    if (Ymm) {
        EMIT(&Whole, 0xc5, 0xf8, 0x77); /* vzeroupper */
    }
#ifdef _WIN32
    EMIT(&Whole, 0x5f);
#endif
    EMIT(&Whole, 0xc3);
    memcpy(HostCode, Whole.Bytes, Whole.Size);
    memcpy(&Run, &HostCode, sizeof(Run));
    _mm_setcsr(Mxcsr);
    Run(Values, Turns);
    _mm_setcsr(Old);
}

static uc_engine *open_engine(int Bits)
{
    uc_engine *UC;

    OK(uc_open(UC_ARCH_X86, Bits == 64 ? UC_MODE_64 : UC_MODE_32, &UC));
    OK(uc_ctl_set_cpu_model(UC, UC_CPU_X86_RAPTORLAKE));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Rows, RowsSize, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(UC, Stack, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    return UC;
}

static void run_in_engine(uc_engine *UC, const Loop *L, Row *Values,
                          uint64_t Turns, uint32_t Mxcsr, int Bits)
{
    static const int Registers[2][3] = {
        {UC_X86_REG_EDI, UC_X86_REG_ECX, UC_X86_REG_ESP},
        {UC_X86_REG_RDI, UC_X86_REG_RCX, UC_X86_REG_RSP}};
    const int *Register_ = Registers[Bits == 64];
    uint64_t First = Rows, Top = Stack + 0x800;
    uint64_t End = Code + L->Size;

    OK(uc_mem_write(UC, Code, L->Bytes, L->Size));
    OK(uc_mem_write(UC, Rows, Values, sizeof(Row) * Turns));
    OK(uc_reg_write(UC, Register_[0], &First));
    OK(uc_reg_write(UC, Register_[1], &Turns));
    OK(uc_reg_write(UC, Register_[2], &Top));
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(uc_emu_start(UC, Code, End, 0, 0));
    OK(uc_mem_read(UC, Rows, Values, sizeof(Row) * Turns));
}

typedef enum {
    Gather, /* the flags of all rows gather in MXCSR */
    Hooked, /* and a hook is told of the memory accesses */
    Fresh,  /* each row begins with other flags */
    Modes   /* and with other modes */
} Kind;

static void on_access(uc_engine *UC, uc_mem_type Type, uint64_t Address,
                      int Size, int64_t Value, void *Accesses)
{
    ++*(uint64_t *)Accesses;
}

static bool is_nan32(uint32_t Value)
{
    return (Value & 0x7fffffff) > 0x7f800000;
}

static bool is_nan64(uint64_t Value)
{
    return (Value & INT64_MAX) > 0x7ff0000000000000;
}

/* Processors differ in which of several NaNs a dot product gives. */
static void forget_nans(Row *H, Row *G, Element E)
{
    for (int I = 0; I < 12; I++) {
        uint64_t *A = &H->R[I / 4][I % 4], *B = &G->R[I / 4][I % 4];

        if (E == Double) {
            if (is_nan64(*A) && is_nan64(*B)) {
                *B = *A;
            }
            continue;
        }
        for (int Shift = 0; Shift < 64; Shift += 32) {
            if (is_nan32((uint32_t)(*A >> Shift)) &&
                is_nan32((uint32_t)(*B >> Shift))) {
                const uint64_t Mask = (uint64_t)UINT32_MAX << Shift;

                *B = (*B & ~Mask) | (*A & Mask);
            }
        }
    }
}

static void show_vector(const char *What, const uint64_t Vector[4])
{
    TEST_MSG("%-9s %016llx %016llx %016llx %016llx", What,
             (unsigned long long)Vector[3], (unsigned long long)Vector[2],
             (unsigned long long)Vector[1], (unsigned long long)Vector[0]);
}

static bool compare_loop(uc_engine *UC, const Instruction *I, Form F,
                         Encoding E, Kind K, int Turns, bool Ymm, int Bits)
{
    static Row Space[2 * Count + 1];
    const uint64_t Arithmetic_ = 0x8d5;
    /* The legacy forms want aligned operands. */
    Row *Host = (Row *)(((uintptr_t)Space + 31) & ~(uintptr_t)31);
    Row *Engine = Host + Count;
    Loop L;

    for (int N = 0; N < Turns; N++) {
        Row *R = &Host[N];

        memset(R, 0, sizeof(*R));
        random_vector(R->A, NULL, I->Source);
        random_vector(R->B, R->A, I->Source);
        random_vector(R->C, R->B, I->Source == Counts ? Bytes : I->Source);
        R->IntegerIn = random_integer();
        R->MxcsrIn = 0x1f80 | (next_random() & 0x3f);
        if (K == Modes) {
            R->MxcsrIn |= next_random() & 0xe040;
        }
    }
    memcpy(Engine, Host, sizeof(Row) * Turns);
    write_loop(&L, I, F, E, K >= Fresh, Ymm, 64);
    run_on_host(&L, Host, Turns, 0x1f80, Ymm);
    write_loop(&L, I, F, E, K >= Fresh, Ymm, Bits);
    run_in_engine(UC, &L, Engine, Turns, 0x1f80, Bits);
    for (int N = 0; N < Turns; N++) {
        Row *H = &Host[N], *G = &Engine[N];

        H->Flags &= Arithmetic_;
        G->Flags &= Arithmetic_;
        if (Bits == 32) {
            H->IntegerOut = (uint32_t)H->IntegerOut;
        }
        if (I->Needs & AnyNan) {
            forget_nans(H, G, I->Source);
        }
        if (!TEST_CHECK(memcmp(H, G, sizeof(*H)) == 0)) {
            TEST_MSG("%s, form %d, %d bits of an integer, %d of a vector, "
                     "immediate 0x%x, row %d, %d-bit code",
                     I->Name, F, E.Wide ? 64 : 32, E.Long ? 256 : 128,
                     E.Immediate, N, Bits);
            TEST_MSG("MXCSR 0x%x, then 0x%x on the host, 0x%x here", H->MxcsrIn,
                     H->MxcsrOut, G->MxcsrOut);
            TEST_MSG("flags 0x%x on the host, 0x%x here", (unsigned)H->Flags,
                     (unsigned)G->Flags);
            TEST_MSG("integer 0x%llx, then 0x%llx on the host, 0x%llx here",
                     (unsigned long long)H->IntegerIn,
                     (unsigned long long)H->IntegerOut,
                     (unsigned long long)G->IntegerOut);
            show_vector("1", H->A);
            show_vector("1 here", G->A);
            show_vector("2", H->B);
            show_vector("3", H->C);
            for (int Which = 0; Which < 3; Which++) {
                show_vector("on host", H->R[Which]);
                show_vector("here", G->R[Which]);
            }
            return false;
        }
    }
    return true;
}

static bool has_form(const Instruction *I, Form F, int Features)
{
    const bool Pair = I->Operands <= Shift;

    if (I->Needs & Processor & ~Features) {
        return false;
    }
    if (F >= Vex ? !(Features & Avx) || (I->Needs & NoVex)
                 : I->Needs & NoLegacy) {
        return false;
    }
    if (F == Memory || F == VexMemory) {
        return !(I->Needs & NoMemory);
    }
    /* The others are about registers that are the same. */
    return !(I->Needs & NoRegister) && (F == Register || F == Vex || Pair);
}

static void compare_encodings(uc_engine *UC, const Instruction *I, Form F,
                              Encoding E, Kind K, bool Ymm, int Bits)
{
    int Immediates = I->Immediates, Turns = Count;

    if (I->Opcode == 0xc2 && F >= Vex) {
        Immediates = 32;
    }
    if (Immediates > 8) {
        Turns /= 4;
    }
    if (Immediates < 0) { /* the number of a register: the third */
        E.Immediate = 3 << 4;
        compare_loop(UC, I, F, E, K, Turns, Ymm, Bits);
        return;
    }
    for (int N = 0; N < (Immediates > 32 ? 32 : Immediates + !Immediates);
         N++) {
        E.Immediate = (uint8_t)N;
        if (Immediates > 32 && N >= 20) {
            E.Immediate = (uint8_t)next_random();
        }
        if (!compare_loop(UC, I, F, E, K, Turns, Ymm, Bits)) {
            return;
        }
    }
}

static void compare_with_host(const Instruction *Table, size_t Size, Kind K,
                              int Bits)
{
    const int Features = host_features();
    const bool Ymm = Features & Avx;
    uc_engine *UC = open_engine(Bits);
    uint64_t Accesses = 0;
    uc_hook Hook;

    TEST_CHECK(sizeof(Row) == 0x100);
    if (K == Hooked) {
        OK(uc_hook_add(UC, &Hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       (void *)on_access, &Accesses, 1, 0));
    }
    Seed = 0x9e3779b97f4a7c15;
    open_host();
    for (size_t N = 0; N < Size && HostCode; N++) {
        const Instruction *I = &Table[N];
        const bool Long = (I->Needs & Lanes && Features & Avx) ||
                          (I->Needs & Lanes2 && Features & Avx2);
        const bool Wider = I->Needs & Wide && Bits == 64;

        for (int F = 0; F < Forms; F++) {
            if (!has_form(I, (Form)F, Features)) {
                continue;
            }
            for (int J = I->Needs & OnlyLong && Long; J <= (F >= Vex && Long);
                 J++) {
                for (int W = 0; W <= Wider; W++) {
                    const Encoding E = {W || I->Needs & OnlyWide, J != 0, 0};

                    compare_encodings(UC, I, (Form)F, E, K, Ymm, Bits);
                }
            }
        }
    }
    OK(uc_close(UC));
}

#define COMPARISON_TEST(Name, Table, K, Bits)                                  \
    static void test_x86_sse_host_##Name(void)                                 \
    {                                                                          \
        compare_with_host(Table, LENGTH(Table), K, Bits);                      \
    }

COMPARISON_TEST(arithmetic, Arithmetic, Gather, 64)
COMPARISON_TEST(arithmetic_flags, Arithmetic, Fresh, 64)
COMPARISON_TEST(arithmetic_modes, Arithmetic, Modes, 64)
COMPARISON_TEST(arithmetic_32, Arithmetic, Gather, 32)
COMPARISON_TEST(conversions, Conversions, Gather, 64)
COMPARISON_TEST(conversions_flags, Conversions, Fresh, 64)
COMPARISON_TEST(conversions_modes, Conversions, Modes, 64)
COMPARISON_TEST(conversions_32, Conversions, Gather, 32)
COMPARISON_TEST(comparisons, Comparisons, Gather, 64)
COMPARISON_TEST(comparisons_flags, Comparisons, Fresh, 64)
COMPARISON_TEST(comparisons_modes, Comparisons, Modes, 64)
COMPARISON_TEST(comparisons_32, Comparisons, Gather, 32)
COMPARISON_TEST(rounding, Rounding, Gather, 64)
COMPARISON_TEST(rounding_flags, Rounding, Fresh, 64)
COMPARISON_TEST(rounding_modes, Rounding, Modes, 64)
COMPARISON_TEST(rounding_32, Rounding, Gather, 32)
COMPARISON_TEST(integers, Integers, Gather, 64)
COMPARISON_TEST(integers_modes, Integers, Modes, 64)
COMPARISON_TEST(integers_32, Integers, Gather, 32)
COMPARISON_TEST(shifts, Shifts, Gather, 64)
COMPARISON_TEST(shifts_modes, Shifts, Modes, 64)
COMPARISON_TEST(shifts_32, Shifts, Gather, 32)
COMPARISON_TEST(shuffles, Shuffles, Gather, 64)
COMPARISON_TEST(shuffles_modes, Shuffles, Modes, 64)
COMPARISON_TEST(shuffles_32, Shuffles, Gather, 32)
COMPARISON_TEST(moves, Moves, Gather, 64)
COMPARISON_TEST(moves_modes, Moves, Modes, 64)
COMPARISON_TEST(moves_32, Moves, Gather, 32)
COMPARISON_TEST(moves_hooked, Moves, Hooked, 64)
COMPARISON_TEST(fused, Fused, Gather, 64)
COMPARISON_TEST(fused_flags, Fused, Fresh, 64)
COMPARISON_TEST(fused_modes, Fused, Modes, 64)
COMPARISON_TEST(fused_32, Fused, Gather, 32)
COMPARISON_TEST(lanes, Lanes256, Gather, 64)
COMPARISON_TEST(lanes_modes, Lanes256, Modes, 64)
COMPARISON_TEST(lanes_32, Lanes256, Gather, 32)
COMPARISON_TEST(lanes_hooked, Lanes256, Hooked, 64)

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
    uc_engine *UC = open_engine(64);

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
            uc_engine *UC = open_engine(64);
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
    {"test_x86_sse_host_arithmetic_32", test_x86_sse_host_arithmetic_32},
    {"test_x86_sse_host_conversions", test_x86_sse_host_conversions},
    {"test_x86_sse_host_conversions_flags",
     test_x86_sse_host_conversions_flags},
    {"test_x86_sse_host_conversions_modes",
     test_x86_sse_host_conversions_modes},
    {"test_x86_sse_host_conversions_32", test_x86_sse_host_conversions_32},
    {"test_x86_sse_host_comparisons", test_x86_sse_host_comparisons},
    {"test_x86_sse_host_comparisons_flags",
     test_x86_sse_host_comparisons_flags},
    {"test_x86_sse_host_comparisons_modes",
     test_x86_sse_host_comparisons_modes},
    {"test_x86_sse_host_comparisons_32", test_x86_sse_host_comparisons_32},
    {"test_x86_sse_host_rounding", test_x86_sse_host_rounding},
    {"test_x86_sse_host_rounding_flags", test_x86_sse_host_rounding_flags},
    {"test_x86_sse_host_rounding_modes", test_x86_sse_host_rounding_modes},
    {"test_x86_sse_host_rounding_32", test_x86_sse_host_rounding_32},
    {"test_x86_sse_host_integers", test_x86_sse_host_integers},
    {"test_x86_sse_host_integers_modes", test_x86_sse_host_integers_modes},
    {"test_x86_sse_host_integers_32", test_x86_sse_host_integers_32},
    {"test_x86_sse_host_shifts", test_x86_sse_host_shifts},
    {"test_x86_sse_host_shifts_modes", test_x86_sse_host_shifts_modes},
    {"test_x86_sse_host_shifts_32", test_x86_sse_host_shifts_32},
    {"test_x86_sse_host_shuffles", test_x86_sse_host_shuffles},
    {"test_x86_sse_host_shuffles_modes", test_x86_sse_host_shuffles_modes},
    {"test_x86_sse_host_shuffles_32", test_x86_sse_host_shuffles_32},
    {"test_x86_sse_host_moves", test_x86_sse_host_moves},
    {"test_x86_sse_host_moves_modes", test_x86_sse_host_moves_modes},
    {"test_x86_sse_host_moves_32", test_x86_sse_host_moves_32},
    {"test_x86_sse_host_moves_hooked", test_x86_sse_host_moves_hooked},
    {"test_x86_sse_host_fused", test_x86_sse_host_fused},
    {"test_x86_sse_host_fused_flags", test_x86_sse_host_fused_flags},
    {"test_x86_sse_host_fused_modes", test_x86_sse_host_fused_modes},
    {"test_x86_sse_host_fused_32", test_x86_sse_host_fused_32},
    {"test_x86_sse_host_lanes", test_x86_sse_host_lanes},
    {"test_x86_sse_host_lanes_modes", test_x86_sse_host_lanes_modes},
    {"test_x86_sse_host_lanes_32", test_x86_sse_host_lanes_32},
    {"test_x86_sse_host_lanes_hooked", test_x86_sse_host_lanes_hooked},
    {"test_x86_sse_host_program_state", test_x86_sse_host_program_state},
    {"test_x86_sse_host_mode_in_block", test_x86_sse_host_mode_in_block},
    {NULL, NULL}};
#else
static void test_x86_sse_host_other(void) {}

TEST_LIST = {{"test_x86_sse_host_other", test_x86_sse_host_other},
             {NULL, NULL}};
#endif
