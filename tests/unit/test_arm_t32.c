/* Original Thumb instruction tests, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
static int last_intno;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    last_intno = (int)intno;
    OK(uc_emu_stop(uc));
}

/* Runs one instruction, in Thumb state when thumb is set, with every
 * register pointing at writable memory; returns whether it was undefined,
 * which ends the run with UC_ERR_INSN_INVALID or raises EXCP_UDEF (1). */
static bool undefined(const uint8_t *code, size_t len, bool thumb)
{
    uc_err err;
    uc_engine *uc;
    uc_hook hook;
    uint32_t r = 0x20100;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A15));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, code, len));
    for (int i = 0; i < 13; i++) {
        OK(uc_reg_write(uc, UC_ARM_REG_R0 + i, &r));
    }
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    last_intno = -1;
    err = uc_emu_start(uc, code_start | (thumb ? 1 : 0), code_start + len, 0,
                       1);
    TEST_CHECK(err == UC_ERR_OK || err == UC_ERR_INSN_INVALID);
    OK(uc_close(uc));
    return err == UC_ERR_INSN_INVALID || last_intno == 1;
}

/* A Thumb store with the PC as its base register is UNDEFINED; they ran as
 * stores to the PC's address. An Arm store through the PC is defined. */
static void test_arm_t32_store_pc_base(void)
{
    static const uint8_t stores[][4] = {
        {0xcf, 0xf8, 0x04, 0x00}, /* str.w r0, [pc, #4] */
        {0x8f, 0xf8, 0x04, 0x00}, /* strb.w r0, [pc, #4] */
        {0xaf, 0xf8, 0x04, 0x00}, /* strh.w r0, [pc, #4] */
        {0x4f, 0xf8, 0x04, 0x0c}, /* str r0, [pc, #-4] */
        {0x4f, 0xf8, 0x01, 0x00}, /* str.w r0, [pc, r1] */
    };
    static const uint8_t arm_store[4] = {0x04, 0x00, 0x8f, 0xe5}; /* str r0, [pc, #4] */
    static const uint8_t t32_load[4] = {0xdf, 0xf8, 0x04, 0x00};  /* ldr.w r0, [pc, #4] */

    for (size_t i = 0; i < sizeof(stores) / sizeof(stores[0]); i++) {
        TEST_CHECK(undefined(stores[i], 4, true));
        TEST_MSG("store %u ran", (unsigned)i);
    }
    TEST_CHECK(!undefined(arm_store, 4, false));
    TEST_CHECK(!undefined(t32_load, 4, true));
}

/* Runs one Thumb instruction in M-class mode on the given model, or the
 * default when model is -1; returns whether it was undefined. */
static bool m_undefined(int model, const uint8_t *code)
{
    uc_engine *uc;
    uint32_t r = 0x20100;
    uc_err err;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS, &uc));
    if (model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, model));
    }
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, code, 4));
    for (int i = 0; i < 13; i++) {
        OK(uc_reg_write(uc, UC_ARM_REG_R0 + i, &r));
    }
    err = uc_emu_start(uc, code_start | 1, code_start + 4, 0, 1);
    TEST_CHECK(err == UC_ERR_OK || err == UC_ERR_INSN_INVALID);
    OK(uc_close(uc));
    return err == UC_ERR_INSN_INVALID;
}

/* In M-class mode the engine built a Cortex-M33 whatever model was set:
 * a Cortex-M0 ran Thumb-2 and a Cortex-M3 the DSP instructions. */
static void test_arm_cortex_m_models(void)
{
    static const uint8_t add_w[4] = {0x00, 0xeb, 0x01, 0x00};  /* add.w r0, r0, r1 */
    static const uint8_t sadd16[4] = {0x90, 0xfa, 0x01, 0xf0}; /* sadd16 r0, r0, r1 */
    static const uint8_t dmb[4] = {0xbf, 0xf3, 0x5f, 0x8f};    /* dmb sy */

    /* ARMv6-M: no Thumb-2 beyond BL, MSR, MRS and the barriers */
    TEST_CHECK(m_undefined(UC_CPU_ARM_CORTEX_M0, add_w));
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_M0, dmb));
    /* ARMv7-M without the DSP extension, which the Cortex-M4 has */
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_M3, add_w));
    TEST_CHECK(m_undefined(UC_CPU_ARM_CORTEX_M3, sadd16));
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_M4, sadd16));
    /* the default, and a model of another profile as before, give the
       Cortex-M33 */
    TEST_CHECK(!m_undefined(-1, sadd16));
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_A15, sadd16));
}

TEST_LIST = {{"test_arm_t32_store_pc_base", test_arm_t32_store_pc_base},
             {"test_arm_cortex_m_models", test_arm_cortex_m_models},
             {NULL, NULL}};
