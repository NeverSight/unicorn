/* Original ARM alignment regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "unicorn_test.h"

/* LDM, STM, PUSH, POP, LDRD, STRD, the acquire and release loads and
 * stores, VLDR, VSTR, VLDM and VSTM require word alignment whatever
 * SCTLR.A or CCR.UNALIGN_TRP say. Unaligned, they used to complete:
 * now each raises an alignment fault before it changes memory or
 * registers. Single LDR and STR stay allowed. */

static const uint64_t rom = 0x08000000;
static const uint64_t ram = 0x20000000;

typedef struct {
    int cpu;
    bool thumb;
    const char *code;
    size_t len;
    int base_reg;
    uint64_t base;
} Case;

static const uint32_t r4_to_r7[4] = {0x11111111, 0x22222222, 0x33333333,
                                     0x44444444};

/* Runs one instruction; returns its result. The RAM must be unchanged
 * when it faults. */
static uc_err run_case(const Case *c, uint32_t *r4)
{
    static const uint8_t pattern[16] = {0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5,
                                        0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xab,
                                        0xac, 0xad, 0xae, 0xaf};
    uint8_t after[16];
    uc_engine *uc;
    uint32_t base = (uint32_t)c->base;
    uc_err err;

    OK(uc_open(UC_ARCH_ARM, c->thumb ? UC_MODE_THUMB : UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, c->cpu));
    if (!c->thumb) {
        /* Enable VFP: CPACR full access to cp10 and cp11, and FPEXC.EN. */
        uint32_t cpacr = 0, fpexc = 0x40000000;
        OK(uc_reg_read(uc, UC_ARM_REG_C1_C0_2, &cpacr));
        cpacr |= 0xf << 20;
        OK(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &cpacr));
        OK(uc_reg_write(uc, UC_ARM_REG_FPEXC, &fpexc));
    }
    OK(uc_mem_map(uc, rom, 0x1000, UC_PROT_READ | UC_PROT_EXEC));
    OK(uc_mem_map(uc, ram, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, rom, c->code, c->len));
    OK(uc_mem_write(uc, ram, pattern, sizeof(pattern)));
    for (int i = 0; i < 4; i++) {
        OK(uc_reg_write(uc, UC_ARM_REG_R4 + i, &r4_to_r7[i]));
    }
    OK(uc_reg_write(uc, c->base_reg, &base));
    err = uc_emu_start(uc, rom | (c->thumb ? 1 : 0), rom + c->len, 0, 0);
    OK(uc_reg_read(uc, UC_ARM_REG_R4, r4));
    OK(uc_mem_read(uc, ram, after, sizeof(after)));
    if (err != UC_ERR_OK) {
        uint32_t pc = 0;
        OK(uc_reg_read(uc, UC_ARM_REG_PC, &pc));
        TEST_CHECK(pc == rom);
        TEST_CHECK(memcmp(after, pattern, sizeof(after)) == 0);
        TEST_CHECK(*r4 == r4_to_r7[0]);
    }
    OK(uc_close(uc));
    return err;
}

#define CASE(cpu, thumb, code, reg, base)                                      \
    {cpu, thumb, code, sizeof(code) - 1, reg, base}

static void check_faults(const Case *c, const char *what)
{
    uint32_t r4;

    TEST_CHECK(run_case(c, &r4) == UC_ERR_EXCEPTION);
    TEST_MSG("%s", what);
}

static void test_arm_thumb_multiple_and_doubleword(void)
{
    const Case cases[] = {
        CASE(UC_CPU_ARM_CORTEX_M3, true, "\x80\xe8\xf0\x00", UC_ARM_REG_R0,
             ram + 1), /* stmia.w r0, {r4-r7} */
        CASE(UC_CPU_ARM_CORTEX_M3, true, "\x90\xe8\xf0\x00", UC_ARM_REG_R0,
             ram + 1), /* ldmia.w r0, {r4-r7} */
        /* push {r4, r5}, of a core whose SP can have the low bits */
        CASE(UC_CPU_ARM_CORTEX_A15, true, "\x30\xb4", UC_ARM_REG_SP,
             ram + 0x102),
        CASE(UC_CPU_ARM_CORTEX_M3, true, "\xd0\xe9\x00\x45", UC_ARM_REG_R0,
             ram + 2), /* ldrd r4, r5, [r0] */
    };
    const char *names[] = {"stmia.w", "ldmia.w", "push", "ldrd"};

    for (int i = 0; i < 4; i++) {
        check_faults(&cases[i], names[i]);
    }
}

static void test_arm_a32_multiple_and_doubleword(void)
{
    const Case cases[] = {
        CASE(UC_CPU_ARM_CORTEX_A15, false, "\xf0\x00\x80\xe8", UC_ARM_REG_R0,
             ram + 1), /* stm r0, {r4-r7} */
        CASE(UC_CPU_ARM_CORTEX_A15, false, "\xf0\x00\x90\xe8", UC_ARM_REG_R0,
             ram + 2), /* ldm r0, {r4-r7} */
        CASE(UC_CPU_ARM_CORTEX_A15, false, "\xd0\x40\xc0\xe1", UC_ARM_REG_R0,
             ram + 2), /* ldrd r4, r5, [r0] */
        CASE(UC_CPU_ARM_CORTEX_A15, false, "\xf0\x40\xc0\xe1", UC_ARM_REG_R0,
             ram + 1), /* strd r4, r5, [r0] */
        CASE(UC_CPU_ARM_MAX, false, "\x9f\x4c\x90\xe1", UC_ARM_REG_R0,
             ram + 2), /* lda r4, [r0] */
        CASE(UC_CPU_ARM_MAX, false, "\x94\xfc\x80\xe1", UC_ARM_REG_R0,
             ram + 1), /* stl r4, [r0] */
    };
    const char *names[] = {"stm", "ldm", "ldrd", "strd", "lda", "stl"};

    for (int i = 0; i < 6; i++) {
        check_faults(&cases[i], names[i]);
    }
}

static void test_arm_vfp_load_store(void)
{
    const Case cases[] = {
        CASE(UC_CPU_ARM_CORTEX_A15, false, "\x00\x0a\x90\xed", UC_ARM_REG_R0,
             ram + 1), /* vldr s0, [r0] */
        CASE(UC_CPU_ARM_CORTEX_A15, false, "\x00\x0b\x80\xed", UC_ARM_REG_R0,
             ram + 2), /* vstr d0, [r0] */
        CASE(UC_CPU_ARM_CORTEX_A15, false, "\x02\x0a\x90\xec", UC_ARM_REG_R0,
             ram + 3), /* vldmia r0, {s0-s1} */
        CASE(UC_CPU_ARM_CORTEX_A15, false, "\x04\x0b\x80\xec", UC_ARM_REG_R0,
             ram + 1), /* vstmia r0, {d0-d1} */
    };
    const char *names[] = {"vldr s", "vstr d", "vldm s", "vstm d"};

    for (int i = 0; i < 4; i++) {
        check_faults(&cases[i], names[i]);
    }
}

/* Single loads stay allowed unaligned, and doubleword accesses need only
 * word alignment. */
static void test_arm_alignment_allowed(void)
{
    const Case ldr = CASE(UC_CPU_ARM_CORTEX_M3, true, "\x04\x68",
                          UC_ARM_REG_R0, ram + 1); /* ldr r4, [r0] */
    const Case ldrd = CASE(UC_CPU_ARM_CORTEX_A15, false, "\xd0\x40\xc0\xe1",
                           UC_ARM_REG_R0, ram + 4); /* ldrd r4, r5, [r0] */
    const Case vldr = CASE(UC_CPU_ARM_CORTEX_A15, false, "\x00\x0b\x90\xed",
                           UC_ARM_REG_R0, ram + 4); /* vldr d0, [r0] */
    const Case lda = CASE(UC_CPU_ARM_MAX, false, "\x9f\x4c\x90\xe1",
                          UC_ARM_REG_R0, ram + 4); /* lda r4, [r0] */
    uint32_t r4;

    OK(run_case(&ldr, &r4));
    TEST_CHECK(r4 == 0xa4a3a2a1);
    OK(run_case(&ldrd, &r4));
    TEST_CHECK(r4 == 0xa7a6a5a4);
    OK(run_case(&vldr, &r4));
    OK(run_case(&lda, &r4));
    TEST_CHECK(r4 == 0xa7a6a5a4);
}

static void ignore_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                         int size, int64_t value, void *user_data)
{
}

/* Doubleword VFP stores need only word alignment too. Stores that took
 * the slow path, as the first store to a page or any store under a write
 * hook does, used to repeat the word check for each byte they were split
 * into, and faulted. */
static void test_arm_doubleword_store_word_aligned(void)
{
    static const struct {
        const char *name;
        const char *code;
        int base_reg;
        uint32_t offset;
    } stores[] = {
        {"vstr d0, [r0]", "\x00\x0b\x80\xed", UC_ARM_REG_R0, 4},
        {"vstmia r0, {d0-d1}", "\x04\x0b\x80\xec", UC_ARM_REG_R0, 4},
        {"vpush {d0, d1}", "\x04\x0b\x2d\xed", UC_ARM_REG_SP, 0x114},
    };
    static const uint64_t d[2] = {0x0706050403020100ULL,
                                  0x0f0e0d0c0b0a0908ULL};

    for (size_t i = 0; i < sizeof(stores) / sizeof(stores[0]); i++) {
        for (int hooked = 0; hooked < 2; hooked++) {
            uint32_t cpacr = 0xf << 20, fpexc = 0x40000000;
            uint32_t base = (uint32_t)ram + stores[i].offset;
            uint32_t at = stores[i].base_reg == UC_ARM_REG_SP ? base - 16 : base;
            uint64_t got[2] = {0, 0};
            uc_engine *uc;
            uc_hook hook;

            OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
            OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A15));
            OK(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &cpacr));
            OK(uc_reg_write(uc, UC_ARM_REG_FPEXC, &fpexc));
            OK(uc_mem_map(uc, rom, 0x1000, UC_PROT_READ | UC_PROT_EXEC));
            OK(uc_mem_map(uc, ram, 0x1000, UC_PROT_ALL));
            OK(uc_mem_write(uc, rom, stores[i].code, 4));
            OK(uc_reg_write(uc, UC_ARM_REG_D0, &d[0]));
            OK(uc_reg_write(uc, UC_ARM_REG_D1, &d[1]));
            OK(uc_reg_write(uc, stores[i].base_reg, &base));
            if (hooked) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, ignore_write,
                               NULL, 1, 0));
            }
            TEST_CHECK(uc_emu_start(uc, rom, rom + 4, 0, 0) == UC_ERR_OK);
            TEST_MSG("%s, hooked %d", stores[i].name, hooked);
            /* vstr stores d0; the others store d0 and d1 */
            OK(uc_mem_read(uc, at, got, i == 0 ? 8 : 16));
            TEST_CHECK(LEINT64(got[0]) == d[0]);
            TEST_CHECK(i == 0 || LEINT64(got[1]) == d[1]);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_arm_thumb_multiple_and_doubleword",
              test_arm_thumb_multiple_and_doubleword},
             {"test_arm_a32_multiple_and_doubleword",
              test_arm_a32_multiple_and_doubleword},
             {"test_arm_vfp_load_store", test_arm_vfp_load_store},
             {"test_arm_alignment_allowed", test_arm_alignment_allowed},
             {"test_arm_doubleword_store_word_aligned",
              test_arm_doubleword_store_word_aligned},
             {NULL, NULL}};
