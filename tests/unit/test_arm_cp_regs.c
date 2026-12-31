/* Original ARM coprocessor register regression, NeverD contributors,
 * 2026-12-22. Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: packed register buffers. */
#include "unicorn_test.h"
#include <stddef.h>

/* A coprocessor register with no storage, such as a cache maintenance
 * operation, was read and written at offset 0 of the CPU state, which
 * holds R0: writing ICIALLU through the register API overwrote R0. Such
 * accesses are refused now, as is a new value for a constant. A refused
 * access only warns unless UC_IGNORE_REG_BREAK is set. */

static void strict_register_errors(void)
{
#ifdef _WIN32
    _putenv_s("UC_IGNORE_REG_BREAK", "1");
#else
    setenv("UC_IGNORE_REG_BREAK", "1", 1);
#endif
}

static void test_arm_cp_reg_operation_refused(void)
{
    uc_engine *uc;
    /* MCR p15, 0, Rt, c7, c5, 0 */
    uc_arm_cp_reg iciallu = {.cp = 15, .crn = 7, .crm = 5, .opc1 = 0,
                             .opc2 = 0, .val = 0xdeadbeef};
    uint32_t r0 = 0x11111111;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_reg_write(uc, UC_ARM_REG_R0, &r0));
    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &iciallu));
    strict_register_errors();
    uc_assert_err(UC_ERR_ARG, uc_reg_write(uc, UC_ARM_REG_CP_REG, &iciallu));
    uc_assert_err(UC_ERR_ARG, uc_reg_read(uc, UC_ARM_REG_CP_REG, &iciallu));
    OK(uc_reg_read(uc, UC_ARM_REG_R0, &r0));
    TEST_CHECK(r0 == 0x11111111);
    TEST_MSG("r0 = 0x%08x", r0);
    OK(uc_close(uc));
}

static void test_arm_cp_reg_constant_and_field(void)
{
    uc_engine *uc;
    /* ID_PFR0 is a constant; TPIDRURW has a field. */
    uc_arm_cp_reg id_pfr0 = {.cp = 15, .crn = 0, .crm = 1, .opc1 = 0,
                             .opc2 = 0};
    uc_arm_cp_reg tpidrurw = {.cp = 15, .crn = 13, .crm = 0, .opc1 = 0,
                              .opc2 = 2, .val = 0x1234};
    uint64_t constant;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    strict_register_errors();
    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &id_pfr0));
    constant = id_pfr0.val;
    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &id_pfr0));
    id_pfr0.val = constant ^ 1;
    uc_assert_err(UC_ERR_ARG, uc_reg_write(uc, UC_ARM_REG_CP_REG, &id_pfr0));
    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &id_pfr0));
    TEST_CHECK(id_pfr0.val == constant);

    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &tpidrurw));
    tpidrurw.val = 0;
    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &tpidrurw));
    TEST_CHECK(tpidrurw.val == 0x1234);
    OK(uc_close(uc));
}

/* LDC and STC are undefined for the system registers. They used to act as the
 * MRRC and MCRR with the same fields. */
static void test_arm_ldc_stc(void)
{
    enum { Code = 0x10000, Old = 0x1111 };
    static const struct {
        const char *name, *arm, *thumb;
        bool defined;
    } rows[] = {
        {"mrrc p15, 1, r2, r3, c14", "\x1e\x2f\x53\xec", "\x53\xec\x1e\x2f",
         true},
        {"mcrr p15, 0, r2, r3, c2", "\x02\x2f\x43\xec", "\x43\xec\x02\x2f",
         true},
        {"ldc p15, c2, [r3], #-120", "\x1e\x2f\x33\xec", "\x33\xec\x1e\x2f",
         false},
        {"ldcl p15, c2, [r3, #-120]", "\x1e\x2f\x53\xed", "\x53\xed\x1e\x2f",
         false},
        {"ldc p15, c2, [r3], {30}", "\x1e\x2f\x93\xec", "\x93\xec\x1e\x2f",
         false},
        {"stc p15, c2, [r3], #-8", "\x02\x2f\x23\xec", "\x23\xec\x02\x2f",
         false},
        {"stcl p15, c2, [r3, #8]", "\x02\x2f\xc3\xed", "\xc3\xed\x02\x2f",
         false},
    };

    for (size_t i = 0; i < 2 * sizeof(rows) / sizeof(rows[0]); i++) {
        const bool thumb = i & 1, defined = rows[i / 2].defined;
        const char *code = thumb ? rows[i / 2].thumb : rows[i / 2].arm;
        uc_arm_cp_reg ttbr0 = {.cp = 15, .is64 = 1, .crm = 2, .opc1 = 0};
        uint32_t r2 = Old, r3 = Old;
        uc_engine *uc;
        uc_err err;

        OK(uc_open(UC_ARCH_ARM, thumb ? UC_MODE_THUMB : UC_MODE_ARM, &uc));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, 4));
        OK(uc_reg_write(uc, UC_ARM_REG_R2, &r2));
        OK(uc_reg_write(uc, UC_ARM_REG_R3, &r3));
        err = uc_emu_start(uc, Code | thumb, Code + 4, 0, 0);
        OK(uc_reg_read(uc, UC_ARM_REG_R2, &r2));
        OK(uc_reg_read(uc, UC_ARM_REG_R3, &r3));
        OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &ttbr0));
        if (defined) {
            TEST_CHECK(err == UC_ERR_OK);
        } else {
            TEST_CHECK(err == UC_ERR_INSN_INVALID && r2 == Old && r3 == Old &&
                       ttbr0.val == 0);
        }
        TEST_MSG("%s, %s: %s, R2 %x, R3 %x, TTBR0 %llx", rows[i / 2].name,
                 thumb ? "Thumb" : "ARM", uc_strerror(err), r2, r3,
                 (unsigned long long)ttbr0.val);
        OK(uc_close(uc));
    }
}

/* Truncation to the coprocessor register width applies to the stored
 * value. Even a rejected write must leave the input descriptor intact. */
static void test_arm_cp_reg_input(void)
{
    uc_engine *uc;
    uc_arm_cp_reg cp = {.cp = 15, .crn = 13, .opc2 = 2,
                        .val = 0x98765432deadbeefULL};
    uc_arm_cp_reg id = {.cp = 15, .crm = 1};
    uint64_t before;
    size_t size;
    union {
        uint64_t align;
        unsigned char bytes[sizeof(cp) + 2];
    } buf;
    unsigned char original[sizeof(buf.bytes)];
    unsigned char *p = buf.bytes + 1;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    strict_register_errors();
    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &id));
    id.val |= 0x8765432100000000ULL;
    before = id.val;
    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &id));
    TEST_CHECK(id.val == before);
    id.val = before ^ 1;
    uc_assert_err(UC_ERR_ARG, uc_reg_write(uc, UC_ARM_REG_CP_REG, &id));
    TEST_CHECK(id.val == (before ^ 1));

    memset(buf.bytes, 0x55, sizeof(buf.bytes));
    memcpy(p, &cp, sizeof(cp));
    memcpy(original, buf.bytes, sizeof(original));
    size = sizeof(cp) - 1;
    uc_assert_err(UC_ERR_OVERFLOW,
                  uc_reg_write2(uc, UC_ARM_REG_CP_REG, p, &size));
    TEST_CHECK(!memcmp(buf.bytes, original, sizeof(original)));
    size = sizeof(cp);
    OK(uc_reg_write2(uc, UC_ARM_REG_CP_REG, p, &size));
    TEST_CHECK(size == sizeof(cp));
    TEST_CHECK(!memcmp(buf.bytes, original, sizeof(original)));

    /* A read replaces just val, including its high word. */
    cp.val = 0xdeadbeef;
    memcpy(original + 1 + offsetof(uc_arm_cp_reg, val), &cp.val,
           sizeof(cp.val));
    OK(uc_reg_read2(uc, UC_ARM_REG_CP_REG, p, &size));
    TEST_CHECK(!memcmp(buf.bytes, original, sizeof(original)));
    OK(uc_close(uc));
}

TEST_LIST = {
    {"test_arm_cp_reg_operation_refused", test_arm_cp_reg_operation_refused},
    {"test_arm_cp_reg_constant_and_field", test_arm_cp_reg_constant_and_field},
    {"test_arm_ldc_stc", test_arm_ldc_stc},
    {"test_arm_cp_reg_input", test_arm_cp_reg_input},
    {NULL, NULL}};
