/* Original tests of what the ARM engine does in the privileged modes, after
 * the Arm Architecture Reference Manuals, NeverD contributors, 2026-12-27.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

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
    OK(uc_mem_write(uc, address, &value, sizeof(value)));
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
    OK(uc_mem_write(uc, Code, code, count * 4));
    OK(uc_ctl_remove_cache(uc, Code, Code + count * 4));
    return run_to(uc, false, Code + (uint32_t)count * 4);
}

static Taken run_thumb(uc_engine *uc, const uint16_t *code, size_t count)
{
    OK(uc_mem_write(uc, Code, code, count * 2));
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

TEST_LIST = {
    {"test_arm_domain_fault_from_hyp", test_arm_domain_fault_from_hyp},
    {"test_arm_cpsr_modes", test_arm_cpsr_modes},
    {NULL, NULL}};
