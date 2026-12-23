/* Original m68k user-mode instruction tests, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
static const uint64_t stack_top = 0x21000;
static int last_intno;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    last_intno = (int)intno;
    OK(uc_emu_stop(uc));
}

/* Runs the code in user mode with the given CCR; returns the interrupt
 * number raised, or -1. */
static int run_user(int model, const uint16_t *words, size_t n, uint32_t ccr,
                    uc_engine **out)
{
    uc_engine *uc;
    uc_hook hook;
    uint8_t code[32];
    uint32_t sr = ccr, sp = (uint32_t)stack_top;

    for (size_t i = 0; i < n; i++) {
        code[2 * i] = words[i] >> 8;
        code[2 * i + 1] = words[i] & 0xff;
    }
    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, code, 2 * n));
    /* user mode first: SR selects the stack pointer a7 names */
    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
    OK(uc_reg_write(uc, UC_M68K_REG_A7, &sp));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    last_intno = -1;
    OK(uc_emu_start(uc, code_start, code_start + 2 * n, 0, 0));
    if (out) {
        *out = uc;
    } else {
        OK(uc_close(uc));
    }
    return last_intno;
}

/* MOVE from SR is privileged from the 68010 on; it ran in user mode on
 * every 680x0 model. */
static void test_m68k_move_from_sr_privilege(void)
{
    static const uint16_t move_sr_d0[] = {0x40c0}; /* move %sr, %d0 */
    uc_engine *uc;
    uint32_t d0 = 0;

    TEST_CHECK(run_user(UC_CPU_M68K_M68040, move_sr_d0, 1, 0x1f, NULL) == 8);
    TEST_CHECK(run_user(UC_CPU_M68K_M68020, move_sr_d0, 1, 0x1f, NULL) == 8);
    TEST_CHECK(run_user(UC_CPU_M68K_CFV4E, move_sr_d0, 1, 0x1f, NULL) == 8);
    TEST_CHECK(run_user(UC_CPU_M68K_M68000, move_sr_d0, 1, 0x1f, &uc) == -1);
    OK(uc_reg_read(uc, UC_M68K_REG_D0, &d0));
    TEST_CHECK((d0 & 0xffff) == 0x1f);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_m68k_move_from_sr_privilege", test_m68k_move_from_sr_privilege},
             {NULL, NULL}};
