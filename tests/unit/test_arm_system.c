/* Original tests of what the ARM engine does in the privileged modes, after
 * the Arm Architecture Reference Manuals, NeverD contributors, 2026-12-27.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"
#include <time.h>

#define COUNT(array) (sizeof(array) / sizeof(*(array)))

enum {
    Code = 0x10000,
    Data = 0x20000,
    Tables = 0x40000,
    Size = 0x10000, /* of each */
    Undefined = 1,  /* the exceptions as hooks see them */
    PrefetchAbort = 3,
    DataAbort = 4,
    Usr = 0x1d0,
    Svc = 0x1d3,
    Hyp = 0x1da,
};

/* A coprocessor register, named by the MRC of it with R0 */
enum {
    SCTLR = 0xee110f10,
    TTBR0 = 0xee120f10,
    TTBCR = 0xee120f50,
    DACR = 0xee130f10,
    SCR = 0xee110f11,
    HCR = 0xee910f11,
    VTCR = 0xee920f51,
    MAIR0 = 0xee1a0f12,
    PMCR = 0xee190f1c,
    PMEVCNTR0 = 0xee1e0f18,
};

static uc_arm_cp_reg name_cp(uint32_t mrc, uint64_t value)
{
    uc_arm_cp_reg name = {.cp = mrc >> 8 & 15,
                          .opc1 = mrc >> 21 & 7,
                          .crn = mrc >> 16 & 15,
                          .crm = mrc & 15,
                          .opc2 = mrc >> 5 & 7,
                          .val = value};

    return name;
}

static void write_cp(uc_engine *uc, uint32_t mrc, uint64_t value)
{
    uc_arm_cp_reg name = name_cp(mrc, value);

    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &name));
}

static uint64_t read_cp(uc_engine *uc, uint32_t mrc)
{
    uc_arm_cp_reg name = name_cp(mrc, 0);

    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &name));
    return name.val;
}

static void write_reg(uc_engine *uc, int reg, uint32_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static uint32_t read_reg(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_word(uc_engine *uc, uint64_t address, uint32_t value)
{
    arm_write_le32(uc, address, value);
}

static uc_engine *open_model(int model, uc_mode mode)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_ARM, mode, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, Tables, Size, UC_PROT_READ | UC_PROT_WRITE));
    return uc;
}

/* What a run ends with: the first exception, and where. An instruction that is
 * undefined ends the run with an error, and has its number here. */
typedef struct {
    unsigned calls;
    uint32_t number;
    uint32_t pc;
} Taken;

static void stop_at_interrupt(uc_engine *uc, uint32_t number, void *data)
{
    Taken *taken = data;

    if (!taken->calls++) {
        taken->number = number;
        taken->pc = read_reg(uc, UC_ARM_REG_PC);
    }
    OK(uc_emu_stop(uc));
}

/* Runs the code at Code up to an address. */
static Taken run_to(uc_engine *uc, bool thumb, uint32_t end)
{
    Taken taken = {0};
    uc_hook hook;
    uc_err err;

    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1, 0));
    err = uc_emu_start(uc, Code | thumb, end, 0, 0);
    if (err == UC_ERR_INSN_INVALID && !taken.calls) {
        taken.calls = 1;
        taken.number = Undefined;
        taken.pc = read_reg(uc, UC_ARM_REG_PC);
    } else {
        OK(err);
    }
    OK(uc_hook_del(uc, hook));
    return taken;
}

static Taken run_arm(uc_engine *uc, const uint32_t *code, size_t count)
{
    arm_write_words(uc, Code, code, count);
    OK(uc_ctl_remove_cache(uc, Code, Code + count * 4));
    return run_to(uc, false, Code + (uint32_t)count * 4);
}

static Taken run_thumb(uc_engine *uc, const uint16_t *code, size_t count)
{
    arm_write_halfwords(uc, Code, code, count);
    OK(uc_ctl_remove_cache(uc, Code, Code + count * 2));
    return run_to(uc, true, Code + (uint32_t)count * 2);
}

#define ARM(uc, ...)                                                           \
    run_arm(uc, (const uint32_t[]){__VA_ARGS__},                               \
            sizeof((const uint32_t[]){__VA_ARGS__}) / 4)
#define THUMB(uc, ...)                                                         \
    run_thumb(uc, (const uint16_t[]){__VA_ARGS__},                             \
              sizeof((const uint16_t[]){__VA_ARGS__}) / 2)

/* An address translation from Hyp mode reports a fault of the short
 * descriptors in the format of the long ones. The program enters Hyp mode by
 * an exception return of Monitor mode. */
static void test_arm_domain_fault_from_hyp(void)
{
    static const int models[] = {UC_CPU_ARM_CORTEX_A7, UC_CPU_ARM_CORTEX_A15,
                                 UC_CPU_ARM_MAX};

    for (size_t i = 0; i < COUNT(models) * 2; i++) {
        const bool page = i & 1;
        uc_engine *uc = open_model(models[i / 2], UC_MODE_ARM);
        uint32_t low, high;
        Taken taken;

        /* Domain 0 has no access. The address is in a section or a page. */
        write_cp(uc, DACR, 0);
        write_cp(uc, TTBR0, Tables);
        write_word(uc, Tables + 4,
                   page ? (Tables + 0x4000) | 1 : 0x00100000 | 0xc02);
        write_word(uc, Tables + 0x4000, 0x00100000 | 0x32);
        write_cp(uc, SCTLR, read_cp(uc, SCTLR) | 1);
        write_cp(uc, SCR, 0);
        write_reg(uc, UC_ARM_REG_CPSR, Svc);
        write_reg(uc, UC_ARM_REG_R0, 0x00100000);
        write_reg(uc, UC_ARM_REG_R1, 0x101); /* SCR.NS, SCR.HCE */
        write_reg(uc, UC_ARM_REG_R2, Hyp);
        write_reg(uc, UC_ARM_REG_R3, Code + 0x14);
        /* cps #22; mov lr, r3; mcr p15, 0, r1, c1, c1, 0; msr spsr_fsxc, r2;
         * movs pc, lr; mcr p15, 0, r0, c7, c8, 0; isb;
         * mrrc p15, 0, r2, r3, c7 */
        taken = ARM(uc, 0xf1020016, 0xe1a0e003, 0xee011f11, 0xe16ff002,
                    0xe1b0f00e, 0xee070f18, 0xf57ff06f, 0xec532f07);
        low = read_reg(uc, UC_ARM_REG_R2);
        high = read_reg(uc, UC_ARM_REG_R3);
        TEST_CHECK(!taken.calls && low == (page ? 0x87d : 0x87b) && !high);
        TEST_MSG("model %d, %s: %u exceptions, PAR %x_%08x", models[i / 2],
                 page ? "page" : "section", taken.calls, high, low);
        OK(uc_close(uc));
    }
}

/* CPSR as the API writes it: every mode that the CPU has can be entered from
 * any other, and with one that it has not the mode stays. */
static void test_arm_cpsr_modes(void)
{
    static const struct {
        uint8_t mode;
        bool hyp, monitor; /* needs these */
    } modes[] = {{0x10}, {0x11}, {0x12}, {0x13},       {0x17},      {0x1b},
                 {0x1f}, {0},    {5},    {0x1a, true}, {0x16, 0, 1}};
    static const struct {
        int model;
        bool hyp, monitor;
    } models[] = {{UC_CPU_ARM_926, false, false},
                  {UC_CPU_ARM_CORTEX_A9, false, true},
                  {UC_CPU_ARM_CORTEX_A15, true, true},
                  {UC_CPU_ARM_MAX, true, true}};
    const uint32_t flags = 0x60000000;

    for (size_t m = 0; m < COUNT(models); m++) {
        for (size_t i = 0; i < COUNT(modes) * COUNT(modes); i++) {
            const size_t from = i / COUNT(modes), to = i % COUNT(modes);
            uc_engine *uc;
            uint32_t want = modes[to].mode, before, after;

            if (modes[from].mode < 0x10 ||
                (modes[from].hyp && !models[m].hyp) ||
                (modes[from].monitor && !models[m].monitor)) {
                continue;
            }
            if (want < 0x10 || (modes[to].hyp && !models[m].hyp) ||
                (modes[to].monitor && !models[m].monitor)) {
                want = modes[from].mode;
            }
            uc = open_model(models[m].model, UC_MODE_ARM);
            write_reg(uc, UC_ARM_REG_CPSR, 0x1c0 | modes[from].mode);
            before = read_reg(uc, UC_ARM_REG_CPSR);
            write_reg(uc, UC_ARM_REG_CPSR, flags | 0x1c0 | modes[to].mode);
            after = read_reg(uc, UC_ARM_REG_CPSR);
            TEST_CHECK((before & 0x1f) == modes[from].mode &&
                       after == (flags | 0x1c0 | want));
            TEST_MSG("model %d, %x to %x: CPSR %x, then %x", models[m].model,
                     modes[from].mode, modes[to].mode, before, after);
            OK(uc_close(uc));
        }
    }
}

/* SMLAD sets Q when the sum of both products and the accumulator overflows,
 * not for the products alone. */
static void test_arm_smlad_saturation(void)
{
    static const struct {
        uint32_t code, thumb, r1, r2, r3, r0;
        bool q;
    } cases[] = {
        /* smlad r0, r1, r2, r3 */
        {0xe7003211, 0xfb213002, 0x80008000, 0x80008000, 0xffffffff, 0x7fffffff,
         false},
        {0xe7003211, 0xfb213002, 0x80008000, 0x80008000, 0, 0x80000000, true},
        {0xe7003211, 0xfb213002, 0x80008000, 0x80008000, 0x80000000, 0, false},
        {0xe7003211, 0xfb213002, 0x00010001, 0x00010001, 0x7fffffff, 0x80000001,
         true},
        {0xe7003211, 0xfb213002, 0x00010001, 0x00010001, 0x7ffffffd, 0x7fffffff,
         false},
        {0xe7003211, 0xfb213002, 0x00010001, 0xffffffff, 0x80000001, 0x7fffffff,
         true},
        /* smladx r0, r1, r2, r3 */
        {0xe7003231, 0xfb213012, 0x80008000, 0x80008000, 0xffffffff, 0x7fffffff,
         false},
        {0xe7003231, 0xfb213012, 0x00020003, 0x00050007, 1, 0x1e, false},
        /* smuad r0, r1, r2 */
        {0xe700f211, 0xfb21f002, 0x80008000, 0x80008000, 0, 0x80000000, true},
        /* smlsd r0, r1, r2, r3 */
        {0xe7003251, 0xfb413002, 0x00018000, 0x00018000, 0x7fffffff, 0xbffffffe,
         true},
        {0xe7003251, 0xfb413002, 0x80008000, 0x80008000, 0x7fffffff, 0x7fffffff,
         false},
    };

    for (size_t i = 0; i < COUNT(cases) * 4; i++) {
        const bool thumb = i & 1, sticky = i & 2;
        const size_t n = i / 4;
        uc_engine *uc = open_model(UC_CPU_ARM_CORTEX_A15, UC_MODE_ARM);
        uint32_t r0, q;
        Taken taken;

        write_reg(uc, UC_ARM_REG_CPSR, Svc | (uint32_t)sticky << 27);
        write_reg(uc, UC_ARM_REG_R1, cases[n].r1);
        write_reg(uc, UC_ARM_REG_R2, cases[n].r2);
        write_reg(uc, UC_ARM_REG_R3, cases[n].r3);
        taken = thumb ? THUMB(uc, (uint16_t)(cases[n].thumb >> 16),
                              (uint16_t)cases[n].thumb)
                      : ARM(uc, cases[n].code);
        r0 = read_reg(uc, UC_ARM_REG_R0);
        q = read_reg(uc, UC_ARM_REG_CPSR) >> 27 & 1;
        TEST_CHECK(!taken.calls && r0 == cases[n].r0 &&
                   q == (cases[n].q || sticky));
        TEST_MSG("%x of %x, %x, %x, thumb %d, Q before %d: %x, Q %u",
                 cases[n].code, cases[n].r1, cases[n].r2, cases[n].r3, thumb,
                 sticky, r0, q);
        OK(uc_close(uc));
    }
}

/* The conversions from fixed point round to nearest in every mode, and those
 * to fixed point to zero. */
static void test_arm_fixed_point_rounding(void)
{
    static const struct {
        uint32_t code, source, want;
    } cases[] = {
        {0xeeba0aef, 0x7fffffff, 0x4e800000}, /* vcvt.f32.s32 s0, s0, #1 */
        {0xeeba0aef, 0x01000001, 0x4b000000},
        {0xeeba0aef, 0x01000003, 0x4b000002},
        {0xeeba0aef, 0xfefffffd, 0xcb000002},
        {0xeebb0aef, 0xffffffff, 0x4f000000}, /* vcvt.f32.u32 s0, s0, #1 */
        {0xeebb0aef, 0x02000002, 0x4b800000},
        {0xeeba0a67, 0xffff8001, 0xc67ffe00}, /* vcvt.f32.s16 s0, s0, #1 */
        {0xeebe0aef, 0x3fc00000, 0x00000003}, /* vcvt.s32.f32 s0, s0, #1 */
        {0xeebe0aef, 0x3fe00000, 0x00000003},
        {0xeebe0aef, 0xbfe00000, 0xfffffffd},
    };

    for (size_t i = 0; i < COUNT(cases) * 4; i++) {
        const uint32_t mode = (uint32_t)(i & 3) << 22;
        uc_engine *uc = open_model(UC_CPU_ARM_CORTEX_A15, UC_MODE_ARM);
        uint32_t s0, fpscr;
        Taken taken;

        write_reg(uc, UC_ARM_REG_C1_C0_2, 0xf00000);
        write_reg(uc, UC_ARM_REG_FPEXC, 0x40000000);
        write_reg(uc, UC_ARM_REG_FPSCR, mode);
        write_reg(uc, UC_ARM_REG_S0, cases[i / 4].source);
        taken = ARM(uc, cases[i / 4].code);
        s0 = read_reg(uc, UC_ARM_REG_S0);
        fpscr = read_reg(uc, UC_ARM_REG_FPSCR);
        TEST_CHECK(!taken.calls && s0 == cases[i / 4].want &&
                   (fpscr & 0xc00000) == mode);
        TEST_MSG("%x of %x, mode %x: %x instead of %x, FPSCR %x",
                 cases[i / 4].code, cases[i / 4].source, mode, s0,
                 cases[i / 4].want, fpscr);
        OK(uc_close(uc));
    }
}

/* A barrier in an IT block does not end the IT block. */
static void test_arm_barrier_in_it_block(void)
{
    static const struct {
        int model;
        uc_mode mode;
        bool sb;
    } models[] = {
        {UC_CPU_ARM_CORTEX_A15, UC_MODE_THUMB, false},
        {UC_CPU_ARM_MAX, UC_MODE_THUMB, false},
        {UC_CPU_ARM_MAX, UC_MODE_THUMB, true},
        {UC_CPU_ARM_CORTEX_M3, UC_MODE_THUMB | UC_MODE_MCLASS, false},
        {UC_CPU_ARM_CORTEX_M33, UC_MODE_THUMB | UC_MODE_MCLASS, false}};

    for (size_t i = 0; i < COUNT(models) * 2; i++) {
        const bool zero = i & 1;
        uc_engine *uc = open_model(models[i / 2].model, models[i / 2].mode);
        uint32_t r1, r2, r3, flags;
        Taken taken;

        write_reg(uc, UC_ARM_REG_R1, 0x55);
        write_reg(uc, UC_ARM_REG_R3, 0xffffffff);
        /* movs r0, #!zero; ittee eq; isbeq or sbeq; addeq r3, #1;
         * movne r1, #1; addne r1, #2; mrs r4, apsr; movs r2, #1 */
        taken = THUMB(uc, (uint16_t)(0x2000 | !zero), 0xbf07, 0xf3bf,
                      models[i / 2].sb ? 0x8f70 : 0x8f6f, 0x3301, 0x2101,
                      0x3102, 0xf3ef, 0x8400, 0x2201);
        r1 = read_reg(uc, UC_ARM_REG_R1);
        r2 = read_reg(uc, UC_ARM_REG_R2);
        r3 = read_reg(uc, UC_ARM_REG_R3);
        flags = read_reg(uc, UC_ARM_REG_R4) >> 28;
        TEST_CHECK(!taken.calls && r1 == (zero ? 0x55 : 3) && r2 == 1 &&
                   r3 == (zero ? 0 : 0xffffffff) && flags == (zero ? 4 : 0));
        TEST_MSG("model %d, %s, Z %d: %u exceptions, r1 %x, r2 %x, r3 %x, "
                 "flags %x",
                 models[i / 2].model, models[i / 2].sb ? "SB" : "ISB", zero,
                 taken.calls, r1, r2, r3, flags);
        OK(uc_close(uc));
    }
}

/* The long encodings of Thumb transfer a single register too. */
static void test_arm_blocks_of_one_register(void)
{
    static const struct {
        uint16_t code;
        bool store;
        int32_t address, base; /* moves */
    } cases[] = {
        {0xe891, false, 0, 0},   /* ldm.w r1, {r0} */
        {0xe8b1, false, 0, 4},   /* ldm.w r1!, {r0} */
        {0xe911, false, -4, 0},  /* ldmdb.w r1, {r0} */
        {0xe931, false, -4, -4}, /* ldmdb.w r1!, {r0} */
        {0xe881, true, 0, 0},    /* stm.w r1, {r0} */
        {0xe8a1, true, 0, 4},    /* stm.w r1!, {r0} */
        {0xe901, true, -4, 0},   /* stmdb.w r1, {r0} */
        {0xe921, true, -4, -4},  /* stmdb.w r1!, {r0} */
    };

    for (size_t i = 0; i < COUNT(cases) * 2; i++) {
        const uint32_t address = Data + 0x100;
        uc_engine *uc = i & 1
                            ? open_model(UC_CPU_ARM_CORTEX_M3,
                                         UC_MODE_THUMB | UC_MODE_MCLASS)
                            : open_model(UC_CPU_ARM_CORTEX_A15, UC_MODE_THUMB);
        uint32_t r0, r1, word = 0;
        Taken taken;

        write_word(uc, address + cases[i / 2].address, 0x11223344);
        write_reg(uc, UC_ARM_REG_R0, 0x55667788);
        write_reg(uc, UC_ARM_REG_R1, address);
        taken = THUMB(uc, cases[i / 2].code, 1);
        r0 = read_reg(uc, UC_ARM_REG_R0);
        r1 = read_reg(uc, UC_ARM_REG_R1);
        OK(uc_mem_read(uc, address + cases[i / 2].address, &word, 4));
        word = LEINT32(word);
        TEST_CHECK(!taken.calls && r1 == address + cases[i / 2].base &&
                   r0 == (cases[i / 2].store ? 0x55667788 : 0x11223344) &&
                   word == r0);
        TEST_MSG("%x: %u exceptions, r0 %x, r1 %x, memory %x",
                 cases[i / 2].code, taken.calls, r0, r1, word);
        OK(uc_close(uc));
    }
}

/* Encodings that some models do not have */
static void test_arm_absent_encodings(void)
{
    enum { A = UC_MODE_THUMB, M = UC_MODE_THUMB | UC_MODE_MCLASS };
    static const struct {
        int model;
        int mode;
        uint16_t code[2];
        bool present;
    } cases[] = {
        /* Neon: vld1.8 {d0}, [r0]; vadd.i8 d0, d1, d2 */
        {UC_CPU_ARM_CORTEX_M3, M, {0xf920, 0x070f}, false},
        {UC_CPU_ARM_CORTEX_M4, M, {0xf920, 0x070f}, false},
        {UC_CPU_ARM_CORTEX_M33, M, {0xf920, 0x070f}, false},
        {UC_CPU_ARM_CORTEX_M33, M, {0xef01, 0x0802}, false},
        {UC_CPU_ARM_CORTEX_R5F, A, {0xf920, 0x070f}, false},
        {UC_CPU_ARM_CORTEX_R5F, A, {0xef01, 0x0802}, false},
        {UC_CPU_ARM_CORTEX_A15, A, {0xf920, 0x070f}, true},
        {UC_CPU_ARM_CORTEX_A15, A, {0xef01, 0x0802}, true},
        /* blx to the next instruction */
        {UC_CPU_ARM_CORTEX_M0, M, {0xf000, 0xe800}, false},
        {UC_CPU_ARM_CORTEX_M3, M, {0xf000, 0xe800}, false},
        {UC_CPU_ARM_CORTEX_M33, M, {0xf000, 0xe800}, false},
        /* nop and sev */
        {UC_CPU_ARM_926, A, {0xbf00, 0xbf40}, false},
        {UC_CPU_ARM_1136, A, {0xbf00, 0xbf40}, false},
        {UC_CPU_ARM_1176, A, {0xbf40, 0xbf00}, false},
        {UC_CPU_ARM_CORTEX_A8, A, {0xbf00, 0xbf40}, true},
        {UC_CPU_ARM_CORTEX_M0, M, {0xbf00, 0xbf40}, true},
        {UC_CPU_ARM_CORTEX_M3, M, {0xbf00, 0xbf40}, true},
        /* vmrs r0, fpexc, mvfr0, fpsid and fpscr; vmsr fpexc and fpscr, r0 */
        {UC_CPU_ARM_CORTEX_M4, M, {0xeef8, 0x0a10}, false},
        {UC_CPU_ARM_CORTEX_M4, M, {0xeef7, 0x0a10}, false},
        {UC_CPU_ARM_CORTEX_M7, M, {0xeef0, 0x0a10}, false},
        {UC_CPU_ARM_CORTEX_M33, M, {0xeee8, 0x0a10}, false},
        {UC_CPU_ARM_CORTEX_M4, M, {0xeef1, 0x0a10}, true},
        {UC_CPU_ARM_CORTEX_M4, M, {0xeee1, 0x0a10}, true},
        {UC_CPU_ARM_CORTEX_A9, A, {0xeef8, 0x0a10}, true},
        {UC_CPU_ARM_CORTEX_A9, A, {0xeef7, 0x0a10}, true},
        {UC_CPU_ARM_CORTEX_A9, A, {0xeee8, 0x0a10}, true},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        uc_engine *uc = open_model(cases[i].model, (uc_mode)cases[i].mode);
        const uint32_t lr = 0x12345678;
        Taken taken;

        if (cases[i].mode == A) {
            write_reg(uc, UC_ARM_REG_C1_C0_2, 0xf00000);
            write_reg(uc, UC_ARM_REG_FPEXC, 0x40000000);
        }
        write_reg(uc, UC_ARM_REG_R0, Data);
        write_reg(uc, UC_ARM_REG_LR, lr);
        taken = THUMB(uc, cases[i].code[0], cases[i].code[1]);
        TEST_CHECK(taken.calls == !cases[i].present &&
                   (cases[i].present ||
                    (taken.number == Undefined && taken.pc == Code)) &&
                   read_reg(uc, UC_ARM_REG_LR) == lr);
        TEST_MSG("model %d, %x %x: %u exceptions, the first %u at %x",
                 cases[i].model, cases[i].code[0], cases[i].code[1],
                 taken.calls, taken.number, taken.pc);
        OK(uc_close(uc));
    }
}

/* What is WFI, WFE and YIELD since ARMv6K does nothing before it. */
static void test_arm_hints_of_old_models(void)
{
    static const struct {
        int model;
        bool waits;
    } models[] = {{UC_CPU_ARM_926, false},
                  {UC_CPU_ARM_1136_R2, false},
                  {UC_CPU_ARM_SA1110, false},
                  {UC_CPU_ARM_1176, true},
                  {UC_CPU_ARM_CORTEX_A15, true}};

    for (size_t i = 0; i < COUNT(models) * 2; i++) {
        const bool wfi = i & 1;
        const bool goes_on = !wfi || !models[i / 2].waits;
        uc_engine *uc = open_model(models[i / 2].model, UC_MODE_ARM);
        uint32_t r0;
        Taken taken;

        write_reg(uc, UC_ARM_REG_R0, 0);
        /* wfi or yield; mov r0, #1 */
        taken = ARM(uc, wfi ? 0xe320f003 : 0xe320f001, 0xe3a00001);
        r0 = read_reg(uc, UC_ARM_REG_R0);
        TEST_CHECK(!taken.calls && r0 == goes_on);
        TEST_MSG("model %d, %s: %u exceptions, r0 %x", models[i / 2].model,
                 wfi ? "WFI" : "YIELD", taken.calls, r0);
        OK(uc_close(uc));
    }
}

/* The syndrome of BKPT tells the instruction's length. */
static void test_arm_breakpoint_syndrome(void)
{
    for (int thumb = 0; thumb < 2; thumb++) {
        uc_engine *uc = open_model(UC_CPU_ARM_CORTEX_A15,
                                   thumb ? UC_MODE_THUMB : UC_MODE_ARM);
        Taken taken = thumb ? THUMB(uc, 0xbe34) : ARM(uc, 0xe1200374);
        const uint32_t syndrome = read_reg(uc, UC_ARM_REG_ESR);

        TEST_CHECK(taken.calls == 1 &&
                   syndrome == (thumb ? 0xe0000034 : 0xe2000034));
        TEST_MSG("thumb %d: %u exceptions, syndrome %x", thumb, taken.calls,
                 syndrome);
        OK(uc_close(uc));
    }
}

/* A Cortex-M stack pointer is a multiple of 4: the low bits stay 0 whichever
 * way it is written. */
static void test_arm_m_stack_pointer_bits(void)
{
    static const struct {
        uint16_t write[2], read[2];
        bool secure; /* needs the security extension */
    } cases[] = {
        {{0x4685, 0xbf00}, {0x4669, 0xbf00}}, /* mov sp, r0; mov r1, sp */
        {{0x44b5, 0xbf00}, {0x4669, 0xbf00}}, /* add sp, r6 */
        {{0xf8d2, 0xd000}, {0x4669, 0xbf00}}, /* ldr.w sp, [r2] */
        {{0xf380, 0x8808}, {0xf3ef, 0x8108}}, /* msr msp, r0; mrs r1, msp */
        {{0xf380, 0x8809}, {0xf3ef, 0x8109}}, /* msr psp, r0; mrs r1, psp */
        {{0xf380, 0x8888}, {0xf3ef, 0x8188}, true}, /* msr msp_ns, r0 */
        {{0xf380, 0x8889}, {0xf3ef, 0x8189}, true}, /* msr psp_ns, r0 */
        {{0xf380, 0x8898}, {0xf3ef, 0x8198}, true}, /* msr sp_ns, r0 */
    };
    static const int models[] = {UC_CPU_ARM_CORTEX_M0, UC_CPU_ARM_CORTEX_M4,
                                 UC_CPU_ARM_CORTEX_M33};
    static const int regs[] = {UC_ARM_REG_SP, UC_ARM_REG_MSP, UC_ARM_REG_PSP};

    for (size_t i = 0; i < COUNT(cases) * COUNT(models); i++) {
        const size_t n = i / COUNT(models);
        const int model = models[i % COUNT(models)];
        uc_engine *uc;
        uint32_t r1;
        Taken taken;

        if ((cases[n].secure && model != UC_CPU_ARM_CORTEX_M33) ||
            (cases[n].write[0] == 0xf8d2 && model == UC_CPU_ARM_CORTEX_M0)) {
            continue;
        }
        uc = open_model(model, UC_MODE_THUMB | UC_MODE_MCLASS);
        write_word(uc, Data + 0x10, Data + 0x103);
        write_reg(uc, UC_ARM_REG_SP, Data + 0x100);
        write_reg(uc, UC_ARM_REG_R0, Data + 0x103);
        write_reg(uc, UC_ARM_REG_R2, Data + 0x10);
        write_reg(uc, UC_ARM_REG_R6, 3);
        taken = THUMB(uc, cases[n].write[0], cases[n].write[1],
                      cases[n].read[0], cases[n].read[1]);
        r1 = read_reg(uc, UC_ARM_REG_R1);
        TEST_CHECK(!taken.calls && r1 == Data + 0x100);
        TEST_MSG("model %d, %x %x: %u exceptions, %x", model, cases[n].write[0],
                 cases[n].write[1], taken.calls, r1);
        OK(uc_close(uc));
    }
    for (size_t i = 0; i < COUNT(regs) * COUNT(models); i++) {
        uc_engine *uc = open_model(models[i % COUNT(models)],
                                   UC_MODE_THUMB | UC_MODE_MCLASS);
        uint32_t value;

        write_reg(uc, regs[i / COUNT(models)], Data + 0x103);
        value = read_reg(uc, regs[i / COUNT(models)]);
        TEST_CHECK(value == Data + 0x100);
        TEST_MSG("model %d, register %d: %x", models[i % COUNT(models)],
                 regs[i / COUNT(models)], value);
        OK(uc_close(uc));
    }
    {
        /* Other profiles have all bits. */
        uc_engine *uc = open_model(UC_CPU_ARM_CORTEX_R5, UC_MODE_THUMB);

        write_reg(uc, UC_ARM_REG_R0, Data + 0x103);
        THUMB(uc, 0x4685, 0x4669);
        TEST_CHECK(read_reg(uc, UC_ARM_REG_R1) == Data + 0x103);
        OK(uc_close(uc));
    }
}

/* An exception return of the Cortex-M33 finds the frame on the stack that
 * CONTROL of the state it returns to selects. EXC_RETURN.SPSEL is of the state
 * that took the exception. */
static void test_arm_m_return_between_states(void)
{
    static const struct {
        uint32_t control, exc_return;
        bool psp;
    } cases[] = {{0, 0xfffffffd, true}, /* S and ES, and SPSEL */
                 {0, 0xfffffff9, false},
                 {0, 0xfffffffc, false}, /* S, but not ES */
                 {2, 0xfffffff8, true}};
    const uint32_t main_sp = Data + 0x800, process_sp = Data + 0xc00;

    for (size_t i = 0; i < COUNT(cases); i++) {
        uc_engine *uc =
            open_model(UC_CPU_ARM_CORTEX_M33, UC_MODE_THUMB | UC_MODE_MCLASS);
        uint32_t r0, r4;
        Taken taken;

        for (uint32_t psp = 0; psp < 2; psp++) {
            const uint32_t stack = psp ? process_sp : main_sp;
            /* The registers of the callee, below them the signature */
            uint32_t frame[18] = {0xfefa125b, 0};

            for (uint32_t n = 2; n < COUNT(frame); n++) {
                frame[n] = 0x100 * (psp + 1) + n;
            }
            frame[16] = Code + 2;
            frame[17] = 0x01000000;
            if (cases[i].exc_return & 1) {
                /* This return pops the registers of the caller alone. */
                memmove(frame, frame + 10, 32);
            }
            arm_write_words(uc, stack, frame, COUNT(frame));
        }
        write_reg(uc, UC_ARM_REG_MSP, main_sp);
        write_reg(uc, UC_ARM_REG_PSP, process_sp);
        write_reg(uc, UC_ARM_REG_CONTROL, cases[i].control);
        write_reg(uc, UC_ARM_REG_R4, 0);
        write_reg(uc, UC_ARM_REG_XPSR, 0x01000003);
        write_reg(uc, UC_ARM_REG_LR, cases[i].exc_return);
        taken = THUMB(uc, 0x4770, 0xbf00); /* bx lr; nop */
        r0 = read_reg(uc, UC_ARM_REG_R0);
        r4 = read_reg(uc, UC_ARM_REG_R4);
        TEST_CHECK(!taken.calls && r0 == 0x100U * (cases[i].psp + 1) + 10 &&
                   r4 == (cases[i].exc_return & 1
                              ? 0
                              : 0x100U * (cases[i].psp + 1) + 2));
        TEST_MSG("CONTROL %x, EXC_RETURN %x: %u exceptions, the first %u, "
                 "r0 %x, r4 %x",
                 cases[i].control, cases[i].exc_return, taken.calls,
                 taken.number, r0, r4);
        OK(uc_close(uc));
    }
}

/* A return from an exception clears FAULTMASK, but for NMI, and with the
 * security extension HardFault. */
static void test_arm_m_return_clears_faultmask(void)
{
    static const struct {
        int model;
        uint32_t exception;
        bool stays;
    } cases[] = {
        {UC_CPU_ARM_CORTEX_M4, 2, true},   {UC_CPU_ARM_CORTEX_M4, 3, false},
        {UC_CPU_ARM_CORTEX_M4, 11, false}, {UC_CPU_ARM_CORTEX_M33, 2, true},
        {UC_CPU_ARM_CORTEX_M33, 3, true},  {UC_CPU_ARM_CORTEX_M33, 11, false}};

    for (size_t i = 0; i < COUNT(cases); i++) {
        static const uint32_t frame[] = {1,  2, 3,        4,
                                         12, 0, Code + 2, 0x01000000};
        uc_engine *uc =
            open_model(cases[i].model, UC_MODE_THUMB | UC_MODE_MCLASS);
        uint32_t mask;
        Taken taken;

        arm_write_words(uc, Data + 0x800, frame, COUNT(frame));
        write_reg(uc, UC_ARM_REG_MSP, Data + 0x800);
        write_reg(uc, UC_ARM_REG_FAULTMASK, 1);
        write_reg(uc, UC_ARM_REG_XPSR, 0x01000000 | cases[i].exception);
        write_reg(uc, UC_ARM_REG_LR, 0xfffffff9);
        taken = THUMB(uc, 0x4770, 0xbf00); /* bx lr; nop */
        mask = read_reg(uc, UC_ARM_REG_FAULTMASK);
        TEST_CHECK(!taken.calls && read_reg(uc, UC_ARM_REG_R0) == 1 &&
                   mask == cases[i].stays);
        TEST_MSG("model %d, exception %u: %u exceptions, FAULTMASK %x",
                 cases[i].model, cases[i].exception, taken.calls, mask);
        OK(uc_close(uc));
    }
}

/* An Arm instruction is at a multiple of 4. */
static void test_arm_pc_alignment(void)
{
    static const int models[] = {UC_CPU_ARM_926, UC_CPU_ARM_CORTEX_A15,
                                 UC_CPU_ARM_CORTEX_R5};
    static const uint32_t branches[] = {
        0xe12fff10, /* bx r0 */
        0xe12fff30, /* blx r0 */
        0xe49df004, /* pop {pc} */
        0xe89d8000, /* ldm sp, {pc} */
        0,          /* the run begins there */
    };

    for (size_t i = 0; i < COUNT(models) * COUNT(branches) * 2; i++) {
        const uint32_t branch = branches[i / 2 % COUNT(branches)];
        const uint32_t target = Code + 0x20 + (i & 1) * 2;
        uc_engine *uc =
            open_model(models[i / 2 / COUNT(branches)], UC_MODE_ARM);
        Taken taken = {0};
        uint32_t syndrome;
        uc_hook hook;

        for (int n = 0; n < 32; n++) {
            write_word(uc, Code + n * 4, 0xe1a00000); /* mov r0, r0 */
        }
        write_word(uc, Code, branch);
        write_word(uc, Data, target);
        write_reg(uc, UC_ARM_REG_R0, target);
        write_reg(uc, UC_ARM_REG_SP, Data);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, branch ? Code : target, Code + 0x40, 0, 0));
        syndrome = read_reg(uc, UC_ARM_REG_ESR);
        TEST_CHECK(taken.calls == (i & 1));
        TEST_CHECK(!(i & 1) || (taken.number == PrefetchAbort &&
                                taken.pc == target && syndrome == 0x8a000000));
        TEST_MSG("model %d, %x to %x: %u exceptions, the first %u at %x, "
                 "syndrome %x",
                 models[i / 2 / COUNT(branches)], branch, target, taken.calls,
                 taken.number, taken.pc, syndrome);
        OK(uc_close(uc));
    }
}

/* With SCTLR.A a load or store that is not aligned to its elements is a fault,
 * and transfers nothing. Some check their address without it. */
static void test_arm_alignment_check(void)
{
    static const struct {
        uint32_t code;
        uint8_t align, checked;
        const char *name;
    } cases[] = {
        /* TABLE */
        {0xe5d10000, 1, 1, "ldrb r0, [r1]"},
        {0xe1d100b0, 1, 2, "ldrh r0, [r1]"},
        {0xe1d100f0, 1, 2, "ldrsh r0, [r1]"},
        {0xe5910000, 1, 4, "ldr r0, [r1]"},
        {0xe4b10000, 1, 4, "ldrt r0, [r1]"},
        {0xe5c10000, 1, 1, "strb r0, [r1]"},
        {0xe1c100b0, 1, 2, "strh r0, [r1]"},
        {0xe5810000, 1, 4, "str r0, [r1]"},
        {0xe1c120d0, 4, 4, "ldrd r2, r3, [r1]"},
        {0xe891000c, 4, 4, "ldm r1, {r2, r3}"},
        {0xe881000c, 4, 4, "stm r1, {r2, r3}"},
        {0xed910a00, 4, 4, "vldr s0, [r1]"},
        {0xed910b00, 4, 4, "vldr d0, [r1]"},
        {0xed810b00, 4, 4, "vstr d0, [r1]"},
        {0xf421070f, 1, 1, "vld1.8 {d0}, [r1]"},
        {0xf421074f, 1, 2, "vld1.16 {d0}, [r1]"},
        {0xf421078f, 1, 4, "vld1.32 {d0}, [r1]"},
        {0xf42107cf, 1, 8, "vld1.64 {d0}, [r1]"},
        {0xf421071f, 8, 8, "vld1.8 {d0}, [r1:64]"},
        {0xf421084f, 1, 2, "vld2.16 {d0, d1}, [r1]"},
        {0xf401020f, 1, 1, "vst1.8 {d0-d3}, [r1]"},
        {0xf4010a4f, 1, 2, "vst1.16 {d0, d1}, [r1]"},
        {0xf4010aef, 16, 16, "vst1.64 {d0, d1}, [r1:128]"},
        {0xf40102ff, 32, 32, "vst1.64 {d0-d3}, [r1:256]"},
        {0xf401008f, 1, 4, "vst4.32 {d0, d1, d2, d3}, [r1]"},
        {0xf4a1088f, 1, 4, "vld1.32 {d0[1]}, [r1]"},
        {0xf4a1002f, 1, 1, "vld1.8 {d0[1]}, [r1]"},
        {0xf481044f, 1, 2, "vst1.16 {d0[1]}, [r1]"},
        {0xf481045f, 2, 2, "vst1.16 {d0[1]}, [r1:16]"},
        {0xf4a10c8f, 1, 4, "vld1.32 {d0[]}, [r1]"},
        {0xf4a10d1f, 2, 2, "vld2.8 {d0[], d1[]}, [r1:16]"},
        /* END */
    };

    for (size_t i = 0; i < COUNT(cases) * 4; i++) {
        const bool check = i & 1;
        const uint32_t cpsr = i & 2 ? Svc : Usr;
        const uint32_t align =
            check ? cases[i / 4].checked : cases[i / 4].align;
        uc_engine *uc = open_model(UC_CPU_ARM_CORTEX_A15, UC_MODE_ARM);

        write_reg(uc, UC_ARM_REG_C1_C0_2, 0xf00000);
        write_reg(uc, UC_ARM_REG_FPEXC, 0x40000000);
        write_cp(uc, SCTLR, read_cp(uc, SCTLR) | (uint32_t)check << 1);
        write_reg(uc, UC_ARM_REG_CPSR, cpsr);
        for (uint32_t offset = 0; offset < 32; offset++) {
            const bool fault = offset % align;
            uint8_t before[96], after[96];
            bool same = true;
            Taken taken;

            for (size_t n = 0; n < sizeof(before); n++) {
                before[n] = (uint8_t)(n * 7 + 1);
            }
            OK(uc_mem_write(uc, Data, before, sizeof(before)));
            for (int n = 0; n < 4; n++) {
                const uint64_t d = 0x5555000000000000 + (unsigned)n;

                OK(uc_reg_write(uc, UC_ARM_REG_D0 + n, &d));
                write_reg(uc, UC_ARM_REG_R0 + n, 0x5555);
            }
            write_reg(uc, UC_ARM_REG_R1, Data + offset);
            taken = ARM(uc, cases[i / 4].code);
            OK(uc_mem_read(uc, Data, after, sizeof(after)));
            for (int n = 0; n < 4; n++) {
                uint64_t d = 0;

                OK(uc_reg_read(uc, UC_ARM_REG_D0 + n, &d));
                same &= d == 0x5555000000000000 + (unsigned)n;
            }
            same &= read_reg(uc, UC_ARM_REG_R0) == 0x5555 &&
                    read_reg(uc, UC_ARM_REG_R1) == Data + offset &&
                    read_reg(uc, UC_ARM_REG_R2) == 0x5555 &&
                    read_reg(uc, UC_ARM_REG_R3) == 0x5555 &&
                    !memcmp(before, after, sizeof(before));
            TEST_CHECK(taken.calls == fault &&
                       (!fault || (taken.number == DataAbort &&
                                   taken.pc == Code && same)));
            TEST_MSG("%s, check %d, CPSR %x, offset %u: %u exceptions, the "
                     "first %u, unchanged %d",
                     cases[i / 4].name, check, cpsr, offset, taken.calls,
                     taken.number, same);
        }
        OK(uc_close(uc));
    }
}

/* An engine in a privileged mode; it starts in the non-secure state. */
static uc_engine *open_svc(int model)
{
    uc_engine *uc = open_model(model, UC_MODE_ARM);

    write_reg(uc, UC_ARM_REG_CPSR, Svc);
    return uc;
}

/* Writes a coprocessor register as the guest does, in its state. */
static void guest_write_cp(uc_engine *uc, uint32_t mrc, uint32_t value)
{
    Taken taken;

    write_reg(uc, UC_ARM_REG_R0, value);
    taken = ARM(uc, mrc & ~(1u << 20));
    TEST_CHECK(!taken.calls);
    TEST_MSG("%x: exception %u", mrc, taken.number);
}

/* The tests map the first memory again at Alias. What they use of it there is
 * Shared, which holds code or data. */
enum { Alias = 0x40000000, Shared = Code + 0x8000 };

/* Translation with one mapping of the memory for privileged code, and with an
 * entry of the test for the addresses from Alias on */
static void translate_on(uc_engine *uc, bool lpae, uint32_t entry,
                         uint32_t sctlr)
{
    if (lpae) {
        write_word(uc, Tables, 0x701);
        write_word(uc, Tables + 8, entry);
        guest_write_cp(uc, MAIR0, 0xff);
        guest_write_cp(uc, TTBCR, 0x80000000);
    } else {
        write_word(uc, Tables, 0x402);
        write_word(uc, Tables + (Alias >> 18), entry);
        guest_write_cp(uc, DACR, 1);
        guest_write_cp(uc, TTBCR, 0);
    }
    guest_write_cp(uc, TTBR0, Tables);
    guest_write_cp(uc, SCTLR, sctlr);
}

static uint32_t guest_read_cp(uc_engine *uc, uint32_t mrc)
{
    TEST_CHECK(!ARM(uc, mrc).calls);
    return read_reg(uc, UC_ARM_REG_R0);
}

/* CPSR.PAN takes user memory away from the loads and stores of privileged
 * code, but not from its LDRT and STRT, nor from its branches. */
static void test_arm_privileged_access_never(void)
{
    static const struct {
        uint32_t code;
        bool data;
        const char *name;
    } cases[] = {{0xe5904000, true, "ldr"},
                 {0xe5804000, true, "str"},
                 {0xe4b04000, false, "ldrt"},
                 {0xe4a04000, false, "strt"},
                 {0xe12fff30, false, "blx"}};

    for (size_t i = 0; i < COUNT(cases) * 16; i++) {
        const bool pan = i & 1, user = i & 2, lpae = i & 4, nonsecure = i & 8;
        const bool privileged =
            cases[i / 16].data || cases[i / 16].code >> 24 == 0xe1;
        const bool fault = user ? pan && cases[i / 16].data : !privileged;
        uc_engine *uc = open_svc(UC_CPU_ARM_MAX);
        Taken taken;

        write_word(uc, Shared, 0xe12fff1e); /* bx lr */
        write_cp(uc, SCR, nonsecure);
        translate_on(uc, lpae,
                     lpae   ? user ? 0x741 : 0x701
                     : user ? 0xc02
                            : 0x402,
                     guest_read_cp(uc, SCTLR) | 1);
        write_reg(uc, UC_ARM_REG_CPSR, Svc | (uint32_t)pan << 22);
        write_reg(uc, UC_ARM_REG_R0, Alias + Shared);
        write_reg(uc, UC_ARM_REG_R4, 0xe12fff1e);
        taken = ARM(uc, cases[i / 16].code);
        TEST_CHECK(taken.calls == fault &&
                   (!fault || (taken.number == DataAbort && taken.pc == Code)));
        TEST_MSG("%s, PAN %d, user memory %d, long descriptors %d, NS %d: %u "
                 "exceptions, the first %u at %x",
                 cases[i / 16].name, pan, user, lpae, nonsecure, taken.calls,
                 taken.number, taken.pc);
        OK(uc_close(uc));
    }
}

/* The two address translations that heed CPSR.PAN; mcr p15, 0, r0, c7, c8, 0
 * and c7, c9, 0, each with mrrc p15, 0, r2, r3, c7 */
static void test_arm_translate_with_pan(void)
{
    for (int i = 0; i < 8; i++) {
        const bool pan = i & 1, heeds = i & 2, nonsecure = i & 4;
        uc_engine *uc = open_svc(UC_CPU_ARM_MAX);
        const uint32_t want = pan && heeds ? 0x81b : Data;
        uint32_t par;
        Taken taken;

        write_cp(uc, SCR, nonsecure);
        translate_on(uc, true, 0x741, guest_read_cp(uc, SCTLR) | 1);
        write_reg(uc, UC_ARM_REG_CPSR, Svc | (uint32_t)pan << 22);
        write_reg(uc, UC_ARM_REG_R0, Alias + Data);
        taken = ARM(uc, heeds ? 0xee070f19 : 0xee070f18, 0xec532f07);
        par = read_reg(uc, UC_ARM_REG_R2);
        TEST_CHECK(!taken.calls && (par & 1 ? par : par & 0xfffff000) == want);
        TEST_MSG("PAN %d, c%d, NS %d: %u exceptions, PAR %x", pan, 8 + heeds,
                 nonsecure, taken.calls, par);
        OK(uc_close(uc));
    }
}

/* SCTLR bit 23 chooses the format of the short descriptors on Armv6 alone. A
 * small page has one set of permissions in the later one, and one for each
 * quarter in the older. */
static void test_arm_short_descriptor_format(void)
{
    static const struct {
        int model;
        bool chooses;
    } models[] = {{UC_CPU_ARM_1136, true},       {UC_CPU_ARM_1176, true},
                  {UC_CPU_ARM_CORTEX_A7, false}, {UC_CPU_ARM_CORTEX_A8, false},
                  {UC_CPU_ARM_CORTEX_A9, false}, {UC_CPU_ARM_CORTEX_A15, false},
                  {UC_CPU_ARM_MAX, false}};

    for (size_t i = 0; i < COUNT(models) * 2; i++) {
        const bool xp = i & 1;
        uc_engine *uc = open_svc(models[i / 2].model);

        /* The page at Alias is that at Data, for everybody. */
        write_word(uc, Tables + 0x4000, Data | 0x32);
        translate_on(uc, false, (Tables + 0x4000) | 1,
                     (guest_read_cp(uc, SCTLR) & ~(1u << 23)) |
                         (uint32_t)xp << 23 | 1);
        for (uint32_t offset = 0; offset < 0x1000; offset += 0x400) {
            const bool fault = models[i / 2].chooses && !xp && offset;
            Taken taken;

            write_reg(uc, UC_ARM_REG_R0, Alias + offset);
            taken = ARM(uc, 0xe5904000); /* ldr r4, [r0] */
            TEST_CHECK(taken.calls == fault);
            TEST_MSG("model %d, bit 23 %d, offset %x: %u exceptions, the first "
                     "%u",
                     models[i / 2].model, xp, offset, taken.calls,
                     taken.number);
        }
        OK(uc_close(uc));
    }
}

/* Which sections code is fetched from: SCTLR.WXN and UWXN, SCR.SIF and XN */
static void test_arm_short_descriptor_execution(void)
{
    enum { WXN = 1 << 19, UWXN = 1 << 20, SIF = 1 << 9 };
    static const struct {
        int model;
        uint32_t entry, sctlr, scr, cpsr;
        bool fetched;
    } cases[] = {
        {UC_CPU_ARM_CORTEX_A15, 0x0c02, 0, 1, Svc, true},
        {UC_CPU_ARM_CORTEX_A15, 0x0c12, 0, 1, Svc, false}, /* XN */
        {UC_CPU_ARM_CORTEX_A15, 0x0c03, 0, 1, Svc, false}, /* PXN */
        {UC_CPU_ARM_CORTEX_A15, 0x0c03, 0, 1, Usr, true},
        {UC_CPU_ARM_CORTEX_A15, 0x0402, 0, 1, Usr, false},
        {UC_CPU_ARM_CORTEX_A15, 0x0c02, WXN, 1, Svc, false},
        {UC_CPU_ARM_CORTEX_A15, 0x0c02, WXN, 1, Usr, false},
        {UC_CPU_ARM_CORTEX_A15, 0x0802, WXN, 1, Svc, false},
        {UC_CPU_ARM_CORTEX_A15, 0x0802, WXN, 1, Usr, true},
        {UC_CPU_ARM_CORTEX_A15, 0x8c02, WXN, 1, Svc, true},
        {UC_CPU_ARM_CORTEX_A15, 0x0c02, UWXN, 1, Svc, false},
        {UC_CPU_ARM_CORTEX_A15, 0x0c02, UWXN, 1, Usr, true},
        {UC_CPU_ARM_CORTEX_A15, 0x0802, UWXN, 1, Svc, true},
        {UC_CPU_ARM_CORTEX_A15, 0x80c02, 0, 0, Svc, true}, /* NS */
        {UC_CPU_ARM_CORTEX_A15, 0x80c02, 0, SIF, Svc, false},
        {UC_CPU_ARM_CORTEX_A15, 0x0c02, 0, SIF, Svc, true},
        {UC_CPU_ARM_1176, 0x0c02, 1 << 23, 1, Svc, true},
        {UC_CPU_ARM_1176, 0x0c12, 1 << 23, 1, Svc, false},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        uc_engine *uc = open_svc(cases[i].model);
        Taken taken = {0};
        uint32_t sctlr;
        uc_hook hook;

        write_cp(uc, SCR, cases[i].scr);
        sctlr = guest_read_cp(uc, SCTLR);
        translate_on(uc, false, cases[i].entry, sctlr | 1);
        /* With SCTLR.WXN no code runs in memory that can be written. */
        write_word(uc, Tables, 0x8402);
        guest_write_cp(uc, SCTLR, sctlr | 1 | cases[i].sctlr);
        write_word(uc, Shared, 0xe1a00000); /* mov r0, r0 */
        write_reg(uc, UC_ARM_REG_CPSR, cases[i].cpsr);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, Alias + Shared, Alias + Shared + 4, 0, 0));
        TEST_CHECK(taken.calls == !cases[i].fetched &&
                   (!taken.calls || (taken.number == PrefetchAbort &&
                                     taken.pc == Alias + Shared)));
        TEST_MSG("model %d, section %x, SCTLR %x, SCR %x, CPSR %x: %u "
                 "exceptions, the first %u at %x",
                 cases[i].model, cases[i].entry, cases[i].sctlr, cases[i].scr,
                 cases[i].cpsr, taken.calls, taken.number, taken.pc);
        OK(uc_close(uc));
    }
}

/* The descriptors of 64 bits: a block's other bits, the address bits that Armv8
 * has not, and a table that is not there */
static void test_arm_long_descriptors(void)
{
    for (int i = 0; i < 2; i++) {
        const bool v8 = i;
        uc_engine *uc = open_svc(v8 ? UC_CPU_ARM_MAX : UC_CPU_ARM_CORTEX_A15);
        uint32_t syndrome;
        Taken taken;

        write_word(uc, Data, 0x1234);
        translate_on(uc, true, 0x701, guest_read_cp(uc, SCTLR) | 1);
        for (int bit = 11; bit < 48; bit++) {
            const bool fault = bit >= 40 && v8;

            if (bit >= 30 && bit < 40) {
                continue;
            }
            write_word(uc, Tables + 8,
                       0x701 | (bit < 30 && bit > 11 ? 1u << bit : 0));
            write_word(uc, Tables + 12, bit < 40 ? 0 : 1u << (bit - 32));
            write_reg(uc, UC_ARM_REG_R0, 0);
            write_reg(uc, UC_ARM_REG_R4, 0);
            write_reg(uc, UC_ARM_REG_R1, Alias + Data);
            /* mcr p15, 0, r0, c8, c7, 0; ldr r4, [r1] */
            taken = ARM(uc, 0xee080f17, 0xe5914000);
            syndrome = read_reg(uc, UC_ARM_REG_ESR) & 0x3f;
            TEST_CHECK(taken.calls == fault &&
                       (fault ? taken.number == DataAbort && syndrome == 1
                              : read_reg(uc, UC_ARM_REG_R4) == 0x1234));
            TEST_MSG("Armv%d, bit %d: %u exceptions, the first %u, DFSC %x",
                     7 + v8, bit, taken.calls, taken.number, syndrome);
        }
        write_word(uc, Tables + 8, 0x80000003);
        write_word(uc, Tables + 12, 0);
        write_reg(uc, UC_ARM_REG_R0, 0);
        taken = ARM(uc, 0xee080f17, 0xe5914000);
        syndrome = read_reg(uc, UC_ARM_REG_ESR) & 0x3f;
        TEST_CHECK(taken.calls == 1 && taken.number == DataAbort &&
                   syndrome == 0x16);
        TEST_MSG("Armv%d, no table: %u exceptions, the first %u, DFSC %x",
                 7 + v8, taken.calls, taken.number, syndrome);
        OK(uc_close(uc));
    }
}

/* What stage 1 gives to stage 2 has 40 bits. */
static void test_arm_intermediate_address(void)
{
    static const int models[] = {UC_CPU_ARM_CORTEX_A7, UC_CPU_ARM_CORTEX_A15,
                                 UC_CPU_ARM_MAX};

    for (size_t i = 0; i < COUNT(models); i++) {
        const uint32_t stage2 = Tables + 0x2000; /* for 40 bits */
        uc_engine *uc = open_svc(models[i]);
        uint32_t value;
        Taken taken;

        /* The GB from 4 GB on is the first memory again. */
        write_word(uc, stage2, 0x7fd);
        write_word(uc, stage2 + 4 * 8, 0x7fd);
        write_word(uc, Data, 0x1234);
        translate_on(uc, true, 0x701, guest_read_cp(uc, SCTLR));
        write_word(uc, Tables + 12, 1); /* bits 32 to 63 of the entry */
        write_reg(uc, UC_ARM_REG_CPSR, Hyp);
        guest_write_cp(uc, VTCR, 0x80000058);
        write_reg(uc, UC_ARM_REG_R0, stage2);
        write_reg(uc, UC_ARM_REG_R1, 0);
        taken = ARM(uc, 0xec410f62); /* mcrr p15, 6, r0, r1, c2 */
        TEST_CHECK(!taken.calls);
        guest_write_cp(uc, HCR, 1);
        write_reg(uc, UC_ARM_REG_CPSR, Svc);
        guest_write_cp(uc, SCTLR, guest_read_cp(uc, SCTLR) | 1);
        write_reg(uc, UC_ARM_REG_R0, Alias + Data);
        write_reg(uc, UC_ARM_REG_R4, 0);
        taken = ARM(uc, 0xe5904000); /* ldr r4, [r0] */
        value = read_reg(uc, UC_ARM_REG_R4);
        TEST_CHECK(!taken.calls && value == 0x1234);
        TEST_MSG("model %d: %u exceptions, the first %u, read %x", models[i],
                 taken.calls, taken.number, value);
        OK(uc_close(uc));
    }
}

/* A mode that there is not, or CPSR.IL, leads an Armv8 processor to the illegal
 * execution state, in which each instruction is undefined, also one that its
 * condition skips. */
static void test_arm_illegal_state(void)
{
    enum { Illegal = 1 << 20, Eq = 0x0400, T = 0x20 }; /* IT for one more */
    static const uint32_t states[] = {Svc, Usr, Svc | T, Svc | T | Eq};

    for (size_t i = 0; i < COUNT(states) * 4; i++) {
        const bool v8 = i & 1, illegal = i & 2;
        const uint32_t cpsr = states[i / 4];
        uc_engine *uc = open_model(v8 ? UC_CPU_ARM_MAX : UC_CPU_ARM_CORTEX_A15,
                                   UC_MODE_ARM);
        const bool fault = v8 && illegal;
        Taken taken;

        write_reg(uc, UC_ARM_REG_CPSR, cpsr | (illegal ? Illegal : 0));
        /* mov r0, r0, or movs r0, #1 and nop */
        taken = cpsr & T ? THUMB(uc, 0x2001, 0xbf00) : ARM(uc, 0xe1a00000);
        TEST_CHECK(taken.calls == fault &&
                   (!fault || (taken.number == Undefined && taken.pc == Code)));
        TEST_MSG("Armv%d, CPSR %x, IL %d: %u exceptions, the first %u at %x",
                 7 + v8, cpsr, illegal, taken.calls, taken.number, taken.pc);
        OK(uc_close(uc));
    }

    for (int i = 0; i < 4; i++) {
        const bool returns = i & 1, legal = i & 2;
        uc_engine *uc = open_model(UC_CPU_ARM_MAX, UC_MODE_ARM);
        const uint32_t at = returns ? Code + 0x20 : Code + 4;
        Taken taken;
        uint32_t mode;

        /* msr cpsr_c, #0x1e or #0x10, or movs pc, lr; mov r0, r0 */
        write_reg(uc, UC_ARM_REG_CPSR, Svc);
        write_reg(uc, UC_ARM_REG_SPSR, legal ? Usr : 0x1de);
        write_reg(uc, UC_ARM_REG_LR, at);
        for (uint32_t n = 0; n < 0x40; n += 4) {
            write_word(uc, Code + n, 0xe1a00000);
        }
        write_word(uc, Code,
                   returns ? 0xe1b0f00e
                   : legal ? 0xe321f010
                           : 0xe321f01e);
        taken = run_to(uc, false, Code + 0x30);
        mode = read_reg(uc, UC_ARM_REG_CPSR) & 0x1f;
        TEST_CHECK(mode == (legal ? 0x10 : 0x13) && taken.calls == !legal &&
                   (legal || (taken.number == Undefined && taken.pc == at)));
        TEST_MSG("%s, legal %d: mode %x, %u exceptions, the first %u at %x",
                 returns ? "movs pc, lr" : "msr cpsr_c", legal, mode,
                 taken.calls, taken.number, taken.pc);
        OK(uc_close(uc));
    }
}

/* A register that a core has or has not, and what it reads as */
typedef struct {
    const char *name;
    int model;
    uint32_t code; /* mrc of R0, or mcr of it */
    uint32_t cpsr;
    uint32_t read;
    bool undefined;
} Register;

static void check_registers(const Register *registers, size_t count)
{
    enum { Keep = 0x1234 };

    for (size_t i = 0; i < count; i++) {
        uc_engine *uc = open_model(registers[i].model, UC_MODE_ARM);
        uint32_t r0;
        Taken taken;

        write_reg(uc, UC_ARM_REG_CPSR, registers[i].cpsr);
        write_reg(uc, UC_ARM_REG_R0, Keep);
        taken = ARM(uc, registers[i].code);
        r0 = read_reg(uc, UC_ARM_REG_R0);
        TEST_CHECK_(taken.calls == registers[i].undefined &&
                        (!taken.calls || taken.number == Undefined) &&
                        r0 ==
                            (registers[i].undefined ? Keep : registers[i].read),
                    "%s, %zu", registers[i].name, i);
        TEST_MSG("%u exceptions, %08x", taken.calls, r0);
        OK(uc_close(uc));
    }
}

/* The registers of the debug architecture that nothing is behind */
static void test_arm_debug_registers(void)
{
    static const Register registers[] = {
        {"DBGDCCINT", UC_CPU_ARM_CORTEX_A15, 0xee100e12, Svc, 0},
        {"DBGVCR", UC_CPU_ARM_CORTEX_A15, 0xee100e17, Svc, 0},
        {"DBGOSDLR", UC_CPU_ARM_CORTEX_A15, 0xee110e93, Svc, 0},
        {"DBGDTRRXint", UC_CPU_ARM_CORTEX_A15, 0xee100e15, Usr, 0},
        {"DBGCLAIMSET", UC_CPU_ARM_CORTEX_A15, 0xee170ed8, Svc, 0xff},
        {"DBGCLAIMCLR", UC_CPU_ARM_CORTEX_A15, 0xee170ed9, Svc, 0},
        {"DBGDSCRint", UC_CPU_ARM_CORTEX_A15, 0xee100e11, Svc, 0},
    };

    check_registers(registers, COUNT(registers));
}

/* DBGOSDLR of the models that have the double lock, and of one without */
static void test_arm_double_lock(void)
{
    for (int has = 0; has < 2; has++) {
        uc_engine *uc = open_model(
            has ? UC_CPU_ARM_CORTEX_A7 : UC_CPU_ARM_CORTEX_A8, UC_MODE_ARM);
        Taken taken;

        write_reg(uc, UC_ARM_REG_R0, 0x1234);
        write_reg(uc, UC_ARM_REG_R1, 3);
        /* mcr p14, 0, r1, c1, c3, 4; mrc p14, 0, r0, c1, c3, 4 */
        taken = ARM(uc, 0xee011e93, 0xee110e93);
        TEST_CHECK(!taken.calls &&
                   read_reg(uc, UC_ARM_REG_R0) == (uint32_t)has);
        OK(uc_close(uc));
    }
}

/* The registers that identify a model, and those that it has none of */
static void test_arm_model_registers(void)
{
    enum { Mon = 0x1d6 };
    static const Register registers[] = {
        /* reserved identification registers of Armv8 */
        {"c0, c3, 0", UC_CPU_ARM_MAX, 0xee100f13, Svc, 0},
        {"c0, c15, 7", UC_CPU_ARM_MAX, 0xee100fff, Svc, 0},
        {"c0, c3, 0", UC_CPU_ARM_CORTEX_A15, 0xee100f13, Svc, 0},
        /* TLBTR came with Armv6. */
        {"TLBTR", UC_CPU_ARM_926, 0xee100f70, Svc, 0x41069265},
        {"TLBTR", UC_CPU_ARM_CORTEX_A15, 0xee100f70, Svc, 0},
        /* The older cores read the MIDR there. */
        {"REVIDR", UC_CPU_ARM_CORTEX_A7, 0xee100fd0, Svc, 0},
        {"REVIDR", UC_CPU_ARM_CORTEX_A15, 0xee100fd0, Svc, 0},
        {"REVIDR", UC_CPU_ARM_CORTEX_A8, 0xee100fd0, Svc, 0x410fc080},
        /* no translation, so no result of one */
        {"PAR", UC_CPU_ARM_CORTEX_R5, 0xee170f14, Svc, 0, true},
        {"PAR", UC_CPU_ARM_CORTEX_A8, 0xee170f14, Svc, 0},
        /* registers of a mode that the core has not */
        {"HCR", UC_CPU_ARM_CORTEX_A9, 0xee910f11, Mon, 0, true},
        {"HCR", UC_CPU_ARM_CORTEX_A15, 0xee910f11, Mon, 0},
        /* after a reset */
        {"SCTLR", UC_CPU_ARM_926, 0xee110f10, Svc, 0x00050078},
        {"SCTLR", UC_CPU_ARM_1026, 0xee110f10, Svc, 0x00050078},
        {"SCTLR", UC_CPU_ARM_11MPCORE, 0xee110f10, Svc, 0x00054078},
    };

    check_registers(registers, COUNT(registers));
}

/* A program in User mode changes the order of the bytes. */
static void test_arm_user_endianness(void)
{
    uc_engine *uc = open_model(UC_CPU_ARM_CORTEX_A15, UC_MODE_ARM);
    uint32_t r1, cpsr;
    Taken taken;

    write_word(uc, Data, 0x44332211);
    write_reg(uc, UC_ARM_REG_CPSR, Usr);
    write_reg(uc, UC_ARM_REG_R0, 0x200);
    write_reg(uc, UC_ARM_REG_R2, Data);
    taken = ARM(uc, 0xe122f000, 0xe5921000); /* msr cpsr_x, r0; ldr r1, [r2] */
    r1 = read_reg(uc, UC_ARM_REG_R1);
    cpsr = read_reg(uc, UC_ARM_REG_CPSR);
    TEST_CHECK(!taken.calls && r1 == 0x11223344 && cpsr == (Usr | 0x200));
    TEST_MSG("%08x, CPSR %x", r1, cpsr);
    OK(uc_close(uc));
}

/* The performance monitors: how many counters a model has, and the cycle
 * counter, whose cycles are those of the host's clock at 1 GHz. */
static void test_arm_counters(void)
{
    enum {
        PMCNTENSET = 0xee190f3c,
        PMOVSR = 0xee190f7c,
        PMCCNTR = 0xee190f1d,
        CounterE = 1,
    };
    static const struct {
        int model;
        uint32_t control; /* PMCR after a reset */
    } models[] = {
        {UC_CPU_ARM_CORTEX_A8, 0x41002000}, {UC_CPU_ARM_CORTEX_A9, 0x41093000},
        {UC_CPU_ARM_CORTEX_A7, 0x41072000}, {UC_CPU_ARM_CORTEX_A15, 0x410f3000},
        {UC_CPU_ARM_CORTEX_R5, 0x41151800}, {UC_CPU_ARM_MAX, 0x410f3000},
    };

    for (size_t i = 0; i < COUNT(models); i++) {
        const uint32_t counters = (1u << (models[i].control >> 11 & 31)) - 1;
        uc_engine *uc = open_model(models[i].model, UC_MODE_ARM);
        const uint32_t control = (uint32_t)read_cp(uc, PMCR);
        const clock_t start = clock();
        uint32_t cycles, enabled, flags, count;
        Taken taken;

        write_reg(uc, UC_ARM_REG_R0, CounterE);
        write_reg(uc, UC_ARM_REG_R1, 0xffffffff);
        /* mcr PMCR, r0; mcr PMCNTENSET, r1; mcr PMSWINC, r1; mrc r2,
         * PMCNTENSET; mcr PMCCNTR, r1 */
        taken =
            ARM(uc, 0xee090f1c, 0xee091f3c, 0xee091f9c, 0xee192f3c, 0xee091f1d);
        do {
            cycles = (uint32_t)read_cp(uc, PMCCNTR) + 1;
        } while (cycles < 1000 && clock() - start < 10 * CLOCKS_PER_SEC);
        flags = (uint32_t)read_cp(uc, PMOVSR);
        enabled = read_reg(uc, UC_ARM_REG_R2);
        count = (uint32_t)read_cp(uc, PMEVCNTR0);
        TEST_CHECK_(!taken.calls && control == models[i].control &&
                        enabled == (0x80000000 | counters) && cycles >= 1000 &&
                        flags == 0x80000000 && count == 1,
                    "model %d", models[i].model);
        TEST_MSG("%u exceptions at %x, PMCR %x, on %x, %u cycles, "
                 "overflows %x, counted %x",
                 taken.calls, taken.pc, control, enabled, cycles, flags, count);
        OK(uc_close(uc));
    }
}

/* What EL2 and EL3 trap */
enum {
    HSTR_REG = 0xee910f71, /* HSTR alone is a type of Windows */
    PMUSERENR = 0xee190f1e,
    HSCTLR = 0xee910f10,
    Mon = 0x1d6,
    MonitorTrap = 29,
    TrapWFI = 1 << 12, /* SCR.TWI */
};

/* The class and the immediate part of a syndrome: 0 when an instruction is
 * undefined, 3 and 5 for the coprocessors 15 and 14, 10 for BXJ */
static uint32_t syndrome_class(uc_engine *uc)
{
    return read_reg(uc, UC_ARM_REG_ESR) >> 26;
}

/* HCR.TID1 and TID3 trap the registers that identify the processor, those that
 * came with Armv8 only there. */
static void test_arm_identification_traps(void)
{
    static const struct {
        const char *name;
        uint32_t mrc, group;
        bool v8;
    } registers[] = {
        {"TCMTR", 0xee100f50, 1},          {"TLBTR", 0xee100f70, 1},
        {"REVIDR", 0xee100fd0, 1},         {"AIDR", 0xee300ff0, 1},
        {"ID_PFR0", 0xee100f11, 3},        {"ID_PFR1", 0xee100f31, 3},
        {"ID_DFR0", 0xee100f51, 3},        {"ID_AFR0", 0xee100f71, 3},
        {"ID_MMFR0", 0xee100f91, 3},       {"ID_MMFR1", 0xee100fb1, 3},
        {"ID_MMFR2", 0xee100fd1, 3},       {"ID_MMFR3", 0xee100ff1, 3},
        {"ID_ISAR0", 0xee100f12, 3},       {"ID_ISAR5", 0xee100fb2, 3},
        {"ID_MMFR4", 0xee100fd2, 3, true},
    };
    static const int models[] = {UC_CPU_ARM_CORTEX_A7, UC_CPU_ARM_CORTEX_A15,
                                 UC_CPU_ARM_MAX};

    for (size_t m = 0; m < COUNT(models); m++) {
        for (size_t i = 0; i < COUNT(registers); i++) {
            for (uint32_t group = 1; group <= 3; group += 2) {
                const bool trapped =
                    registers[i].group == group &&
                    (!registers[i].v8 || models[m] == UC_CPU_ARM_MAX);
                uc_engine *uc = open_model(models[m], UC_MODE_ARM);
                uint32_t class = 0;
                Taken taken;

                write_cp(uc, HCR, 1 << (15 + group));
                taken = ARM(uc, registers[i].mrc);
                if (taken.calls) {
                    class = syndrome_class(uc);
                }
                TEST_CHECK_(taken.calls == trapped &&
                                class == (trapped ? 3u : 0u),
                            "model %d, HCR.TID%u, %s", models[m], group,
                            registers[i].name);
                TEST_MSG("%u exceptions, class %u", taken.calls, class);
                OK(uc_close(uc));
            }
        }
    }
}

/* HSTR traps ThumbEE, Jazelle and BXJ on Armv7 only. Its traps of coprocessor
 * 15 come before the exception for a register that EL1 has not. */
static void test_arm_hstr_traps(void)
{
    enum { TTEE = 1 << 16, TJDBX = 1 << 17, All = 0xffff };
    static const struct {
        const char *name;
        uint32_t code, mode, hstr;
        uint32_t calls, number, class;
        bool enabled; /* PMUSERENR.EN */
        bool v8;
    } cases[] = {
        {"TEECR", 0xeed00e10, Svc, TTEE, 1, Undefined, 5},
        {"TEECR", 0xeed00e10, Svc, TJDBX | All, 0},
        {"TEEHBR", 0xeed10e10, Svc, TTEE, 1, Undefined, 5},
        {"TEEHBR", 0xeed10e10, Usr, TTEE, 1, Undefined, 5},
        {"TEEHBR", 0xeed10e10, Usr, TJDBX, 0},
        {"JOSCR", 0xeef10e10, Svc, TJDBX, 1, Undefined, 5},
        {"JOSCR", 0xeef10e10, Svc, TTEE, 0},
        {"JMCR", 0xeef20e10, Svc, TJDBX, 1, Undefined, 5},
        {"JMCR", 0xeef20e10, Svc, TJDBX, 0, 0, 0, false, true},
        {"BXJ", 0xe12fff21, Svc, TJDBX, 1, 12, 10},
        {"BXJ", 0xe12fff21, Usr, TJDBX, 1, 12, 10},
        {"BXJ", 0xe12fff21, Hyp, TJDBX, 0},
        {"BXJ", 0xe12fff21, Svc, TTEE, 0},
        {"BXJ", 0xe12fff21, Svc, TJDBX, 0, 0, 0, false, true},
        /* a register that does not exist */
        {"c5, c2", 0xee150f12, Svc, 1 << 5, 1, Undefined, 3},
        {"c5, c2", 0xee150f12, Svc, 1 << 6, 1, Undefined, 0},
        {"c5, c2", 0xee150f12, Usr, 1 << 5, 1, Undefined, 0},
        /* one that PMUSERENR gives to EL0 */
        {"PMCR", 0xee190f1c, Usr, 1 << 9, 1, Undefined, 3, true},
        {"PMCR", 0xee190f1c, Usr, 0, 0, 0, 0, true},
        {"PMCR", 0xee190f1c, Svc, 1 << 9, 1, Undefined, 3},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        uc_engine *uc = open_model(
            cases[i].v8 ? UC_CPU_ARM_MAX : UC_CPU_ARM_CORTEX_A15, UC_MODE_ARM);
        uint32_t class = 0;
        Taken taken;

        write_cp(uc, HSTR_REG, cases[i].hstr);
        write_cp(uc, PMUSERENR, cases[i].enabled);
        write_reg(uc, UC_ARM_REG_CPSR, cases[i].mode);
        write_reg(uc, UC_ARM_REG_R1, Code + 4);
        taken = ARM(uc, cases[i].code);
        if (taken.calls) {
            class = syndrome_class(uc);
        }
        TEST_CHECK_(
            taken.calls == cases[i].calls && taken.number == cases[i].number &&
                class == cases[i].class && (!taken.calls || taken.pc == Code),
            "case %d, %s", (int)i, cases[i].name);
        TEST_MSG("%u exceptions, number %u, class %u, at %x", taken.calls,
                 taken.number, class, taken.pc);
        OK(uc_close(uc));
    }
}

/* Hyp mode has its own SPSR under the name SPSR_hyp, too. */
static void test_arm_spsr_hyp(void)
{
    uc_engine *uc = open_model(UC_CPU_ARM_CORTEX_A15, UC_MODE_ARM);
    uint32_t r0, r2;
    Taken taken;

    write_reg(uc, UC_ARM_REG_CPSR, Hyp);
    write_reg(uc, UC_ARM_REG_R1, Svc);
    /* msr spsr_hyp, r1; mrs r0, spsr_hyp; mrs r2, spsr */
    taken = ARM(uc, 0xe16ef301, 0xe14e0300, 0xe14f2000);
    r0 = read_reg(uc, UC_ARM_REG_R0);
    r2 = read_reg(uc, UC_ARM_REG_R2);
    TEST_CHECK(!taken.calls && r0 == Svc && r2 == Svc);
    TEST_MSG("%u exceptions, %x, %x", taken.calls, r0, r2);
    OK(uc_close(uc));
}

/* WFI is trapped by SCR.TWI on Armv8, outside Monitor mode, and by the SCTLR of
 * the state that EL0 runs in. */
static void test_arm_wfi_traps(void)
{
    enum { DoNotTrap = 1 << 16 }; /* SCTLR.nTWI */
    static const struct {
        const char *name;
        int model;
        uint32_t scr, mode, sctlr, secure_sctlr;
        uint32_t calls, number;
    } cases[] = {
        {"v7", UC_CPU_ARM_CORTEX_A15, 1 | TrapWFI, Svc, DoNotTrap, DoNotTrap,
         0},
        {"non-secure", UC_CPU_ARM_MAX, 1 | TrapWFI, Svc, DoNotTrap, DoNotTrap,
         1, MonitorTrap},
        {"secure", UC_CPU_ARM_MAX, TrapWFI, Svc, DoNotTrap, DoNotTrap, 1,
         MonitorTrap},
        {"monitor", UC_CPU_ARM_MAX, TrapWFI, Mon, DoNotTrap, DoNotTrap, 0},
        {"secure user", UC_CPU_ARM_MAX, 0, Usr, 0, DoNotTrap, 0},
        {"secure user", UC_CPU_ARM_MAX, 0, Usr, DoNotTrap, 0, 1, Undefined},
        {"user", UC_CPU_ARM_MAX, 1, Usr, 0, DoNotTrap, 1, Undefined},
        {"user", UC_CPU_ARM_MAX, 1, Usr, DoNotTrap, 0, 0},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        uc_engine *uc = open_model(cases[i].model, UC_MODE_ARM);
        uc_arm_cp_reg secure = name_cp(SCTLR, cases[i].secure_sctlr);
        Taken taken;

        secure.sec = 1;
        OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &secure));
        write_cp(uc, SCTLR, cases[i].sctlr);
        write_cp(uc, SCR, cases[i].scr);
        write_reg(uc, UC_ARM_REG_CPSR, cases[i].mode);
        taken = ARM(uc, 0xe320f003); /* wfi */
        TEST_CHECK_(taken.calls == cases[i].calls &&
                        taken.number == cases[i].number,
                    "case %d, %s", (int)i, cases[i].name);
        TEST_MSG("%u exceptions, number %u", taken.calls, taken.number);
        OK(uc_close(uc));
    }
}

/* A fault of the tables of Hyp mode has no syndrome of the instruction. */
static void test_arm_hyp_fault_syndrome(void)
{
    uc_engine *uc = open_model(UC_CPU_ARM_CORTEX_A15, UC_MODE_ARM);
    uc_arm_cp_reg httbr = {
        .cp = 15, .is64 = 1, .opc1 = 4, .crm = 2, .val = Tables};
    const uint64_t first = 0x741; /* a block of 1 GB at 0 */
    uint32_t syndrome;
    Taken taken;

    arm_write_le64(uc, Tables, first);
    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &httbr));
    write_reg(uc, UC_ARM_REG_CPSR, Hyp);
    write_cp(uc, HSCTLR, 1);
    write_reg(uc, UC_ARM_REG_R0, 0x40000000);
    taken = ARM(uc, 0xe5901000); /* ldr r1, [r0] */
    syndrome = read_reg(uc, UC_ARM_REG_ESR);
    TEST_CHECK(taken.calls == 1 && taken.number == DataAbort &&
               taken.pc == Code && syndrome >> 26 == 0x25 &&
               !(syndrome & 1 << 24));
    TEST_MSG("%u exceptions, number %u at %x, syndrome %x", taken.calls,
             taken.number, taken.pc, syndrome);
    OK(uc_close(uc));
}

/* After a section has got other memory, TLBIMVA of any address in it is enough
 * for code at all of its addresses. */
static void test_arm_invalidate_section_of_code(void)
{
    enum { Section = 0x400000, Other = 0x500000, Routine = 0x5000 };

    for (int page = 0; page < 2; page++) {
        uc_engine *uc = open_svc(UC_CPU_ARM_CORTEX_A15);
        const uint32_t entry = Tables + (Alias >> 18);
        /* mov r1, #n; bx lr */
        static const uint32_t first[] = {0xe3a01001, 0xe12fff1e};
        static const uint32_t second[] = {0xe3a01002, 0xe12fff1e};
        uint32_t r1;
        Taken taken;

        OK(uc_mem_map(uc, Section, 0x200000, UC_PROT_ALL));
        arm_write_words(uc, Section + Routine, first, COUNT(first));
        arm_write_words(uc, Other + Routine, second, COUNT(second));
        translate_on(uc, false, Section | 0x402, guest_read_cp(uc, SCTLR) | 1);
        write_reg(uc, UC_ARM_REG_R0, Alias + Routine);
        write_reg(uc, UC_ARM_REG_R2, Alias + page * Routine);
        write_reg(uc, UC_ARM_REG_R3, Other | 0x402);
        write_reg(uc, UC_ARM_REG_R4, entry);
        /* blx r0; str r3, [r4]; dsb ish; tlbimva r2; dsb ish; isb; blx r0 */
        taken = ARM(uc, 0xe12fff30, 0xe5843000, 0xf57ff04b, 0xee082f37,
                    0xf57ff04b, 0xf57ff06f, 0xe12fff30);
        r1 = read_reg(uc, UC_ARM_REG_R1);
        TEST_CHECK_(!taken.calls && r1 == 2, "page %d", page);
        TEST_MSG("%u exceptions, the first %u at %x, routine %u", taken.calls,
                 taken.number, taken.pc, r1);
        OK(uc_close(uc));
    }
}

/* A routine that is called in two states has a block for each. A block is
 * looked up by what is in the state, and not by its address alone. */
static void test_arm_blocks_of_two_states(void)
{
    enum {
        CPACR = 0xee110f50,
        Routine = Code + 0x800,
        One = 0x3f800000, /* 1.0 */
        Three = 0x40400000,
        T32 = 0x400001f3 /* SVC mode in T32 state, Z */
    };
    static const struct {
        const char *name;
        uint32_t r0, r1;
        uint32_t routine[3];
        uint32_t code[8];
        uint32_t first, second; /* what the calls leave */
        bool undefined;         /* the second one */
    } cases[] = {
        /* vadd.f32 s8, s16, s24; bx lr - vmsr fpscr, r0; blx r4; vmov r2, s9;
         * vmsr fpscr, r1; blx r4; vmov r3, s9 */
        {"the length of a vector",
         0,
         0x10000,
         {0xee384a0c, 0xe12fff1e},
         {0xeee10a10, 0xe12fff34, 0xee142a90, 0xeee11a10, 0xe12fff34,
          0xee143a90},
         0,
         Three},
        /* the same with s10 for s9 */
        {"its stride",
         0x10000,
         0x310000,
         {0xee384a0c, 0xe12fff1e},
         {0xeee10a10, 0xe12fff34, 0xee152a10, 0xeee11a10, 0xe12fff34,
          0xee153a10},
         0,
         Three},
        /* vmsr fpexc, r0; blx r4; vmov r2, s8; vmsr fpexc, r1; blx r4 */
        {"FPEXC.EN",
         0x40000000,
         0,
         {0xee384a0c, 0xe12fff1e},
         {0xeee80a10, 0xe12fff34, 0xee142a10, 0xeee81a10, 0xe12fff34},
         Three,
         0,
         true},
        /* In T32 state bx lr. In A32 state mov r4, #0x1c00000; mov r5, #7;
         * bx lr - blx r6; mov r2, r5; blx r4; mov r3, r5 */
        {"the instruction set",
         0,
         0,
         {0xe3a04770, 0xe3a05007, 0xe12fff1e},
         {0xe12fff36, 0xe1a02005, 0xe12fff34, 0xe1a03005},
         0,
         7},
        /* movs r5, #7; bx lr - add lr, pc, #0; rfeia r3!; mov r2, r5;
         * mov r5, #0; add lr, pc, #0; rfeia r3; mov r3, r5 */
        {"an IT block",
         0,
         0,
         {0x47702507},
         {0xe28fe000, 0xf8b30a00, 0xe1a02005, 0xe3a05000, 0xe28fe000,
          0xf8930a00, 0xe1a03005},
         7,
         0},
    };
    /* what RFE loads: the second time movs is in an IT block of NE */
    static const uint32_t returns[] = {Routine, T32, Routine, T32 | 0x1800};

    for (size_t i = 0; i < COUNT(cases); i++) {
        uc_engine *uc = open_model(UC_CPU_ARM_CORTEX_A8, UC_MODE_ARM);
        size_t count = 0;
        uint32_t r2, r3;
        Taken taken;

        write_cp(uc, CPACR, 0xf00000);
        write_reg(uc, UC_ARM_REG_FPEXC, 0x40000000);
        for (int s = 0; s < 32; s++) {
            /* 1.0 in s16 to s23, 2.0 in s24 to s31 */
            write_reg(uc, UC_ARM_REG_S0 + s,
                      s < 16   ? 0
                      : s < 24 ? One
                               : 0x40000000);
        }
        write_reg(uc, UC_ARM_REG_R0, cases[i].r0);
        write_reg(uc, UC_ARM_REG_R1, cases[i].r1);
        write_reg(uc, UC_ARM_REG_R3, Data);
        write_reg(uc, UC_ARM_REG_R4, Routine);
        write_reg(uc, UC_ARM_REG_R6, Routine | 1);
        arm_write_words(uc, Data, returns, COUNT(returns));
        arm_write_words(uc, Routine, cases[i].routine, COUNT(cases[i].routine));
        while (count < COUNT(cases[i].code) && cases[i].code[count]) {
            count++;
        }
        taken = run_arm(uc, cases[i].code, count);
        r2 = read_reg(uc, UC_ARM_REG_R2);
        r3 = read_reg(uc, UC_ARM_REG_R3);
        if (cases[i].undefined) {
            TEST_CHECK(taken.calls == 1 && taken.number == Undefined &&
                       taken.pc == Routine && r2 == cases[i].first);
        } else {
            TEST_CHECK(!taken.calls && r2 == cases[i].first &&
                       r3 == cases[i].second);
        }
        TEST_MSG("%s: %u exceptions, the first %u at %x, r2 %x, r3 %x",
                 cases[i].name, taken.calls, taken.number, taken.pc, r2, r3);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_arm_domain_fault_from_hyp", test_arm_domain_fault_from_hyp},
    {"test_arm_cpsr_modes", test_arm_cpsr_modes},
    {"test_arm_smlad_saturation", test_arm_smlad_saturation},
    {"test_arm_fixed_point_rounding", test_arm_fixed_point_rounding},
    {"test_arm_barrier_in_it_block", test_arm_barrier_in_it_block},
    {"test_arm_blocks_of_one_register", test_arm_blocks_of_one_register},
    {"test_arm_absent_encodings", test_arm_absent_encodings},
    {"test_arm_hints_of_old_models", test_arm_hints_of_old_models},
    {"test_arm_breakpoint_syndrome", test_arm_breakpoint_syndrome},
    {"test_arm_m_stack_pointer_bits", test_arm_m_stack_pointer_bits},
    {"test_arm_m_return_between_states", test_arm_m_return_between_states},
    {"test_arm_m_return_clears_faultmask", test_arm_m_return_clears_faultmask},
    {"test_arm_pc_alignment", test_arm_pc_alignment},
    {"test_arm_alignment_check", test_arm_alignment_check},
    {"test_arm_privileged_access_never", test_arm_privileged_access_never},
    {"test_arm_translate_with_pan", test_arm_translate_with_pan},
    {"test_arm_short_descriptor_format", test_arm_short_descriptor_format},
    {"test_arm_short_descriptor_execution", test_arm_short_descriptor_execution},
    {"test_arm_long_descriptors", test_arm_long_descriptors},
    {"test_arm_intermediate_address", test_arm_intermediate_address},
    {"test_arm_illegal_state", test_arm_illegal_state},
    {"test_arm_debug_registers", test_arm_debug_registers},
    {"test_arm_double_lock", test_arm_double_lock},
    {"test_arm_model_registers", test_arm_model_registers},
    {"test_arm_user_endianness", test_arm_user_endianness},
    {"test_arm_counters", test_arm_counters},
    {"test_arm_identification_traps", test_arm_identification_traps},
    {"test_arm_hstr_traps", test_arm_hstr_traps},
    {"test_arm_spsr_hyp", test_arm_spsr_hyp},
    {"test_arm_wfi_traps", test_arm_wfi_traps},
    {"test_arm_hyp_fault_syndrome", test_arm_hyp_fault_syndrome},
    {"test_arm_invalidate_section_of_code", test_arm_invalidate_section_of_code},
    {"test_arm_blocks_of_two_states", test_arm_blocks_of_two_states},
    {NULL, NULL}};
