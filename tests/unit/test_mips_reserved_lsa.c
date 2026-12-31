/* Modified by NeverD contributors, 2026-12-30: code and register widths. */
/* Original MIPS reserved LSA and DLSA regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"
#include "test_word.h"

/* SPECIAL function 0x05 is LSA and 0x15 is DLSA in R6, and on earlier
 * processors that implement MSA. Elsewhere both are reserved. 0x05 ran a
 * PMON monitor call instead, which printed a guest byte on the host's
 * stdout or set v0, and 0x15 did nothing. */

static const uint64_t code_start = 0x10000;
static int hook_count;
static uint32_t hook_intno;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    hook_intno = intno;
    OK(uc_emu_stop(uc));
}

/* Runs one instruction word with a0, a1 and v0 set; returns v0. */
static uint64_t run_one(uc_mode mode, int model, uint32_t insn)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t a0 = 0, a1 = 7, v0 = 0x5555;
    uint64_t pc;
    bool wide = mode == UC_MODE_MIPS64;

    OK(uc_open(UC_ARCH_MIPS, mode | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le32(uc, code_start, insn);
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    if (wide) {
        a0 = 0x123456789ULL;
    } else {
        a0 = 0x12345678;
    }
    write_word(uc, UC_MIPS_REG_A0, a0, wide);
    write_word(uc, UC_MIPS_REG_A1, a1, wide);
    write_word(uc, UC_MIPS_REG_V0, v0, wide);
    hook_count = 0;
    hook_intno = 0;
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 1));
    v0 = read_word(uc, UC_MIPS_REG_V0);
    pc = read_word(uc, UC_MIPS_REG_PC);
    if (hook_count) {
        TEST_CHECK(pc == code_start);
    }
    OK(uc_close(uc));
    return v0;
}

#define EXCP_RI 20

/* The PMON calls: functions 2 and 11 set v0, function 3 printed a byte. */
static void test_mips32_pmon_slot_reserved(void)
{
    static const uint32_t words[] = {0x00000105, 0x00000185, 0x00000585};

    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        uint64_t v0 = run_one(UC_MODE_MIPS32, UC_CPU_MIPS32_74KF, words[i]);
        TEST_CHECK(hook_count == 1 && hook_intno == EXCP_RI);
        TEST_CHECK(v0 == 0x5555);
        TEST_MSG("%08x: hooks %d intno %u v0 0x%llx", words[i], hook_count,
                 hook_intno, (unsigned long long)v0);
    }
}

/* lsa v0, a0, a1, 2 is available through MSA on the P5600. */
static void test_mips32_lsa_with_msa(void)
{
    uint64_t v0 = run_one(UC_MODE_MIPS32, UC_CPU_MIPS32_P5600, 0x00851045);
    TEST_CHECK(hook_count == 0 && v0 == 0x12345678u * 4 + 7);
    TEST_MSG("hooks %d v0 0x%llx", hook_count, (unsigned long long)v0);
}

/* dlsa v0, a0, a1, 2 */
static void test_mips64_dlsa_reserved_before_r6(void)
{
    uint64_t v0 = run_one(UC_MODE_MIPS64, UC_CPU_MIPS64_MIPS64R2_GENERIC,
                          0x00851055);
    TEST_CHECK(hook_count == 1 && hook_intno == EXCP_RI);
    TEST_CHECK(v0 == 0x5555);
    TEST_MSG("hooks %d intno %u v0 0x%llx", hook_count, hook_intno,
             (unsigned long long)v0);
}

static void test_mips64r6_dlsa(void)
{
    uint64_t v0 = run_one(UC_MODE_MIPS64, UC_CPU_MIPS64_I6400, 0x00851055);
    TEST_CHECK(hook_count == 0 && v0 == 0x123456789ULL * 4 + 7);
    TEST_MSG("hooks %d v0 0x%llx", hook_count, (unsigned long long)v0);
}

/* Bits 8-10 of LSA and DLSA are zero; with any of them set the encoding
 * is reserved, as upstream QEMU and LLVM decode it. */
static void test_mips_lsa_reserved_bits(void)
{
    struct {
        uc_mode mode;
        int model;
        uint32_t insn;
    } cases[] = {
        {UC_MODE_MIPS32, UC_CPU_MIPS32_P5600, 0x00851145},  /* lsa */
        {UC_MODE_MIPS64, UC_CPU_MIPS64_I6400, 0x00851145},  /* lsa */
        {UC_MODE_MIPS64, UC_CPU_MIPS64_I6400, 0x00851455},  /* dlsa */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint64_t v0 = run_one(cases[i].mode, cases[i].model, cases[i].insn);
        TEST_CHECK(hook_count == 1 && hook_intno == EXCP_RI && v0 == 0x5555);
        TEST_MSG("%08x: hooks %d intno %u v0 0x%llx", cases[i].insn,
                 hook_count, hook_intno, (unsigned long long)v0);
    }
}

TEST_LIST = {{"test_mips32_pmon_slot_reserved", test_mips32_pmon_slot_reserved},
             {"test_mips_lsa_reserved_bits", test_mips_lsa_reserved_bits},
             {"test_mips32_lsa_with_msa", test_mips32_lsa_with_msa},
             {"test_mips64_dlsa_reserved_before_r6",
              test_mips64_dlsa_reserved_before_r6},
             {"test_mips64r6_dlsa", test_mips64r6_dlsa},
             {NULL, NULL}};
