/* Original AArch64 state write regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-26: breakpoints of the API. */
/* Modified by NeverD contributors, 2026-12-31: restored breakpoints. */
/* Modified by NeverD contributors, 2026-12-27: ordered register reads. */
/* Modified by NeverD contributors, 2026-12-30: bytes and register widths. */
#include "test_arm_values.h"

/* A PSTATE write changes the exception level, which translated code takes
 * from cached state. The cache was not rebuilt, so code kept running at
 * the old level until some other write rebuilt it. */

static const uint64_t code_start = 0x10000;

/* mrs x0, CurrentEL */
static const uint32_t mrs_x0_currentel = LEINT32(0xd5384240u);

#define PSTATE_DAIF 0x3c0u
#define PSTATE_EL0T 0x0u
#define PSTATE_EL1H 0x5u
#define PSTATE_EL2H 0x9u

static uc_engine *open_arm64(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, &mrs_x0_currentel,
                    sizeof(mrs_x0_currentel)));
    return uc;
}

static uc_err read_current_el(uc_engine *uc, uint32_t pstate, uint64_t *x0)
{
    uc_err err;

    *x0 = 0;
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, x0));
    OK(uc_reg_write(uc, UC_ARM64_REG_PSTATE, &pstate));
    err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, x0));
    return err;
}

static void test_arm64_pstate_write_sets_el(void)
{
    uc_engine *uc = open_arm64();
    uint64_t x0;

    OK(read_current_el(uc, PSTATE_DAIF | PSTATE_EL2H, &x0));
    TEST_CHECK(x0 == 2 << 2);
    TEST_MSG("CurrentEL at EL2: 0x%llx", (unsigned long long)x0);
    OK(read_current_el(uc, PSTATE_DAIF | PSTATE_EL1H, &x0));
    TEST_CHECK(x0 == 1 << 2);
    TEST_MSG("CurrentEL at EL1: 0x%llx", (unsigned long long)x0);
    OK(uc_close(uc));
}

/* MRS CurrentEL is undefined at EL0. */
static void test_arm64_pstate_write_to_el0(void)
{
    uc_engine *uc = open_arm64();
    uint64_t x0;

    uc_assert_err(UC_ERR_EXCEPTION,
                  read_current_el(uc, PSTATE_DAIF | PSTATE_EL0T, &x0));
    OK(uc_close(uc));
}

/* Coprocessor registers through the register API. The translator computes
 * CurrentEL and NZCV: a raw access read or wrote offset 0 of the CPU state
 * instead. Operations such as DC ZVA, and other registers with no storage,
 * are refused, as is a new value for a constant. A refused access only
 * warns unless UC_IGNORE_REG_BREAK is set. */
static void strict_register_errors(void)
{
#ifdef _WIN32
    _putenv_s("UC_IGNORE_REG_BREAK", "1");
#else
    setenv("UC_IGNORE_REG_BREAK", "1", 1);
#endif
}

static void test_arm64_cp_reg_computed(void)
{
    uc_engine *uc = open_arm64();
    uc_arm64_cp_reg currentel = {.crn = 4, .crm = 2, .op0 = 3, .op1 = 0,
                                 .op2 = 2};
    uc_arm64_cp_reg nzcv = {.crn = 4, .crm = 2, .op0 = 3, .op1 = 3, .op2 = 0};
    uint32_t flags = 0x60000000, pstate = PSTATE_DAIF | PSTATE_EL2H;

    strict_register_errors();
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &currentel));
    TEST_CHECK(currentel.val == 1 << 2);
    OK(uc_reg_write(uc, UC_ARM64_REG_PSTATE, &pstate));
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &currentel));
    TEST_CHECK(currentel.val == 2 << 2);
    uc_assert_err(UC_ERR_ARG,
                  uc_reg_write(uc, UC_ARM64_REG_CP_REG, &currentel));

    OK(uc_reg_write(uc, UC_ARM64_REG_NZCV, &flags));
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &nzcv));
    TEST_CHECK(nzcv.val == 0x60000000);
    nzcv.val = 0x90000000;
    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &nzcv));
    OK(uc_reg_read(uc, UC_ARM64_REG_NZCV, &flags));
    TEST_CHECK(flags == 0x90000000);
    OK(uc_close(uc));
}

static void test_arm64_cp_reg_refused(void)
{
    uc_engine *uc = open_arm64();
    uc_arm64_cp_reg dc_zva = {.crn = 7, .crm = 4, .op0 = 1, .op1 = 3, .op2 = 1};
    uc_arm64_cp_reg isar1 = {.crn = 0, .crm = 6, .op0 = 3, .op1 = 0, .op2 = 1};
    uc_arm64_cp_reg tpidr = {.crn = 13, .crm = 0, .op0 = 3, .op1 = 3,
                             .op2 = 2, .val = 0x1234};
    uint64_t constant;

    strict_register_errors();
    uc_assert_err(UC_ERR_ARG, uc_reg_read(uc, UC_ARM64_REG_CP_REG, &dc_zva));
    uc_assert_err(UC_ERR_ARG, uc_reg_write(uc, UC_ARM64_REG_CP_REG, &dc_zva));

    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &isar1));
    constant = isar1.val;
    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &isar1));
    isar1.val = constant ^ 1;
    uc_assert_err(UC_ERR_ARG, uc_reg_write(uc, UC_ARM64_REG_CP_REG, &isar1));
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &isar1));
    TEST_CHECK(isar1.val == constant);

    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &tpidr));
    tpidr.val = 0;
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &tpidr));
    TEST_CHECK(tpidr.val == 0x1234);
    OK(uc_close(uc));
}

static void test_arm64_batch_reads(void)
{
    uc_engine *uc = open_arm64();
    uint64_t x = 0x123456789abcdef0ULL;
    uint64_t q[2] = {0x1122334455667788ULL, 0x99aabbccddeeff00ULL};
    uint64_t v[2] = {0}, out[2] = {0}, last = 0;
    uint32_t w = 0;
    int regs[] = {UC_ARM64_REG_X28, UC_ARM64_REG_W28, UC_ARM64_REG_V31,
                  UC_ARM64_REG_Q31, UC_ARM64_REG_X0};
    void *values[] = {&last, &w, v, out, &last};
    size_t size = sizeof(uint64_t);

    strict_register_errors();
    OK(uc_reg_write(uc, UC_ARM64_REG_X28, &x));
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &q[0]));
    OK(uc_reg_write(uc, UC_ARM64_REG_Q31, q));
    OK(uc_reg_read_batch(uc, regs, values, 5));
    TEST_CHECK(last == q[0]); /* Later writes to the same output win. */
    TEST_CHECK(w == (uint32_t)x);
    TEST_CHECK(v[0] == q[0] && v[1] == q[1]);
    TEST_CHECK(out[0] == q[0] && out[1] == q[1]);

    /* Stop at the first error, keeping earlier writes but not later ones. */
    regs[1] = UC_ARM64_REG_INVALID;
    out[0] = 0;
    uc_assert_err(UC_ERR_ARG, uc_reg_read_batch(uc, regs, values, 5));
    TEST_CHECK(last == x && out[0] == 0);
    uc_assert_err(UC_ERR_OVERFLOW,
                  uc_reg_read2(uc, UC_ARM64_REG_Q31, out, &size));
    TEST_CHECK(out[0] == 0);
    OK(uc_close(uc));
}

/* A breakpoint that the debug registers describe is armed when the API writes
 * them, as when the guest does. It is taken in front of its instruction, and
 * not any more when the hook that is told of it has written the register. */
struct debug_registers {
    const char *name;
    uc_arch arch;
    uc_mode mode;
    int pc, counter;
    const char *add;
};

static const struct debug_registers debug_registers[] = {
    {"AArch64", UC_ARCH_ARM64, UC_MODE_ARM, UC_ARM64_REG_PC, UC_ARM64_REG_X0,
     "\0\4\0\x91"},
    {"AArch32", UC_ARCH_ARM, UC_MODE_ARM, UC_ARM_REG_PC, UC_ARM_REG_R0,
     "\1\0\x80\xe2"},
};

/* The register with these CRm and op2 of the debug registers. */
static void write_debug(uc_engine *uc, const struct debug_registers *row,
                        int crm, int op2, uint32_t value)
{
    if (row->arch == UC_ARCH_ARM64) {
        const uc_arm64_cp_reg reg = {0, crm, 2, 0, op2, value};

        OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &reg));
    } else {
        const uc_arm_cp_reg reg = {14, 0, 0, 0, crm, 0, op2, value};

        OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &reg));
    }
}

struct breakpoint_calls {
    const struct debug_registers *row;
    unsigned count;
    uint32_t number;
    uint64_t pc;
    unsigned slot;
    unsigned blocks;
};

static void on_debug_block(uc_engine *uc, uint64_t pc, uint32_t size,
                           void *user_data)
{
    struct breakpoint_calls *calls = user_data;

    calls->blocks++;
}

static void on_breakpoint(uc_engine *uc, uint32_t number, void *user_data)
{
    struct breakpoint_calls *calls = user_data;

    calls->count++;
    calls->number = number;
    calls->pc = arm_read_gpr(uc, calls->row->arch, calls->row->pc);
    write_debug(uc, calls->row, calls->slot, 5, 0);
    if (calls->count > 3) {
        OK(uc_emu_stop(uc));
    }
}

static void test_arm_api_arms_breakpoint(void)
{
    enum { Count = 6, At = 3, PrefetchAbort = 3, Stop = 0x1e6 };
    enum { DirectOn, DirectOff, DirectClear, RestoreOn, RestoreOff, Ways };

    for (size_t i = 0; i < 2; i++) {
        const struct debug_registers *row = &debug_registers[i];
        const uint32_t at = (uint32_t)code_start + 4 * At;

        /* Direct writes to slot zero, then restore slot one both ways. */
        for (unsigned way = 0; way < Ways; way++) {
            const bool restore = way == RestoreOn || way == RestoreOff;
            const unsigned slot = restore ? 1 : 0;
            const bool armed = way == DirectOn || way == RestoreOn;
            unsigned first_blocks = 0;
            struct breakpoint_calls calls = {.row = row, .slot = slot};
            uint64_t counter, zero = 0;
            uc_engine *uc;
            uc_hook hook;

            if (!uc_arch_supported(row->arch)) {
                continue;
            }
            OK(uc_open(row->arch, row->mode, &uc));
            OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
            for (unsigned k = 0; k < Count; k++) {
                OK(uc_mem_write(uc, code_start + 4 * k, row->add, 4));
            }
            OK(uc_reg_write(uc, row->counter, &zero));
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_breakpoint, &calls, 1,
                           0));
            if (way == RestoreOff) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_debug_block, &calls,
                               1, 0));
            }
            /* MDSCR.MDE and KDE, and PSTATE.D for AArch64 */
            write_debug(uc, row, 2, 2, 0xa000);
            if (row->arch == UC_ARCH_ARM64) {
                uint32_t state = 0;

                OK(uc_reg_read(uc, UC_ARM64_REG_PSTATE, &state));
                state &= ~0x200u;
                OK(uc_reg_write(uc, UC_ARM64_REG_PSTATE, &state));
            }
            write_debug(uc, row, slot, 4, at);
            if (restore) {
                uc_context *ctx;

                OK(uc_context_alloc(uc, &ctx));
                write_debug(uc, row, slot, 5, armed ? Stop | 1 : 0);
                OK(uc_context_save(uc, ctx));
                write_debug(uc, row, slot, 5, armed ? 0 : Stop | 1);
                OK(uc_context_restore(uc, ctx));
                OK(uc_context_free(ctx));
            } else {
                write_debug(uc, row, slot, 5, Stop | (way != DirectOff));
                if (way == DirectClear) {
                    write_debug(uc, row, slot, 5, Stop);
                }
            }
            /* Blocks that are there already are made anew as well. */
            for (unsigned again = 0; again < 2; again++) {
                calls.count = 0;
                calls.blocks = 0;
                OK(uc_reg_write(uc, row->counter, &zero));
                OK(uc_emu_start(uc, code_start, code_start + 4 * Count, 0, 0));
                counter = arm_read_gpr(uc, row->arch, row->counter);
                TEST_CHECK(counter == Count && calls.count == armed &&
                           (!armed ||
                            (calls.pc == at && calls.number == PrefetchAbort)));
                TEST_MSG("%s, way %u, run %u: %u instructions, %u exceptions, "
                         "the last is %u at %llx",
                         row->name, way, again, (unsigned)counter, calls.count,
                         calls.number, (unsigned long long)calls.pc);
                /* A stale breakpoint still splits the first run even
                 * if the restored control suppresses its exception.
                 * The direct write below disables it for the next run. */
                if (!again) {
                    first_blocks = calls.blocks;
                } else if (way == RestoreOff) {
                    TEST_CHECK(first_blocks == calls.blocks);
                    TEST_MSG("%s: %u blocks after restore, %u after write",
                             row->name, first_blocks, calls.blocks);
                }
                write_debug(uc, row, slot, 5, Stop | armed);
            }
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_arm64_pstate_write_sets_el",
              test_arm64_pstate_write_sets_el},
             {"test_arm64_pstate_write_to_el0", test_arm64_pstate_write_to_el0},
             {"test_arm64_cp_reg_computed", test_arm64_cp_reg_computed},
             {"test_arm64_cp_reg_refused", test_arm64_cp_reg_refused},
             {"test_arm64_batch_reads", test_arm64_batch_reads},
             {"test_arm_api_arms_breakpoint", test_arm_api_arms_breakpoint},
             {NULL, NULL}};
