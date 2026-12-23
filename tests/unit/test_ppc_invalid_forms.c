/* Original PPC invalid-form regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The 7450 manual leaves instructions with nonzero reserved fields
 * boundedly undefined rather than illegal, and upstream QEMU executes
 * them as if the fields were zero. The translator raised an illegal
 * instruction for many of them. Extended-opcode bits are not reserved
 * fields: mcrf with a nonzero extended opcode is illegal, as is dcbf with
 * an L value no form defines, and a store conditional with its record
 * bit clear. Separately, fctiw saturated an out-of-range
 * operand to 0x80000000, the NaN result, and left FI stale when exact. */

static const uint64_t code_start = 0x10000;
static const uint64_t data_start = 0x20000;

static int hook_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    OK(uc_emu_stop(uc));
}

static uc_engine *open_ppc(uint32_t insn)
{
    uc_engine *uc;
    uc_hook hook;
    uint8_t code[4] = {insn >> 24, insn >> 16, insn >> 8, insn};
    uint32_t msr, r;

    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, 4));
    OK(uc_mem_write(uc, data_start + 0x10, "\x12\x34\x56\x78", 4));
    OK(uc_reg_read(uc, UC_PPC_REG_MSR, &msr));
    msr |= 1u << 13; /* FP */
    OK(uc_reg_write(uc, UC_PPC_REG_MSR, &msr));
    r = (uint32_t)data_start;
    OK(uc_reg_write(uc, UC_PPC_REG_4, &r));
    r = 0x10;
    OK(uc_reg_write(uc, UC_PPC_REG_5, &r));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    return uc;
}

static int raises(uint32_t insn)
{
    uc_engine *uc = open_ppc(insn);
    int n;

    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    n = hook_count;
    OK(uc_close(uc));
    return n;
}

typedef struct {
    const char *name;
    uint32_t insn;
    int raises;
} Form;

static const Form forms[] = {
    {"cmpwi with reserved bit 9", 0x2c030005 | 0x00400000, 0},
    {"fadd with a nonzero FRC", 0xfc22182a | (4 << 6), 0},
    {"lwzx with bit 31", 0x7c64282e | 1, 0},
    {"addze with a nonzero RB", 0x7c640194 | (5 << 11), 0},
    {"tw with bit 31", 0x7c032008 | 1, 0},
    {"mulhwu with the OE bit", 0x7c642816 | 0x400, 0},
    {"mulhw with the OE bit", 0x7c642896 | 0x400, 0},
    {"dcbfl (L=1)", 0x7c0428ac | (1 << 21), 0},
    {"dcbf with L=2", 0x7c0428ac | (2 << 21), 1},
    {"mcrf with extended opcode 32", 0x4c800000 | (1 << 6), 1},
    {"lhbrx with bit 31", 0x7c642e2c | 1, 1},
    {"stwcx.", 0x7c64292d, 0},
    {"stwcx with bit 31 clear", 0x7c64292d & ~1u, 1},
};

static void test_ppc_invalid_forms(void)
{
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++) {
        int n = raises(forms[i].insn);

        TEST_CHECK(n == forms[i].raises);
        TEST_MSG("%s (0x%08x): %d interrupts", forms[i].name, forms[i].insn,
                 n);
    }
}

/* mulhwu 3, 4, 5 with the reserved OE bit multiplies as mulhwu. */
static void test_ppc_mulhwu_oe_multiplies(void)
{
    uc_engine *uc = open_ppc(0x7c642816 | 0x400);
    uint32_t r4 = 0x80000000, r5 = 6, r3 = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_4, &r4));
    OK(uc_reg_write(uc, UC_PPC_REG_5, &r5));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_3, &r3));
    TEST_CHECK(hook_count == 0 && r3 == 3);
    TEST_MSG("r3 0x%08x", r3);
    OK(uc_close(uc));
}

/* lwzx 3, 4, 5 with bit 31 loads as lwzx. */
static void test_ppc_lwzx_bit31_loads(void)
{
    uc_engine *uc = open_ppc(0x7c64282e | 1);
    uint32_t r3 = 0;

    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_3, &r3));
    TEST_CHECK(hook_count == 0 && r3 == 0x12345678);
    TEST_MSG("r3 0x%08x", r3);
    OK(uc_close(uc));
}

static uint64_t fctiw(uint64_t f2, uint32_t fpscr_in, uint32_t *fpscr_out)
{
    uc_engine *uc = open_ppc(0xfc20101c); /* fctiw 1, 2 */
    uint64_t f1 = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_FPSCR, &fpscr_in));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR2, &f2));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_FPR1, &f1));
    OK(uc_reg_read(uc, UC_PPC_REG_FPSCR, fpscr_out));
    OK(uc_close(uc));
    return f1;
}

static void test_ppc_fctiw_saturates(void)
{
    uint32_t fpscr = 0;
    uint64_t f1;

    /* 1e10 saturates to 0x7fffffff, with VXCVI */
    f1 = fctiw(0x4202a05f20000000ULL, 0, &fpscr);
    TEST_CHECK((uint32_t)f1 == 0x7fffffff);
    TEST_CHECK((fpscr & 0x100) != 0);
    TEST_MSG("1e10: f1 0x%016" PRIx64 " fpscr 0x%08x", f1, fpscr);

    /* -1e10 saturates to 0x80000000 */
    f1 = fctiw(0xc202a05f20000000ULL, 0, &fpscr);
    TEST_CHECK((uint32_t)f1 == 0x80000000);
    TEST_MSG("-1e10: f1 0x%016" PRIx64, f1);

    /* a NaN converts to 0x80000000 */
    f1 = fctiw(0x7ff8000000000000ULL, 0, &fpscr);
    TEST_CHECK((uint32_t)f1 == 0x80000000);
    TEST_MSG("NaN: f1 0x%016" PRIx64, f1);

    /* 3.0 converts exactly, and FI is cleared */
    f1 = fctiw(0x4008000000000000ULL, 0x00020000, &fpscr);
    TEST_CHECK((uint32_t)f1 == 3);
    TEST_CHECK((fpscr & 0x00020000) == 0);
    TEST_MSG("3.0: f1 0x%016" PRIx64 " fpscr 0x%08x", f1, fpscr);
}

/* Before ISA 3.0 the mffsl encoding is mffs with reserved bits set: on
 * the 7457 it copies all of FPSCR, XX included. */
static void test_ppc_mffsl_is_mffs_before_isa300(void)
{
    uc_engine *uc = open_ppc(0xfc98048e);
    uint32_t fpscr = 0x02000000;
    uint64_t f4 = 0x1111;

    OK(uc_reg_write(uc, UC_PPC_REG_FPSCR, &fpscr));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR4, &f4));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_FPR4, &f4));
    TEST_CHECK(hook_count == 0 && (f4 & 0x02000000) != 0);
    TEST_MSG("f4 %016" PRIx64, f4);
    OK(uc_close(uc));
}

/* hashst is not a no-op on the 7457, which has no reserved no-op class. */
static void test_ppc_hash_illegal_on_7457(void)
{
    TEST_CHECK(raises(0x7fe12da5) == 1);
}

TEST_LIST = {{"test_ppc_invalid_forms", test_ppc_invalid_forms},
             {"test_ppc_mffsl_is_mffs_before_isa300",
              test_ppc_mffsl_is_mffs_before_isa300},
             {"test_ppc_hash_illegal_on_7457", test_ppc_hash_illegal_on_7457},
             {"test_ppc_lwzx_bit31_loads", test_ppc_lwzx_bit31_loads},
             {"test_ppc_mulhwu_oe_multiplies", test_ppc_mulhwu_oe_multiplies},
             {"test_ppc_fctiw_saturates", test_ppc_fctiw_saturates},
             {NULL, NULL}};
