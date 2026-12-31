/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original RISC-V compressed decode regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

/* Compressed encodings with no instruction, such as funct3 100 in
 * quadrant 0 or the reserved forms of the quadrant 1 ALU group, ran as
 * no-ops. They raise an illegal instruction exception now, while the
 * HINT encodings stay no-ops. */

static const uint64_t code_start = 0x1000;

static uc_err run_half(uint16_t insn, uint64_t *a1, uint64_t *pc)
{
    uc_engine *uc;
    uint64_t a2 = 12;
    uc_err err;

    *a1 = 11;
    OK(uc_open(UC_ARCH_RISCV, UC_MODE_RISCV64, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le_halfwords(uc, code_start, &insn, 1);
    OK(uc_reg_write(uc, UC_RISCV_REG_A1, a1));
    OK(uc_reg_write(uc, UC_RISCV_REG_A2, &a2));
    err = uc_emu_start(uc, code_start, code_start + 2, 0, 1);
    OK(uc_reg_read(uc, UC_RISCV_REG_A1, a1));
    OK(uc_reg_read(uc, UC_RISCV_REG_PC, pc));
    OK(uc_close(uc));
    return err;
}

static void test_riscv_rvc_reserved(void)
{
    static const uint16_t reserved[] = {
        0x80e8, /* quadrant 0, funct3 100 */
        0x8f9c, /* quadrant 0, funct3 100 */
        0x9e4d, /* quadrant 1 ALU group, bit 12 set, funct2 10 */
        0x9e61, /* quadrant 1 ALU group, bit 12 set, funct2 11 */
    };

    for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
        uint64_t a1, pc;

        TEST_CHECK(run_half(reserved[i], &a1, &pc) == UC_ERR_EXCEPTION);
        TEST_MSG("0x%04x", reserved[i]);
        TEST_CHECK(pc == code_start);
    }
}

/* c.add a1, a2 still runs. */
static void test_riscv_rvc_add(void)
{
    uint64_t a1, pc;

    OK(run_half(0x95b2, &a1, &pc));
    TEST_CHECK(a1 == 23);
    TEST_CHECK(pc == code_start + 2);
}

/* The HINT forms run as no-ops, the shifts by 0 included: a shift amount
 * of 0 means 64 only in RV128. */
static void test_riscv_rvc_hints(void)
{
    static const uint16_t hints[] = {
        0x0005, /* c.nop 1 */
        0x4005, /* c.li x0, 1 */
        0x900a, /* c.add x0, x2 */
        0x0582, /* c.slli a1, 0 */
        0x8181, /* c.srli a1, 0 */
        0x8581, /* c.srai a1, 0 */
    };

    for (size_t i = 0; i < sizeof(hints) / sizeof(hints[0]); i++) {
        uint64_t a1, pc;

        TEST_CHECK(run_half(hints[i], &a1, &pc) == UC_ERR_OK);
        TEST_MSG("0x%04x", hints[i]);
        TEST_CHECK(a1 == 11 && pc == code_start + 2);
    }
}

TEST_LIST = {{"test_riscv_rvc_reserved", test_riscv_rvc_reserved},
             {"test_riscv_rvc_add", test_riscv_rvc_add},
             {"test_riscv_rvc_hints", test_riscv_rvc_hints},
             {NULL, NULL}};
