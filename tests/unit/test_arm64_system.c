/* Original tests of what the ARM64 engine does at the exception levels 1 to 3,
 * after the Arm Architecture Reference Manual, NeverD contributors,
 * 2026-12-27. Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: bytes and register widths. */
/* Modified by NeverD contributors, 2026-12-31: SVE context transfers. */
#include "test_arm_values.h"
#include <time.h>

#define COUNT(array) (sizeof(array) / sizeof(*(array)))

enum {
    Code = 0x10000,
    Data = 0x20000,
    Tables = 0x30000,
    Size = 0x10000, /* of each */
    Undefined = 1,  /* the exceptions as hooks see them */
    PrefetchAbort = 3,
    DataAbort = 4,
    Hvc = 11,
    Illegal = 1 << 20, /* PSTATE.IL */
    EL0t = 0x3c0,
    EL1h = 0x3c5,
    EL2h = 0x3c9,
    EL3h = 0x3cd,
};

/* The system registers as MRS and MSR name them */
#define SYSREG(op0, op1, crn, crm, op2)                                        \
    ((op0) << 14 | (op1) << 11 | (crn) << 7 | (crm) << 3 | (op2))

enum {
    SCTLR_EL1 = SYSREG(3, 0, 1, 0, 0),
    CPACR_EL1 = SYSREG(3, 0, 1, 0, 2),
    ZCR_EL1 = SYSREG(3, 0, 1, 2, 0),
    TTBR0_EL1 = SYSREG(3, 0, 2, 0, 0),
    TCR_EL1 = SYSREG(3, 0, 2, 0, 2),
    MAIR_EL1 = SYSREG(3, 0, 10, 2, 0),
    SPSR_EL1 = SYSREG(3, 0, 4, 0, 0),
    ELR_EL1 = SYSREG(3, 0, 4, 0, 1),
    PAR_EL1 = SYSREG(3, 0, 7, 4, 0),
    HCR_EL2 = SYSREG(3, 4, 1, 1, 0),
    CPTR_EL2 = SYSREG(3, 4, 1, 1, 2),
    HSTR_EL2 = SYSREG(3, 4, 1, 1, 3),
    SCTLR_EL2 = SYSREG(3, 4, 1, 0, 0),
    ZCR_EL2 = SYSREG(3, 4, 1, 2, 0),
    TTBR0_EL2 = SYSREG(3, 4, 2, 0, 0),
    TTBR1_EL2 = SYSREG(3, 4, 2, 0, 1),
    TCR_EL2 = SYSREG(3, 4, 2, 0, 2),
    VTTBR_EL2 = SYSREG(3, 4, 2, 1, 0),
    VTCR_EL2 = SYSREG(3, 4, 2, 1, 2),
    MAIR_EL2 = SYSREG(3, 4, 10, 2, 0),
    SPSR_EL3 = SYSREG(3, 6, 4, 0, 0),
    ELR_EL3 = SYSREG(3, 6, 4, 0, 1),
    SCR_EL3 = SYSREG(3, 6, 1, 1, 0),
    CPTR_EL3 = SYSREG(3, 6, 1, 1, 2),
    ZCR_EL3 = SYSREG(3, 6, 1, 2, 0),
    PMCR_EL0 = SYSREG(3, 3, 9, 12, 0),
    PMEVCNTR0_EL0 = SYSREG(3, 3, 14, 8, 0),
};

/* The bits of SCR_EL3 */
enum { ScrNS = 1, ScrHCE = 1 << 8, ScrRW = 1 << 10, ScrPauth = 3 << 16 };

static uc_arm64_cp_reg name_sys(uint32_t reg, uint64_t value)
{
    uc_arm64_cp_reg name = {.op0 = reg >> 14,
                            .op1 = reg >> 11 & 7,
                            .crn = reg >> 7 & 15,
                            .crm = reg >> 3 & 15,
                            .op2 = reg & 7,
                            .val = value};

    return name;
}

static void write_sys(uc_engine *uc, uint32_t reg, uint64_t value)
{
    uc_arm64_cp_reg name = name_sys(reg, value);

    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &name));
}

static uint64_t read_sys(uc_engine *uc, uint32_t reg)
{
    uc_arm64_cp_reg name = name_sys(reg, 0);

    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &name));
    return name.val;
}

static void write_reg(uc_engine *uc, int reg, uint64_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_pstate(uc_engine *uc, uint32_t state)
{
    OK(uc_reg_write(uc, UC_ARM64_REG_PSTATE, &state));
}

static void write_quad(uc_engine *uc, uint64_t address, uint64_t value)
{
    arm_write_le64(uc, address, value);
}

static uc_engine *open_model(int model)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, Tables, Size, UC_PROT_READ | UC_PROT_WRITE));
    return uc;
}

/* What a run ends with: the first exception, and where */
typedef struct {
    unsigned calls;
    uint32_t number;
    uint64_t pc;
} Taken;

static void stop_at_interrupt(uc_engine *uc, uint32_t number, void *data)
{
    Taken *taken = data;

    if (!taken->calls++) {
        taken->number = number;
        taken->pc = read_reg(uc, UC_ARM64_REG_PC);
    }
    OK(uc_emu_stop(uc));
}

/* Runs instructions from Code to their end. */
static Taken run(uc_engine *uc, const uint32_t *code, size_t count)
{
    Taken taken = {0};
    uc_hook hook;

    arm_write_words(uc, Code, code, count);
    OK(uc_ctl_remove_cache(uc, Code, Code + count * 4));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1, 0));
    OK(uc_emu_start(uc, Code, Code + count * 4, 0, 0));
    OK(uc_hook_del(uc, hook));
    return taken;
}

#define RUN(uc, ...)                                                           \
    run(uc, (const uint32_t[]){__VA_ARGS__},                                   \
        sizeof((const uint32_t[]){__VA_ARGS__}) / 4)

/* Hyp mode has the registers of the second stage, also below an EL3 that uses
 * AArch64. */
static void test_arm64_hyp_registers(void)
{
    static const int models[] = {UC_CPU_ARM64_A57, UC_CPU_ARM64_A53,
                                 UC_CPU_ARM64_A72, UC_CPU_ARM64_MAX};

    for (size_t i = 0; i < COUNT(models); i++) {
        uc_engine *uc = open_model(models[i]);
        uint64_t midr;
        uint32_t vpidr = 0;
        Taken taken;

        midr = read_sys(uc, SYSREG(3, 0, 0, 0, 0));
        write_pstate(uc, EL3h);
        write_sys(uc, SCR_EL3, ScrNS);
        write_sys(uc, SPSR_EL3, 0x1da);
        write_sys(uc, ELR_EL3, Code + 4);
        /* eret; mrc p15, 4, r0, c2, c1, 2 (VTCR); mrc p15, 4, r2, c0, c0, 0
         * (VPIDR); mrc p15, 4, r0, c0, c0, 5 (VMPIDR); mrrc p15, 6, r0, r1, c2
         * (VTTBR); mrc p15, 4, r0, c6, c0, 4 (HPFAR); mov r5, #0x20000;
         * str r2, [r5] */
        taken = RUN(uc, 0xd69f03e0, 0xee920f51, 0xee902f10, 0xee900fb0,
                    0xec510f62, 0xee960f90, 0xe3a05802, 0xe5852000);
        OK(uc_mem_read(uc, Data, &vpidr, sizeof(vpidr)));
        vpidr = LEINT32(vpidr);
        TEST_CHECK(!taken.calls && vpidr == midr);
        TEST_MSG("model %d: %u exceptions, VPIDR %x", models[i], taken.calls,
                 vpidr);
        OK(uc_close(uc));
    }
}

/* The AArch32 views of the translation controls name the low words. */
static void test_arm64_hyp_translation_controls(void)
{
    uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
    uint64_t tcr, htcr, vtcr;
    Taken taken;

    write_pstate(uc, EL3h);
    write_sys(uc, SCR_EL3, ScrNS);
    write_sys(uc, SPSR_EL3, 0x1da);
    write_sys(uc, ELR_EL3, Code + 4);
    write_sys(uc, TCR_EL1, UINT64_C(1) << 37);
    /* Return to Hyp. Write TTBCR, VTCR and HTCR with MCR. */
    taken = RUN(uc, 0xd69f03e0, 0xe3a00102, 0xee020f50, 0xe3a00058,
                0xee820f51, 0xe3a00001, 0xee820f50);
    tcr = read_sys(uc, TCR_EL1);
    htcr = read_sys(uc, TCR_EL2);
    vtcr = read_sys(uc, VTCR_EL2);
    TEST_CHECK(!taken.calls && tcr == (UINT64_C(1) << 37 | 0x80000000) &&
               htcr == 1 && vtcr == 0x58);
    TEST_MSG("%u exceptions, TCR_EL1 %" PRIx64 ", TCR_EL2 %" PRIx64
             ", VTCR_EL2 %" PRIx64, taken.calls, tcr, htcr, vtcr);
    OK(uc_close(uc));
}

/* FCVTZS and FCVTZU round towards zero. FRINTI on the same source must
 * still use the rounding mode selected in FPCR. Scaling the input by 256
 * gives 320.5. The conversion must produce 320 and FRINTI must give 2. */
static void test_arm64_fixed_point_rounding(void)
{
    static const struct {
        uint32_t convert, round;
        uint64_t source, fixed, rounded;
    } cases[] = {
        {0x5f18fc01, 0x1ee7c002, 0x3d02, 320, 0x4000}, /* H */
        {0x5f38fc01, 0x1e27c002, 0x3fa04000, 320, 0x40000000}, /* S */
        {0x7f78fc01, 0x1e67c002, UINT64_C(0x3ff4080000000000), 320,
         UINT64_C(0x4000000000000000)}, /* D */
        {0x6f18fc01, 0x6ef99802, UINT64_C(0x3d023d023d023d02),
         UINT64_C(0x0140014001400140), UINT64_C(0x4000400040004000)}, /* 8H */
    };
    uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
    uint32_t fpcr = 1u << 22; /* round towards positive infinity */

    OK(uc_reg_write(uc, UC_ARM64_REG_FPCR, &fpcr));
    for (size_t i = 0; i < COUNT(cases); i++) {
        uint64_t fixed, rounded;
        Taken taken;

        write_reg(uc, UC_ARM64_REG_D0, cases[i].source);
        write_reg(uc, UC_ARM64_REG_D1, 0);
        write_reg(uc, UC_ARM64_REG_D2, 0);
        taken = RUN(uc, cases[i].convert, cases[i].round);
        fixed = read_reg(uc, UC_ARM64_REG_D1);
        rounded = read_reg(uc, UC_ARM64_REG_D2);
        TEST_CHECK(!taken.calls && fixed == cases[i].fixed &&
                   rounded == cases[i].rounded);
        TEST_MSG("%x gave %" PRIx64 ", FRINTI gave %" PRIx64,
                 cases[i].convert, fixed, rounded);
    }
    OK(uc_close(uc));
}

/* The number of event counters is not a program's to choose, nor the API's. */
static void test_arm64_number_of_counters(void)
{
    uc_engine *uc = open_model(UC_CPU_ARM64_A57);
    const uint64_t reset = read_sys(uc, PMCR_EL0);
    uint64_t control, counter;

    write_sys(uc, PMCR_EL0, 1);
    control = read_sys(uc, PMCR_EL0);
    write_sys(uc, PMEVCNTR0_EL0, 0x1234);
    counter = read_sys(uc, PMEVCNTR0_EL0);
    TEST_CHECK((reset & 0xf800) && control == ((reset & 0xffffff80) | 1) &&
               counter == 0x1234);
    TEST_MSG("PMCR_EL0 %" PRIx64 ", then %" PRIx64 ", a counter %" PRIx64,
             reset, control, counter);
    OK(uc_close(uc));
}

/* The same fault, of an EL1 that uses AArch32, for AT of EL2 */
static void test_arm64_domain_fault_from_el2(void)
{
    enum { DACR32_EL2 = SYSREG(3, 4, 3, 0, 0) };
    uc_engine *uc = open_model(UC_CPU_ARM64_A57);
    const uint32_t section = 0x00100c02;
    uint64_t par;
    Taken taken;

    arm_write_le32(uc, Tables + 4, section);
    write_sys(uc, SCR_EL3, ScrNS | ScrRW | ScrHCE);
    write_sys(uc, HCR_EL2, 0);
    write_sys(uc, DACR32_EL2, 0);
    write_sys(uc, TTBR0_EL1, Tables);
    write_sys(uc, TCR_EL1, 0);
    write_sys(uc, SCTLR_EL1, read_sys(uc, SCTLR_EL1) | 1);
    write_pstate(uc, EL2h);
    write_reg(uc, UC_ARM64_REG_X0, 0x100000);
    /* at s1e1r, x0; mrs x2, par_el1 */
    taken = RUN(uc, 0xd5087800, 0xd5387402);
    par = read_reg(uc, UC_ARM64_REG_X2);
    TEST_CHECK(!taken.calls && (par & 0x7f) == 0x7b);
    TEST_MSG("%u exceptions, PAR %" PRIx64, taken.calls, par);
    OK(uc_close(uc));
}

/* In the secure state, which the engine starts in, there is no EL2 that could
 * trap the keys of pointer authentication and its instructions. */
static void test_arm64_pointer_keys(void)
{
    static const struct {
        uint64_t scr, hcr;
        bool traps;
    } states[] = {
        {ScrRW, 0, true}, /* EL3 traps. */
        {ScrRW | ScrPauth, 0, false},
        {ScrRW | ScrPauth | ScrNS, 1ULL << 31, true}, /* EL2 traps. */
        {ScrRW | ScrPauth | ScrNS, 1ULL << 31 | 3ULL << 40, false},
    };
    /* msr APIAKeyLo_EL1, x2; mrs x3, APIAKeyLo_EL1; pacia x0, x1;
     * mov x4, x0; autia x0, x1 */
    static const uint32_t code[] = {0xd5182102, 0xd5382103, 0xdac10020,
                                    0xaa0003e4, 0xdac11020};

    for (size_t i = 0; i < COUNT(states) * 2; i++) {
        const bool key = i & 1; /* the key registers or the instructions */
        const bool traps = states[i / 2].traps;
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        uint64_t x0, x3, x4;
        Taken taken;

        write_sys(uc, SCR_EL3, states[i / 2].scr);
        write_sys(uc, HCR_EL2, states[i / 2].hcr);
        write_sys(uc, SCTLR_EL1, read_sys(uc, SCTLR_EL1) | 1U << 31);
        write_reg(uc, UC_ARM64_REG_X0, 0x1000);
        write_reg(uc, UC_ARM64_REG_X1, 0x55);
        write_reg(uc, UC_ARM64_REG_X2, 0x123456789abcdef0);
        taken = key ? run(uc, code, 2) : run(uc, code + 2, 3);
        x0 = read_reg(uc, UC_ARM64_REG_X0);
        x3 = read_reg(uc, UC_ARM64_REG_X3);
        x4 = read_reg(uc, UC_ARM64_REG_X4);
        TEST_CHECK(taken.calls == traps &&
                   (!traps || taken.number == Undefined) && x0 == 0x1000);
        TEST_CHECK(traps || (key ? x3 == 0x123456789abcdef0
                                 : x4 != 0x1000 && (x4 & 0xffff) == 0x1000));
        TEST_MSG("SCR_EL3 %" PRIx64 ", HCR_EL2 %" PRIx64
                 ": %u exceptions, x0 %" PRIx64 ", x3 %" PRIx64 ", x4 %" PRIx64,
                 states[i / 2].scr, states[i / 2].hcr, taken.calls, x0, x3, x4);
        OK(uc_close(uc));
    }
}

/* ZCR_EL2 limits the vectors where there is an EL2. */
static void test_arm64_vector_length(void)
{
    for (int ns = 0; ns < 2; ns++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        const uint64_t want = ns ? 64 : 256;
        uint64_t x0;
        Taken taken;

        write_sys(uc, SCR_EL3, ScrRW | ns);
        write_sys(uc, CPTR_EL3, 0x100);
        write_sys(uc, CPACR_EL1, 0x330000);
        write_sys(uc, ZCR_EL1, 15);
        write_sys(uc, ZCR_EL2, 3);
        write_sys(uc, ZCR_EL3, 15);
        taken = RUN(uc, 0x04bf5020); /* rdvl x0, #1 */
        x0 = read_reg(uc, UC_ARM64_REG_X0);
        TEST_CHECK(!taken.calls && x0 == want);
        TEST_MSG("NS %d: %u exceptions, %d bytes", ns, taken.calls, (int)x0);
        OK(uc_close(uc));
    }
}

/* HVC calls EL2, and is undefined where there is none. */
static void test_arm64_hvc(void)
{
    static const struct {
        uint64_t scr, pstate;
        uint32_t number;
    } states[] = {{ScrRW, EL1h, Undefined},
                  {ScrRW | ScrHCE, EL1h, Undefined},
                  {ScrRW | ScrNS, EL1h, Undefined},
                  {ScrRW | ScrNS | ScrHCE, EL1h, Hvc},
                  {ScrRW | ScrNS | ScrHCE, EL2h, Hvc},
                  {ScrRW | ScrHCE, EL3h, Hvc}};

    for (size_t i = 0; i < COUNT(states); i++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_A57);
        Taken taken;

        write_sys(uc, SCR_EL3, states[i].scr);
        write_pstate(uc, states[i].pstate);
        taken = RUN(uc, 0xd4000002); /* hvc #0 */
        TEST_CHECK(taken.calls == 1 && taken.number == states[i].number);
        TEST_MSG("SCR_EL3 %" PRIx64 ", PSTATE %" PRIx64
                 ": %u exceptions, the first %u",
                 states[i].scr, states[i].pstate, taken.calls, taken.number);
        OK(uc_close(uc));
    }
}

/* HSTR_EL2 traps the coprocessor registers of a non-secure AArch32 system. */
static void test_arm64_hstr(void)
{
    for (int ns = 0; ns < 2; ns++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_A57);
        Taken taken;

        write_pstate(uc, EL3h);
        write_sys(uc, HSTR_EL2, 1 << 5);
        write_sys(uc, SCR_EL3, ns);
        write_sys(uc, SPSR_EL3, 0x1d3);
        write_sys(uc, ELR_EL3, Code + 4);
        /* eret; mrc p15, 0, r0, c5, c0, 0 */
        taken = RUN(uc, 0xd69f03e0, 0xee150f10);
        TEST_CHECK(taken.calls == (unsigned)ns &&
                   taken.number == (ns ? Undefined : 0));
        TEST_MSG("NS %d: %u exceptions, the first %u", ns, taken.calls,
                 taken.number);
        OK(uc_close(uc));
    }
}

/* A pointer that is no address gets a signature that is wrong, by the bit
 * below the top one: 54 with a tag and 62 without. */
static void test_arm64_sign_bad_pointer(void)
{
    for (int i = 0; i < 4; i++) {
        const bool tagged = i & 1, high = i & 2;
        const uint64_t good = high ? 0xffffffffffff1000 : 0x1000;
        const uint64_t bad = good ^ 1ULL << 48;
        const int error = tagged ? 53 : 61; /* two bits, of AUTIA 01 */
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        uint64_t x0, x2, x3, x4;
        Taken taken;

        write_sys(uc, SCR_EL3, ScrRW | ScrPauth);
        write_sys(uc, SCTLR_EL1, read_sys(uc, SCTLR_EL1) | 1U << 31);
        write_sys(uc, TCR_EL1, 0x190019 | (tagged ? 3ULL << 37 : 0));
        write_reg(uc, UC_ARM64_REG_X0, good);
        write_reg(uc, UC_ARM64_REG_X1, 0);
        write_reg(uc, UC_ARM64_REG_X2, bad);
        /* pacia x0, x1; pacia x2, x1; mov x3, x0; autia x3, x1; mov x4, x2;
         * autia x4, x1 */
        taken = RUN(uc, 0xdac10020, 0xdac10022, 0xaa0003e3, 0xdac11023,
                    0xaa0203e4, 0xdac11024);
        x0 = read_reg(uc, UC_ARM64_REG_X0);
        x2 = read_reg(uc, UC_ARM64_REG_X2);
        x3 = read_reg(uc, UC_ARM64_REG_X3);
        x4 = read_reg(uc, UC_ARM64_REG_X4);
        TEST_CHECK(!taken.calls && x3 == good && (x0 ^ x2) == 2ULL << error &&
                   x4 == ((good & ~(3ULL << error)) | 1ULL << error));
        TEST_MSG("tagged %d, high %d: signed %" PRIx64 " and %" PRIx64
                 ", authenticated %" PRIx64 " and %" PRIx64,
                 tagged, high, x0, x2, x3, x4);
        OK(uc_close(uc));
    }
}

/* FCVTZS to a half clears the rest of the register. */
static void test_arm64_half_to_fixed_point(void)
{
    static const struct {
        uint32_t code;
        uint16_t source;
        uint64_t want;
    } cases[] = {
        {0x5f18fc01, 0xbc00, 0xff00}, /* fcvtzs h1, h0, #8: -1.0 */
        {0x5f18fc01, 0x3c00, 0x0100},
        {0x5f18fc01, 0xfbff, 0x8000}, /* the greatest negative number */
        {0x7f18fc01, 0x3c00, 0x0100}, /* fcvtzu h1, h0, #8 */
        {0x7f18fc01, 0xbc00, 0},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        const uint64_t source = cases[i].source;
        uint64_t before[2] = {~0ULL, ~0ULL}, after[2] = {1, 1};
        Taken taken;

        OK(uc_reg_write(uc, UC_ARM64_REG_Q1, before));
        write_reg(uc, UC_ARM64_REG_D0, source);
        taken = RUN(uc, cases[i].code);
        OK(uc_reg_read(uc, UC_ARM64_REG_Q1, after));
        TEST_CHECK(!taken.calls && after[0] == cases[i].want && !after[1]);
        TEST_MSG("%x of %x: %" PRIx64 "_%016" PRIx64, cases[i].code,
                 cases[i].source, after[1], after[0]);
        OK(uc_close(uc));
    }
}

/* FJCVTZS sets Z for an exact result alone. A denormal is not exact, also when
 * it counts as zero. */
static void test_arm64_javascript_conversion(void)
{
    static const struct {
        uint64_t source;
        uint32_t want;
        bool exact;
    } cases[] = {{0, 0, true},
                 {0x8000000000000000, 0, false},
                 {1, 0, false},
                 {0x8000000000000001, 0, false},
                 {0x3ff0000000000000, 1, true},
                 {0x3ff8000000000000, 1, false}};

    for (size_t i = 0; i < COUNT(cases) * 2; i++) {
        const bool flush = i & 1;
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        uint32_t fpcr = (uint32_t)flush << 24, flags = 0;
        uint64_t x0;
        Taken taken;

        OK(uc_reg_write(uc, UC_ARM64_REG_FPCR, &fpcr));
        write_reg(uc, UC_ARM64_REG_D0, cases[i / 2].source);
        taken = RUN(uc, 0x1e7e0000); /* fjcvtzs w0, d0 */
        x0 = read_reg(uc, UC_ARM64_REG_X0);
        OK(uc_reg_read(uc, UC_ARM64_REG_NZCV, &flags));
        flags >>= 28;
        TEST_CHECK(!taken.calls && x0 == cases[i / 2].want &&
                   flags == (cases[i / 2].exact ? 4 : 0));
        TEST_MSG("%" PRIx64 ", flush %d: %" PRIx64 ", flags %x",
                 cases[i / 2].source, flush, x0, (unsigned)flags);
        OK(uc_close(uc));
    }
}

/* The registers of a table of VTBL follow each other in AArch32 state. */
static void test_arm64_aarch32_tables(void)
{
    const uint64_t indexes = 0x1f17100f08070020, before = 0x1122334455667788;

    for (int i = 0; i < 16; i++) {
        const int first = i & 3, count = (i >> 2 & 3) + 1;
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        uint64_t d[2], want[2] = {0, 0}, after[2];
        Taken taken;

        /* Byte n of D0 to D7 is 0x80 + n. */
        for (int v = 0; v < 4; v++) {
            for (int n = 0; n < 2; n++) {
                unsigned byte = 0x80 + v * 16 + n * 8;

                d[n] = UINT64_C(0x0706050403020100) +
                       UINT64_C(0x0101010101010101) * byte;
            }
            OK(uc_reg_write(uc, UC_ARM64_REG_Q0 + v, d));
        }
        /* D16 and D17 are the results, D18 has the indexes. */
        d[0] = d[1] = before;
        OK(uc_reg_write(uc, UC_ARM64_REG_Q8, d));
        d[0] = indexes;
        OK(uc_reg_write(uc, UC_ARM64_REG_Q9, d));
        for (int n = 0; n < 8; n++) {
            const unsigned index = indexes >> n * 8 & 0xff;
            const uint64_t byte = 0x80 + (unsigned)first * 8 + index;

            if (index < (unsigned)count * 8) {
                want[0] |= byte << n * 8;
                want[1] |= byte << n * 8;
            } else {
                want[1] |= before & 0xffULL << n * 8;
            }
        }
        write_sys(uc, CPACR_EL1, 0x300000);
        write_sys(uc, SPSR_EL1, 0x10);
        write_sys(uc, ELR_EL1, Code + 4);
        /* eret; vtbl.8 d16, {...}, d18; vtbx.8 d17, {...}, d18 */
        taken = RUN(
            uc, 0xd69f03e0,
            0xf3f00822 | (uint32_t)first << 16 | (uint32_t)(count - 1) << 8,
            0xf3f01862 | (uint32_t)first << 16 | (uint32_t)(count - 1) << 8);
        OK(uc_reg_read(uc, UC_ARM64_REG_Q8, after));
        TEST_CHECK(!taken.calls && after[0] == want[0] && after[1] == want[1]);
        TEST_MSG("%d registers from d%d: %016" PRIx64 " and %016" PRIx64
                 " instead of %016" PRIx64 " and %016" PRIx64,
                 count, first, after[0], after[1], want[0], want[1]);
        OK(uc_close(uc));
    }
}

/* The scalar pairwise operations on halves have one size. */
static void test_arm64_half_pairs(void)
{
    /* fmaxnmp, faddp, fmaxp, fminnmp and fminp h0, v1.2h */
    static const uint32_t codes[] = {0x5e30c820, 0x5e30d820, 0x5e30f820,
                                     0x5eb0c820, 0x5eb0f820};
    static const uint16_t results[] = {0x4000, 0x4200, 0x4000, 0x3c00, 0x3c00};

    for (size_t i = 0; i < COUNT(codes) * 2; i++) {
        const bool bad = i & 1;
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        uint64_t d0;
        Taken taken;

        write_reg(uc, UC_ARM64_REG_D0, 0x55);
        write_reg(uc, UC_ARM64_REG_D1, 0x40003c00); /* 1.0 and 2.0 */
        taken = RUN(uc, codes[i / 2] | (uint32_t)bad << 22);
        d0 = read_reg(uc, UC_ARM64_REG_D0);
        TEST_CHECK(taken.calls == bad && (!bad || taken.number == Undefined) &&
                   d0 == (bad ? 0x55 : results[i / 2]));
        TEST_MSG("%x: %u exceptions, %" PRIx64,
                 codes[i / 2] | (uint32_t)bad << 22, taken.calls, d0);
        OK(uc_close(uc));
    }
}

/* A PC with low bits is a fault at that address, whatever is there. */
static void test_arm64_pc_alignment(void)
{
    static const struct {
        uint32_t branch;
        const char *name;
    } cases[] = {{0xd61f0000, "br x0"},
                 {0xd63f0000, "blr x0"},
                 {0xd65f0000, "ret x0"},
                 {0xd69f03e0, "eret"},
                 {0, "start"}};

    for (size_t i = 0; i < COUNT(cases) * 4; i++) {
        const uint64_t target = Code + 0x20 + (i & 3);
        const uint32_t branch = cases[i / 4].branch;
        uc_engine *uc = open_model(UC_CPU_ARM64_A57);
        Taken taken = {0};
        uc_hook hook;

        for (int n = 0; n < 32; n++) {
            OK(uc_mem_write(uc, Code + n * 4, "\x1f\x20\x03\xd5", 4));
        }
        arm_write_le32(uc, Code, branch);
        write_reg(uc, UC_ARM64_REG_X0, target);
        write_sys(uc, ELR_EL1, target);
        write_sys(uc, SPSR_EL1, EL1h);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, branch ? Code : target, Code + 0x40, 0, 0));
        TEST_CHECK(taken.calls == !!(i & 3));
        TEST_CHECK(!(i & 3) ||
                   (taken.number == PrefetchAbort && taken.pc == target));
        TEST_MSG("%s to %" PRIx64 ": %u exceptions, the first %u at %" PRIx64,
                 cases[i / 4].name, target, taken.calls, taken.number,
                 taken.pc);
        OK(uc_close(uc));
    }
}

/* With SCTLR_EL1.A a load or store that is not aligned to its elements is a
 * fault, and transfers nothing. */
static void test_arm64_alignment_check(void)
{
    static const struct {
        uint32_t code;
        uint8_t align;
        const char *name;
    } cases[] = {
        /* TABLE */
        {0x39400020, 1, "ldrb w0, [x1]"},
        {0x79400020, 2, "ldrh w0, [x1]"},
        {0x79800020, 2, "ldrsh x0, [x1]"},
        {0xb9400020, 4, "ldr w0, [x1]"},
        {0xb9800020, 4, "ldrsw x0, [x1]"},
        {0xf9400020, 8, "ldr x0, [x1]"},
        {0xf8400820, 8, "ldtr x0, [x1]"},
        {0xf87f6820, 8, "ldr x0, [x1, xzr]"},
        {0x39000020, 1, "strb w0, [x1]"},
        {0x79000020, 2, "strh w0, [x1]"},
        {0xb9000020, 4, "str w0, [x1]"},
        {0xf9000020, 8, "str x0, [x1]"},
        {0x29400c22, 4, "ldp w2, w3, [x1]"},
        {0xa9400c22, 8, "ldp x2, x3, [x1]"},
        {0x29000c22, 4, "stp w2, w3, [x1]"},
        {0xa9000c22, 8, "stp x2, x3, [x1]"},
        {0x3d400020, 1, "ldr b0, [x1]"},
        {0x7d400020, 2, "ldr h0, [x1]"},
        {0xbd400020, 4, "ldr s0, [x1]"},
        {0xfd400020, 8, "ldr d0, [x1]"},
        {0x3dc00020, 16, "ldr q0, [x1]"},
        {0x7d000020, 2, "str h0, [x1]"},
        {0xfd000020, 8, "str d0, [x1]"},
        {0x3d800020, 16, "str q0, [x1]"},
        {0x6d400420, 8, "ldp d0, d1, [x1]"},
        {0xad400420, 16, "ldp q0, q1, [x1]"},
        {0x2d000420, 4, "stp s0, s1, [x1]"},
        {0xad000420, 16, "stp q0, q1, [x1]"},
        {0x4c407020, 1, "ld1 {v0.16b}, [x1]"},
        {0x4c407420, 2, "ld1 {v0.8h}, [x1]"},
        {0x4c407820, 4, "ld1 {v0.4s}, [x1]"},
        {0x4c407c20, 8, "ld1 {v0.2d}, [x1]"},
        {0x4c402020, 1, "ld1 {v0.16b-v3.16b}, [x1]"},
        {0x4c408420, 2, "ld2 {v0.8h, v1.8h}, [x1]"},
        {0x0c007020, 1, "st1 {v0.8b}, [x1]"},
        {0x0c007420, 2, "st1 {v0.4h}, [x1]"},
        {0x4c007c20, 8, "st1 {v0.2d}, [x1]"},
        {0x4c000820, 4, "st4 {v0.4s-v3.4s}, [x1]"},
        {0x0d409020, 4, "ld1 {v0.s}[1], [x1]"},
        {0x0d400420, 1, "ld1 {v0.b}[1], [x1]"},
        {0x0d004820, 2, "st1 {v0.h}[1], [x1]"},
        {0x4d208420, 8, "st2 {v0.d, v1.d}[1], [x1]"},
        {0x0d40c420, 2, "ld1r {v0.4h}, [x1]"},
        {0x4d40ec20, 8, "ld3r {v0.2d-v2.2d}, [x1]"},
        {0x85804020, 16, "ldr z0, [x1]"},
        {0xe5804020, 16, "str z0, [x1]"},
        {0x85800021, 2, "ldr p1, [x1]"},
        {0xe5800021, 2, "str p1, [x1]"},
        {0x8540c020, 4, "ld1rw {z0.s}, p0/z, [x1]"},
        {0x8440c020, 1, "ld1rb {z0.s}, p0/z, [x1]"},
        /* END */
    };
    static const int regs[] = {UC_ARM64_REG_Q0, UC_ARM64_REG_Q1,
                               UC_ARM64_REG_Q2, UC_ARM64_REG_Q3};

    for (size_t i = 0; i < COUNT(cases) * 4; i++) {
        const bool check = i & 1;
        const uint64_t pstate = i & 2 ? EL1h : EL0t;
        const uint32_t code = cases[i / 4].code;
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);

        write_sys(uc, CPACR_EL1, 0x330000);
        write_sys(uc, CPTR_EL3, 0x100);
        write_sys(uc, SCTLR_EL1,
                  read_sys(uc, SCTLR_EL1) | (uint64_t)check << 1);
        write_pstate(uc, pstate);
        RUN(uc, 0x2598e3e0); /* ptrue p0.s */
        for (uint64_t offset = 0; offset < 32; offset++) {
            const bool fault = check && offset % cases[i / 4].align;
            uint8_t before[96], after[96];
            uint64_t vector[2], x0, x2;
            bool same = true;
            Taken taken;

            for (size_t n = 0; n < sizeof(before); n++) {
                before[n] = (uint8_t)(n * 7 + 1);
            }
            OK(uc_mem_write(uc, Data, before, sizeof(before)));
            for (size_t n = 0; n < COUNT(regs); n++) {
                vector[0] = vector[1] = 0x5555000000000000 + n;
                OK(uc_reg_write(uc, regs[n], vector));
            }
            write_reg(uc, UC_ARM64_REG_X0, 0x5555);
            write_reg(uc, UC_ARM64_REG_X1, Data + offset);
            write_reg(uc, UC_ARM64_REG_X2, 0x6666);
            taken = RUN(uc, code);
            OK(uc_mem_read(uc, Data, after, sizeof(after)));
            for (size_t n = 0; n < COUNT(regs); n++) {
                OK(uc_reg_read(uc, regs[n], vector));
                same &= vector[0] == 0x5555000000000000 + n &&
                        vector[1] == vector[0];
            }
            x0 = read_reg(uc, UC_ARM64_REG_X0);
            x2 = read_reg(uc, UC_ARM64_REG_X2);
            same &= x0 == 0x5555 && x2 == 0x6666 &&
                    !memcmp(before, after, sizeof(before));
            TEST_CHECK(taken.calls == fault &&
                       (!fault || (taken.number == DataAbort &&
                                   taken.pc == Code && same)));
            TEST_MSG("%s, check %d, PSTATE %x, offset %d: %u exceptions, the "
                     "first %u, unchanged %d",
                     cases[i / 4].name, check, (unsigned)pstate, (int)offset,
                     taken.calls, taken.number, same);
        }
        OK(uc_close(uc));
    }
}

/* The halves of 16 bytes with big-endian data */
static void test_arm64_big_endian_vectors(void)
{
    for (int check = 0; check < 2; check++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_A57);
        uint8_t bytes[32], copy[32] = {0};
        uint64_t q0[2] = {0};
        Taken taken;

        for (size_t n = 0; n < sizeof(bytes); n++) {
            bytes[n] = (uint8_t)n;
        }
        OK(uc_mem_write(uc, Data, bytes, sizeof(bytes)));
        write_sys(uc, SCTLR_EL1,
                  read_sys(uc, SCTLR_EL1) | 1 << 25 | (uint64_t)check << 1);
        write_reg(uc, UC_ARM64_REG_X1, Data);
        write_reg(uc, UC_ARM64_REG_X2, Data + 0x100);
        /* ldp q0, q1, [x1]; stp q0, q1, [x2] */
        taken = RUN(uc, 0xad400420, 0xad000440);
        OK(uc_reg_read(uc, UC_ARM64_REG_Q0, q0));
        OK(uc_mem_read(uc, Data + 0x100, copy, sizeof(copy)));
        TEST_CHECK(!taken.calls && q0[0] == 0x08090a0b0c0d0e0f &&
                   q0[1] == 0x0001020304050607 &&
                   !memcmp(bytes, copy, sizeof(bytes)));
        TEST_MSG("check %d: %u exceptions, q0 %016" PRIx64 "%016" PRIx64, check,
                 taken.calls, q0[1], q0[0]);
        OK(uc_close(uc));
    }
}

/* A walk through tables for 48 bits of address, whose first entries lead to
 * the next table and at last to a page or a block */
typedef struct {
    uint8_t tg0, page, first; /* TCR.TG0, log2 of the size, the first level */
} Granule;

static const Granule granules[] = {{0, 12, 0}, {2, 14, 0}, {1, 16, 1}};

enum { Walk = 0x100000, Descriptor = 0x701 /* a block that EL1 writes */ };

/* The address bits that an entry of a level leaves to what follows */
static int level_shift(const Granule *g, int level)
{
    return g->page + (3 - level) * (g->page - 3);
}

static uint64_t table_at(int level)
{
    return Walk + (uint64_t)level * 0x10000;
}

/* The engine is at EL3, whose own addresses are not translated. */
static void start_walk(uc_engine *uc, const Granule *g)
{
    OK(uc_mem_map(uc, Walk, 0x80000, UC_PROT_READ | UC_PROT_WRITE));
    write_pstate(uc, EL3h);
    write_sys(uc, MAIR_EL1, 0xbb40440c0400ff);
    write_sys(uc, TCR_EL1, 16 | (uint64_t)g->tg0 << 14);
    write_sys(uc, TTBR0_EL1, table_at(g->first));
    write_sys(uc, SCTLR_EL1, read_sys(uc, SCTLR_EL1) | 1);
    for (int level = g->first; level < 3; level++) {
        write_quad(uc, table_at(level), table_at(level + 1) | 3);
    }
}

static uc_engine *open_walk(int model, const Granule *g)
{
    uc_engine *uc = open_model(model);

    start_walk(uc, g);
    return uc;
}

/* AT and the PAR that it leaves; at s1e1r, x0; mrs x2, par_el1 */
static uint64_t translate(uc_engine *uc, uint32_t at, uint64_t address)
{
    Taken taken;

    write_reg(uc, UC_ARM64_REG_X0, address);
    taken = RUN(uc, at, 0xd5387402);
    TEST_CHECK(!taken.calls);
    TEST_MSG("%x of %" PRIx64 ": exception %u at %" PRIx64, at, address,
             taken.number, taken.pc);
    return read_reg(uc, UC_ARM64_REG_X2);
}

enum { AtS1E1R = 0xd5087800, ParAddress = 0x801 /* F and a bit that is 1 */ };

/* Bits of a block's descriptor below the address of the block are no part of
 * it. Levels that have no blocks refuse them. */
static void test_arm64_block_descriptors(void)
{
    for (size_t i = 0; i < COUNT(granules) * 4; i++) {
        const Granule *g = &granules[i / 4];
        const int level = i & 3, shift = level_shift(g, level);
        const bool block = level == 2 || (level == 1 && g->page == 12);
        const uint64_t base = 0xa5500000000;
        const uint64_t address =
            0x123456789 & ((1ull << shift) - 1) & ~0xfffull;
        uc_engine *uc;

        if (level < g->first || level == 3) {
            continue;
        }
        uc = open_walk(UC_CPU_ARM64_A57, g);
        for (int bit = g->page - 1; bit < (block ? shift : g->page); bit++) {
            const uint64_t extra = bit < g->page ? 0 : 1ull << bit;
            const uint64_t want = block
                                      ? base | address | 0xff00000000000b80
                                      : ParAddress | (uint64_t)(4 + level) << 1;
            uint64_t par;

            write_quad(uc, table_at(level), base | extra | Descriptor);
            par = translate(uc, AtS1E1R, address);
            TEST_CHECK((block ? par | 0x200 : par) == want);
            TEST_MSG("pages of %d bits, level %d, bit %d: PAR %016" PRIx64
                     ", not %016" PRIx64,
                     g->page, level, bit, par, want);
        }
        OK(uc_close(uc));
    }
}

/* An address with more bits than the CPU has is a fault of the level where it
 * stands, and of level 0 in TTBR0. */
static void test_arm64_physical_address_size(void)
{
    static const struct {
        int model, bits;
    } models[] = {{UC_CPU_ARM64_A53, 40},
                  {UC_CPU_ARM64_A57, 44},
                  {UC_CPU_ARM64_A72, 44},
                  {UC_CPU_ARM64_MAX, 44}};

    for (size_t i = 0; i < COUNT(models) * COUNT(granules) * 5; i++) {
        const Granule *g = &granules[i / 5 % COUNT(granules)];
        const int bits = models[i / 5 / COUNT(granules)].bits;
        const int level = (int)(i % 5) - 1; /* -1 is TTBR0 */
        uc_engine *uc;
        uint64_t entry;

        if (level >= 0 && level < g->first) {
            continue;
        }
        uc = open_walk(models[i / 5 / COUNT(granules)].model, g);
        entry = level < 0    ? table_at(g->first)
                : level == 3 ? 0x80000000 | Descriptor | 2
                             : table_at(level + 1) | 3;
        for (int bit = bits; bit < 48; bit++) {
            const uint64_t want = ParAddress | (uint64_t)(level < 0 ? 0 : level)
                                                   << 1;
            uint64_t par;

            if (level < 0) {
                write_sys(uc, TTBR0_EL1, entry | 1ull << bit);
            } else {
                write_quad(uc, table_at(level), entry | 1ull << bit);
            }
            par = translate(uc, AtS1E1R, 0);
            TEST_CHECK(par == want);
            TEST_MSG(
                "model %d, pages of %d bits, level %d, bit %d: PAR %" PRIx64
                ", not %" PRIx64,
                models[i / 5 / COUNT(granules)].model, g->page, level, bit, par,
                want);
        }
        OK(uc_close(uc));
    }
}

/* A table that is not there: the address translation instruction takes a data
 * abort, and PAR stays. */
static void test_arm64_absent_table(void)
{
    for (size_t i = 0; i < COUNT(granules) * 4; i++) {
        const Granule *g = &granules[i / 4];
        const int level = i & 3;
        const uint64_t absent = 0x80000000;
        uc_engine *uc;
        uint64_t par;
        Taken taken;

        if (level < g->first) {
            continue;
        }
        uc = open_walk(UC_CPU_ARM64_A57, g);
        if (level == g->first) {
            write_sys(uc, TTBR0_EL1, absent);
        } else {
            write_quad(uc, table_at(level - 1), absent | 3);
        }
        write_sys(uc, PAR_EL1, 0x5555);
        write_reg(uc, UC_ARM64_REG_X0, 0);
        taken = RUN(uc, AtS1E1R);
        par = read_sys(uc, PAR_EL1);
        TEST_CHECK(taken.calls == 1 && taken.number == DataAbort &&
                   taken.pc == Code && par == 0x5555);
        TEST_MSG("pages of %d bits, level %d: %u exceptions, the first %u at "
                 "%" PRIx64 ", PAR %" PRIx64,
                 g->page, level, taken.calls, taken.number, taken.pc, par);
        OK(uc_close(uc));
    }
}

/* An invalidation by address takes a block with it whose pages stage 2 maps
 * one by one. The engine's own pages are of 4 KB, as smaller ones would make a
 * block of each page. */
static void test_arm64_invalidate_block_over_pages(void)
{
    const uint64_t page = 0x201000, block = 0x40000000;
    uint64_t first, second;
    uc_engine *uc;
    Taken taken;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_A57));
    OK(uc_ctl_set_page_size(uc, 0x1000));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_READ | UC_PROT_WRITE));
    start_walk(uc, &granules[0]);
    /* Stage 2: the first 2 MB as they are, then a page in each of two blocks.
     * It has pages alone, as a large block would be invalidated with all. */
    write_quad(uc, table_at(4), (table_at(4) + 0x1000) | 3);
    write_quad(uc, table_at(4) + 0x1000, (table_at(4) + 0x2000) | 3);
    for (uint64_t n = 0; n < 512; n++) {
        write_quad(uc, table_at(4) + 0x2000 + n * 8, n << 12 | 0x7ff);
    }
    write_quad(uc, table_at(4) + 8, table_at(5) | 3);
    write_quad(uc, table_at(5), table_at(6) | 3);
    write_quad(uc, table_at(5) + 8, table_at(7) | 3);
    write_quad(uc, table_at(6) + 8, Data | 0x7ff);
    write_quad(uc, table_at(7) + 8, (Data + 0x1000) | 0x7ff);
    write_quad(uc, Data, 0x1111);
    write_quad(uc, Data + 0x1000, 0x2222);
    /* Stage 1: 2 MB as they are, then a block */
    write_quad(uc, table_at(2), Descriptor);
    write_quad(uc, table_at(2) + 8, block | Descriptor);
    write_sys(uc, VTCR_EL2, 1ull << 31 | 2 << 16 | 1 << 6 | 24);
    write_sys(uc, VTTBR_EL2, table_at(4));
    write_sys(uc, SCR_EL3, ScrNS | ScrRW);
    write_sys(uc, HCR_EL2, 1ull << 31 | 1);
    write_pstate(uc, EL1h);
    write_reg(uc, UC_ARM64_REG_X0, page);
    write_reg(uc, UC_ARM64_REG_X1, block | 0x200000 | Descriptor);
    write_reg(uc, UC_ARM64_REG_X4, table_at(2) + 8);
    write_reg(uc, UC_ARM64_REG_X5, 0x200);
    /* ldr x3, [x0]; str x1, [x4]; dsb ish; tlbi vae1, x5; dsb ish; isb;
     * ldr x6, [x0] */
    taken = RUN(uc, 0xf9400003, 0xf9000081, 0xd5033b9f, 0xd5088725, 0xd5033b9f,
                0xd5033fdf, 0xf9400006);
    first = read_reg(uc, UC_ARM64_REG_X3);
    second = read_reg(uc, UC_ARM64_REG_X6);
    TEST_CHECK(!taken.calls && first == 0x1111 && second == 0x2222);
    TEST_MSG("%u exceptions, the first %u at %" PRIx64 "; read %" PRIx64
             ", then %" PRIx64,
             taken.calls, taken.number, taken.pc, first, second);
    OK(uc_close(uc));
}

/* What PAR says of the memory: devices and memory without caches are outer
 * shareable. */
static void test_arm64_par_attributes(void)
{
    static const uint8_t attributes[] = {0xff, 0x00, 0x04, 0x0c,
                                         0x44, 0x40, 0xbb, 0x00};
    static const uint8_t shared[] = {0, 1, 1, 1, 1, 1, 0, 1};
    uc_engine *uc = open_walk(UC_CPU_ARM64_MAX, &granules[0]);
    uint64_t par;

    for (int i = 0; i < 8 * 4; i++) {
        const int index = i >> 2, sh = i & 3;
        const uint64_t want = (uint64_t)attributes[index] << 56 | 0x80000800 |
                              (uint64_t)(shared[index] ? 2 : sh) << 7;

        write_quad(uc, table_at(3),
                   0x80000403 | (uint64_t)index << 2 | (uint64_t)sh << 8);
        par = translate(uc, AtS1E1R, 0);
        TEST_CHECK(par == want);
        TEST_MSG("attribute %02x, SH %d: PAR %" PRIx64 ", not %" PRIx64,
                 attributes[index], sh, par, want);
    }
    /* Without translation, and with HCR_EL2.DC in the non-secure state */
    write_sys(uc, SCTLR_EL1, read_sys(uc, SCTLR_EL1) & ~1ull);
    par = translate(uc, AtS1E1R, 0x123000);
    TEST_CHECK(par == 0x123900);
    TEST_MSG("without translation: PAR %" PRIx64, par);
    write_sys(uc, SCR_EL3, ScrNS | ScrRW);
    write_sys(uc, HCR_EL2, 1ull << 31 | 1 << 12);
    par = translate(uc, AtS1E1R, 0x123000);
    TEST_CHECK(par == 0xff00000000123a00);
    TEST_MSG("with HCR_EL2.DC: PAR %" PRIx64, par);
    OK(uc_close(uc));
}

/* With HCR_EL2.E2H and TGE the instructions for EL1 and EL0 are about the
 * regime of EL2 and EL0. */
static void test_arm64_translate_for_host(void)
{
    static const struct {
        uint32_t code;
        const char *name;
    } cases[] = {{0xd5087800, "s1e1r"},  {0xd5087840, "s1e0r"},
                 {0xd50c7880, "s12e1r"}, {0xd50c78c0, "s12e0r"},
                 {0xd50c7800, "s1e2r"},  {0xd5087900, "s1e1rp"}};

    for (size_t i = 0; i < COUNT(cases) * 8; i++) {
        const bool e2h = i & 1, tge = i & 2, pan = i & 4;
        const uint32_t at = cases[i / 8].code;
        const bool el2 = at == 0xd50c7800 || (e2h && tge);
        /* With TGE alone nothing is translated for EL1 and EL0. */
        const bool flat = at != 0xd50c7800 && tge && !e2h;
        const bool denied = at == 0xd5087900 && pan && !flat;
        const uint64_t high = 0xffff000000000000;
        uc_engine *uc = open_walk(UC_CPU_ARM64_MAX, &granules[0]);
        uint64_t par, want = flat     ? 0
                             : denied ? 0x81f
                             : el2    ? 0x90000000
                                      : 0x80000000;

        /* Of EL1 the page is at 0x80000000, of EL2 at 0x90000000. */
        write_quad(uc, table_at(3), 0x80000743);
        write_quad(uc, table_at(7), 0x90000743);
        for (int level = 4; level < 7; level++) {
            write_quad(uc, table_at(level), table_at(level + 1) | 3);
        }
        write_sys(uc, SCR_EL3, ScrNS | ScrRW);
        write_sys(uc, HCR_EL2,
                  1ull << 31 | (uint64_t)e2h << 34 | (uint64_t)tge << 27);
        write_sys(uc, TTBR0_EL2, table_at(4));
        write_sys(uc, TTBR1_EL2, table_at(4));
        write_sys(uc, TCR_EL2, 2ull << 30 | 16 << 16 | 16);
        write_sys(uc, SCTLR_EL2, read_sys(uc, SCTLR_EL2) | 1);
        write_pstate(uc, EL3h | (uint32_t)pan << 22);
        par = translate(uc, at, 0);
        if (!denied) {
            par &= 0xfffffffff001;
        }
        TEST_CHECK(par == want);
        TEST_MSG("at %s, E2H %d, TGE %d, PAN %d: PAR %" PRIx64 ", not %" PRIx64,
                 cases[i / 8].name, e2h, tge, pan, par, want);
        if (el2 && e2h && !denied) {
            par = translate(uc, at, high) & 0xfffffffff001;
            TEST_CHECK(par == want);
            TEST_MSG("at %s, a high address: PAR %" PRIx64 ", not %" PRIx64,
                     cases[i / 8].name, par, want);
        }
        OK(uc_close(uc));
    }
}

/* An exception return to a state that there is not, or with SPSR.IL, leads to
 * the illegal execution state, in which each instruction is an exception. */
static void test_arm64_illegal_state(void)
{
    static const struct {
        uint32_t spsr;
        uint32_t pstate; /* the state behind the return */
    } cases[] = {
        {EL2h, EL1h | Illegal},
        {EL3h, EL1h | Illegal},
        {EL1h | 2, EL1h | Illegal},
        {EL0t | 1, EL1h | Illegal},
        {0x3d3, EL1h | Illegal}, /* a mode of AArch32 */
        {EL1h | Illegal, EL1h | Illegal},
        {EL0t | Illegal, EL0t | Illegal},
        {EL1h, EL1h},
        {EL0t, EL0t},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        const uint64_t target = Code + 0x40;
        const bool illegal = cases[i].pstate & Illegal;
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        uint32_t pstate = 0;
        uc_hook hook;

        for (int n = 0; n < 32; n++) {
            OK(uc_mem_write(uc, Code + n * 4, "\x1f\x20\x03\xd5", 4));
        }
        OK(uc_mem_write(uc, Code, "\xe0\x03\x9f\xd6", 4)); /* eret */
        write_sys(uc, SPSR_EL1, cases[i].spsr);
        write_sys(uc, ELR_EL1, target);
        for (int round = 0; round < 3; round++) {
            Taken taken = {0};
            const bool fault = illegal && round < 2;

            /* The state stays until something else sets PSTATE. */
            if (round == 2) {
                write_pstate(uc, EL1h);
            }
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken,
                           1, 0));
            OK(uc_emu_start(uc, round ? target : Code, Code + 0x80, 0, 0));
            OK(uc_hook_del(uc, hook));
            OK(uc_reg_read(uc, UC_ARM64_REG_PSTATE, &pstate));
            pstate &= 0x1003df;
            TEST_CHECK(
                taken.calls == fault &&
                (!fault || (taken.number == Undefined && taken.pc == target)));
            TEST_CHECK(round == 2 || pstate == cases[i].pstate);
            TEST_MSG("SPSR %x, round %d: %u exceptions, the first %u at "
                     "%" PRIx64 ", PSTATE %x",
                     cases[i].spsr, round, taken.calls, taken.number, taken.pc,
                     pstate);
        }
        OK(uc_close(uc));
    }
}

/* The registers of the debug architecture that nothing is behind read as zero,
 * and the claim tags are the program's. */
static void test_arm64_debug_registers(void)
{
    enum { Keep = 0x1234 };
    static const struct {
        const char *name;
        uint32_t mrs;
        uint64_t scr, pstate;
        uint64_t written, read;
        bool undefined;
    } registers[] = {
        {"MDCCSR_EL0", 0xd5330100, ScrRW, EL1h, 0, 0},
        {"MDCCSR_EL0", 0xd5330100, ScrRW, EL0t, 0, 0},
        {"S2_0_C0_C1_0", 0xd5300100, ScrRW, EL1h, 0, 0, true},
        {"MDCCINT_EL1", 0xd5300200, ScrRW, EL1h, 5, 0},
        {"OSDLR_EL1", 0xd5301380, ScrRW, EL1h, 3, 1},
        {"DBGVCR32_EL2", 0xd5340700, ScrRW | ScrNS, EL2h, 5, 0},
        {"OSDTRRX_EL1", 0xd5300040, ScrRW, EL1h, 5, 0},
        {"OSDTRTX_EL1", 0xd5300340, ScrRW, EL1h, 5, 0},
        {"DBGDTRTX_EL0", 0xd5330500, ScrRW, EL0t, 5, 0},
        {"DBGDTR_EL0", 0xd5330400, ScrRW, EL0t, 5, 0},
        {"OSECCR_EL1", 0xd5300640, ScrRW, EL1h, 5, 0},
        {"DBGCLAIMSET_EL1", 0xd53078c0, ScrRW, EL1h, 0x35, 0xff},
        {"DBGCLAIMCLR_EL1", 0xd53079c0, ScrRW, EL1h, 0x35, 0},
    };
    uc_engine *uc;
    Taken taken;

    for (size_t i = 0; i < COUNT(registers); i++) {
        const bool read_only = registers[i].mrs == 0xd5330100;
        uint64_t x0;

        uc = open_model(UC_CPU_ARM64_A57);
        write_sys(uc, SCR_EL3, registers[i].scr);
        write_pstate(uc, registers[i].pstate);
        write_reg(uc, UC_ARM64_REG_X0, Keep);
        write_reg(uc, UC_ARM64_REG_X1, registers[i].written);
        /* msr NAME, x1, or nop; mrs x0, NAME */
        taken =
            RUN(uc, read_only ? 0xd503201f : (registers[i].mrs ^ 0x200000) + 1,
                registers[i].mrs);
        x0 = read_reg(uc, UC_ARM64_REG_X0);
        TEST_CHECK_(taken.calls == registers[i].undefined &&
                        x0 ==
                            (registers[i].undefined ? Keep : registers[i].read),
                    "%s", registers[i].name);
        TEST_MSG("%u exceptions, %" PRIx64, taken.calls, x0);
        OK(uc_close(uc));
    }

    /* tags set and cleared: msr dbgclaimset_el1, x1; msr dbgclaimclr_el1, x2;
     * mrs x0, dbgclaimclr_el1 */
    uc = open_model(UC_CPU_ARM64_A57);
    write_reg(uc, UC_ARM64_REG_X1, 0x1ff);
    write_reg(uc, UC_ARM64_REG_X2, 0x35);
    taken = RUN(uc, 0xd51078c1, 0xd51079c2, 0xd53079c0);
    TEST_CHECK(!taken.calls && read_reg(uc, UC_ARM64_REG_X0) == 0xca);
    OK(uc_close(uc));

    /* MDSCR_EL1.TDCC keeps EL0 from the channel. */
    uc = open_model(UC_CPU_ARM64_A57);
    write_sys(uc, SYSREG(2, 0, 0, 2, 2), 1 << 12);
    write_pstate(uc, EL0t);
    taken = RUN(uc, 0xd5330100);
    TEST_CHECK(taken.calls == 1 && taken.number == Undefined);
    OK(uc_close(uc));
}

/* Single steps are debug exceptions, which the double lock holds back. */
static void test_arm64_double_lock(void)
{
    for (int locked = 0; locked < 2; locked++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_A57);
        Taken taken;

        /* MDSCR_EL1.KDE and SS, with PSTATE.D and PSTATE.SS clear */
        write_pstate(uc, 0x1c5);
        write_reg(uc, UC_ARM64_REG_X1, locked);
        write_reg(uc, UC_ARM64_REG_X2, 0x2001);
        /* msr osdlr_el1, x1; msr mdscr_el1, x2; nop; nop */
        taken = RUN(uc, 0xd5101381, 0xd5100242, 0xd503201f, 0xd503201f);
        TEST_CHECK(taken.calls == !locked);
        TEST_MSG("locked %d: %u exceptions", locked, taken.calls);
        OK(uc_close(uc));
    }
}

/* What tells a program about the processor */
static void test_arm64_identification(void)
{
    uc_engine *uc = open_model(UC_CPU_ARM64_A53);
    Taken taken = RUN(uc, 0xd53800c0); /* mrs x0, revidr_el1 */

    TEST_CHECK(!taken.calls && read_reg(uc, UC_ARM64_REG_X0) == 0x100);
    OK(uc_close(uc));

    /* mrs x0, id_aa64mmfr0_el1: pages of 4 KB, 16 KB and 64 KB */
    uc = open_model(UC_CPU_ARM64_MAX);
    taken = RUN(uc, 0xd5380700);
    TEST_CHECK(!taken.calls &&
               (read_reg(uc, UC_ARM64_REG_X0) >> 20 & 0xfff) == 1);
    TEST_MSG("%" PRIx64, read_reg(uc, UC_ARM64_REG_X0));
    OK(uc_close(uc));
}

/* Half precision in AArch32 state is more than its conversions, which is what
 * MVFR1 tells of. */
static void test_arm64_aarch32_half_precision(void)
{
    /* vcadd.f32 and vcadd.f16 d0, d1, d2, #90 */
    static const uint32_t codes[] = {0xfc910802, 0xfc810802};

    for (int half = 0; half < 2; half++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        Taken taken;

        write_sys(uc, CPACR_EL1, 0x300000);
        write_sys(uc, SPSR_EL1, 0x10);
        write_sys(uc, ELR_EL1, Code + 4);
        taken = RUN(uc, 0xd69f03e0, codes[half]); /* eret; vcadd */
        TEST_CHECK(taken.calls == half);
        OK(uc_close(uc));
    }
}

/* The performance monitors. The cycles are those of the host's clock, at 1 GHz:
 * a test can say how many have gone by at least. */
enum {
    CounterE = 1,       /* PMCR.E, all counters on */
    CounterD = 1 << 3,  /* PMCR.D, a tick for 64 cycles */
    CounterLC = 1 << 6, /* PMCR.LC, a cycle counter of 64 bits */
    HPME = 1 << 7,      /* MDCR_EL2 */
    HPMD = 1 << 17,
    TPMCR = 1 << 5,
    PMCNTENSET_EL0 = SYSREG(3, 3, 9, 12, 1),
    PMCNTENCLR_EL0 = SYSREG(3, 3, 9, 12, 2),
    PMOVSCLR_EL0 = SYSREG(3, 3, 9, 12, 3),
    PMCCNTR_EL0 = SYSREG(3, 3, 9, 13, 0),
    PMUSERENR_EL0 = SYSREG(3, 3, 9, 14, 0),
    PMEVTYPER0_EL0 = SYSREG(3, 3, 14, 12, 0),
    PMEVCNTR3_EL0 = SYSREG(3, 3, 14, 8, 3),
    MDCR_EL2 = SYSREG(3, 4, 1, 1, 1),
    Cycles = 0x11, /* the number of the event */
};

static const uint64_t CycleCounter = UINT64_C(1) << 31;

/* Reads a counter until it is so many cycles behind a value, or 10 s are
 * over. */
static uint64_t wait_for(uc_engine *uc, uint32_t reg, uint64_t from,
                         uint64_t cycles)
{
    const clock_t start = clock();
    uint64_t now;

    do {
        now = read_sys(uc, reg);
    } while (now - from < cycles && clock() - start < 10 * CLOCKS_PER_SEC);
    return now;
}

/* A counter goes on from what it has, whether it is looked at or not. */
static void test_arm64_cycle_counter(void)
{
    const uint64_t start = UINT64_C(5) << 40;
    uc_engine *uc = open_model(UC_CPU_ARM64_A57);
    uint64_t first, second, off, later;
    Taken taken;

    /* msr pmcr_el0, x1; msr pmcntenset_el0, x2; msr pmccntr_el0, x3;
     * mrs x4, pmccntr_el0; mrs x5, pmccntr_el0; msr pmcntenclr_el0, x2;
     * mrs x6, pmccntr_el0; mrs x7, pmccntr_el0 */
    write_reg(uc, UC_ARM64_REG_X1, CounterE | CounterLC);
    write_reg(uc, UC_ARM64_REG_X2, CycleCounter);
    write_reg(uc, UC_ARM64_REG_X3, start);
    taken = RUN(uc, 0xd51b9c01, 0xd51b9c22, 0xd51b9d03, 0xd53b9d04, 0xd53b9d05,
                0xd51b9c42, 0xd53b9d06, 0xd53b9d07);
    first = read_reg(uc, UC_ARM64_REG_X4);
    second = read_reg(uc, UC_ARM64_REG_X5);
    off = read_reg(uc, UC_ARM64_REG_X6);
    later = read_reg(uc, UC_ARM64_REG_X7);
    TEST_CHECK(!taken.calls && first >= start && second >= first &&
               off >= second && later == off);
    TEST_MSG("%u exceptions, from %" PRIx64 ": %" PRIx64 ", %" PRIx64
             ", off %" PRIx64 ", %" PRIx64,
             taken.calls, start, first, second, off, later);

    /* the API writes and reads what a program does */
    write_sys(uc, PMCCNTR_EL0, start);
    TEST_CHECK(read_sys(uc, PMCCNTR_EL0) == start);
    write_sys(uc, PMCNTENSET_EL0, CycleCounter);
    TEST_CHECK(wait_for(uc, PMCCNTR_EL0, start, 100000) - start >= 100000);
    OK(uc_close(uc));
}

/* PMCR.D counts a sixty-fourth of the cycles, unless PMCR.LC is set. The
 * counter of events counts them all. */
static void test_arm64_cycle_divider(void)
{
    for (int lc = 0; lc < 2; lc++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_A57);
        uint64_t before, cycles, after;

        write_sys(uc, PMEVTYPER0_EL0, Cycles);
        write_sys(uc, PMCNTENSET_EL0, CycleCounter | 1);
        write_sys(uc, PMCR_EL0, CounterE | CounterD | (lc ? CounterLC : 0));
        before = wait_for(uc, PMEVCNTR0_EL0, 0, 1000000);
        cycles = read_sys(uc, PMCCNTR_EL0);
        after = read_sys(uc, PMEVCNTR0_EL0);
        TEST_CHECK(before >= 1000000 && after >= before);
        TEST_CHECK(lc ? cycles >= before
                      : cycles >= before / 64 - 1 && cycles < after / 2);
        TEST_MSG("LC %d: %" PRIu64 " with %" PRIu64 " to %" PRIu64 " cycles",
                 lc, cycles, before, after);
        OK(uc_close(uc));
    }
}

/* An overflow is one of 32 bits, or of 64 with PMCR.LC. */
static void test_arm64_counter_overflow(void)
{
    static const struct {
        uint32_t control;
        uint64_t start;
        bool overflow;
    } cases[] = {
        {CounterE, 0xffffff00, true},
        {CounterE, 0x7fffff00, false},
        {CounterE | CounterLC, 0xffffff00, false},
        {CounterE | CounterLC, UINT64_C(0xffffffffffffff00), true},
    };
    uint64_t counter, flags;
    uc_engine *uc;

    for (size_t i = 0; i < COUNT(cases); i++) {
        uint64_t before, now;

        uc = open_model(UC_CPU_ARM64_A57);
        write_sys(uc, PMCR_EL0, cases[i].control);
        write_sys(uc, PMCCNTR_EL0, cases[i].start);
        before = read_sys(uc, PMOVSCLR_EL0);
        write_sys(uc, PMCNTENSET_EL0, CycleCounter);
        now = wait_for(uc, PMCCNTR_EL0, cases[i].start, 0x200);
        flags = read_sys(uc, PMOVSCLR_EL0);
        TEST_CHECK_(!before && now - cases[i].start >= 0x200 &&
                        flags == (cases[i].overflow ? CycleCounter : 0),
                    "case %d", (int)i);
        TEST_MSG("flags %" PRIx64 ", then %" PRIx64 " at %" PRIx64, before,
                 flags, now);
        OK(uc_close(uc));
    }

    /* A counter of an event has 32 bits: the software's, by two increments.
     * msr pmswinc_el0, x1; msr pmswinc_el0, x1; mrs x0, pmovsset_el0 */
    uc = open_model(UC_CPU_ARM64_A57);
    write_sys(uc, PMCR_EL0, CounterE);
    write_sys(uc, PMCNTENSET_EL0, 1);
    write_sys(uc, PMEVCNTR0_EL0, 0xffffffff);
    write_reg(uc, UC_ARM64_REG_X1, 1);
    TEST_CHECK(!RUN(uc, 0xd51b9c81, 0xd51b9c81, 0xd53b9e60).calls);
    counter = read_sys(uc, PMEVCNTR0_EL0);
    flags = read_reg(uc, UC_ARM64_REG_X0);
    TEST_CHECK(counter == 1 && flags == 1);
    TEST_MSG("counter %" PRIx64 ", flags %" PRIx64, counter, flags);
    OK(uc_close(uc));
}

/* The models have six counters. EL2 has as many of them as it wants for
 * itself, and hides them from the levels below. */
static void test_arm64_counters_of_el2(void)
{
    static const int models[] = {UC_CPU_ARM64_A57, UC_CPU_ARM64_A53,
                                 UC_CPU_ARM64_A72, UC_CPU_ARM64_MAX};
    static const uint32_t reset[] = {0x41013000, 0x41033000, 0x41023000,
                                     0x41013000};
    static const struct {
        const char *name;
        uint64_t mdcr, pstate;
        uint64_t counters; /* PMCR.N as a program sees it */
        uint32_t counted;  /* what a software increment of all changes */
        bool trapped;
    } cases[] = {
        {"EL1, all", 6, EL1h, 6, 0x3f},
        {"EL1, two", 2, EL1h, 2, 0x03},
        {"EL1, four of EL2 on", 2 | HPME, EL1h, 2, 0x3f},
        {"EL2, two", 2, EL2h, 6, 0x03},
        {"EL2, off for EL2", 2 | HPME | HPMD, EL2h, 6, 0x3c},
        {"EL1, PMCR trapped", 6 | TPMCR, EL1h, 0, 0, true},
        {"EL2, PMCR trapped", 6 | TPMCR, EL2h, 6, 0x3f},
    };
    uc_engine *uc;

    for (size_t i = 0; i < COUNT(models); i++) {
        uint64_t pmcr, mdcr, on;
        Taken taken;

        uc = open_model(models[i]);
        pmcr = read_sys(uc, PMCR_EL0);
        mdcr = read_sys(uc, MDCR_EL2);
        /* msr pmcntenset_el0, x1; mrs x0, pmcntenset_el0 */
        write_reg(uc, UC_ARM64_REG_X1, UINT64_MAX);
        taken = RUN(uc, 0xd51b9c21, 0xd53b9c20);
        on = read_reg(uc, UC_ARM64_REG_X0);
        TEST_CHECK_(!taken.calls && pmcr == reset[i] && mdcr == 6 &&
                        on == (CycleCounter | 0x3f),
                    "model %d", models[i]);
        TEST_MSG("PMCR %" PRIx64 ", MDCR %" PRIx64 ", PMCNTENSET %" PRIx64,
                 pmcr, mdcr, on);
        OK(uc_close(uc));
    }

    for (size_t i = 0; i < COUNT(cases); i++) {
        uint32_t counted = 0;
        uint64_t n;
        Taken taken;

        uc = open_model(UC_CPU_ARM64_A57);
        write_sys(uc, SCR_EL3, ScrRW | ScrNS | ScrHCE);
        write_sys(uc, HCR_EL2, UINT64_C(1) << 31);
        write_sys(uc, MDCR_EL2, cases[i].mdcr);
        write_sys(uc, PMCR_EL0, CounterE);
        write_sys(uc, PMCNTENSET_EL0, 0x3f);
        for (int c = 0; c < 6; c++) { /* PMEVTYPER.NSH: count at EL2 as well */
            write_sys(uc, PMEVTYPER0_EL0 + c, 1 << 27);
        }
        write_pstate(uc, cases[i].pstate);
        write_reg(uc, UC_ARM64_REG_X1, 0x3f);
        /* mrs x0, pmcr_el0; msr pmswinc_el0, x1 */
        taken = RUN(uc, 0xd53b9c00, 0xd51b9c81);
        n = read_reg(uc, UC_ARM64_REG_X0) >> 11 & 31;
        for (int c = 0; c < 6; c++) {
            counted |= (uint32_t)read_sys(uc, PMEVCNTR0_EL0 + c) << c;
        }
        TEST_CHECK_(taken.calls == cases[i].trapped && n == cases[i].counters &&
                        counted == cases[i].counted,
                    "%s", cases[i].name);
        TEST_MSG("%u exceptions, %d counters, counted %x", taken.calls, (int)n,
                 counted);
        OK(uc_close(uc));
    }
}

/* PMUSERENR.ER lets EL0 read a counter and not write it. */
static void test_arm64_counters_of_el0(void)
{
    uc_engine *uc = open_model(UC_CPU_ARM64_A57);
    Taken taken;

    write_sys(uc, PMUSERENR_EL0, 1 << 3);
    write_sys(uc, PMEVCNTR3_EL0, 77);
    write_pstate(uc, EL0t);
    taken = RUN(uc, 0xd53be860); /* mrs x0, pmevcntr3_el0 */
    TEST_CHECK(!taken.calls && read_reg(uc, UC_ARM64_REG_X0) == 77);
    taken = RUN(uc, 0xd51be861); /* msr pmevcntr3_el0, x1 */
    TEST_CHECK(taken.calls == 1 && read_sys(uc, PMEVCNTR3_EL0) == 77);
    OK(uc_close(uc));
}

/* AArch32 state has a register of 64 bits for the cycle counter, since Armv8.
 */
static void test_arm64_cycle_counter_of_a32(void)
{
    const uint64_t start = UINT64_C(3) << 40;
    uc_engine *uc = open_model(UC_CPU_ARM64_A57);
    uint64_t now;
    Taken taken;

    write_sys(uc, PMCR_EL0, CounterE | CounterLC);
    write_sys(uc, PMCNTENSET_EL0, CycleCounter);
    write_sys(uc, PMUSERENR_EL0, 1);
    write_sys(uc, PMCCNTR_EL0, start);
    write_sys(uc, SPSR_EL1, 0x10);
    write_sys(uc, ELR_EL1, Code + 4);
    write_reg(uc, UC_ARM64_REG_X2, Data);
    /* eret; mrrc p15, 0, r0, r1, c9; strd r0, r1, [r2] */
    taken = RUN(uc, 0xd69f03e0, 0xec510f09, 0xe1c200f0);
    now = arm_read_le64(uc, Data);
    TEST_CHECK(!taken.calls && now >= start &&
               now <= read_sys(uc, PMCCNTR_EL0));
    TEST_MSG("%u exceptions, %" PRIx64, taken.calls, now);
    OK(uc_close(uc));
}

/* SVE belongs to EL2 where that is a host's: HCR_EL2.E2H gives CPTR_EL2 the
 * fields of CPACR_EL1, and with TGE the EL0 of the host has neither the traps
 * nor the vector length of EL1. */
static void test_arm64_sve_of_host(void)
{
    enum { Zen1 = 1 << 16, Zen3 = 3 << 16, Fpen = 3 << 20, TZ = 1 << 8 };
    const uint64_t rw = UINT64_C(1) << 31;
    const uint64_t e2h = rw | UINT64_C(1) << 34;
    const uint64_t host = e2h | 1 << 27;
    const struct {
        const char *name;
        uint64_t hcr, cptr, pstate, length; /* length 0: trapped */
    } cases[] = {
        {"E2H, ZEN 0, EL2", host, Fpen, EL2h, 0},
        {"E2H, ZEN 2, EL2", host, Fpen | 2 << 16, EL2h, 0},
        {"E2H, ZEN 1, EL2", host, Fpen | Zen1, EL2h, 256},
        {"E2H, ZEN 1, EL0", host, Fpen | Zen1, EL0t, 0},
        {"E2H, ZEN 3, EL0", host, Fpen | Zen3, EL0t, 256},
        {"E2H, ZEN 3 and TZ, EL2", host, Fpen | Zen3 | TZ, EL2h, 256},
        {"E2H alone, ZEN 1, EL1", e2h, Fpen | Zen1, EL1h, 16},
        {"E2H alone, ZEN 1, EL0", e2h, Fpen | Zen1, EL0t, 16},
        {"E2H alone, ZEN 0, EL1", e2h, Fpen, EL1h, 0},
        {"no E2H, EL2", rw, 0, EL2h, 256},
        {"no E2H, EL1", rw, 0, EL1h, 16},
        {"no E2H, TZ, EL1", rw, TZ, EL1h, 0},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        uint64_t length;
        Taken taken;

        write_sys(uc, SCR_EL3, ScrRW | ScrNS | ScrHCE);
        write_sys(uc, CPTR_EL3, 1 << 8);
        write_sys(uc, CPACR_EL1, 0x330000);
        write_sys(uc, ZCR_EL3, 15);
        write_sys(uc, ZCR_EL2, 15);
        write_sys(uc, ZCR_EL1, 0);
        write_sys(uc, HCR_EL2, cases[i].hcr);
        write_sys(uc, CPTR_EL2, cases[i].cptr);
        write_pstate(uc, cases[i].pstate);
        taken = RUN(uc, 0x04bf5020); /* rdvl x0, #1 */
        length = read_reg(uc, UC_ARM64_REG_X0);
        TEST_CHECK_(taken.calls == !cases[i].length &&
                        length == cases[i].length,
                    "%s", cases[i].name);
        TEST_MSG("%u exceptions, %d bytes", taken.calls, (int)length);
        OK(uc_close(uc));
    }
}

/* SCR_EL3.TLOR traps LORID_EL1 in both states. */
static void test_arm64_lorid_trap(void)
{
    for (int secure = 0; secure < 2; secure++) {
        for (int trapped = 0; trapped < 2; trapped++) {
            uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
            Taken taken;

            write_sys(uc, SCR_EL3,
                      ScrRW | (secure ? 0 : ScrNS) | trapped << 14);
            write_pstate(uc, EL1h);
            taken = RUN(uc, 0xd538a4e0); /* mrs x0, lorid_el1 */
            TEST_CHECK_(taken.calls == (unsigned)trapped, "secure %d, TLOR %d",
                        secure, trapped);
            OK(uc_close(uc));
        }
    }
}

/* SCTLR_EL2 decides whether a host's EL0 may wait. */
static void test_arm64_wfi_of_host(void)
{
    const uint64_t rw = UINT64_C(1) << 31;
    const uint64_t host = rw | UINT64_C(1) << 34 | 1 << 27;

    for (int i = 0; i < 4; i++) {
        const bool by_el2 = i & 1, permitted = i & 2;
        uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
        Taken taken;

        write_sys(uc, SCR_EL3, ScrRW | ScrNS | ScrHCE);
        write_sys(uc, HCR_EL2, by_el2 ? host : rw);
        write_sys(uc, SCTLR_EL1, permitted == by_el2 ? 0 : 1 << 16);
        write_sys(uc, SCTLR_EL2, permitted == by_el2 ? 1 << 16 : 0);
        write_pstate(uc, EL0t);
        taken = RUN(uc, 0xd503207f); /* wfi */
        TEST_CHECK_(taken.calls == !permitted, "EL2's %d, nTWI %d", by_el2,
                    permitted);
        TEST_MSG("%u exceptions", taken.calls);
        OK(uc_close(uc));
    }
}

/* CNTHCTL_EL2 has a bit for the counter and one for the timer. */
static void test_arm64_counter_of_el0(void)
{
    for (int bits = 0; bits < 4; bits++) {
        const bool counter = bits & 1;
        uc_engine *uc = open_model(UC_CPU_ARM64_A57);
        Taken taken;

        write_sys(uc, SCR_EL3, ScrRW | ScrNS);
        write_sys(uc, HCR_EL2, 1ULL << 31);
        write_sys(uc, SYSREG(3, 0, 14, 1, 0), 0x201); /* CNTKCTL_EL1 */
        write_sys(uc, SYSREG(3, 4, 14, 1, 0), bits);  /* CNTHCTL_EL2 */
        write_pstate(uc, EL0t);
        taken = RUN(uc, 0xd53be020); /* mrs x0, cntpct_el0 */
        TEST_CHECK(taken.calls == !counter);
        TEST_MSG("CNTHCTL_EL2 %d: %u exceptions", bits, taken.calls);
        OK(uc_close(uc));
    }
}

/* The generic timers: what a program writes is there, and a timer tells that
 * its time has come. */
enum {
    CNTP_CTL_EL0 = SYSREG(3, 3, 14, 2, 1),
    CNTP_CVAL_EL0 = SYSREG(3, 3, 14, 2, 2),
    CNTV_CTL_EL0 = SYSREG(3, 3, 14, 3, 1),
    CNTV_CVAL_EL0 = SYSREG(3, 3, 14, 3, 2),
    CNTPCT_EL0 = SYSREG(3, 3, 14, 0, 1),
    CNTVOFF_EL2 = SYSREG(3, 4, 14, 0, 3),
    CNTHP_CVAL_EL2 = SYSREG(3, 4, 14, 2, 2),
    CNTHV_CVAL_EL2 = SYSREG(3, 4, 14, 3, 2),
    CNTPS_CVAL_EL1 = SYSREG(3, 7, 14, 2, 2),
};

static void test_arm64_timers(void)
{
    static const struct {
        const char *name;
        uint32_t cval; /* the value to compare */
        uint32_t ctl;  /* mrs x0 of the control register */
        uint64_t pstate;
        bool host; /* HCR_EL2.E2H */
    } timers[] = {
        {"CNTP", CNTP_CVAL_EL0, 0xd53be220, EL1h},
        {"CNTV", CNTV_CVAL_EL0, 0xd53be320, EL1h},
        {"CNTHP", CNTHP_CVAL_EL2, 0xd53ce220, EL2h},
        {"CNTHV", CNTHV_CVAL_EL2, 0xd53ce320, EL2h, true},
        {"CNTPS", CNTPS_CVAL_EL1, 0xd53fe220, EL3h},
        {"CNTP of the host", CNTHP_CVAL_EL2, 0xd53be220, EL2h, true},
        {"CNTV of the host", CNTHV_CVAL_EL2, 0xd53be320, EL2h, true},
        {"CNTP_EL02", CNTP_CVAL_EL0, 0xd53de220, EL2h, true},
        {"CNTV_EL02", CNTV_CVAL_EL0, 0xd53de320, EL2h, true},
    };
    static const struct {
        uint64_t control, reached, not_yet; /* the control register then */
    } controls[] = {{0, 0, 0}, {1, 5, 1}, {2, 2, 2}, {3, 7, 3}, {7, 7, 3}};

    for (size_t t = 0; t < COUNT(timers); t++) {
        for (size_t c = 0; c < COUNT(controls); c++) {
            for (int reached = 0; reached < 2; reached++) {
                /* msr CVAL, x1; msr CTL, x2; mrs x0, CTL; mrs x3, CVAL */
                const uint32_t ctl = timers[t].ctl;
                const uint64_t cval = reached ? 1 : UINT64_MAX;
                uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
                uint64_t x0, x3;
                Taken taken;

                write_sys(uc, SCR_EL3, ScrRW | ScrNS | ScrHCE);
                write_sys(uc, HCR_EL2,
                          UINT64_C(1) << 31 | (uint64_t)timers[t].host << 34);
                write_pstate(uc, timers[t].pstate);
                write_reg(uc, UC_ARM64_REG_X1, cval);
                write_reg(uc, UC_ARM64_REG_X2, controls[c].control);
                taken = RUN(uc, (ctl ^ 0x200000) + 0x21, (ctl ^ 0x200000) + 2,
                            ctl, ctl + 0x23);
                x0 = read_reg(uc, UC_ARM64_REG_X0);
                x3 = read_reg(uc, UC_ARM64_REG_X3);
                TEST_CHECK_(!taken.calls && x3 == cval &&
                                read_sys(uc, timers[t].cval) == cval &&
                                x0 == (reached ? controls[c].reached
                                               : controls[c].not_yet),
                            "%s, control %d, reached %d", timers[t].name,
                            (int)controls[c].control, reached);
                TEST_MSG("%u exceptions, CTL %" PRIx64 ", CVAL %" PRIx64,
                         taken.calls, x0, x3);
                OK(uc_close(uc));
            }
        }
    }
}

/* A program that waits for the time of a timer gets there. */
static void test_arm64_timer_wait(void)
{
    static const uint32_t wait[] = {
        0xd51be301, /* msr cntv_tval_el0, x1 */
        0xd51be322, /* msr cntv_ctl_el0, x2 */
        0xd53be320, /* mrs x0, cntv_ctl_el0 */
        0x3617ffe0, /* tbz x0, #2, the one before */
        0xd53be303, /* mrs x3, cntv_tval_el0 */
    };
    uc_engine *uc = open_model(UC_CPU_ARM64_A57);
    uint64_t pc, control, value;

    write_reg(uc, UC_ARM64_REG_X1, 10000);
    write_reg(uc, UC_ARM64_REG_X2, 1);
    arm_write_words(uc, Code, wait, COUNT(wait));
    OK(uc_emu_start(uc, Code, Code + sizeof(wait), 20 * 1000000, 0));
    pc = read_reg(uc, UC_ARM64_REG_PC);
    control = read_reg(uc, UC_ARM64_REG_X0);
    value = read_reg(uc, UC_ARM64_REG_X3);
    TEST_CHECK(pc == Code + sizeof(wait) && control == 5 &&
               (int32_t)value <= 0);
    TEST_MSG("PC %" PRIx64 ", control %" PRIx64 ", value %" PRIx64, pc, control,
             value);
    OK(uc_close(uc));
}

/* CNTVOFF_EL2 moves the virtual timer of EL1, seen from anywhere but a host's
 * own registers, and not the one of EL2. */
static void test_arm64_timer_offset(void)
{
    enum { Offset = 0x12345678 };
    static const struct {
        const char *name;
        uint32_t mrs; /* the 32 bits until the time comes, for x0 */
        uint32_t cval;
        uint64_t pstate;
        bool host, moved;
    } cases[] = {
        {"CNTV_TVAL_EL0 at EL1", 0xd53be300, CNTV_CVAL_EL0, EL1h, false, true},
        {"CNTV_TVAL_EL0 at EL2", 0xd53be300, CNTV_CVAL_EL0, EL2h, false, true},
        {"CNTV_TVAL_EL0 of the host", 0xd53be300, CNTHV_CVAL_EL2, EL2h, true},
        {"CNTHV_TVAL_EL2 at EL2", 0xd53ce300, CNTHV_CVAL_EL2, EL2h, true},
        {"CNTHV_TVAL_EL2 without E2H", 0xd53ce300, CNTHV_CVAL_EL2, EL2h},
        {"CNTHV_TVAL_EL2 at EL3", 0xd53ce300, CNTHV_CVAL_EL2, EL3h},
        {"CNTV_TVAL_EL02 at EL2", 0xd53de300, CNTV_CVAL_EL0, EL2h, true, true},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        for (int write = 0; write < 2; write++) {
            uc_engine *uc = open_model(UC_CPU_ARM64_MAX);
            uint32_t before, after, count, offset = cases[i].moved ? Offset : 0;
            Taken taken;

            write_sys(uc, SCR_EL3, ScrRW | ScrNS | ScrHCE);
            write_sys(uc, HCR_EL2,
                      UINT64_C(1) << 31 | (uint64_t)cases[i].host << 34);
            write_sys(uc, CNTVOFF_EL2, Offset);
            write_pstate(uc, cases[i].pstate);
            write_reg(uc, UC_ARM64_REG_X0, 0);
            before = (uint32_t)read_sys(uc, CNTPCT_EL0);
            taken = RUN(uc, write ? cases[i].mrs ^ 0x200000 : cases[i].mrs);
            after = (uint32_t)read_sys(uc, CNTPCT_EL0);
            /* CVAL is 0 for the read, and the count of the write behind it */
            count = write ? (uint32_t)read_sys(uc, cases[i].cval) + offset
                          : offset - read_reg(uc, UC_ARM64_REG_X0);
            TEST_CHECK_(!taken.calls && count - before <= after - before,
                        "%s, write %d", cases[i].name, write);
            TEST_MSG("%u exceptions, count %x of %x to %x", taken.calls, count,
                     before, after);
            OK(uc_close(uc));
        }
    }
}

/* Vectors of `quads` times 128 bits for EL1 */
static uc_engine *open_sve(int quads)
{
    uc_engine *uc = open_model(UC_CPU_ARM64_MAX);

    write_sys(uc, CPTR_EL3, 1 << 8);
    write_sys(uc, CPACR_EL1, 0x330000);
    write_sys(uc, ZCR_EL3, quads - 1);
    write_sys(uc, ZCR_EL2, quads - 1);
    write_sys(uc, ZCR_EL1, quads - 1);
    write_reg(uc, UC_ARM64_REG_X1, Data);
    write_reg(uc, UC_ARM64_REG_X2, Data + 0x1000);
    return uc;
}

/* Store all of Z31 and P15, including the bits outside the register API. */
static void check_sve_context(uc_engine *uc, uint8_t low, uint8_t upper)
{
    uint8_t z[256], p[32];
    Taken taken;

    memset(z, 0x55, sizeof(z));
    memset(p, 0x55, sizeof(p));
    OK(uc_mem_write(uc, Data, z, sizeof(z)));
    OK(uc_mem_write(uc, Data + 0x1000, p, sizeof(p)));
    /* str z31, [x1]; str p15, [x2] */
    taken = RUN(uc, 0xe580403f, 0xe580004f);
    TEST_ASSERT(!taken.calls);
    OK(uc_mem_read(uc, Data, z, sizeof(z)));
    OK(uc_mem_read(uc, Data + 0x1000, p, sizeof(p)));
    for (size_t i = 0; i < sizeof(z); i++) {
        TEST_ASSERT_(z[i] == (i < 16 ? low : upper), "Z31 byte %zu", i);
    }
    for (size_t i = 0; i < sizeof(p); i++) {
        TEST_ASSERT_(p[i] == upper, "P15 byte %zu", i);
    }
}

static void test_arm64_sve_context_reuse(void)
{
    uc_engine *a = open_sve(16);
    uc_engine *b = open_sve(16);
    uc_engine *c = open_sve(16);
    uc_context *image, *copy;
    uint64_t q[2];
    const uint32_t fill[] = {0x2538dfff, 0x2518e3ef};
    uint64_t saved[2];

    /* Only B executes SVE instructions before the first transfer. */
    OK(uc_context_alloc(a, &image));
    OK(uc_context_alloc(a, &copy));
    OK(uc_context_save(a, image));
    OK(uc_context_save(a, copy));
    memset(q, 0xaa, sizeof(q));
    OK(uc_reg_write(a, UC_ARM64_REG_Q31, q));
    OK(uc_context_save(a, image));
    OK(uc_context_restore(c, image));
    OK(uc_reg_read(c, UC_ARM64_REG_Q31, saved));
    TEST_CHECK(!memcmp(saved, q, sizeof(q)));

    /* Translate once, restore an earlier state, then run the block again.
     * dup z31.b, #-1; ptrue p15.b */
    arm_write_words(b, Code, fill, COUNT(fill));
    OK(uc_emu_start(b, Code, Code + sizeof(fill), 0, 0));
    OK(uc_context_restore(b, copy));
    OK(uc_emu_start(b, Code, Code + sizeof(fill), 0, 0));

    /* A used bank must overwrite an empty one, even on a CPU that
     * has never translated an SVE instruction. */
    OK(uc_context_save(b, image));
    OK(uc_context_restore(c, image));
    OK(uc_context_save(c, copy));
    memset(q, 0x33, sizeof(q));
    OK(uc_context_reg_write(copy, UC_ARM64_REG_Q31, q));
    OK(uc_context_restore(b, copy));
    check_sve_context(b, 0x33, 0xff);
    check_sve_context(c, 0xff, 0xff);

    /* Reusing the image in the opposite direction clears both banks. */
    OK(uc_context_save(a, image));
    OK(uc_context_restore(c, image));
    check_sve_context(c, 0xaa, 0);
    OK(uc_context_free(copy));
    OK(uc_context_free(image));
    OK(uc_close(c));
    OK(uc_close(b));
    OK(uc_close(a));
}

/* An instruction that writes a V register clears what the Z register has above
 * its 128 bits. */
static void test_arm64_upper_parts(void)
{
    static const struct {
        const char *name;
        uint32_t code; /* writes V0 */
    } cases[] = {
        {"sshll", 0x0f08a420},     {"ushll2", 0x6f23a420},
        {"smull", 0x0e62c020},     {"sqdmlal", 0x0ea29020},
        {"uabal2", 0x6e225020},    {"saddw", 0x0e221020},
        {"fcvtl.2d", 0x0e617820},  {"fcvtl.4s", 0x0e217820},
        {"saddlp", 0x4e202820},    {"uadalp", 0x6ea06820},
        {"shll", 0x2e213820},      {"addp.2d", 0x4ee2bc20},
        {"fmaxp.2d", 0x6e62f420},  {"rev64.4s", 0x4ea00820},
        {"rev32.8h", 0x6e600820},  {"ld1.b", 0x0d400c40},
        {"ld4.d", 0x4d60a440},     {"aese", 0x4e284820},
        {"aesimc", 0x4e287820},    {"sha1c", 0x5e020020},
        {"sha1h", 0x5e280820},     {"sha1su1", 0x5e281820},
        {"sha256h", 0x5e024020},   {"sha256su0", 0x5e282820},
        {"sha512h", 0xce628020},   {"sha512su0", 0xcec08020},
        {"rax1", 0xce628c20},      {"sm3partw1", 0xce62c020},
        {"sm4e", 0xcec08420},      {"eor3", 0xce020c20},
        {"sm3ss1", 0xce420c20},    {"xar", 0xce821420},
        {"sm3tt1a", 0xce429020},   {"smlal by element", 0x0f422020},
        {"sqdmull.s", 0x5f42b020},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        uint8_t vector[256];
        uc_engine *uc = open_sve(16);
        unsigned stays = 0;
        Taken taken;

        /* dup z0.b, #-1; the instruction; str z0, [x1] */
        taken = RUN(uc, 0x2538dfe0, cases[i].code, 0xe5804020);
        OK(uc_mem_read(uc, Data, vector, sizeof(vector)));
        for (size_t n = 16; n < sizeof(vector); n++) {
            stays += vector[n] != 0;
        }
        TEST_CHECK_(!taken.calls && !stays, "%s", cases[i].name);
        TEST_MSG("%u exceptions, %u bytes stay", taken.calls, stays);
        OK(uc_close(uc));
    }
}

/* The n-th group of 1 << size bits of a predicate */
static unsigned group(const uint8_t *predicate, int size, int n)
{
    int bit = n << size;

    return predicate[bit / 8] >> bit % 8 & ((1 << (1 << size)) - 1);
}

static void set_group(uint8_t *predicate, int size, int n, unsigned value)
{
    int bit = n << size;

    predicate[bit / 8] |= (uint8_t)(value << bit % 8);
}

/* Permutations of predicates, for every length of the vectors: the result has
 * no bits beyond the length either, which longer vectors would show. */
static void test_arm64_predicate_permutations(void)
{
    enum { Zip1, Zip2, Uzp1, Uzp2, Trn1, Trn2, Rev, PunpkLo, PunpkHi, Count };
    static const uint32_t codes[Count] = {
        0x05224020, 0x05224420, 0x05224820, 0x05224c20, 0x05225020,
        0x05225420, 0x05344020, 0x05304020, 0x05314020,
    };
    uint64_t random = 88172645463325252;

    for (int quads = 1; quads <= 16; quads++) {
        uc_engine *uc = open_sve(quads);
        const int bytes = quads * 2;

        for (int i = 0; i < Count * 4; i++) {
            const int op = i / 4, size = i % 4, high = op & 1;
            const int count = bytes * 8 >> size;
            uint8_t source[2][32] = {{0}}, want[32] = {0}, have[32];
            Taken taken;

            if (op >= PunpkLo && size) {
                continue;
            }
            for (int n = 0; n < bytes * 2; n++) {
                random ^= random << 13;
                random ^= random >> 7;
                random ^= random << 17;
                source[n / bytes][n % bytes] = (uint8_t)(random >> 32);
            }
            for (int n = 0; n < count; n++) {
                const int half = count / 2;

                switch (op) {
                case Zip1:
                case Zip2:
                    set_group(want, size, n,
                              group(source[n & 1], size, n / 2 + high * half));
                    break;
                case Uzp1:
                case Uzp2:
                    set_group(
                        want, size, n,
                        group(source[n >= half], size, n % half * 2 + high));
                    break;
                case Trn1:
                case Trn2:
                    set_group(want, size, n,
                              group(source[n & 1], size, (n & ~1) + high));
                    break;
                case Rev:
                    set_group(want, size, n,
                              group(source[0], size, count - 1 - n));
                    break;
                default:
                    if (n < half) {
                        set_group(
                            want, 1, n,
                            group(source[0], 0, n + (op == PunpkHi) * half));
                    }
                    break;
                }
            }
            OK(uc_mem_write(uc, Data + 0x1000, source[0], bytes));
            OK(uc_mem_write(uc, Data + 0x1000 + bytes, source[1], bytes));
            write_sys(uc, ZCR_EL1, quads - 1);
            /* ldr p1, [x2]; ldr p2, [x2, #1, mul vl]; the instruction */
            taken = RUN(uc, 0x85800041, 0x85800442,
                        codes[op] | (uint32_t)size << 22);
            TEST_CHECK(!taken.calls);
            write_sys(uc, ZCR_EL3, 15);
            write_sys(uc, ZCR_EL2, 15);
            write_sys(uc, ZCR_EL1, 15);
            taken = RUN(uc, 0xe5800020); /* str p0, [x1] */
            OK(uc_mem_read(uc, Data, have, sizeof(have)));
            TEST_CHECK_(!taken.calls && !memcmp(have, want, sizeof(want)),
                        "operation %d, size %d, %d bits", op, size,
                        quads * 128);
            for (int n = 0; n < 32; n += 8) {
                uint64_t a, b;

                memcpy(&a, want + n, 8);
                memcpy(&b, have + n, 8);
                TEST_MSG("%d: %016" PRIx64 ", have %016" PRIx64, n, a, b);
            }
            write_sys(uc, ZCR_EL3, quads - 1);
            write_sys(uc, ZCR_EL2, quads - 1);
        }
        OK(uc_close(uc));
    }
}

/* A step that is pending comes before a breakpoint, and MSR DAIFClr switches
 * steps on at once. */
static void test_arm64_pending_step(void)
{
    enum {
        MDSCR_EL1 = SYSREG(2, 0, 0, 2, 2),
        DBGBVR0_EL1 = SYSREG(2, 0, 0, 0, 4),
        DBGBCR0_EL1 = SYSREG(2, 0, 0, 0, 5),
        SS = 1, /* of MDSCR */
        KDE = 1 << 13,
        MDE = 1 << 15,
        StepOnce = 1 << 21, /* PSTATE.SS */
        D = 1 << 9,
        Breakpoint = 0x1e3, /* for EL1, all four bytes */
    };
    static const struct {
        uint32_t mdscr, pstate, breakpoint;
        uint32_t number, offset; /* the exception and its PC; number 0: none */
    } cases[] = {
        /* msr daifclr, #8; nop; nop */
        {SS | KDE, EL1h, 0, Undefined, 4},
        {KDE, EL1h, 0, 0, 0},
        {SS, EL1h, 0, 0, 0},
        {SS | KDE, EL1h & ~D, 0, Undefined, 0},
        {SS | KDE, (EL1h & ~D) | StepOnce, 0, Undefined, 4},
        /* with a breakpoint at the first instruction */
        {KDE | MDE, EL1h & ~D, Breakpoint, PrefetchAbort, 0},
        {SS | KDE | MDE, EL1h & ~D, Breakpoint, Undefined, 0},
        {SS | KDE | MDE, (EL1h & ~D) | StepOnce, Breakpoint, PrefetchAbort, 0},
    };

    for (size_t i = 0; i < COUNT(cases); i++) {
        uc_engine *uc = open_model(UC_CPU_ARM64_A57);
        Taken taken;

        write_sys(uc, MDSCR_EL1, cases[i].mdscr);
        write_sys(uc, DBGBVR0_EL1, Code);
        write_sys(uc, DBGBCR0_EL1, cases[i].breakpoint);
        write_pstate(uc, cases[i].pstate);
        taken = RUN(uc, 0xd50348ff, 0xd503201f, 0xd503201f);
        TEST_CHECK_(cases[i].number ? taken.number == cases[i].number &&
                                          taken.pc == Code + cases[i].offset
                                    : !taken.calls,
                    "case %d", (int)i);
        TEST_MSG("%u exceptions, the first %u at %" PRIx64, taken.calls,
                 taken.number, taken.pc);
        OK(uc_close(uc));
    }
}

/* After a block of 2 MB has got other memory, TLBI by any address in it is
 * enough for code at all of its addresses. */
static void test_arm64_invalidate_block_of_code(void)
{
    enum { Block = 0x400000, Other = 0x600000, Routine = 0x5000 };

    for (int page = 0; page < 2; page++) {
        uc_engine *uc = open_walk(UC_CPU_ARM64_A57, &granules[0]);
        const uint64_t entry = table_at(2) + 16;
        /* mov w1, #n; ret */
        static const uint32_t first[] = {0x52800021, 0xd65f03c0};
        static const uint32_t second[] = {0x52800041, 0xd65f03c0};
        uint64_t w1;
        Taken taken;

        OK(uc_mem_map(uc, Block, 0x400000, UC_PROT_ALL));
        arm_write_words(uc, Block + Routine, first, COUNT(first));
        arm_write_words(uc, Other + Routine, second, COUNT(second));
        write_quad(uc, table_at(2), Descriptor);
        write_quad(uc, entry, Block | Descriptor);
        write_pstate(uc, EL1h);
        write_reg(uc, UC_ARM64_REG_X0, Block + Routine);
        write_reg(uc, UC_ARM64_REG_X2, (Block + page * Routine) >> 12);
        write_reg(uc, UC_ARM64_REG_X3, Other | Descriptor);
        write_reg(uc, UC_ARM64_REG_X4, entry);
        /* blr x0; str x3, [x4]; dsb ish; tlbi vae1, x2; dsb ish; isb;
         * blr x0 */
        taken = RUN(uc, 0xd63f0000, 0xf9000083, 0xd5033b9f, 0xd5088722,
                    0xd5033b9f, 0xd5033fdf, 0xd63f0000);
        w1 = read_reg(uc, UC_ARM64_REG_X1);
        TEST_CHECK_(!taken.calls && w1 == 2, "page %d", page);
        TEST_MSG("%u exceptions, routine %d", taken.calls, (int)w1);
        OK(uc_close(uc));
    }
}

/* In a guarded page a routine that is no target of BLR can be called by BL,
 * which the state of its block tells apart. */
static void test_arm64_blocks_of_two_states(void)
{
    enum { Block = 0x400000, Routine = Block + 0x5000 };
    /* mov w1, #1; ret */
    static const uint32_t routine[] = {0x52800021, 0xd65f03c0};

    for (int guarded = 0; guarded < 2; guarded++) {
        uc_engine *uc = open_walk(UC_CPU_ARM64_MAX, &granules[0]);
        Taken taken;
        uint64_t w1;

        OK(uc_mem_map(uc, Block, 0x200000, UC_PROT_ALL));
        arm_write_words(uc, Routine, routine, COUNT(routine));
        write_quad(uc, table_at(2), Descriptor);
        write_quad(uc, table_at(2) + 16,
                   (uint64_t)guarded << 50 | Block | Descriptor);
        write_pstate(uc, EL1h);
        write_reg(uc, UC_ARM64_REG_X0, Routine);
        taken = RUN(uc, 0x940fd400 /* bl Routine */, 0xd63f0000 /* blr x0 */);
        w1 = read_reg(uc, UC_ARM64_REG_X1);
        TEST_CHECK(
            w1 == 1 && taken.calls == (unsigned)guarded &&
            (!guarded || (taken.number == Undefined && taken.pc == Routine)));
        TEST_MSG("%s page: %u exceptions, the first %u at %" PRIx64 ", w1 %d",
                 guarded ? "guarded" : "other", taken.calls, taken.number,
                 taken.pc, (int)w1);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_arm64_hyp_registers", test_arm64_hyp_registers},
    {"test_arm64_hyp_translation_controls",
     test_arm64_hyp_translation_controls},
    {"test_arm64_fixed_point_rounding", test_arm64_fixed_point_rounding},
    {"test_arm64_number_of_counters", test_arm64_number_of_counters},
    {"test_arm64_domain_fault_from_el2", test_arm64_domain_fault_from_el2},
    {"test_arm64_pointer_keys", test_arm64_pointer_keys},
    {"test_arm64_vector_length", test_arm64_vector_length},
    {"test_arm64_hvc", test_arm64_hvc},
    {"test_arm64_hstr", test_arm64_hstr},
    {"test_arm64_sign_bad_pointer", test_arm64_sign_bad_pointer},
    {"test_arm64_half_to_fixed_point", test_arm64_half_to_fixed_point},
    {"test_arm64_javascript_conversion", test_arm64_javascript_conversion},
    {"test_arm64_aarch32_tables", test_arm64_aarch32_tables},
    {"test_arm64_half_pairs", test_arm64_half_pairs},
    {"test_arm64_pc_alignment", test_arm64_pc_alignment},
    {"test_arm64_alignment_check", test_arm64_alignment_check},
    {"test_arm64_big_endian_vectors", test_arm64_big_endian_vectors},
    {"test_arm64_block_descriptors", test_arm64_block_descriptors},
    {"test_arm64_physical_address_size", test_arm64_physical_address_size},
    {"test_arm64_absent_table", test_arm64_absent_table},
    {"test_arm64_invalidate_block_over_pages", test_arm64_invalidate_block_over_pages},
    {"test_arm64_par_attributes", test_arm64_par_attributes},
    {"test_arm64_translate_for_host", test_arm64_translate_for_host},
    {"test_arm64_illegal_state", test_arm64_illegal_state},
    {"test_arm64_debug_registers", test_arm64_debug_registers},
    {"test_arm64_double_lock", test_arm64_double_lock},
    {"test_arm64_identification", test_arm64_identification},
    {"test_arm64_aarch32_half_precision", test_arm64_aarch32_half_precision},
    {"test_arm64_cycle_counter", test_arm64_cycle_counter},
    {"test_arm64_cycle_divider", test_arm64_cycle_divider},
    {"test_arm64_counter_overflow", test_arm64_counter_overflow},
    {"test_arm64_counters_of_el2", test_arm64_counters_of_el2},
    {"test_arm64_counters_of_el0", test_arm64_counters_of_el0},
    {"test_arm64_cycle_counter_of_a32", test_arm64_cycle_counter_of_a32},
    {"test_arm64_sve_of_host", test_arm64_sve_of_host},
    {"test_arm64_lorid_trap", test_arm64_lorid_trap},
    {"test_arm64_wfi_of_host", test_arm64_wfi_of_host},
    {"test_arm64_counter_of_el0", test_arm64_counter_of_el0},
    {"test_arm64_timers", test_arm64_timers},
    {"test_arm64_timer_wait", test_arm64_timer_wait},
    {"test_arm64_timer_offset", test_arm64_timer_offset},
    {"test_arm64_sve_context_reuse", test_arm64_sve_context_reuse},
    {"test_arm64_upper_parts", test_arm64_upper_parts},
    {"test_arm64_predicate_permutations", test_arm64_predicate_permutations},
    {"test_arm64_pending_step", test_arm64_pending_step},
    {"test_arm64_invalidate_block_of_code", test_arm64_invalidate_block_of_code},
    {"test_arm64_blocks_of_two_states", test_arm64_blocks_of_two_states},
    {NULL, NULL}};
