/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original MIPS R6 GINVT regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

/* No model implements the global invalidates (Config5.GI is 0), so GINVI
 * and GINVT raise a reserved instruction. The translator still emitted
 * GINVT after the exception, passing the TCG global of rs to its helper,
 * and $zero has none: translating GINVT with rs = 0 crashed the process. */

static const uint64_t code_start = 0x10000;
static int hook_count;
static uint32_t hook_intno;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    hook_intno = intno;
    OK(uc_emu_stop(uc));
}

static void run_ginvt(uint32_t insn, int user, uint64_t *pc_out)
{
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS64_I6400));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le32(uc, code_start, insn);
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    if (user) {
        /* FR, UX and user mode */
        uint64_t status = 0x04000030;
        OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
    }
    hook_count = 0;
    hook_intno = 0;
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 1));
    OK(uc_reg_read(uc, UC_MIPS_REG_PC, pc_out));
    OK(uc_close(uc));
}

#define EXCP_RI 20

static void test_mips64r6_ginv_reserved(void)
{
    /* ginvt $zero, 0; ginvt $a0, 0; ginvi $zero */
    static const uint32_t words[] = {0x7c0000bd, 0x7c8000bd, 0x7c00003d};

    for (int user = 0; user < 2; user++) {
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
            uint64_t pc = 0;
            run_ginvt(words[i], user, &pc);
            TEST_CHECK(hook_count == 1 && hook_intno == EXCP_RI &&
                       pc == code_start);
            TEST_MSG("%08x user %d: hooks %d intno %u pc 0x%llx", words[i],
                     user, hook_count, hook_intno, (unsigned long long)pc);
        }
    }
}

TEST_LIST = {{"test_mips64r6_ginv_reserved", test_mips64r6_ginv_reserved},
             {NULL, NULL}};
