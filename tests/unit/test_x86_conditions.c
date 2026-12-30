/* Modified by NeverD contributors, 2026-12-30: overflow after INC. */
/* Modified by NeverD contributors, 2026-12-30: EFLAGS width and jump byte order. */
/* Original tests of the conditions of x86 behind the instructions that set
 * flags, NeverD contributors, 2026-12-28. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "test_word.h"

/* Every condition behind every kind of instruction, asked by SETcc, Jcc and
 * CMOVcc, next to the instruction or in another block, and with instructions in
 * between that change some of the flags. What has to come out is computed here,
 * as the manuals describe it. */
enum {
    Code = 0x100000,
    Size = 0x200000,
    End = 0x400000,
    CF = 1,
    PF = 4,
    AF = 0x10,
    ZF = 0x40,
    SF = 0x80,
    OF = 0x800,
    All = CF | PF | AF | ZF | SF | OF
};

enum {
    /* in the order of their opcodes */
    Add,
    Or,
    Adc,
    Sbb,
    And,
    Sub,
    Xor,
    Cmp,
    Test,
    Inc,
    Dec,
    Neg,
    Imul,
    Shift, /* by a number: ROL, ROR, two that are left out, SHL, SHR, SAR */
    ShiftByCL = Shift + 8,
    Ops = ShiftByCL + 8
};

typedef struct Outcome {
    uint64_t result;
    unsigned flags;
    unsigned defined; /* flags that the manuals say something about */
} Outcome;

static uint32_t random_state = 0x2345678;

static unsigned pick(unsigned n)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state % n;
}

static unsigned flags_of(uint64_t result, uint64_t sign)
{
    uint8_t low = (uint8_t)result;

    low ^= low >> 4;
    low ^= low >> 2;
    low ^= low >> 1;
    return (low & 1 ? 0 : PF) | (result ? 0 : ZF) | (result & sign ? SF : 0);
}

/* A op B with FLAGS in front of it, for operands of BITS */
static Outcome outcome_of(int op, int bits, uint64_t a, uint64_t b,
                          unsigned flags)
{
    const uint64_t sign = (uint64_t)1 << (bits - 1);
    const uint64_t mask = sign | (sign - 1);
    const unsigned carry = (op == Adc || op == Sbb) && flags & CF;
    Outcome o = {0, 0, All};
    unsigned count, shift;
    int64_t left, right;
    bool out;

    a &= mask;
    b &= mask;
    switch (op) {
    case Inc:
    case Dec:
        o = outcome_of(op == Inc ? Add : Sub, bits, a, 1, 0);
        o.flags = (o.flags & ~CF) | (flags & CF);
        return o;
    case Neg:
        return outcome_of(Sub, bits, 0, a, 0);
    case Add:
    case Adc:
        o.result = (a + b + carry) & mask;
        out = carry ? o.result <= a : o.result < a;
        o.flags = ((a ^ o.result) & (b ^ o.result) & sign ? OF : 0);
        break;
    case Sub:
    case Sbb:
    case Cmp:
        o.result = (a - b - carry) & mask;
        out = carry ? a <= b : a < b;
        o.flags = ((a ^ b) & (a ^ o.result) & sign ? OF : 0);
        break;
    case Or:
    case And:
    case Xor:
    case Test:
        o.result = op == Or ? a | b : op == Xor ? a ^ b : a & b;
        o.flags = flags_of(o.result, sign);
        o.defined = All & ~AF;
        return o;
    case Imul:
        left = (int64_t)((a ^ sign) - sign);
        right = (int64_t)((b ^ sign) - sign);
        o.result = (a * b) & mask;
        if (bits < 64) {
            out = left * right != (int64_t)((o.result ^ sign) - sign);
        } else {
            out = left && ((left == -1 && b == sign) ||
                           (left != -1 && (int64_t)o.result / left != right));
        }
        o.flags = out ? CF | OF : 0;
        o.defined = CF | OF;
        return o;
    default:
        count = b & (bits == 64 ? 63 : 31);
        shift = count & (bits - 1);
        if (!count) {
            o.result = a;
            o.flags = flags & All;
            return o;
        }
        switch ((op - Shift) % 8) {
        case 0:
            o.result = shift ? (a << shift | a >> (bits - shift)) & mask : a;
            o.flags = (flags & (PF | AF | ZF | SF)) | (o.result & 1 ? CF : 0);
            o.flags |= !(o.result & sign) != !(o.result & 1) ? OF : 0;
            break;
        case 1:
            o.result = shift ? (a >> shift | a << (bits - shift)) & mask : a;
            o.flags =
                (flags & (PF | AF | ZF | SF)) | (o.result & sign ? CF : 0);
            o.flags |= !(o.result & sign) != !(o.result & sign >> 1) ? OF : 0;
            break;
        case 4:
            o.result = count < (unsigned)bits ? (a << count) & mask : 0;
            out = count <= (unsigned)bits && a >> (bits - count) & 1;
            o.flags = flags_of(o.result, sign) | (out ? CF : 0);
            o.flags |= !(o.result & sign) != !out ? OF : 0;
            o.defined &= ~(AF | (count < (unsigned)bits ? 0 : CF));
            break;
        case 5:
            o.result = count < (unsigned)bits ? a >> count : 0;
            out = a >> (count - 1) & 1;
            o.flags = flags_of(o.result, sign) | (out ? CF : 0);
            o.flags |= a & sign ? OF : 0;
            o.defined &= ~(AF | (count < (unsigned)bits ? 0 : CF));
            break;
        case 7:
            left = (int64_t)((a ^ sign) - sign);
            out = left >> (count - 1) & 1;
            o.result = (uint64_t)(left >> count) & mask;
            o.flags = flags_of(o.result, sign) | (out ? CF : 0);
            o.defined &= ~AF;
            break;
        }
        if (count != 1) {
            o.defined &= ~OF;
        }
        return o;
    }
    o.flags |=
        flags_of(o.result, sign) | (out ? CF : 0) | ((a ^ b ^ o.result) & AF);
    return o;
}

/* Which flags a condition looks at, and whether it holds */
static unsigned flags_for(int cc)
{
    static const unsigned looks_at[] = {OF, CF, ZF,      CF | ZF,
                                        SF, PF, SF | OF, ZF | SF | OF};

    return looks_at[cc / 2];
}

static bool holds(int cc, unsigned flags)
{
    const bool less = !(flags & SF) != !(flags & OF);
    const bool half[] = {(flags & OF) != 0,
                         (flags & CF) != 0,
                         (flags & ZF) != 0,
                         (flags & (CF | ZF)) != 0,
                         (flags & SF) != 0,
                         (flags & PF) != 0,
                         less,
                         less || flags & ZF};

    return half[cc / 2] != (cc % 2);
}

typedef struct Stub {
    uint8_t bytes[64];
    int size;
} Stub;

static void put(Stub *s, const char *bytes, int size)
{
    memcpy(s->bytes + s->size, bytes, size);
    s->size += size;
}

static void put_byte(Stub *s, unsigned value)
{
    s->bytes[s->size++] = value;
}

/* op RAX, RDX of a size of 1 << LOG bytes, or RAX by CL or by COUNT */
static void put_op(Stub *s, int op, int log, int count)
{
    const int wide = log > 0;

    if (log == 1) {
        put_byte(s, 0x66);
    } else if (log == 3) {
        put_byte(s, 0x48);
    }
    if (op <= Cmp) {
        put_byte(s, op << 3 | wide);
        put_byte(s, 0xd0);
    } else if (op == Test) {
        put_byte(s, 0x84 | wide);
        put_byte(s, 0xd0);
    } else if (op == Inc || op == Dec) {
        put_byte(s, 0xfe | wide);
        put_byte(s, op == Inc ? 0xc0 : 0xc8);
    } else if (op == Neg) {
        put_byte(s, 0xf6 | wide);
        put_byte(s, 0xd8);
    } else if (op == Imul) {
        put(s, "\x0f\xaf\xc2", 3);
    } else if (op < ShiftByCL) {
        put_byte(s, 0xc0 | wide);
        put_byte(s, 0xc0 | (op - Shift) << 3);
        put_byte(s, count);
    } else {
        put_byte(s, 0xd2 | wide);
        put_byte(s, 0xc0 | (op - ShiftByCL) << 3);
    }
}

enum { BySet, ByJump, ByMove, Askers };
/* On top of the instruction: these change EBX and some of the flags. */
enum {
    None,
    IncEBX,
    DecEBX,
    RolEBX,
    BtEBX,
    Stc,
    Clc,
    Cmc,
    XorEBX,
    PopcntEBX,
    BlsrEBX,
    AdcxEBX,
    AdoxEBX,
    PushPop, /* of the flags */
    Tops,
    MaxTops = 2
};

static const struct {
    int size;
    const char *bytes;
} tops[Tops] = {{0, ""},
                {2, "\xff\xc3"},
                {2, "\xff\xcb"},
                {2, "\xd1\xc3"},
                {4, "\x0f\xba\xe3\x07"},
                {1, "\xf9"},
                {1, "\xf8"},
                {1, "\xf5"},
                {2, "\x31\xdb"},
                {4, "\xf3\x0f\xb8\xdb"},
                {5, "\xc4\xe2\x60\xf3\xcb"},
                {5, "\x66\x0f\x38\xf6\xdb"},
                {5, "\xf3\x0f\x38\xf6\xdb"},
                {2, "\x9c\x9d"}};

/* What the flags O are behind the instruction TOP, which changes EBX: false if
 * it adds a flag that nobody knows. */
static bool go_on(Outcome *o, int top, uint64_t *ebx)
{
    const uint64_t was = (uint32_t)*ebx, sum = was * 2;
    Outcome next;
    int i;

    switch (top) {
    case IncEBX:
    case DecEBX:
        next = outcome_of(top == IncEBX ? Inc : Dec, 32, *ebx, 0, o->flags);
        o->defined |= All & ~CF;
        break;
    case RolEBX:
        next = outcome_of(Shift, 32, *ebx, 1, o->flags);
        o->defined |= CF | OF;
        break;
    case BtEBX:
        o->flags = (o->flags & ~CF) | (*ebx >> 7 & CF);
        o->defined = (o->defined & ZF) | CF;
        return true;
    case Stc:
        o->flags |= CF;
        o->defined |= CF;
        return true;
    case Clc:
        o->flags &= ~CF;
        o->defined |= CF;
        return true;
    case Cmc:
        o->flags ^= CF;
        return true;
    case XorEBX:
        next = outcome_of(Xor, 32, *ebx, *ebx, 0);
        o->defined = next.defined;
        break;
    case PopcntEBX:
        o->flags = was ? 0 : ZF;
        o->defined = All;
        *ebx = 0;
        for (i = 0; i < 32; i++) {
            *ebx += was >> i & 1;
        }
        return true;
    case BlsrEBX:
        *ebx = was & (was - 1);
        o->flags = flags_of(*ebx, (uint64_t)1 << 31) | (was ? 0 : CF);
        o->defined = All & ~(AF | PF);
        return true;
    case AdcxEBX:
        *ebx = (uint32_t)(sum + (o->flags & CF));
        o->flags = (o->flags & ~CF) | (unsigned)(sum >> 32);
        return (o->defined & CF) != 0;
    case AdoxEBX:
        *ebx = (uint32_t)(sum + !!(o->flags & OF));
        o->flags = (o->flags & ~OF) | (sum >> 32 ? OF : 0);
        return (o->defined & OF) != 0;
    default:
        return true;
    }
    o->flags = next.flags;
    *ebx = next.result;
    return true;
}

/* The instruction and the ways to ask for CC, which leave their answers in
 * R8, R9 and R10 */
static void make_stub(Stub *s, uint64_t at, int op, int log, int count, int cc,
                      int first, const int *on_top, unsigned apart)
{
    uint32_t distance;
    int i;

    s->size = 0;
    put_op(s, op, log, count);
    for (i = 0; i <= MaxTops; i++) {
        if (apart >> i & 1) {
            put(s, "\xeb\x00", 2); /* into another block */
        }
        if (i < MaxTops) {
            put(s, tops[on_top[i]].bytes, tops[on_top[i]].size);
        }
    }
    for (i = 0; i < Askers; i++) {
        switch ((first + i) % Askers) {
        case BySet:
            put(s, "\x41\x0f", 2);
            put_byte(s, 0x90 | cc);
            put_byte(s, 0xc0);
            break;
        case ByJump:
            /* jcc 1f; mov r9d, 0; 1: */
            put_byte(s, 0x70 | cc);
            put(s, "\x06\x41\xb9\x00\x00\x00\x00", 7);
            break;
        case ByMove:
            put(s, "\x4d\x0f", 2); /* cmovcc r10, r11 */
            put_byte(s, 0x40 | cc);
            put_byte(s, 0xd3);
            break;
        }
    }
    distance = LEINT32(End - (uint32_t)(at + s->size + 5));
    put_byte(s, 0xe9);
    put(s, (const char *)&distance, 4);
}

static uint64_t any_operand(int bits)
{
    const uint64_t sign = (uint64_t)1 << (bits - 1);
    const uint64_t values[] = {
        0, 1, 2, sign - 1, sign, sign + 1, sign * 2 - 1, 0x0f, 0x10, sign >> 1};
    const unsigned n = pick(16);

    return n < 10 ? values[n]
                  : ((uint64_t)pick(~0u) << 32 | pick(~0u)) >> pick(64);
}

static void check_stub(uc_engine *uc, uint64_t at, int op, int log, int count,
                       int cc, const int *on_top, uint64_t until)
{
    static const int names[] = {
        UC_X86_REG_RAX, UC_X86_REG_RDX, UC_X86_REG_RCX,
        UC_X86_REG_RBX, UC_X86_REG_R8,  UC_X86_REG_R9,
        UC_X86_REG_R10, UC_X86_REG_R11, UC_X86_REG_EFLAGS};
    const uint64_t stack = End + 0x800;
    const int bits = 8 << log;
    const uint64_t mask = ~(uint64_t)0 >> (64 - bits);
    const uint64_t b =
        op >= ShiftByCL ? (pick(3) ? pick(70) : 1) : any_operand(bits);
    const uint64_t in[] = {
        any_operand(bits),        b, b, any_operand(32), 0, 1, 0, 1,
        0x202 | (pick(~0u) & All)};
    uint64_t reg[9], ebx = in[3];
    Outcome o;
    int i;

    o = outcome_of(op, bits, in[0], op >= Shift && op < ShiftByCL ? count : b,
                   (unsigned)in[8]);
    for (i = 0; i < 9; i++) {
        write_word(uc, names[i], in[i], names[i] != UC_X86_REG_EFLAGS);
    }
    OK(uc_reg_write(uc, UC_X86_REG_RSP, &stack));
    OK(uc_emu_start(uc, at, until, 0, 0));
    for (i = 0; i < 9; i++) {
        reg[i] = read_word(uc, names[i]);
    }
    if (op != Cmp && op != Test) {
        TEST_CHECK((reg[0] & mask) == o.result);
        TEST_MSG("op %d, %d bits: %" PRIx64 " and %" PRIx64 " give %" PRIx64
                 ", not %" PRIx64,
                 op, bits, in[0], b, reg[0], o.result);
    }
    for (i = 0; i < MaxTops; i++) {
        if (!go_on(&o, on_top[i], &ebx)) {
            return;
        }
    }
    TEST_CHECK(((reg[8] ^ o.flags) & o.defined) == 0);
    TEST_MSG("op %d, %d bits, %" PRIx64 " and %" PRIx64 ", number %d, on top "
             "%d and %d: flags %x, not %x (of %x)",
             op, bits, in[0], b, count, on_top[0], on_top[1],
             (unsigned)reg[8] & All, o.flags, o.defined);
    if ((flags_for(cc) & ~o.defined) == 0) {
        const bool right = holds(cc, o.flags);

        TEST_CHECK(reg[4] == right && reg[5] == right && reg[6] == right);
        TEST_MSG("op %d, %d bits, %" PRIx64 " and %" PRIx64 ", number %d, on "
                 "top %d and %d, condition %x: %d %d %d, not %d",
                 op, bits, in[0], b, count, on_top[0], on_top[1], cc,
                 (int)reg[4], (int)reg[5], (int)reg[6], right);
    }
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
}

enum { FirstRuns, Translated, Told };

/* TOLD: a hook is called for each instruction, and could change the flags.
 * What they are is known at run time only. */
static void check_all(int way)
{
    const uint64_t exits[1] = {End};
    uint64_t at = Code;
    uc_engine *uc;
    uc_hook hook;
    int op, log, cc, i, k;
    Stub s;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_X86_BROADWELL));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, End, 0x1000, UC_PROT_ALL));
    if (way != FirstRuns) {
        /* Runs with exits are translated from their first one. */
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, exits, 1));
    }
    if (way == Told) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    }
    for (op = 0; op < Ops; op++) {
        const int kind = op >= Shift ? (op - Shift) % 8 : 0;

        if (kind == 2 || kind == 3 || kind == 6) {
            continue;
        }
        /* every size and condition, and who asks first */
        for (i = 0; i < 4 * 16 * Askers * 8; i++) {
            const int count = pick(3) ? pick(70) : 1;
            const int on_top[MaxTops] = {pick(2) * pick(Tops),
                                         pick(2) * pick(Tops)};

            log = i % 4;
            cc = i / 4 % 16;
            if (op == Imul && log == 0) {
                continue;
            }
            if (at + sizeof(s.bytes) > Code + Size) {
                at = Code;
            }
            make_stub(&s, at, op, log, count, cc, i / 64 % Askers, on_top,
                      pick(2) * pick(8));
            OK(uc_mem_write(uc, at, s.bytes, s.size));
            for (k = 0; k < 3; k++) {
                check_stub(uc, at, op, log, count, cc, on_top, End);
            }
            at += sizeof(s.bytes);
        }
    }
    OK(uc_close(uc));
}

static void test_conditions_in_translated_code(void)
{
    check_all(Translated);
}

static void test_conditions_behind_a_hook(void)
{
    check_all(Told);
}

static void test_conditions_in_first_runs(void)
{
    check_all(FirstRuns);
}

/* INC sets OF precisely when its 32-bit result is 0x80000000. A 64-bit
 * conditional move can compare that zero-extended result directly. */
static void test_cmov_after_inc(void)
{
    static const uint8_t code[] = {
        0xff, 0xc3,             /* inc ebx */
        0x4d, 0x0f, 0x40, 0xd3, /* cmovo r10, r11 */
        0x4d, 0x0f, 0x41, 0xe3, /* cmovno r12, r11 */
        0x0f, 0x90, 0xc0,       /* seto al */
    };
    static const uint32_t before[] = {0x7ffffffe, 0x7fffffff, 0x80000000,
                                      0xffffffff};
    const uint64_t old = UINT64_C(0x123456789abcdef0);
    const uint64_t src = UINT64_C(0xfedcba9876543210);
    const uint64_t exits[] = {Code + sizeof(code)};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_ctl_exits_enable(uc));
    OK(uc_ctl_set_exits(uc, exits, 1));
    OK(uc_reg_write(uc, UC_X86_REG_R11, &src));
    for (unsigned i = 0; i < sizeof(before) / sizeof(before[0]); i++) {
        const bool overflow = before[i] == 0x7fffffff;
        uint64_t yes, no;
        uint8_t flag;

        TEST_CASE_("inc 0x%x", (unsigned)before[i]);
        OK(uc_reg_write(uc, UC_X86_REG_EBX, &before[i]));
        OK(uc_reg_write(uc, UC_X86_REG_R10, &old));
        OK(uc_reg_write(uc, UC_X86_REG_R12, &old));
        OK(uc_emu_start(uc, Code, 0, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_R10, &yes));
        OK(uc_reg_read(uc, UC_X86_REG_R12, &no));
        OK(uc_reg_read(uc, UC_X86_REG_AL, &flag));
        TEST_CHECK(flag == overflow);
        TEST_CHECK(yes == (overflow ? src : old));
        TEST_CHECK(no == (overflow ? old : src));
    }
    OK(uc_close(uc));
}

TEST_LIST = {
    {"test_cmov_after_inc", test_cmov_after_inc},
    {"test_conditions_in_translated_code", test_conditions_in_translated_code},
    {"test_conditions_behind_a_hook", test_conditions_behind_a_hook},
    {"test_conditions_in_first_runs", test_conditions_in_first_runs},
    {NULL, NULL},
};
