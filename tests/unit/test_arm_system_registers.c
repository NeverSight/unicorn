/* Original tests of ARM system registers that the API writes, NeverD
 * contributors, 2026-12-26. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Size = 0x1000 };

static uc_engine *open_with(uc_arch arch, uc_mode mode, int cpu,
                            const char *code, size_t size)
{
    uc_engine *uc;

    OK(uc_open(arch, mode, &uc));
    OK(uc_ctl_set_cpu_model(uc, cpu));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, size));
    return uc;
}

/* CPACR_EL1 decides whether SVE instructions trap. */
static void test_cpacr_enables_sve(void)
{
    static const char code[] = "\x20\xc0\x38\x25"; /* mov z0.b, #1 */
    const uint32_t values[] = {0x330000, 0, 0x330000, 0x300000};
    uc_arm64_cp_reg cptr_el3 = {
        .crn = 1, .crm = 1, .op0 = 3, .op1 = 6, .op2 = 2, .val = 0x100};
    uc_engine *uc;

    if (!uc_arch_supported(UC_ARCH_ARM64)) {
        return;
    }
    uc = open_with(UC_ARCH_ARM64, UC_MODE_ARM, UC_CPU_ARM64_MAX, code,
                   sizeof(code) - 1);
    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &cptr_el3)); /* no trap to EL3 */
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        const bool enabled = values[i] & 0x10000;
        uint64_t q[2] = {0, 0};
        uc_err err;

        OK(uc_reg_write(uc, UC_ARM64_REG_Q0, q));
        OK(uc_reg_write(uc, UC_ARM64_REG_CPACR_EL1, &values[i]));
        err = uc_emu_start(uc, Code, Code + sizeof(code) - 1, 0, 0);
        OK(uc_reg_read(uc, UC_ARM64_REG_Q0, q));
        TEST_CHECK(err == (enabled ? UC_ERR_OK : UC_ERR_EXCEPTION) &&
                   q[0] == (enabled ? 0x0101010101010101 : 0));
        TEST_MSG("CPACR_EL1 %x: %s, %llx", values[i], uc_strerror(err),
                 (unsigned long long)q[0]);
    }
    OK(uc_close(uc));
}

static uint32_t read_reg(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

/* CONTROL decides whether thread mode is privileged: CPSID does nothing in
 * unprivileged code. The API accesses the registers in both cases. */
static void test_control_drops_privileges(void)
{
    static const char code[] = "\x72\xb6"; /* cpsid i */
    static const int models[] = {UC_CPU_ARM_CORTEX_M3, UC_CPU_ARM_CORTEX_M4,
                                 UC_CPU_ARM_CORTEX_M7, UC_CPU_ARM_CORTEX_M33};

    if (!uc_arch_supported(UC_ARCH_ARM)) {
        return;
    }
    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        const uint32_t msp = 0x11000, psp = 0x12000, basepri = 0x40;
        uc_engine *uc = open_with(UC_ARCH_ARM, UC_MODE_THUMB, models[i], code,
                                  sizeof(code) - 1);

        for (uint32_t run = 0; run < 5; run++) {
            const uint32_t control = run & 1, zero = 0;
            const uint32_t next_msp = msp + run * 8, next_psp = psp + run * 8;

            OK(uc_reg_write(uc, UC_ARM_REG_CONTROL, &control));
            OK(uc_reg_write(uc, UC_ARM_REG_PRIMASK, &zero));
            OK(uc_reg_write(uc, UC_ARM_REG_BASEPRI, &basepri));
            OK(uc_reg_write(uc, UC_ARM_REG_MSP, &next_msp));
            OK(uc_reg_write(uc, UC_ARM_REG_PSP, &next_psp));
            OK(uc_emu_start(uc, Code | 1, Code + sizeof(code) - 1, 0, 0));
            TEST_CHECK(read_reg(uc, UC_ARM_REG_PRIMASK) == !control);
            TEST_CHECK((read_reg(uc, UC_ARM_REG_CONTROL) & 1) == control);
            TEST_CHECK(read_reg(uc, UC_ARM_REG_BASEPRI) == basepri);
            TEST_CHECK(read_reg(uc, UC_ARM_REG_MSP) == next_msp);
            TEST_CHECK(read_reg(uc, UC_ARM_REG_PSP) == next_psp);
            TEST_MSG("model %d, CONTROL %u: CONTROL %x, PRIMASK %x, BASEPRI "
                     "%x, MSP %x, PSP %x",
                     models[i], control, read_reg(uc, UC_ARM_REG_CONTROL),
                     read_reg(uc, UC_ARM_REG_PRIMASK),
                     read_reg(uc, UC_ARM_REG_BASEPRI),
                     read_reg(uc, UC_ARM_REG_MSP),
                     read_reg(uc, UC_ARM_REG_PSP));
        }
        OK(uc_close(uc));
    }
}

/* ZCR_ELx decide how long the vectors are. No model said which lengths it has,
 * and with assertions on, the host ended where SVE was enabled or a length was
 * reduced. */
static void test_sve_vector_length(void)
{
    /* msr zcr_el1, x0; isb; rdvl x1, #1; msr zcr_el1, xzr; isb; rdvl x2, #1 */
    static const char code[] = "\x00\x12\x18\xd5\xdf\x3f\x03\xd5"
                               "\x21\x50\xbf\x04\x1f\x12\x18\xd5"
                               "\xdf\x3f\x03\xd5\x22\x50\xbf\x04";
    uc_arm64_cp_reg upper[] = {
        {.crn = 1, .crm = 1, .op0 = 3, .op1 = 6, .op2 = 2, .val = 0x100},
        {.crn = 1, .crm = 2, .op0 = 3, .op1 = 6, .op2 = 0, .val = 15},
        {.crn = 1, .crm = 2, .op0 = 3, .op1 = 4, .op2 = 0, .val = 15},
    }; /* CPTR_EL3, ZCR_EL3, ZCR_EL2: no trap and no limit */
    const uint32_t cpacr = 0x330000;

    if (!uc_arch_supported(UC_ARCH_ARM64)) {
        return;
    }
    for (uint64_t length = 0; length < 16; length++) {
        uint64_t x1 = 0, x2 = 0;
        uc_engine *uc = open_with(UC_ARCH_ARM64, UC_MODE_ARM, UC_CPU_ARM64_MAX,
                                  code, sizeof(code) - 1);

        for (size_t i = 0; i < sizeof(upper) / sizeof(upper[0]); i++) {
            OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &upper[i]));
        }
        OK(uc_reg_write(uc, UC_ARM64_REG_CPACR_EL1, &cpacr));
        OK(uc_reg_write(uc, UC_ARM64_REG_X0, &length));
        OK(uc_emu_start(uc, Code, Code + sizeof(code) - 1, 0, 0));
        OK(uc_reg_read(uc, UC_ARM64_REG_X1, &x1));
        OK(uc_reg_read(uc, UC_ARM64_REG_X2, &x2));
        TEST_CHECK(x1 == 16 * (length + 1) && x2 == 16);
        TEST_MSG("ZCR_EL1 %u: vectors of %u and then %u bytes",
                 (unsigned)length, (unsigned)x1, (unsigned)x2);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_cpacr_enables_sve", test_cpacr_enables_sve},
    {"test_sve_vector_length", test_sve_vector_length},
    {"test_control_drops_privileges", test_control_drops_privileges},
    {NULL, NULL},
};
