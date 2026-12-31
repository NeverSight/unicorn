/* Modified by NeverD contributors, 2026-12-31: host-order FP register fields. */
/* Original tests of the system state of the m68k models, NeverD contributors,
 * 2026-12-27. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Data = 0x20000, Stack = 0x30000, Size = 0x1000 };
enum { Supervisor = 0x2700, Master = 0x3700 };

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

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

static uint32_t read_long(uc_engine *uc, uint32_t address)
{
    uint8_t b[4];

    OK(uc_mem_read(uc, address, b, 4));
    return (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
}

static void write_long(uc_engine *uc, uint32_t address, uint32_t value)
{
    const uint8_t b[4] = {value >> 24, value >> 16 & 0xff, value >> 8 & 0xff,
                          value & 0xff};

    OK(uc_mem_write(uc, address, b, 4));
}

/* An engine of the model in supervisor mode with the program in place */
static uc_engine *open_model(int model, const void *code, size_t length)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Stack, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, length));
    write_reg(uc, UC_M68K_REG_SR, Supervisor);
    write_reg(uc, UC_M68K_REG_A7, Stack + 0x100);
    return uc;
}

/* The source of MOVE to SR is read with one stack pointer, and A7 is another
 * one behind it: the step of (A7)+ and -(A7) belongs to the first. */
static void test_m68k_move_to_sr_changes_stack(void)
{
    static const int models[] = {UC_CPU_M68K_M68000, UC_CPU_M68K_M68020,
                                 UC_CPU_M68K_M68030, UC_CPU_M68K_M68040,
                                 UC_CPU_M68K_M68060};
    static const struct {
        const char *name;
        uint8_t code[2];
        int32_t step;
    } rows[] = {
        {"move.w (%a7)+, %sr", {0x46, 0xdf}, 2},
        {"move.w -(%a7), %sr", {0x46, 0xe7}, -2},
        {"move.w (%a7), %sr", {0x46, 0xd7}, 0},
    };

    for (size_t i = 0; i < COUNT(models) * COUNT(rows) * 2; i++) {
        const int model = models[i / 2 % COUNT(models)];
        const size_t row = i / 2 / COUNT(models);
        const bool master = i % 2;
        const uint32_t sr = master ? Master : 0;
        uint32_t a7, old;
        uc_engine *uc;

        if (master && model != UC_CPU_M68K_M68020 &&
            model != UC_CPU_M68K_M68030 && model != UC_CPU_M68K_M68040) {
            continue;
        }
        uc = open_model(model, rows[row].code, 2);
        write_reg(uc, UC_M68K_REG_CR_USP, Stack + 0x200);
        write_reg(uc, UC_M68K_REG_CR_MSP, Stack + 0x300);
        write_long(uc, Stack + 0x100 + (rows[row].step < 0 ? -2 : 0), sr << 16);
        OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
        TEST_CHECK(read_reg(uc, UC_M68K_REG_SR) == sr);
        a7 = read_reg(uc, UC_M68K_REG_A7);
        write_reg(uc, UC_M68K_REG_SR, Supervisor);
        old = read_reg(uc, UC_M68K_REG_A7);
        TEST_CHECK(a7 == Stack + (master ? 0x300 : 0x200) &&
                   old == Stack + 0x100 + rows[row].step);
        TEST_MSG("model %d, %s, SR %x: A7 is %x, and %x is left of the first",
                 model, rows[row].name, sr, a7, old);
        OK(uc_close(uc));
    }
}

/* MOVE MACSR,CCR copies N, Z, V and EV, and clears X. It wrote the whole
 * status register: the program went on in user mode. */
static void test_m68k_macsr_to_ccr(void)
{
    static const int models[] = {UC_CPU_M68K_M5208, UC_CPU_M68K_CFV4E};

    for (int i = 0; i < 32; i++) {
        /* move.l #i, %macsr; move.l %macsr, %ccr */
        const uint8_t code[] = {0xa9, 0x3c, 0, 0, 0, i % 16, 0xa9, 0xc0};
        uc_engine *uc = open_model(models[i / 16], code, sizeof(code));
        uint32_t sr;

        write_reg(uc, UC_M68K_REG_SR, Supervisor | 0x1f);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        sr = read_reg(uc, UC_M68K_REG_SR);
        TEST_CHECK(sr == (Supervisor | i % 16));
        TEST_MSG("MACSR %x: SR is %x", i % 16, sr);
        OK(uc_close(uc));
    }
}

/* CAS2 with one register for both comparisons: when they fail, it gets the
 * first operand. */
static void test_m68k_cas2_one_register(void)
{
    static const int models[] = {UC_CPU_M68K_M68020, UC_CPU_M68K_M68030,
                                 UC_CPU_M68K_M68040};

    for (size_t i = 0; i < 2 * COUNT(models); i++) {
        const bool is_long = i % 2;
        /* cas2.w or .l %d0:%d0, %d1:%d2, (%a0):(%a1) */
        const uint8_t code[] = {
            is_long ? 0x0e : 0x0c, 0xfc, 0x80, 0x40, 0x90, 0x80};
        uc_engine *uc = open_model(models[i / 2], code, sizeof(code));
        uint32_t d0, z;

        write_long(uc, Data, 0x11112222);
        write_long(uc, Data + 0x10, 0x33334444);
        write_reg(uc, UC_M68K_REG_A0, Data);
        write_reg(uc, UC_M68K_REG_A1, Data + 0x10);
        write_reg(uc, UC_M68K_REG_D0, 0x55556666);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        d0 = read_reg(uc, UC_M68K_REG_D0);
        z = read_reg(uc, UC_M68K_REG_SR) & 4;
        TEST_CHECK(d0 == (is_long ? 0x11112222 : 0x55551111) && z == 0);
        TEST_MSG("model %d, %s: D0 is %x", models[i / 2],
                 is_long ? "cas2.l" : "cas2.w", d0);
        TEST_CHECK(read_long(uc, Data) == 0x11112222 &&
                   read_long(uc, Data + 0x10) == 0x33334444);
        OK(uc_close(uc));
    }
}

typedef struct Taken {
    unsigned calls;
    uint32_t number[16], pc[16];
} Taken;

static void on_interrupt(uc_engine *uc, uint32_t number, void *user_data)
{
    Taken *taken = user_data;

    if (taken->calls < COUNT(taken->number)) {
        taken->number[taken->calls] = number;
        taken->pc[taken->calls] = read_reg(uc, UC_M68K_REG_PC);
    }
    taken->calls++;
}

static void stop_at_interrupt(uc_engine *uc, uint32_t number, void *user_data)
{
    on_interrupt(uc, number, user_data);
    OK(uc_emu_stop(uc));
}

/* MOVEC knows the registers of its model. Every other code is an illegal
 * instruction, in both directions. */
static void test_m68k_control_registers_of_models(void)
{
    enum { IllegalInstruction = 4 };
    static const struct {
        int model;
        uint32_t low, high; /* a bit for each of 000-008 and 800-808 */
    } rows[] = {
        /* SFC, DFC, CACR; USP, VBR, CAAR, MSP, ISP */
        {UC_CPU_M68K_M68020, 0x007, 0x01f},
        {UC_CPU_M68K_M68030, 0x007, 0x01f},
        /* and TC, ITT0, ITT1, DTT0, DTT1; no CAAR; MMUSR, URP, SRP */
        {UC_CPU_M68K_M68040, 0x0ff, 0x0fb},
        /* and BUSCR; no MSP, ISP and MMUSR; PCR */
        {UC_CPU_M68K_M68060, 0x1ff, 0x1c3},
    };

    for (size_t i = 0; i < COUNT(rows) * 2 * 2 * 9; i++) {
        const size_t row = i / 36;
        const bool high = i / 18 % 2, to = i / 9 % 2;
        const int reg = i % 9;
        const bool there = (high ? rows[row].high : rows[row].low) >> reg & 1;
        /* movec %d1, reg or reg, %d1 */
        const uint8_t code[] = {0x4e, 0x7a + to, high ? 0x18 : 0x10, reg};
        uc_engine *uc = open_model(rows[row].model, code, sizeof(code));
        Taken taken = {0};
        uc_hook hook;

        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(taken.calls == (there ? 0 : 1) &&
                   (there || (taken.number[0] == IllegalInstruction &&
                              taken.pc[0] == Code)));
        TEST_MSG("model %d, movec %s %x: %u exceptions, the first %u at %x",
                 rows[row].model, to ? "to" : "from", (high ? 0x800 : 0) + reg,
                 taken.calls, taken.number[0], taken.pc[0]);
        OK(uc_close(uc));
    }
}

/* What a control register keeps of a value. The bits of CACR that clear the
 * caches are read as zeros. */
static void test_m68k_control_register_bits(void)
{
    static const struct {
        int model;
        uint16_t reg;
        uint32_t value, kept;
    } rows[] = {
        {UC_CPU_M68K_M68020, 0x002, 0xffffffff, 0x00000003},
        {UC_CPU_M68K_M68030, 0x002, 0xffffffff, 0x00003313},
        {UC_CPU_M68K_M68040, 0x002, 0xffffffff, 0x80008000},
        {UC_CPU_M68K_M68060, 0x002, 0xffffffff, 0xf880e000},
        {UC_CPU_M68K_M68020, 0x802, 0x12345678, 0x12345678},
        {UC_CPU_M68K_M68030, 0x802, 0x12345678, 0x12345678},
        {UC_CPU_M68K_M68060, 0x008, 0xffffffff, 0xf0000000},
        {UC_CPU_M68K_M68060, 0x808, 0x00000000, 0x04300000},
        {UC_CPU_M68K_M68060, 0x808, 0xffffffff, 0x04300083},
    };

    for (size_t i = 0; i < COUNT(rows); i++) {
        /* movec %d1, reg; movec reg, %d2 */
        const uint8_t code[] = {
            0x4e, 0x7b, 0x10 | rows[i].reg >> 8, rows[i].reg & 0xff,
            0x4e, 0x7a, 0x20 | rows[i].reg >> 8, rows[i].reg & 0xff};
        uc_engine *uc = open_model(rows[i].model, code, sizeof(code));
        uint32_t d2;

        write_reg(uc, UC_M68K_REG_D1, rows[i].value);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        d2 = read_reg(uc, UC_M68K_REG_D2);
        TEST_CHECK(d2 == rows[i].kept);
        TEST_MSG("model %d, register %x: %x of %x", rows[i].model, rows[i].reg,
                 d2, rows[i].value);
        if (rows[i].reg == 0x002) {
            write_reg(uc, UC_M68K_REG_CR_CACR, 0);
            write_reg(uc, UC_M68K_REG_CR_CACR, rows[i].value);
            TEST_CHECK(read_reg(uc, UC_M68K_REG_CR_CACR) == rows[i].kept);
        }
        OK(uc_close(uc));
    }
}

/* DFP of the 68060's PCR switches the floating-point unit off: its
 * instructions are line F exceptions. */
static void test_m68k_floating_point_off(void)
{
    enum { LineF = 11 };
    static const struct {
        const char *name;
        uint8_t code[4];
        int length;
    } rows[] = {
        {"fmove.x %fp0, %fp1", {0xf2, 0x00, 0x00, 0x80}, 4},
        {"fnop", {0xf2, 0x80, 0x00, 0x00}, 4},
    };

    for (size_t i = 0; i < 2 * COUNT(rows); i++) {
        const bool off = i % 2;
        const int length = rows[i / 2].length;
        uint8_t code[8] = {0x4e, 0x7b, 0x18, 0x08}; /* movec %d1, %pcr */
        Taken taken = {0};
        uc_engine *uc;
        uc_hook hook;

        memcpy(code + 4, rows[i / 2].code, length);
        uc = open_model(UC_CPU_M68K_M68060, code, sizeof(code));
        write_reg(uc, UC_M68K_REG_A0, Data);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        /* on, and then on or off: the same code is right for both */
        write_reg(uc, UC_M68K_REG_D1, 0);
        OK(uc_emu_start(uc, Code, Code + 4 + length, 0, 0));
        TEST_CHECK(taken.calls == 0);
        write_reg(uc, UC_M68K_REG_D1, off ? 2 : 0);
        OK(uc_emu_start(uc, Code, Code + 4 + length, 0, 0));
        TEST_CHECK(taken.calls == off && (!off || (taken.number[0] == LineF &&
                                                   taken.pc[0] == Code + 4)));
        TEST_MSG("%s, FPU %s: %u exceptions, the first %u at %x",
                 rows[i / 2].name, off ? "off" : "on", taken.calls,
                 taken.number[0], taken.pc[0]);
        OK(uc_close(uc));
    }
}

/* The vector base register has a name in the API, which knew nothing of it. */
static void test_m68k_vector_base(void)
{
    /* movec %vbr, %d2; movec %d1, %vbr */
    static const uint8_t code[] = {0x4e, 0x7a, 0x28, 0x01,
                                   0x4e, 0x7b, 0x18, 0x01};
    uc_engine *uc = open_model(UC_CPU_M68K_M68040, code, sizeof(code));

    write_reg(uc, UC_M68K_REG_CR_VBR, 0x1234);
    write_reg(uc, UC_M68K_REG_D1, 0x5678);
    TEST_CHECK(read_reg(uc, UC_M68K_REG_CR_VBR) == 0x1234);
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_M68K_REG_D2) == 0x1234);
    TEST_CHECK(read_reg(uc, UC_M68K_REG_CR_VBR) == 0x5678);
    OK(uc_close(uc));
}

/* The start-up code of a ColdFire says where its memories and peripherals
 * are, with registers that can only be written. */
static void test_m68k_coldfire_base_registers(void)
{
    static const int models[] = {UC_CPU_M68K_M5206, UC_CPU_M68K_M5208,
                                 UC_CPU_M68K_CFV4E, UC_CPU_M68K_ANY};
    static const uint8_t regs[] = {0x00, 0x01, 0x04, 0x05, 0x0d, 0x0e, 0x0f};

    for (size_t i = 0; i < COUNT(models) * COUNT(regs); i++) {
        /* movec %d1, reg; moveq #7, %d0 */
        const uint8_t code[] = {0x4e, 0x7b, 0x1c, regs[i % COUNT(regs)],
                                0x70, 0x07};
        uc_engine *uc = open_model(models[i / COUNT(regs)], code, sizeof(code));
        uc_err err;

        write_reg(uc, UC_M68K_REG_D1, 0x20000001);
        err = uc_emu_start(uc, Code, Code + sizeof(code), 0, 0);
        TEST_CHECK(err == UC_ERR_OK && read_reg(uc, UC_M68K_REG_D0) == 7);
        TEST_MSG("model %d, register c%02x: %s", models[i / COUNT(regs)],
                 code[3], uc_strerror(err));
        OK(uc_close(uc));
    }
}

enum { Trace = 9, T1 = 0x8000, T0 = 0x4000 };

/* The exceptions of a run, which the hook lets go on */
static uc_err run_traced(uc_engine *uc, size_t length, Taken *taken)
{
    uc_hook hook;
    uc_err err;

    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, taken, 1, 0));
    err = uc_emu_start(uc, Code, Code + length, 0, 200);
    OK(uc_hook_del(uc, hook));
    return err;
}

static bool traced_at(const Taken *taken, const uint8_t *offsets,
                      unsigned count)
{
    bool right = taken->calls == count;

    for (unsigned i = 0; right && i < count; i++) {
        right = taken->number[i] == Trace && taken->pc[i] == Code + offsets[i];
    }
    return right;
}

/* The trace exception comes behind each instruction that began with T1 set,
 * or, with T0, behind those that change the flow. PC is the next
 * instruction. The hook takes the place of the handler: SR stays. */
static void test_m68k_trace_program(void)
{
    static const uint8_t code[] = {
        0x70, 0x01,             /* 00 moveq #1, %d0 */
        0x60, 0x02,             /* 02 bra.s 06 */
        0x4e, 0x75,             /* 04 rts */
        0x61, 0x08,             /* 06 bsr.s 10 */
        0x51, 0xc8, 0x00, 0x04, /* 08 dbf %d0, 0e */
        0x4e, 0x75,             /* 0c rts */
        0x60, 0x02,             /* 0e bra.s 12 */
        0x4e, 0x75,             /* 10 rts */
        0x46, 0xfc, 0x27, 0x00, /* 12 move.w #0x2700, %sr */
        0x72, 0x02,             /* 16 moveq #2, %d1 */
    };
    static const uint8_t every[] = {0x02, 0x06, 0x10, 0x08, 0x0e, 0x12, 0x16};
    static const struct {
        int model;
        bool flow;
    } rows[] = {
        {UC_CPU_M68K_M68000, false}, {UC_CPU_M68K_M68020, false},
        {UC_CPU_M68K_M68030, false}, {UC_CPU_M68K_M68040, false},
        {UC_CPU_M68K_M68060, false}, {UC_CPU_M68K_M68020, true},
        {UC_CPU_M68K_M68030, true},  {UC_CPU_M68K_M68040, true},
    };

    for (size_t i = 0; i < 2 * COUNT(rows); i++) {
        const bool counted = i % 2;
        const bool flow = rows[i / 2].flow;
        uc_engine *uc = open_model(rows[i / 2].model, code, sizeof(code));
        const uint32_t sr = Supervisor | (flow ? T0 : T1);
        Taken taken = {0};
        uint32_t d1;

        /* The same block without a trace before */
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        write_reg(uc, UC_M68K_REG_D1, 0);
        write_reg(uc, UC_M68K_REG_SR, sr);
        if (counted) {
            uint32_t pc = Code;
            uc_hook hook;

            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &taken, 1,
                           0));
            for (int step = 0; step < 8; step++) {
                OK(uc_emu_start(uc, pc, Code + sizeof(code), 0, 1));
                pc = read_reg(uc, UC_M68K_REG_PC);
            }
        } else {
            OK(run_traced(uc, sizeof(code), &taken));
        }
        d1 = read_reg(uc, UC_M68K_REG_D1);
        TEST_CHECK(d1 == 2 && traced_at(&taken, every + flow, 7 - flow));
        TEST_MSG("model %d, SR %x, %s: %u exceptions, %u at %x, %u at %x, "
                 "%u at %x; D1 %x",
                 rows[i / 2].model, sr, counted ? "step by step" : "one run",
                 taken.calls, taken.number[0], taken.pc[0], taken.number[1],
                 taken.pc[1], taken.number[2], taken.pc[2], d1);
        OK(uc_close(uc));
    }
}

/* What a trace of the changes of flow tells of */
static void test_m68k_trace_flow(void)
{
    static const struct {
        const char *name;
        uint8_t code[6];
        uint8_t length;
        uint8_t next; /* where the program goes on */
        bool m68020, m68040;
    } rows[] = {
        {"moveq #1, %d1", {0x72, 0x01}, 2, 2, false, false},
        {"bset #0, (%a0)", {0x08, 0xd0, 0, 0}, 4, 4, false, false},
        {"move.w %d1, %ccr", {0x44, 0xc1}, 2, 2, false, false},
        {"move.w %sr, %d1", {0x40, 0xc1}, 2, 2, false, false},
        {"trapf", {0x51, 0xfc}, 2, 2, false, false},
        {"beq.s not taken", {0x67, 0x02}, 2, 2, false, false},
        {"bne.s taken", {0x66, 0x02}, 2, 4, true, true},
        {"bne.w to the next", {0x66, 0x00, 0, 2}, 4, 4, true, true},
        {"bra.w", {0x60, 0x00, 0, 4}, 4, 6, true, true},
        {"bsr.s", {0x61, 0x02}, 2, 4, true, true},
        {"dbf taken", {0x51, 0xc8, 0, 6}, 4, 8, true, true},
        {"dbt not taken", {0x50, 0xc8, 0, 6}, 4, 4, false, false},
        {"jmp (%a2)", {0x4e, 0xd2}, 2, 0x40, true, true},
        {"jsr (%a2)", {0x4e, 0x92}, 2, 0x40, true, true},
        {"rts", {0x4e, 0x75}, 2, 0x40, true, true},
        {"rtd #4", {0x4e, 0x74, 0, 4}, 4, 0x40, true, true},
        {"ori.w #0, %sr", {0x00, 0x7c, 0, 0}, 4, 4, true, true},
        {"andi.w #-1, %sr", {0x02, 0x7c, 0xff, 0xff}, 4, 4, true, true},
        {"eori.w #0, %sr", {0x0a, 0x7c, 0, 0}, 4, 4, true, true},
        {"move.w %d1, %sr", {0x46, 0xc1}, 2, 2, true, true},
        {"fadd.x %fp0, %fp1", {0xf2, 0x00, 0x00, 0xa2}, 4, 4, false, false},
        {"fnop", {0xf2, 0x80, 0, 0}, 4, 4, false, false},
        {"fbt taken", {0xf2, 0x8f, 0, 4}, 4, 6, true, true},
        {"fdbf taken", {0xf2, 0x48, 0, 0, 0, 4}, 6, 8, true, true},
        /* more of the 68040 */
        {"fdbt not taken", {0xf2, 0x48, 0, 15, 0, 4}, 6, 6, false, true},
        {"fmove.l %fpcr, %d0", {0xf2, 0x00, 0xb0, 0}, 4, 4, false, true},
        {"fmovem.x %fp0, (%a0)", {0xf2, 0x10, 0xf0, 0x80}, 4, 4, false, true},
        {"nop", {0x4e, 0x71}, 2, 2, false, true},
        {"movec %vbr, %d1", {0x4e, 0x7a, 0x18, 0x01}, 4, 4, false, true},
        {"move %usp, %a1", {0x4e, 0x69}, 2, 2, false, true},
        {"moves.l (%a0), %d1", {0x0e, 0x90, 0x10, 0}, 4, 4, false, true},
        {"cas.l %d1, %d2, (%a0)", {0x0e, 0xd0, 0, 0x81}, 4, 4, false, true},
        {"cas2.l", {0x0e, 0xfc, 0x80, 0x40, 0x90, 0x80}, 6, 6, false, true},
    };
    static const int models[] = {UC_CPU_M68K_M68020, UC_CPU_M68K_M68030,
                                 UC_CPU_M68K_M68040};

    for (size_t i = 0; i < COUNT(rows) * COUNT(models) * 2; i++) {
        const size_t row = i / 2 / COUNT(models);
        const int model = models[i / 2 % COUNT(models)];
        const bool every = i % 2;
        const bool traced =
            every ||
            (model == UC_CPU_M68K_M68040 ? rows[row].m68040 : rows[row].m68020);
        const uint32_t sr = Supervisor | (every ? T1 : T0);
        uc_engine *uc = open_model(model, rows[row].code, rows[row].length);
        Taken taken = {0};
        uc_err err;

        write_reg(uc, UC_M68K_REG_D0, 5);
        write_reg(uc, UC_M68K_REG_D1, sr);
        write_reg(uc, UC_M68K_REG_A0, Data);
        write_reg(uc, UC_M68K_REG_A1, Data + 0x10);
        write_reg(uc, UC_M68K_REG_A2, Code + 0x40);
        write_long(uc, Stack + 0x100, Code + 0x40);
        write_reg(uc, UC_M68K_REG_SR, sr);
        err = run_traced(uc, rows[row].next, &taken);
        TEST_CHECK(err == UC_ERR_OK &&
                   traced_at(&taken, &rows[row].next, traced));
        TEST_MSG("model %d, SR %x, %s: %s, %u exceptions, the first %u at %x",
                 model, sr, rows[row].name, uc_strerror(err), taken.calls,
                 taken.number[0], taken.pc[0]);
        OK(uc_close(uc));
    }
}

/* A STOP that is traced does not stop. On the 68040 T0 traces it too. */
static void test_m68k_trace_stop(void)
{
    /* stop #0x2700; moveq #7, %d1 */
    static const uint8_t code[] = {0x4e, 0x72, 0x27, 0x00, 0x72, 0x07};
    static const uint8_t behind = 4;
    static const struct {
        int model;
        uint32_t trace;
        bool traced;
    } rows[] = {
        {UC_CPU_M68K_M68000, 0, false},  {UC_CPU_M68K_M68000, T1, true},
        {UC_CPU_M68K_M68020, T0, false}, {UC_CPU_M68K_M68020, T1, true},
        {UC_CPU_M68K_M68030, T0, false}, {UC_CPU_M68K_M68030, T1, true},
        {UC_CPU_M68K_M68040, T0, true},  {UC_CPU_M68K_M68040, T1, true},
        {UC_CPU_M68K_M68060, 0, false},  {UC_CPU_M68K_M68060, T1, true},
    };

    for (size_t i = 0; i < COUNT(rows); i++) {
        uc_engine *uc = open_model(rows[i].model, code, sizeof(code));
        Taken taken = {0};
        uint32_t d1;

        write_reg(uc, UC_M68K_REG_SR, Supervisor | rows[i].trace);
        OK(run_traced(uc, sizeof(code), &taken));
        d1 = read_reg(uc, UC_M68K_REG_D1);
        TEST_CHECK(d1 == (rows[i].traced ? 7 : 0) &&
                   traced_at(&taken, &behind, rows[i].traced));
        TEST_MSG("model %d, trace %x: %u exceptions, the first %u at %x, D1 %x",
                 rows[i].model, rows[i].trace, taken.calls, taken.number[0],
                 taken.pc[0], d1);
        OK(uc_close(uc));
    }
}

/* An instruction that takes an exception of its own is not traced behind it,
 * and without a hook the run ends with the first trace exception. */
static void test_m68k_trace_and_other_exceptions(void)
{
    enum { Trap = 32, ZeroDivide = 5 };
    /* trap #0; divu.w %d2, %d0; moveq #7, %d1 */
    static const uint8_t code[] = {0x4e, 0x40, 0x80, 0xc2, 0x72, 0x07};
    uc_engine *uc = open_model(UC_CPU_M68K_M68040, code, sizeof(code));
    Taken taken = {0};

    write_reg(uc, UC_M68K_REG_SR, Supervisor | T1);
    OK(run_traced(uc, sizeof(code), &taken));
    TEST_CHECK(taken.calls == 3 && taken.number[0] == Trap &&
               taken.pc[0] == Code + 2 && taken.number[1] == ZeroDivide &&
               taken.pc[1] == Code + 4 && taken.number[2] == Trace &&
               taken.pc[2] == Code + 6);
    TEST_MSG("%u exceptions: %u at %x, %u at %x, %u at %x", taken.calls,
             taken.number[0], taken.pc[0], taken.number[1], taken.pc[1],
             taken.number[2], taken.pc[2]);

    write_reg(uc, UC_M68K_REG_D1, 0);
    uc_assert_err(UC_ERR_EXCEPTION,
                  uc_emu_start(uc, Code + 4, Code + 0x20, 0, 0));
    TEST_CHECK(read_reg(uc, UC_M68K_REG_PC) == Code + 6);
    TEST_CHECK(read_reg(uc, UC_M68K_REG_D1) == 7);
    OK(uc_close(uc));
}

/* INTOUCH came with ISA_B and shares its word with a reserved form of CPUSHL,
 * not with FRESTORE. WDDATA is for a user's program too. */
static void test_m68k_coldfire_line_f(void)
{
    enum { Privilege = 8, LineF = 11 };
    static const int models[] = {UC_CPU_M68K_M5206, UC_CPU_M68K_M5208,
                                 UC_CPU_M68K_CFV4E};
    static const struct {
        const char *name;
        uint8_t code[2];
        uint8_t exception[3]; /* of each model for the supervisor */
        uint8_t user;         /* and of the one that has it for a user */
        int step;             /* of A3 */
    } rows[] = {
        {"intouch (%a3)", {0xf4, 0x2b}, {LineF, LineF, 0}, Privilege, 0},
        {"cpushl %dc, (%a3)", {0xf4, 0x6b}, {0, 0, 0}, Privilege, 0},
        {"cpushl %ic, (%a3)", {0xf4, 0xab}, {0, 0, 0}, Privilege, 0},
        {"cpushl %bc, (%a3)", {0xf4, 0xeb}, {0, 0, 0}, Privilege, 0},
        {"wddata.b (%a3)", {0xfb, 0x13}, {0, 0, 0}, 0, 0},
        {"wddata.w (%a3)+", {0xfb, 0x5b}, {0, 0, 0}, 0, 2},
        {"wddata.l -(%a3)", {0xfb, 0xa3}, {0, 0, 0}, 0, -4},
        {"wddata.b %d3", {0xfb, 0x03}, {LineF, LineF, LineF}, LineF, 0},
    };

    for (size_t i = 0; i < COUNT(rows) * 3 * 2; i++) {
        const size_t row = i / 6, model = i / 2 % 3;
        const bool user = i & 1;
        uint32_t want = rows[row].exception[model];
        uc_engine *uc = open_model(models[model], rows[row].code, 2);
        Taken taken = {0};
        uint32_t a3;
        uc_hook hook;

        if (user) {
            write_reg(uc, UC_M68K_REG_SR, 0);
            want = want ? want : rows[row].user;
        }
        write_reg(uc, UC_M68K_REG_A3, Data + 0x80);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
        a3 = read_reg(uc, UC_M68K_REG_A3);
        TEST_CHECK(taken.calls == (want != 0) && taken.number[0] == want &&
                   a3 == Data + 0x80 + (want ? 0 : rows[row].step));
        TEST_MSG("model %d, user %d, %s: %u exceptions, the first %u, A3 %x",
                 models[model], user, rows[row].name, taken.calls,
                 taken.number[0], a3);

        if (rows[row].code[0] == 0xfb && !want) {
            /* The operand is fetched. */
            write_reg(uc, UC_M68K_REG_A3, 0x1000);
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(uc, Code, Code + 2, 0, 0));
        }
        OK(uc_close(uc));
    }
}

/* FMOVE and FMOVEM of the control registers from immediate data, to (An)+ and
 * from -(An), and which operands the models have. A list without a register
 * moves FPIAR. */
static void test_m68k_control_register_moves(void)
{
    enum { LineF = 11, At = Data + 0x20 };
    static const struct {
        const char *name;
        uint8_t code[16];
        uint8_t length;
        bool m68040, coldfire;
        uint32_t fpcr, fpsr, fpiar; /* what the 68040 has then */
        int step;                   /* of A0 */
    } rows[] = {
        {"fmove.l #0x20, %fpcr",
         {0xf2, 0x3c, 0x90, 0, 0, 0, 0, 0x20},
         8,
         true,
         false,
         0x20,
         2,
         3,
         0},
        {"fmove.l #0x05000008, %fpsr",
         {0xf2, 0x3c, 0x88, 0, 5, 0, 0, 8},
         8,
         true,
         false,
         1,
         0x05000008,
         3,
         0},
        {"fmovem.l #0x20, #0x05000008, #0x12345678, %fpcr/%fpsr/%fpiar",
         {0xf2, 0x3c, 0x9c, 0, 0, 0, 0, 0x20, 5, 0, 0, 8, 0x12, 0x34, 0x56,
          0x78},
         16,
         true,
         false,
         0x20,
         0x05000008,
         0x12345678,
         0},
        {"fmove.l %fpcr, #...",
         {0xf2, 0x3c, 0xb0, 0, 0, 0, 0, 0},
         8,
         false,
         false,
         0,
         0,
         0,
         0},
        {"fmove.l %fpiar, (%a0)+",
         {0xf2, 0x18, 0xa4, 0},
         4,
         true,
         true,
         1,
         2,
         3,
         4},
        {"fmovem.l %fpcr/%fpsr, (%a0)+",
         {0xf2, 0x18, 0xb8, 0},
         4,
         true,
         false,
         1,
         2,
         3,
         8},
        {"fmove.l -(%a0), %fpsr",
         {0xf2, 0x20, 0x88, 0},
         4,
         true,
         true,
         1,
         0x77000003,
         3,
         -4},
        {"fmovem.l -(%a0), %fpcr/%fpiar",
         {0xf2, 0x20, 0x94, 0},
         4,
         true,
         false,
         0x20,
         2,
         0x77000003,
         -8},
        {"fmovem.l %fpcr/%fpsr/%fpiar, -(%a0)",
         {0xf2, 0x20, 0xbc, 0},
         4,
         true,
         false,
         1,
         2,
         3,
         -12},
        {"no register, (%a0)",
         {0xf2, 0x10, 0x80, 0},
         4,
         true,
         false,
         1,
         2,
         0x44000004,
         0},
        {"no register, %d0",
         {0xf2, 0x00, 0x80, 0},
         4,
         true,
         false,
         1,
         2,
         0x99,
         0},
        {"fmovem.l %d0, %fpcr/%fpsr",
         {0xf2, 0x00, 0x98, 0},
         4,
         false,
         false,
         0,
         0,
         0,
         0},
        {"fmove.l %a1, %fpcr",
         {0xf2, 0x09, 0x90, 0},
         4,
         false,
         false,
         0,
         0,
         0,
         0},
        {"fmove.l %a1, %fpiar",
         {0xf2, 0x09, 0x84, 0},
         4,
         true,
         true,
         1,
         2,
         0x88,
         0},
        {"fmove.l 4(%a0), %fpcr",
         {0xf2, 0x28, 0x90, 0, 0, 4},
         6,
         true,
         true,
         0x50,
         2,
         3,
         0},
        {"fmove.l 4(%a0,%d1.l), %fpcr",
         {0xf2, 0x30, 0x90, 0, 0x18, 4},
         6,
         true,
         false,
         0x50,
         2,
         3,
         0},
        {"fmove.l %fpcr, 4(%pc)",
         {0xf2, 0x3a, 0xb0, 0, 0, 4},
         6,
         false,
         false,
         0,
         0,
         0,
         0},
    };
    static const uint32_t data[] = {0x11000001, 0x20,      0x77000003,
                                    0x44000004, 0x50,      0x66000006,
                                    0x77000007, 0x88000008};

    for (size_t i = 0; i < COUNT(rows) * 2; i++) {
        const size_t row = i / 2;
        const bool coldfire = i & 1;
        const bool valid = coldfire ? rows[row].coldfire : rows[row].m68040;
        uc_engine *uc =
            open_model(coldfire ? UC_CPU_M68K_CFV4E : UC_CPU_M68K_M68040,
                       rows[row].code, rows[row].length);
        uint32_t fpcr, fpsr, fpiar, a0, stored;
        Taken taken = {0};
        uc_hook hook;

        for (size_t j = 0; j < COUNT(data); j++) {
            write_long(uc, At - 12 + 4 * j, data[j]);
        }
        write_reg(uc, UC_M68K_REG_FPCR, 1);
        write_reg(uc, UC_M68K_REG_FPSR, 2);
        write_reg(uc, UC_M68K_REG_FPIAR, 3);
        write_reg(uc, UC_M68K_REG_A0, At);
        write_reg(uc, UC_M68K_REG_A1, 0x88);
        write_reg(uc, UC_M68K_REG_D0, 0x99);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, Code, Code + rows[row].length, 0, 0));
        fpcr = read_reg(uc, UC_M68K_REG_FPCR);
        fpsr = read_reg(uc, UC_M68K_REG_FPSR);
        fpiar = read_reg(uc, UC_M68K_REG_FPIAR);
        a0 = read_reg(uc, UC_M68K_REG_A0);
        if (!valid) {
            TEST_CHECK(taken.calls == 1 && taken.number[0] == LineF &&
                       taken.pc[0] == Code && fpcr == 1 && fpsr == 2 &&
                       fpiar == 3 && a0 == At);
        } else {
            TEST_CHECK(taken.calls == 0 && fpcr == rows[row].fpcr &&
                       fpsr == rows[row].fpsr && fpiar == rows[row].fpiar &&
                       a0 == At + (uint32_t)rows[row].step);
        }
        TEST_MSG("coldfire %d, %s: %u exceptions, the first %u; FPCR %x, "
                 "FPSR %x, FPIAR %x, A0 %x",
                 coldfire, rows[row].name, taken.calls, taken.number[0], fpcr,
                 fpsr, fpiar, a0);

        if (valid && rows[row].code[2] >= 0xa0) {
            /* a store: 1, 2 and 3 of the list in this order */
            const uint8_t list = rows[row].code[2] >> 2 & 7;
            uint32_t at = rows[row].step < 0 ? a0 : At;

            for (int reg = 0; reg < 3; reg++) {
                if (list & (4 >> reg)) {
                    stored = read_long(uc, at);
                    TEST_CHECK(stored == reg + 1u);
                    TEST_MSG("%s: %x at %x", rows[row].name, stored, at);
                    at += 4;
                }
            }
        }
        OK(uc_close(uc));
    }
}

enum {
    CcN = 0x08000000,
    CcZ = 0x04000000,
    CcI = 0x02000000,
    CcA = 0x01000000,
    CcAll = 0x0f000000,
    Invalid = 0x80
};

/* The register API takes two host-order fields with no padding. */
static void pack_fp(uint8_t *b, uint64_t mantissa, uint16_t exponent)
{
    memcpy(b, &mantissa, sizeof(mantissa));
    memcpy(b + sizeof(mantissa), &exponent, sizeof(exponent));
}

static void write_fp(uc_engine *uc, int n, uint64_t mantissa, uint16_t exponent)
{
    uint8_t b[10];

    pack_fp(b, mantissa, exponent);
    OK(uc_reg_write(uc, UC_M68K_REG_FP0 + n, b));
}

/* FMOVE of a floating-point register to an integer: what does not fit, what a
 * NaN becomes, the part of a data register that it writes, and the condition
 * codes, which stay. */
static void test_m68k_fmove_to_integers(void)
{
    static const int models[] = {UC_CPU_M68K_M68020, UC_CPU_M68K_M68040,
                                 UC_CPU_M68K_M68060, UC_CPU_M68K_CFV4E};
    static const struct {
        const char *name;
        uint64_t mantissa;
        uint16_t exponent;
        uint32_t value[3]; /* as a byte, a word and a long word */
        bool invalid[3];
        uint32_t coldfire[3]; /* where it differs */
    } rows[] = {
        {"100", 0xc800000000000000, 0x4005, {0x64, 0x64, 0x64}, {0}, {0}},
        {"-100",
         0xc800000000000000,
         0xc005,
         {0x9c, 0xff9c, 0xffffff9c},
         {0},
         {0}},
        {"127.5", 0xff00000000000000, 0x4005, {0x7f, 0x80, 0x80}, {true}, {0}},
        {"-128.25",
         0x8040000000000000,
         0xc006,
         {0x80, 0xff80, 0xffffff80},
         {0},
         {0}},
        {"1000", 0xfa00000000000000, 0x4008, {0x7f, 0x3e8, 0x3e8}, {true}, {0}},
        {"-1000",
         0xfa00000000000000,
         0xc008,
         {0x80, 0xfc18, 0xfffffc18},
         {true},
         {0}},
        {"1e5",
         0xc350000000000000,
         0x400f,
         {0x7f, 0x7fff, 0x186a0},
         {true, true},
         {0}},
        {"-3e9",
         0xb2d05e0000000000,
         0xc01e,
         {0x80, 0x8000, 0x80000000},
         {true, true, true},
         {0}},
        {"infinity",
         0,
         0x7fff,
         {0x7f, 0x7fff, 0x7fffffff},
         {true, true, true},
         {0}},
        {"-infinity",
         0,
         0xffff,
         {0x80, 0x8000, 0x80000000},
         {true, true, true},
         {0}},
        {"a NaN",
         0xc123456789abcdef,
         0x7fff,
         {0xc1, 0xc123, 0xc1234567},
         {true, true, true},
         {0xff, 0xffff, 0xffffffff}},
        {"a signaling NaN",
         0x8123456789abcdef,
         0xffff,
         {0xc1, 0xc123, 0xc1234567},
         {true, true, true},
         {0xff, 0xffff, 0xffffffff}},
    };
    static const uint32_t mask[] = {0xff, 0xffff, 0xffffffff};
    static const uint8_t format[] = {0x78, 0x70, 0x60};

    for (size_t i = 0; i < COUNT(rows) * COUNT(models) * 3 * 2; i++) {
        const int size = i % 3, model = models[i / 3 % 4];
        const bool memory = i / 12 % 2;
        const size_t row = i / 24;
        /* fmove.b/.w/.l %fp0, %d1 or (%a0) */
        const uint8_t code[] = {0xf2, memory ? 0x10 : 0x01, format[size], 0};
        uc_engine *uc = open_model(model, code, sizeof(code));
        const uint32_t before = 0x11223344;
        uint32_t want = rows[row].value[size], got, fpsr;

        if (model == UC_CPU_M68K_CFV4E && rows[row].coldfire[0]) {
            want = rows[row].coldfire[size];
        }
        if (memory) {
            const int shift = size == 0 ? 24 : size == 1 ? 16 : 0;

            want = want << shift | (before & ~(mask[size] << shift));
        } else {
            want |= before & ~mask[size];
        }
        write_fp(uc, 0, rows[row].mantissa, rows[row].exponent);
        write_reg(uc, UC_M68K_REG_FPSR, CcZ | CcA);
        write_reg(uc, UC_M68K_REG_D1, before);
        write_reg(uc, UC_M68K_REG_A0, Data);
        write_long(uc, Data, before);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        got = memory ? read_long(uc, Data) : read_reg(uc, UC_M68K_REG_D1);
        fpsr = read_reg(uc, UC_M68K_REG_FPSR);
        TEST_CHECK(got == want && (fpsr & CcAll) == (CcZ | CcA) &&
                   !!(fpsr & Invalid) == rows[row].invalid[size]);
        TEST_MSG("model %d, %s, size %d, %s: %x and FPSR %x, not %x", model,
                 rows[row].name, size, memory ? "memory" : "register", got,
                 fpsr, want);
        OK(uc_close(uc));
    }
}

/* A branch behind a compare and a store takes the way of the compare. */
static void test_m68k_fmove_keeps_condition_codes(void)
{
    /* fcmp.x %fp1, %fp0; fmove %fp2, (%a0); fsgt %d0 */
    uint8_t code[] = {0xf2, 0x00, 0x04, 0x38, 0xf2, 0x10,
                      0x61, 0x00, 0xf2, 0x40, 0x00, 0x12};
    static const uint8_t formats[] = {0x61, 0x65, 0x69, 0x75}; /* l s x d */

    for (size_t i = 0; i < COUNT(formats); i++) {
        uc_engine *uc;
        uint32_t d0;

        code[6] = formats[i];
        uc = open_model(UC_CPU_M68K_M68040, code, sizeof(code));
        write_fp(uc, 0, 0x8000000000000000, 0x4000); /* 2 > 1 */
        write_fp(uc, 1, 0x8000000000000000, 0x3fff);
        write_fp(uc, 2, 0x8000000000000000, 0xbfff); /* -1 is stored */
        write_reg(uc, UC_M68K_REG_A0, Data);
        write_reg(uc, UC_M68K_REG_D0, 0);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        d0 = read_reg(uc, UC_M68K_REG_D0);
        TEST_CHECK(d0 == 0xff);
        TEST_MSG("format %x: %x", formats[i], d0);
        OK(uc_close(uc));
    }
}

/* FCMP: N of two operands that are equal, and quiet NaNs */
static void test_m68k_fcmp_flags(void)
{
    static const uint8_t code[] = {0xf2, 0x00, 0x04, 0x38}; /* fcmp fp1, fp0 */
    static const uint64_t one = 0x8000000000000000, quiet = 0xc000000000000000;
    static const struct {
        const char *name;
        uint64_t dest_mantissa;
        uint16_t dest_exponent, src_exponent;
        uint64_t src_mantissa;
        uint32_t cc, cc_68040;
        bool invalid;
    } rows[] = {
        {"1, 1", one, 0x3fff, 0x3fff, one, CcZ, CcZ, false},
        {"-1, -1", one, 0xbfff, 0xbfff, one, CcZ, CcZ, false},
        {"-1, 1", one, 0xbfff, 0x3fff, one, CcN, CcN, false},
        {"0, -0", 0, 0, 0x8000, 0, CcZ, CcZ, false},
        {"-0, 0", 0, 0x8000, 0, 0, CcN | CcZ, CcN | CcZ, false},
        {"-0, -1", 0, 0x8000, 0xbfff, one, 0, 0, false},
        {"infinity, infinity", 0, 0x7fff, 0x7fff, 0, CcZ, CcZ, false},
        {"-infinity, -infinity", 0, 0xffff, 0xffff, 0, CcN | CcZ, CcN | CcZ,
         false},
        {"-infinity, 1", 0, 0xffff, 0x3fff, one, CcN, CcN, false},
        {"a NaN, 1", quiet, 0x7fff, 0x3fff, one, CcA, CcA, false},
        {"-1, a NaN", one, 0xbfff, 0x7fff, quiet, CcA, CcA, false},
        {"1, a negative NaN", one, 0x3fff, 0xffff, quiet, CcA, CcN | CcA,
         false},
        {"a signaling NaN, 1", one | 1, 0x7fff, 0x3fff, one, CcA, CcA, true},
    };

    for (size_t i = 0; i < COUNT(rows) * 2; i++) {
        const size_t row = i / 2;
        const int model = i & 1 ? UC_CPU_M68K_M68060 : UC_CPU_M68K_M68040;
        const uint32_t cc = i & 1 ? rows[row].cc : rows[row].cc_68040;
        uc_engine *uc = open_model(model, code, sizeof(code));
        uint32_t fpsr;

        write_fp(uc, 0, rows[row].dest_mantissa, rows[row].dest_exponent);
        write_fp(uc, 1, rows[row].src_mantissa, rows[row].src_exponent);
        write_reg(uc, UC_M68K_REG_FPSR, CcI);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        fpsr = read_reg(uc, UC_M68K_REG_FPSR);
        TEST_CHECK((fpsr & CcAll) == cc &&
                   !!(fpsr & Invalid) == rows[row].invalid);
        TEST_MSG("model %d, %s: FPSR %x", model, rows[row].name, fpsr);
        OK(uc_close(uc));
    }
}

/* The operands that the moves of the unit do not take, and those they do */
static void test_m68k_fmove_operands(void)
{
    enum { LineF = 11, DataType = 55 };
    static const struct {
        const char *name;
        uint8_t code[6];
        uint8_t length;
        uint8_t m68040, coldfire; /* the exception */
        int step;                 /* of A0 or A7 */
    } rows[] = {
        {"fmove.p %fp0, (%a0){%d1}",
         {0xf2, 0x10, 0x7c, 0x10},
         4,
         DataType,
         DataType,
         0},
        {"fmove.p %fp0, %d0{%d1}",
         {0xf2, 0x00, 0x7c, 0x10},
         4,
         LineF,
         LineF,
         0},
        {"fmovecr #0, %fp0", {0xf2, 0x00, 0x5c, 0x00}, 4, 0, LineF, 0},
        {"fmovecr with %d1", {0xf2, 0x01, 0x5c, 0x00}, 4, LineF, LineF, 0},
        {"fmovem -(%a0), %fp0-%fp1",
         {0xf2, 0x20, 0xd0, 0xc0},
         4,
         LineF,
         LineF,
         0},
        {"fmovem %fp0-%fp1, (%a0)+",
         {0xf2, 0x18, 0xf0, 0xc0},
         4,
         LineF,
         LineF,
         0},
        {"fmovem %fp0-%fp1, 4(%pc)",
         {0xf2, 0x3a, 0xf0, 0xc0, 0, 4},
         6,
         LineF,
         LineF,
         0},
        {"fmovem 4(%pc), %fp0-%fp1",
         {0xf2, 0x3a, 0xd0, 0xc0, 0, 4},
         6,
         0,
         0,
         0},
        {"fmovem (%a0)+, %fp0-%fp1", {0xf2, 0x18, 0xd0, 0xc0}, 4, 0, LineF, 24},
        {"fmovem %fp0-%fp1, -(%a0)",
         {0xf2, 0x20, 0xe0, 0x03},
         4,
         0,
         LineF,
         -24},
        {"fmovem (%a0), %fp0-%fp1", {0xf2, 0x10, 0xd0, 0xc0}, 4, 0, 0, 0},
        {"fmovem (%a0), nothing", {0xf2, 0x10, 0xd0, 0x00}, 4, 0, LineF, 0},
        {"fmove.b (%a7)+, %fp0", {0xf2, 0x1f, 0x58, 0x00}, 4, 0, 0, 2},
        {"fmove.b (%a0)+, %fp0", {0xf2, 0x18, 0x58, 0x00}, 4, 0, 0, 1},
        {"fmove.b %fp0, -(%a7)", {0xf2, 0x27, 0x78, 0x00}, 4, 0, 0, -2},
    };

    for (size_t i = 0; i < COUNT(rows) * 2; i++) {
        const size_t row = i / 2;
        const bool coldfire = i & 1;
        const uint32_t want = coldfire ? rows[row].coldfire : rows[row].m68040;
        const int reg = (rows[row].code[1] & 7) == 7 && rows[row].code[1] < 0x38
                            ? UC_M68K_REG_A7
                            : UC_M68K_REG_A0;
        uc_engine *uc =
            open_model(coldfire ? UC_CPU_M68K_CFV4E : UC_CPU_M68K_M68040,
                       rows[row].code, rows[row].length);
        int step = want ? 0 : rows[row].step;
        Taken taken = {0};
        uint32_t address;
        uc_hook hook;

        if (coldfire && reg == UC_M68K_REG_A7) {
            step /= 2; /* A7 is a register like the others. */
        }
        write_reg(uc, UC_M68K_REG_A7, Data + 0x80);
        write_reg(uc, UC_M68K_REG_A0, Data + 0x80);
        write_reg(uc, UC_M68K_REG_D1, 0);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, Code, Code + rows[row].length, 0, 0));
        address = read_reg(uc, reg);
        TEST_CHECK(taken.calls == (want != 0) && taken.number[0] == want &&
                   address == Data + 0x80 + (uint32_t)step);
        TEST_MSG("coldfire %d, %s: %u exceptions, the first %u; the address "
                 "register changed by %d",
                 coldfire, rows[row].name, taken.calls, taken.number[0],
                 (int)(address - Data - 0x80));
        OK(uc_close(uc));
    }
}

/* The state frames of the models with a floating-point unit */
enum { LineFEmulator = 11, FormatError = 14, Fpsr = 0x0f0000f8 };

static const struct FrameRow {
    int model;
    uint8_t length; /* of an idle frame */
    uint8_t null;   /* and of a null frame */
    uint32_t idle;  /* the first long word of an idle frame */
    uint32_t bad;   /* and one that the model does not know */
    bool steps;     /* fsave -(An), frestore (An)+ */
} frames[] = {
    {UC_CPU_M68K_M68020, 60, 4, 0x1f380000, 0x1f180000, true},
    {UC_CPU_M68K_M68030, 60, 4, 0x1f380000, 0x41000000, true},
    {UC_CPU_M68K_M68040, 4, 4, 0x41000000, 0x1f380000, true},
    {UC_CPU_M68K_M68060, 12, 12, 0x00006000, 0x00004100, true},
    {UC_CPU_M68K_CFV4E, 16, 16, 0x05000000, 0x41000000, false},
};

/* How many bytes from address on are not 0xcc any more */
static unsigned written(uc_engine *uc, uint32_t address)
{
    uint8_t b[128];
    unsigned n = 0;

    OK(uc_mem_read(uc, address, b, sizeof(b)));
    while (n < sizeof(b) && b[n] != 0xcc) {
        n++;
    }
    return n;
}

static void fill(uc_engine *uc, uint32_t address)
{
    uint8_t b[128];

    memset(b, 0xcc, sizeof(b));
    OK(uc_mem_write(uc, address, b, sizeof(b)));
}

/* The frame of a new engine's unit is an idle one, for its registers are not
 * those of a reset. FRESTORE of a null frame resets the unit, and until an
 * instruction uses it FSAVE stores a null frame. */
static void test_m68k_fsave(void)
{
    static const uint8_t save[] = {0xf3, 0x10};             /* fsave (%a0) */
    static const uint8_t move[] = {0xf2, 0x00, 0x00, 0x80}; /* fmove fp0,fp1 */
    static const uint8_t restore[] = {0xf3, 0x51};          /* frestore (%a1) */
    uint8_t nan[10];

    pack_fp(nan, UINT64_MAX, 0x7fff);
    for (size_t i = 0; i < COUNT(frames); i++) {
        uc_engine *uc = open_model(frames[i].model, save, sizeof(save));
        uint8_t fp0[10];
        uint32_t fpcr, fpsr, fpiar, first;
        unsigned length;

        OK(uc_mem_write(uc, Code + 0x100, move, sizeof(move)));
        OK(uc_mem_write(uc, Code + 0x200, restore, sizeof(restore)));
        write_reg(uc, UC_M68K_REG_A0, Data);
        write_reg(uc, UC_M68K_REG_A1, Data + 0x100);

        for (int round = 0; round < 3; round++) {
            fill(uc, Data);
            OK(uc_emu_start(uc, Code, Code + sizeof(save), 0, 0));
            first = read_long(uc, Data);
            length = written(uc, Data);
            TEST_CHECK(first == frames[i].idle && length == frames[i].length);
            TEST_MSG("model %d, round %d: an idle frame begins with %x and has "
                     "%u bytes",
                     frames[i].model, round, first, length);

            memset(fp0, 0, sizeof(fp0));
            OK(uc_reg_write(uc, UC_M68K_REG_FP0, fp0));
            write_reg(uc, UC_M68K_REG_FPCR, 0x10);
            write_reg(uc, UC_M68K_REG_FPSR, Fpsr);
            write_reg(uc, UC_M68K_REG_FPIAR, 0x1234);
            write_long(uc, Data + 0x100, 0);
            OK(uc_emu_start(uc, Code + 0x200, Code + 0x202, 0, 0));
            OK(uc_reg_read(uc, UC_M68K_REG_FP0, fp0));
            fpcr = read_reg(uc, UC_M68K_REG_FPCR);
            fpsr = read_reg(uc, UC_M68K_REG_FPSR);
            fpiar = read_reg(uc, UC_M68K_REG_FPIAR);
            TEST_CHECK(!memcmp(fp0, nan, sizeof(nan)) && !fpcr && !fpsr &&
                       !fpiar);
            TEST_MSG("model %d, reset by a null frame: FPCR %x, FPSR %x, "
                     "FPIAR %x",
                     frames[i].model, fpcr, fpsr, fpiar);

            for (int again = 0; again < 2; again++) {
                fill(uc, Data);
                OK(uc_emu_start(uc, Code, Code + sizeof(save), 0, 0));
                first = read_long(uc, Data);
                length = written(uc, Data);
                TEST_CHECK(first == 0 && length == frames[i].null);
                TEST_MSG("model %d, round %d: a null frame begins with %x and "
                         "has %u bytes",
                         frames[i].model, round, first, length);
            }
            OK(uc_emu_start(uc, Code + 0x100, Code + 0x104, 0, 0));
        }

        /* What the API writes is no state of a reset either. */
        OK(uc_emu_start(uc, Code + 0x200, Code + 0x202, 0, 0));
        OK(uc_reg_write(uc, UC_M68K_REG_FP0, fp0));
        OK(uc_emu_start(uc, Code, Code + sizeof(save), 0, 0));
        TEST_CHECK(read_long(uc, Data) == frames[i].idle);
        OK(uc_close(uc));
    }
}

/* fsave -(%a7) and frestore (%a7)+ step over the frame that it is, and an
 * idle frame leaves the registers alone. */
static void test_m68k_fsave_on_the_stack(void)
{
    /* fmove.l #0x10, %fpcr; fsave -(%a7); frestore (%a7)+ */
    static const uint8_t code[] = {0xf2, 0x3c, 0x90, 0x00, 0x00, 0x00,
                                   0x00, 0x10, 0xf3, 0x27, 0xf3, 0x5f};

    for (size_t i = 0; i < COUNT(frames); i++) {
        uc_engine *uc = open_model(frames[i].model, code, sizeof(code));
        Taken taken = {0};
        uint32_t a7;
        uc_hook hook;

        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, frames[i].steps ? Code : Code + 8, Code + 10, 0,
                        0));
        a7 = read_reg(uc, UC_M68K_REG_A7);
        if (!frames[i].steps) {
            /* ColdFire has none of these modes. */
            TEST_CHECK(taken.calls == 1 && taken.number[0] == LineFEmulator &&
                       taken.pc[0] == Code + 8 && a7 == Stack + 0x100);
            OK(uc_close(uc));
            continue;
        }
        TEST_CHECK(taken.calls == 0 && a7 == Stack + 0x100 - frames[i].length &&
                   read_long(uc, a7) == frames[i].idle);
        TEST_MSG("model %d: %u exceptions, the first %u at %x, A7 %x",
                 frames[i].model, taken.calls, taken.number[0], taken.pc[0],
                 a7);
        OK(uc_emu_start(uc, Code + 10, Code + 12, 0, 0));
        TEST_CHECK(taken.calls == 0 &&
                   read_reg(uc, UC_M68K_REG_A7) == Stack + 0x100 &&
                   read_reg(uc, UC_M68K_REG_FPCR) == 0x10);

        /* The null frame, as a program begins with the unit */
        write_long(uc, Stack + 0x100, 0);
        OK(uc_emu_start(uc, Code + 10, Code + 12, 0, 0));
        TEST_CHECK(taken.calls == 0 &&
                   read_reg(uc, UC_M68K_REG_A7) ==
                       Stack + 0x100 + frames[i].null &&
                   read_reg(uc, UC_M68K_REG_FPCR) == 0);
        OK(uc_close(uc));
    }
}

/* A frame that the model does not know is a format error, and the registers
 * stay. A fault in the middle of a frame has done nothing either. */
static void test_m68k_fsave_errors(void)
{
    /* frestore (%a7)+ or (%a0); fsave (%a0) */
    static const uint8_t code[] = {0xf3, 0x5f, 0xf3, 0x50, 0xf3, 0x10};

    for (size_t i = 0; i < COUNT(frames); i++) {
        const int first = frames[i].steps ? 0 : 2;
        uc_engine *uc = open_model(frames[i].model, code, sizeof(code));
        Taken taken = {0};
        uc_hook hook;

        write_reg(uc, UC_M68K_REG_FPCR, 0x10);
        write_reg(uc, UC_M68K_REG_A0, Stack + 0x100);
        write_long(uc, Stack + 0x100, frames[i].bad);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, Code + first, Code + first + 2, 0, 0));
        TEST_CHECK(taken.calls == 1 && taken.number[0] == FormatError &&
                   taken.pc[0] == Code + first &&
                   read_reg(uc, UC_M68K_REG_A7) == Stack + 0x100 &&
                   read_reg(uc, UC_M68K_REG_FPCR) == 0x10);
        TEST_MSG("model %d: %u exceptions, the first %u at %x", frames[i].model,
                 taken.calls, taken.number[0], taken.pc[0]);

        if (frames[i].length > 4) {
            const uint32_t at = Data + Size - 4;

            write_long(uc, at, 0x5a5a5a5a);
            write_reg(uc, UC_M68K_REG_A0, at);
            uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                          uc_emu_start(uc, Code + 4, Code + 6, 0, 0));
            TEST_CHECK(read_long(uc, at) == 0x5a5a5a5a);
            TEST_CHECK(read_reg(uc, UC_M68K_REG_FPCR) == 0x10);
            write_long(uc, at, frames[i].idle);
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(uc, Code + 2, Code + 4, 0, 0));
            TEST_CHECK(read_reg(uc, UC_M68K_REG_FPCR) == 0x10);
        }
        OK(uc_close(uc));
    }
}

/* What brings the unit out of the state of a reset: on the 68040 no
 * conditional instruction, on a ColdFire no store of its registers. */
static void test_m68k_first_use_of_the_fpu(void)
{
    static const struct {
        const char *name;
        uint8_t code[4];
        bool m68020, m68040, m68060, coldfire;
    } rows[] = {
        {"fnop", {0xf2, 0x80, 0, 0}, true, false, true, true},
        {"fmove.l %fpcr, (%a0)",
         {0xf2, 0x10, 0xb0, 0},
         true,
         true,
         true,
         false},
        {"fmovem %fp0, (%a0)",
         {0xf2, 0x10, 0xf0, 0x80},
         true,
         true,
         true,
         false},
        {"fmovem (%a0), %fp0",
         {0xf2, 0x10, 0xd0, 0x80},
         true,
         true,
         true,
         true},
        {"ftst %fp0", {0xf2, 0x00, 0x00, 0x3a}, true, true, true, true},
        {"nop; nop", {0x4e, 0x71, 0x4e, 0x71}, false, false, false, false},
        {"fsave (%a0); nop",
         {0xf3, 0x10, 0x4e, 0x71},
         false,
         false,
         false,
         false},
    };

    for (size_t i = 0; i < COUNT(rows) * COUNT(frames); i++) {
        const size_t row = i / COUNT(frames);
        const struct FrameRow *model = &frames[i % COUNT(frames)];
        const bool uses =
            !model->steps                        ? rows[row].coldfire
            : model->model == UC_CPU_M68K_M68040 ? rows[row].m68040
            : model->model == UC_CPU_M68K_M68060 ? rows[row].m68060
                                                 : rows[row].m68020;
        /* frestore (%a2); the row; fsave (%a1) */
        uint8_t code[8] = {0xf3, 0x52, 0, 0, 0, 0, 0xf3, 0x11};
        uc_engine *uc;
        uint32_t first;

        memcpy(code + 2, rows[row].code, 4);
        uc = open_model(model->model, code, sizeof(code));
        write_reg(uc, UC_M68K_REG_A0, Data);
        write_reg(uc, UC_M68K_REG_A1, Data + 0x100);
        write_reg(uc, UC_M68K_REG_A2, Data + 0x200);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        first = read_long(uc, Data + 0x100);
        TEST_CHECK(first == (uses ? model->idle : 0));
        TEST_MSG("model %d behind %s: the frame begins with %x", model->model,
                 rows[row].name, first);
        OK(uc_close(uc));
    }
}

/* The 68060 takes the exception of an EXCP frame at the next instruction of
 * the unit, until FSAVE has it back. */
static void test_m68k_pending_exception(void)
{
    enum { FirstVector = 48 };
    /* frestore (%a0); nop; fnop; fsave (%a1); fnop */
    static const uint8_t code[] = {0xf3, 0x50, 0x4e, 0x71, 0xf2, 0x80, 0x00,
                                   0x00, 0xf3, 0x11, 0xf2, 0x80, 0x00, 0x00};

    for (int vector = 0; vector < 8; vector++) {
        uc_engine *uc = open_model(UC_CPU_M68K_M68060, code, sizeof(code));
        Taken taken = {0};
        uc_hook hook;

        write_long(uc, Data, 0x4000e000 | vector);
        write_long(uc, Data + 4, 0x12345678);
        write_long(uc, Data + 8, 0x9abcdef0);
        write_reg(uc, UC_M68K_REG_A0, Data);
        write_reg(uc, UC_M68K_REG_A1, Data + 0x100);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        for (int i = 0; i < 2; i++) {
            OK(uc_emu_start(uc, Code + i * 4, Code + sizeof(code), 0, 0));
            TEST_CHECK(taken.calls == i + 1 &&
                       taken.number[i] == FirstVector + vector &&
                       taken.pc[i] == Code + 4);
            TEST_MSG("vector %d: %u exceptions, the last %u at %x", vector,
                     taken.calls, taken.number[i], taken.pc[i]);
        }
        OK(uc_emu_start(uc, Code + 8, Code + sizeof(code), 0, 0));
        TEST_CHECK(taken.calls == 2 &&
                   read_long(uc, Data + 0x100) == (0x4000e000 | vector) &&
                   read_long(uc, Data + 0x104) == 0x12345678 &&
                   read_long(uc, Data + 0x108) == 0x9abcdef0);
        /* and the unit is idle again */
        OK(uc_emu_start(uc, Code + 8, Code + 10, 0, 0));
        TEST_CHECK(read_long(uc, Data + 0x100) == 0x6000);
        OK(uc_close(uc));
    }
}

/* A ColdFire has FPCR and FPSR in the frame: FSAVE clears FPCR, and FRESTORE
 * brings both back. The format tells of an enabled exception. */
static void test_m68k_coldfire_state_frame(void)
{
    static const struct {
        uint32_t fpcr, fpsr, format;
    } rows[] = {
        {0x0010, 0x0f0000f8, 0x05000010}, {0x4000, 0x00002000, 0x05004000},
        {0x8000, 0x0000ff00, 0xe5008000}, {0x4000, 0x0000ff00, 0xe5064000},
        {0x7f10, 0x00003f00, 0xe5077f10}, {0x2200, 0x00002200, 0xe5042200},
        {0x1200, 0x00001200, 0xe5051200}, {0x0a00, 0x00000a00, 0xe5030a00},
        {0x0600, 0x00000600, 0xe5020600}, {0x0200, 0x00000200, 0xe5010200},
    };
    /* fsave 8(%a0); frestore 8(%a0) */
    static const uint8_t code[] = {0xf3, 0x28, 0x00, 0x08,
                                   0xf3, 0x68, 0x00, 0x08};

    for (size_t i = 0; i < COUNT(rows); i++) {
        uc_engine *uc = open_model(UC_CPU_M68K_CFV4E, code, sizeof(code));
        uint32_t format, fpsr;

        write_reg(uc, UC_M68K_REG_A0, Data);
        write_reg(uc, UC_M68K_REG_FPCR, rows[i].fpcr);
        write_reg(uc, UC_M68K_REG_FPSR, rows[i].fpsr);
        OK(uc_emu_start(uc, Code, Code + 4, 0, 0));
        format = read_long(uc, Data + 8);
        fpsr = read_long(uc, Data + 20);
        TEST_CHECK(format == rows[i].format && fpsr == rows[i].fpsr &&
                   read_reg(uc, UC_M68K_REG_FPCR) == 0);
        TEST_MSG("FPCR %x, FPSR %x: the frame has %x and %x", rows[i].fpcr,
                 rows[i].fpsr, format, fpsr);
        write_reg(uc, UC_M68K_REG_FPSR, 0);
        OK(uc_emu_start(uc, Code + 4, Code + 8, 0, 0));
        TEST_CHECK(read_reg(uc, UC_M68K_REG_FPCR) == rows[i].fpcr &&
                   read_reg(uc, UC_M68K_REG_FPSR) == rows[i].fpsr);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_m68k_move_to_sr_changes_stack", test_m68k_move_to_sr_changes_stack},
    {"test_m68k_macsr_to_ccr", test_m68k_macsr_to_ccr},
    {"test_m68k_cas2_one_register", test_m68k_cas2_one_register},
    {"test_m68k_control_registers_of_models", test_m68k_control_registers_of_models},
    {"test_m68k_control_register_bits", test_m68k_control_register_bits},
    {"test_m68k_floating_point_off", test_m68k_floating_point_off},
    {"test_m68k_vector_base", test_m68k_vector_base},
    {"test_m68k_coldfire_base_registers", test_m68k_coldfire_base_registers},
    {"test_m68k_trace_program", test_m68k_trace_program},
    {"test_m68k_trace_flow", test_m68k_trace_flow},
    {"test_m68k_trace_stop", test_m68k_trace_stop},
    {"test_m68k_trace_and_other_exceptions", test_m68k_trace_and_other_exceptions},
    {"test_m68k_coldfire_line_f", test_m68k_coldfire_line_f},
    {"test_m68k_control_register_moves", test_m68k_control_register_moves},
    {"test_m68k_fmove_to_integers", test_m68k_fmove_to_integers},
    {"test_m68k_fmove_keeps_condition_codes", test_m68k_fmove_keeps_condition_codes},
    {"test_m68k_fcmp_flags", test_m68k_fcmp_flags},
    {"test_m68k_fmove_operands", test_m68k_fmove_operands},
    {"test_m68k_fsave", test_m68k_fsave},
    {"test_m68k_fsave_on_the_stack", test_m68k_fsave_on_the_stack},
    {"test_m68k_fsave_errors", test_m68k_fsave_errors},
    {"test_m68k_first_use_of_the_fpu", test_m68k_first_use_of_the_fpu},
    {"test_m68k_pending_exception", test_m68k_pending_exception},
    {"test_m68k_coldfire_state_frame", test_m68k_coldfire_state_frame},
    {NULL, NULL}};
