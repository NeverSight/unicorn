/* Original m68k trap and address error tests, NeverD contributors,
 * 2026-12-26. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The words of the instruction, two NOPs and MOVEQ #1,D7 behind it */
enum { Code = 0x1000, Data = 0x3000, Stack = 0x4000 };

typedef struct {
    int intno;   /* of the last interrupt, or -1 */
    uint32_t pc; /* at that one */
    int count;
} Interrupt;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    Interrupt *seen = user_data;

    seen->intno = (int)intno;
    OK(uc_reg_read(uc, UC_M68K_REG_PC, &seen->pc));
    if (++seen->count == 4) {
        /* again and again in front of the same instruction */
        OK(uc_emu_stop(uc));
    }
}

static void on_interrupt_stop(uc_engine *uc, uint32_t intno, void *user_data)
{
    on_interrupt(uc, intno, user_data);
    OK(uc_emu_stop(uc));
}

static uint32_t read_reg(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_reg(uc_engine *uc, int reg, uint32_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static void write_words(uc_engine *uc, uint32_t address, const uint16_t *words,
                        size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t bytes[2] = {words[i] >> 8, words[i] & 0xff};

        OK(uc_mem_write(uc, address + 2 * i, bytes, 2));
    }
}

/* Supervisor mode, with A0 at Data and zeros there */
static uc_engine *open_model(int model, const uint16_t *words, size_t n)
{
    static const uint16_t behind[] = {0x4e71, 0x4e71, 0x7e01};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, Code, 0x4000, UC_PROT_ALL));
    write_words(uc, Code, words, n);
    write_words(uc, Code + 2 * n, behind, 3);
    write_reg(uc, UC_M68K_REG_SR, 0x2700);
    write_reg(uc, UC_M68K_REG_A0, Data);
    write_reg(uc, UC_M68K_REG_A7, Stack);
    return uc;
}

#define ANY_OF_68K                                                             \
    ((1 << UC_CPU_M68K_M68000) | (1 << UC_CPU_M68K_M68020) |                   \
     (1 << UC_CPU_M68K_M68030) | (1 << UC_CPU_M68K_M68040) |                   \
     (1 << UC_CPU_M68K_M68060))
#define FROM_68020 (ANY_OF_68K & ~(1 << UC_CPU_M68K_M68000))
#define COLDFIRE (1 << UC_CPU_M68K_CFV4E)

/* The 68000 family has executed the instruction when it takes the trap: the
 * PC is that of the next one, and the address register has stepped. On
 * ColdFire a division by zero is a fault, which changes no register. */
static void test_m68k_traps_behind_instructions(void)
{
    static const struct {
        const char *name;
        uint16_t words[3];
        int n;
        int intno;
        int step; /* of A0 */
        int models;
    } cases[] = {
        {"divu.w (a0)+,d0", {0x80d8}, 1, 5, 2, ANY_OF_68K | COLDFIRE},
        {"divs.w -(a0),d0", {0x81e0}, 1, 5, -2, ANY_OF_68K | COLDFIRE},
        {"divu.w (16,a0),d0", {0x80e8, 16}, 2, 5, 0, ANY_OF_68K | COLDFIRE},
        {"divs.w $3000.l,d0", {0x81f9, 0, Data}, 3, 5, 0, ANY_OF_68K},
        {"divu.l (a0)+,d0", {0x4c58, 0x0000}, 2, 5, 4, FROM_68020 | COLDFIRE},
        {"divs.l -(a0),d0", {0x4c60, 0x0800}, 2, 5, -4, FROM_68020 | COLDFIRE},
        {"chk.w (a0)+,d0", {0x4198}, 1, 6, 2, ANY_OF_68K},
        {"chk.w (16,a0),d0", {0x41a8, 16}, 2, 6, 0, ANY_OF_68K},
        {"chk.l -(a0),d0", {0x4120}, 1, 6, -4, FROM_68020},
        {"chk.w $3000.l,d0", {0x41b9, 0, Data}, 3, 6, 0, ANY_OF_68K},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int model = 0; model < UC_CPU_M68K_ENDING; model++) {
            const int length = 2 * cases[i].n;
            const bool fault = model == UC_CPU_M68K_CFV4E;
            const uint32_t pc = Code + (fault ? 0 : length);
            const uint32_t a0 = Data + (fault ? 0 : cases[i].step);
            Interrupt seen = {-1, 0, 0};
            uint32_t stepped;
            uc_engine *uc;
            uc_hook hook;

            if (!(cases[i].models & (1 << model))) {
                continue;
            }
            uc = open_model(model, cases[i].words, cases[i].n);
            write_reg(uc, UC_M68K_REG_D0, 0x12345678);
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR,
                           fault ? on_interrupt_stop : on_interrupt, &seen, 1,
                           0));
            OK(uc_emu_start(uc, Code, Code + length + 6, 0, 0));
            TEST_CHECK(seen.intno == cases[i].intno && seen.count == 1 &&
                       seen.pc == pc);
            TEST_MSG("%s, model %d: interrupt %d at %x, %d times",
                     cases[i].name, model, seen.intno, seen.pc, seen.count);
            stepped = read_reg(uc, UC_M68K_REG_A0);
            TEST_CHECK(stepped == a0);
            TEST_MSG("%s, model %d: A0 is %x", cases[i].name, model, stepped);
            TEST_CHECK(read_reg(uc, UC_M68K_REG_D0) == 0x12345678);
            /* The run goes on behind the instruction. */
            TEST_CHECK(read_reg(uc, UC_M68K_REG_D7) == !fault);
            OK(uc_close(uc));
        }
    }
}

/* The condition codes behind an instruction, for each value that they have
 * in front of it. want has the bits that the instruction sets or clears,
 * and kept those that it leaves alone. */
static void check_flags(const char *name, int model, const uint16_t *words,
                        size_t n, const uint32_t *d, uint32_t want,
                        uint32_t kept)
{
    for (uint32_t ccr = 0; ccr < 32; ccr++) {
        uc_engine *uc = open_model(model, words, n);
        Interrupt seen = {-1, 0, 0};
        uint32_t sr;
        uc_hook hook;

        for (int i = 0; i < 3; i++) {
            write_reg(uc, UC_M68K_REG_D0 + i, d[i]);
        }
        write_reg(uc, UC_M68K_REG_SR, 0x2700 | ccr);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt_stop, &seen, 1,
                       0));
        OK(uc_emu_start(uc, Code, Code + 2 * n, 0, 0));
        sr = read_reg(uc, UC_M68K_REG_SR);
        TEST_CHECK(sr == (0x2700 | want | (ccr & (kept | 0x10))));
        TEST_MSG("%s, model %d, ccr %02x: sr is %x", name, model, ccr, sr);
        OK(uc_close(uc));
    }
}

/* What the manual of the 68000 family leaves open, as the chips have it, and
 * what ColdFire's says */
static void test_m68k_flags_of_failed_divisions(void)
{
    enum { V = 2, Z = 4, N = 8, C = 1, NZ = 12, NZV = 14, All = 15 };
    static const struct {
        const char *name;
        uint16_t words[2];
        int n;
        uint32_t d[3]; /* D0, D1 and D2, the divisor */
        /* values and kept bits: 68000, 68020 and 68030, 68040, ColdFire */
        int8_t want[4], kept[4];
    } cases[] = {
        /* by zero */
        {"divu.w, negative",
         {0x80c2}, 1, {0x80001234, 0, 0}, {N, N | V, 0, 0}, {0, 0, NZV, All}},
        {"divu.w, below 65536",
         {0x80c2}, 1, {0x00001234, 0, 0}, {Z, Z | V, 0, 0}, {0, 0, NZV, All}},
        {"divs.w",
         {0x81c2}, 1, {0x80001234, 0, 0}, {Z, Z, 0, 0}, {0, 0, NZV, All}},
        {"divu.l, negative",
         {0x4c42, 0}, 2, {0x80001234, 0, 0}, {-1, N | V, 0, 0}, {0, 0, NZV, All}},
        {"divu.l, zero",
         {0x4c42, 0}, 2, {0, 0, 0}, {-1, Z | V, 0, 0}, {0, 0, NZV, All}},
        {"divs.l",
         {0x4c42, 0x0800}, 2, {5, 0, 0}, {-1, Z, 0, 0}, {0, V, NZV, All}},
        /* overflows */
        {"divu.w, positive dividend",
         {0x80c2}, 1, {0x00010000, 0, 1}, {N | V, V, V, V}, {0, 0, NZ, 0}},
        {"divu.w, negative dividend",
         {0x80c2}, 1, {0x80000000, 0, 1}, {N | V, N | V, V, V}, {0, 0, NZ, 0}},
        {"divs.w, 17 bits",
         {0x81c2}, 1, {0x00010000, 0, 1}, {N | V, V, V, V}, {0, 0, NZ, 0}},
        {"divs.w, quotient c000",
         {0x81c2}, 1, {0x00018000, 0, 2}, {N | V, Z | V, V, V}, {0, 0, NZ, 0}},
        {"divs.w, quotient 8080",
         {0x81c2}, 1, {0x00010100, 0, 2}, {N | V, N | V, V, V}, {0, 0, NZ, 0}},
        {"divs.w, quotient -8080",
         {0x81c2}, 1, {0xfffeff00, 0, 2}, {N | V, N | V, V, V}, {0, 0, NZ, 0}},
        {"divs.l by -1",
         {0x4c42, 0x0800}, 2, {0x80000000, 0, 0xffffffff},
         {-1, N | V, V, V}, {0, 0, NZ, 0}},
        /* 64 bits: D1 and D0 */
        {"divu.l d2,d1:d0, low half negative",
         {0x4c42, 0x0401}, 2, {0x80000000, 1, 1}, {-1, N | V, V, -1}, {0, 0, NZ, 0}},
        {"divu.l d2,d1:d0, low half zero",
         {0x4c42, 0x0401}, 2, {0, 1, 1}, {-1, Z | V, V, -1}, {0, 0, NZ, 0}},
        {"divs.l d2,d1:d0, high half zero",
         {0x4c42, 0x0c01}, 2, {0xffffffff, 0, 1}, {-1, Z | V, V, -1}, {0, 0, NZ, 0}},
        {"divs.l d2,d1:d0, both negative",
         {0x4c42, 0x0c01}, 2, {0, 0xffffffff, 0xfffffffe}, {-1, V, V, -1}, {0, 0, NZ, 0}},
        {"divs.l d2,d1:d0, signs of the halves",
         {0x4c42, 0x0c01}, 2, {0x80000000, 1, 1}, {-1, N | V, V, -1}, {0, 0, NZ, 0}},
    };
    static const int models[5] = {UC_CPU_M68K_M68000, UC_CPU_M68K_M68020,
                                  UC_CPU_M68K_M68040, UC_CPU_M68K_CFV4E,
                                  UC_CPU_M68K_M68030};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int j = 0; j < 5; j++) {
            const int k = j == 4 ? 1 : j;

            if (cases[i].want[k] >= 0) {
                check_flags(cases[i].name, models[j], cases[i].words,
                            cases[i].n, cases[i].d, cases[i].want[k],
                            cases[i].kept[k]);
            }
        }
    }
}

/* CHK compares D0 with D2, which is a word or a long word */
static void test_m68k_flags_of_chk(void)
{
    enum { C = 1, V = 2, Z = 4, N = 8 };
    static const struct {
        int32_t value, bound;
        /* 68000, 68020 and 68030, 68040, 68060 */
        uint8_t want[4];
    } cases[] = {
        {0, 5, {Z, Z, 0, 0}},
        {5, 5, {0, 0, 0, 0}},
        {6, 5, {0, C, C, 0}},
        {-1, 5, {N, N | C, N | C, N}},
        {6, -1, {0, 0, 0, 0}},
        {0x7fff, -2, {0, V, 0, 0}},
        {-1, -2, {N, N | C, N | C, N}},
        {-3, -2, {N, N, N, N}},
        {0, -2, {Z, Z, 0, 0}},
    };
    static const int models[5] = {UC_CPU_M68K_M68000, UC_CPU_M68K_M68020,
                                  UC_CPU_M68K_M68040, UC_CPU_M68K_M68060,
                                  UC_CPU_M68K_M68030};
    static const uint8_t kept[4] = {0, 0, V | Z, V | Z | C};
    static const uint16_t words[] = {0x4182 /* chk.w */, 0x4102 /* chk.l */};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int j = 0; j < 5; j++) {
            const int k = j == 4 ? 1 : j;
            /* The high half of a word operand is not looked at. */
            uint32_t d[3] = {0x12340000 | (cases[i].value & 0xffff), 0,
                             0x56780000 | (cases[i].bound & 0xffff)};

            check_flags("chk.w", models[j], &words[0], 1, d, cases[i].want[k],
                        kept[k]);
            if (k == 0) {
                continue;
            }
            /* As a long word 7fff does not overflow. */
            d[0] = cases[i].value == 0x7fff ? 0x7fffffff : cases[i].value;
            d[2] = cases[i].bound;
            check_flags("chk.l", models[j], &words[1], 1, d, cases[i].want[k],
                        kept[k]);
        }
    }
}

/* The flags that the 68040 keeps are those of the instruction before, in the
 * same block too, where they have not been computed yet. */
static void test_m68k_division_keeps_computed_flags(void)
{
    static const uint16_t code[] = {
        0xb280, /* cmp.l d0,d1 */
        0x86c2, /* divu.w d2,d3 */
    };
    static const struct {
        uint32_t d0, d1;
        uint32_t want; /* N and Z of the comparison, V of the division */
    } cases[] = {
        {0x80000001, 0x80000005, 2}, /* 4, whose operands are negative */
        {7, 5, 10},                  /* -2, whose operands are positive */
        {7, 7, 6},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (uint32_t divisor = 0; divisor < 2; divisor++) {
            uc_engine *uc = open_model(UC_CPU_M68K_M68040, code, 2);
            Interrupt seen = {-1, 0, 0};
            /* A division by zero keeps V as well, which is clear. */
            uint32_t want = divisor ? cases[i].want : cases[i].want & ~2;
            uint32_t sr;
            uc_hook hook;

            write_reg(uc, UC_M68K_REG_D0, cases[i].d0);
            write_reg(uc, UC_M68K_REG_D1, cases[i].d1);
            write_reg(uc, UC_M68K_REG_D2, divisor);
            write_reg(uc, UC_M68K_REG_D3, 0x12345678);
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt_stop, &seen,
                           1, 0));
            OK(uc_emu_start(uc, Code, Code + 4, 0, 0));
            sr = read_reg(uc, UC_M68K_REG_SR);
            TEST_CHECK(sr == (0x2700 | want));
            TEST_MSG("%x - %x, divisor %u: sr is %x", cases[i].d1, cases[i].d0,
                     divisor, sr);
            OK(uc_close(uc));
        }
    }
}

/* What the 68060 leaves to software is its exception 61 at the instruction,
 * which has changed nothing. MOVEP and the products and dividends of 64 bits
 * were illegal instructions, and the others were executed. */
static void test_m68k_instructions_left_to_software(void)
{
    static const struct {
        const char *name;
        uint16_t words[3];
        int n;
        uint32_t a0;
        int intno; /* on the 68060, or -1 */
    } cases[] = {
        {"movep.w d0,(2,a0)", {0x0188, 2}, 2, Data, 61},
        {"movep.l (2,a0),d0", {0x0148, 2}, 2, Data, 61},
        {"muls.l d1,d2:d0", {0x4c01, 0x0c02}, 2, Data, 61},
        {"mulu.l (a0)+,d2:d0", {0x4c18, 0x0402}, 2, Data, 61},
        {"mulu.l d1,d0", {0x4c01, 0x0000}, 2, Data, -1},
        {"divs.l d1,d2:d0", {0x4c41, 0x0c02}, 2, Data, 61},
        {"divu.l d1,d2:d0", {0x4c41, 0x0402}, 2, Data, 61},
        {"divul.l d1,d2:d0", {0x4c41, 0x0002}, 2, Data, -1},
        {"cmp2.l (a0),d0", {0x04d0, 0x0000}, 2, Data, 61},
        {"chk2.w (a0),d2", {0x02d0, 0x2800}, 2, Data, 61},
        {"cas2.w d0:d1,d2:d3,(a0):(a1)", {0x0cfc, 0x8080, 0x90c1}, 3, Data, 61},
        {"cas2.l d0:d1,d2:d3,(a0):(a1)", {0x0efc, 0x8080, 0x90c1}, 3, Data, 61},
        {"cas.w d0,d1,(a0)+", {0x0cd8, 0x0040}, 2, Data + 1, 61},
        {"cas.w d0,d1,(a0)+", {0x0cd8, 0x0040}, 2, Data + 2, -1},
        {"cas.l d0,d1,-(a0)", {0x0ee0, 0x0040}, 2, Data + 6, 61},
        {"cas.l d0,d1,(a0)", {0x0ed0, 0x0040}, 2, Data + 3, 61},
        {"cas.l d0,d1,(a0)", {0x0ed0, 0x0040}, 2, Data + 4, -1},
        {"cas.b d0,d1,(a0)", {0x0ad0, 0x0040}, 2, Data + 1, -1},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int m68060 = 0; m68060 < 2; m68060++) {
            const int length = 2 * cases[i].n;
            const int intno = m68060 ? cases[i].intno : -1;
            Interrupt seen = {-1, 0, 0};
            uc_context *before, *after;
            uc_engine *uc;
            uc_hook hook;
            uint32_t end;

            uc = open_model(m68060 ? UC_CPU_M68K_M68060 : UC_CPU_M68K_M68040,
                            cases[i].words, cases[i].n);
            for (int j = 0; j < 4; j++) {
                write_reg(uc, UC_M68K_REG_D0 + j, j == 2 ? 0 : 3 + j);
            }
            write_reg(uc, UC_M68K_REG_A0, cases[i].a0);
            write_reg(uc, UC_M68K_REG_A1, Data + 8);
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt_stop, &seen, 1,
                           0));
            OK(uc_context_alloc(uc, &before));
            OK(uc_context_alloc(uc, &after));
            OK(uc_context_save(uc, before));
            OK(uc_emu_start(uc, Code, Code + length, 0, 0));
            OK(uc_context_save(uc, after));
            end = read_reg(uc, UC_M68K_REG_PC);
            TEST_CHECK(seen.intno == intno && (intno < 0 || seen.pc == Code) &&
                       end == (uint32_t)(intno < 0 ? Code + length : Code));
            TEST_MSG("%s, 68060 %d: interrupt %d at %x, then at %x",
                     cases[i].name, m68060, seen.intno, seen.pc, end);
            if (intno >= 0) {
                for (int reg = UC_M68K_REG_A0; reg <= UC_M68K_REG_D7; reg++) {
                    uint32_t was = 0, is = 0;

                    OK(uc_context_reg_read(before, reg, &was));
                    OK(uc_context_reg_read(after, reg, &is));
                    TEST_CHECK(was == is);
                    TEST_MSG("%s: register %d was %x and is %x", cases[i].name,
                             reg, was, is);
                }
            }
            OK(uc_context_free(before));
            OK(uc_context_free(after));
            OK(uc_close(uc));
        }
    }
}

/* No model fetches an instruction from an odd address. */
static void test_m68k_odd_instruction_address(void)
{
    static const struct {
        const char *name;
        uint16_t words[3];
        int n;
        uint32_t target; /* 0: A0 + 1 */
        int models;
    } cases[] = {
        {"jmp (a0)", {0x4ed0}, 1, 0, -1},
        {"jsr (a0)", {0x4e90}, 1, 0, -1},
        {"rts", {0x4e75}, 1, 0, -1},
        {"bra.b", {0x6003}, 1, Code + 5, -1},
        {"bsr.w", {0x6100, 0x0101}, 2, Code + 0x103, -1},
        {"beq.b", {0x6703}, 1, Code + 5,
         ~((1 << UC_CPU_M68K_M68040) | (1 << UC_CPU_M68K_M68060))},
        /* The 68000 has no long branches: ff is a displacement of -1. */
        {"bra.b, ff", {0x60ff}, 1, Code + 1, 1 << UC_CPU_M68K_M68000},
        {"beq.b, ff", {0x67ff}, 1, Code + 1, 1 << UC_CPU_M68K_M68000},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int model = 0; model < UC_CPU_M68K_ENDING; model++) {
            static const uint16_t odd[] = {0, Data + 1};
            const uint32_t target =
                cases[i].target ? cases[i].target : Data + 1;
            Interrupt seen = {-1, 0, 0};
            uc_engine *uc;
            uc_hook hook;

            if (!(cases[i].models & (1 << model))) {
                continue;
            }
            uc = open_model(model, cases[i].words, cases[i].n);
            write_words(uc, Stack, odd, 2);
            write_reg(uc, UC_M68K_REG_A0, Data + 1);
            write_reg(uc, UC_M68K_REG_SR, 0x2704);
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt_stop, &seen,
                           1, 0));
            OK(uc_emu_start(uc, Code, 0, 0, 4));
            TEST_CHECK(seen.intno == 3 && seen.pc == target);
            TEST_MSG("%s, model %d: interrupt %d at %x", cases[i].name, model,
                     seen.intno, seen.pc);
            OK(uc_close(uc));

            /* It is where the run ends if that is its end. */
            uc = open_model(model, cases[i].words, cases[i].n);
            write_words(uc, Stack, odd, 2);
            write_reg(uc, UC_M68K_REG_A0, Data + 1);
            write_reg(uc, UC_M68K_REG_SR, 0x2704);
            OK(uc_emu_start(uc, Code, target, 0, 4));
            TEST_CHECK(read_reg(uc, UC_M68K_REG_PC) == target);
            OK(uc_close(uc));
        }
    }
}

/* The 68040 and the 68060 find an odd displacement of a branch that is not
 * taken, too. The others go on behind it. */
static void test_m68k_odd_branch_not_taken(void)
{
    static const struct {
        const char *name;
        uint16_t words[2];
        int n;
    } cases[] = {
        {"bne.b", {0x6603}, 1},
        {"bne.w", {0x6600, 0x0101}, 2},
        {"dbf d0", {0x51c8, 0x0101}, 2},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int model = 0; model < UC_CPU_M68K_ENDING; model++) {
            const bool found =
                model == UC_CPU_M68K_M68040 || model == UC_CPU_M68K_M68060;
            Interrupt seen = {-1, 0, 0};
            uc_engine *uc;
            uc_hook hook;

            if (i == 2 && !(ANY_OF_68K & (1 << model))) {
                continue; /* ColdFire has no DBcc */
            }
            uc = open_model(model, cases[i].words, cases[i].n);
            write_reg(uc, UC_M68K_REG_SR, 0x2704);
            write_reg(uc, UC_M68K_REG_D0, 0);
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt_stop, &seen,
                           1, 0));
            OK(uc_emu_start(uc, Code, Code + 2 * cases[i].n + 6, 0, 0));
            TEST_CHECK(seen.intno == (found ? 3 : -1));
            TEST_CHECK(read_reg(uc, UC_M68K_REG_PC) ==
                       (found ? Code : Code + 2 * cases[i].n + 6));
            TEST_MSG("%s, model %d: interrupt %d, PC %x", cases[i].name, model,
                     seen.intno, read_reg(uc, UC_M68K_REG_PC));
            OK(uc_close(uc));
        }
    }
}

/* The 68000 has words and long words at even addresses only. The others
 * access them anywhere. */
static void test_m68k_odd_operand_address(void)
{
    static const struct {
        const char *name;
        uint16_t words[2];
        int n;
        bool byte;
    } cases[] = {
        {"move.w (a0),d1", {0x3210}, 1, false},
        {"move.l (a0),d1", {0x2210}, 1, false},
        {"move.b (a0),d1", {0x1210}, 1, true},
        {"move.w d0,(a0)", {0x3080}, 1, false},
        {"move.l d0,(a0)", {0x2080}, 1, false},
        {"move.b d0,(a0)", {0x1080}, 1, true},
        {"add.w d0,(a0)", {0xd150}, 1, false},
        {"tst.w (a0)", {0x4a50}, 1, false},
        {"movem.l (a0),d1-d2", {0x4cd0, 6}, 2, false},
        {"movem.l d1-d2,(a0)", {0x48d0, 6}, 2, false},
        {"pea (a0)", {0x4850}, 1, false},
        {"rts", {0x4e75}, 1, false},
        {"link a0", {0x4e50, 0}, 2, false},
        {"unlk a0", {0x4e58}, 1, false},
        {"rte", {0x4e73}, 1, false},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int model = 0; model < UC_CPU_M68K_ENDING; model++) {
            const bool fails = model == UC_CPU_M68K_M68000 && !cases[i].byte;
            /* the frame of RTE in the format of the model */
            static const uint16_t frame[] = {0x4000, 0x2700, 0, 0, 0};
            Interrupt seen = {-1, 0, 0};
            uc_engine *uc;
            uc_hook hook;

            if (cases[i].words[0] == 0xd150 && model == UC_CPU_M68K_M5206) {
                continue; /* ADD.L alone */
            }
            if (cases[i].words[0] == 0x4e73 && model != UC_CPU_M68K_M68000) {
                continue;
            }
            uc = open_model(model, cases[i].words, cases[i].n);
            write_words(uc, Stack, frame, 5);
            write_reg(uc, UC_M68K_REG_A0, Data + 1);
            write_reg(uc, UC_M68K_REG_A7, Stack + 1);
            write_reg(uc, UC_M68K_REG_D0, 0x55667788);
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt_stop, &seen,
                           1, 0));
            OK(uc_emu_start(uc, Code, 0, 0, 1));
            if (cases[i].words[0] == 0xd150 && seen.intno == 4) {
                OK(uc_close(uc));
                continue; /* ColdFire has ADD.L alone */
            }
            TEST_CHECK(seen.intno == (fails ? 3 : -1));
            TEST_MSG("%s, model %d: interrupt %d", cases[i].name, model,
                     seen.intno);
            if (fails) {
                /* in front of the instruction, which has done nothing */
                TEST_CHECK(seen.pc == Code &&
                           read_reg(uc, UC_M68K_REG_A0) == Data + 1 &&
                           read_reg(uc, UC_M68K_REG_A7) == Stack + 1 &&
                           read_reg(uc, UC_M68K_REG_D1) == 0);
                TEST_MSG("%s: PC %x", cases[i].name, seen.pc);
            }
            OK(uc_close(uc));
        }
    }
}

/* ColdFire calls an index word that it does not have an address error. */
static void test_m68k_coldfire_index_words(void)
{
    static const struct {
        uint16_t index; /* behind move.l (0,a0,d0),d1 */
        int intno_v2, intno_v4;
    } cases[] = {
        {0x0800, -1, -1}, /* d0.l */
        {0x0c00, -1, -1}, /* d0.l*4 */
        {0x0000, 3, 3},   /* d0.w */
        {0x0e00, 3, -1},  /* d0.l*8, which takes an FPU */
        {0x0910, 3, 3},   /* the full format */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int v4 = 0; v4 < 2; v4++) {
            const uint16_t words[] = {0x2230, cases[i].index};
            const int want = v4 ? cases[i].intno_v4 : cases[i].intno_v2;
            uc_engine *uc = open_model(
                v4 ? UC_CPU_M68K_CFV4E : UC_CPU_M68K_M5208, words, 2);
            Interrupt seen = {-1, 0, 0};
            uc_hook hook;

            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt_stop, &seen,
                           1, 0));
            OK(uc_emu_start(uc, Code, 0, 0, 1));
            TEST_CHECK(seen.intno == want && (want < 0 || seen.pc == Code));
            TEST_MSG("%04x, V%d: interrupt %d at %x", cases[i].index,
                     v4 ? 4 : 2, seen.intno, seen.pc);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {
    {"test_m68k_traps_behind_instructions",
     test_m68k_traps_behind_instructions},
    {"test_m68k_flags_of_failed_divisions",
     test_m68k_flags_of_failed_divisions},
    {"test_m68k_flags_of_chk", test_m68k_flags_of_chk},
    {"test_m68k_division_keeps_computed_flags",
     test_m68k_division_keeps_computed_flags},
    {"test_m68k_instructions_left_to_software",
     test_m68k_instructions_left_to_software},
    {"test_m68k_odd_instruction_address", test_m68k_odd_instruction_address},
    {"test_m68k_odd_branch_not_taken", test_m68k_odd_branch_not_taken},
    {"test_m68k_odd_operand_address", test_m68k_odd_operand_address},
    {"test_m68k_coldfire_index_words", test_m68k_coldfire_index_words},
    {NULL, NULL},
};
