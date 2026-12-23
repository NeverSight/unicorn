/* Original s390x CVDG, CKSM, LDER and rotate-and-select regression, NeverD
 * contributors, 2026-12-23. Licensed under the same terms as the Unicorn
 * unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
static int hook_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    OK(uc_emu_stop(uc));
}

static uc_engine *open_with(const uint8_t *code, size_t len)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t cr0 = 0x60000, r2 = code_start;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    OK(uc_reg_write(uc, UC_S390X_REG_CR0, &cr0));
    OK(uc_reg_write(uc, UC_S390X_REG_R2, &r2));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    return uc;
}

static uint64_t reg(uc_engine *uc, int r)
{
    uint64_t v = 0;
    OK(uc_reg_read(uc, UC_S390X_REG_R0 + r, &v));
    return v;
}

static void set_reg(uc_engine *uc, int r, uint64_t v)
{
    OK(uc_reg_write(uc, UC_S390X_REG_R0 + r, &v));
}

/* CVDG had no translator entry. */
static void test_s390x_cvdg(void)
{
    static const uint8_t code[] = {0xe3, 0x10, 0x21, 0x00, 0x00, 0x2e};
    static const uint8_t expect[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                       0x12, 0x34, 0x56, 0x78, 0x90, 0x12,
                                       0x34, 0x56, 0x78, 0x9d};
    uc_engine *uc = open_with(code, sizeof(code));
    uint8_t mem[16];

    set_reg(uc, 1, (uint64_t)-1234567890123456789LL);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_mem_read(uc, code_start + 256, mem, sizeof(mem)));
    TEST_CHECK(hook_count == 0 && !memcmp(mem, expect, sizeof(mem)));
    OK(uc_close(uc));
}

/* CKSM takes its operand address from R2, R0 included; it took 0 for R0.
 * R2 must be even. */
static void test_s390x_cksm(void)
{
    static const uint8_t r0[] = {0xb2, 0x41, 0x00, 0x40};
    static const uint8_t odd[] = {0xb2, 0x41, 0x00, 0x41};
    static const uint8_t words[8] = {0x80, 0, 0, 1, 0x80, 0, 0, 2};
    uc_engine *uc;

    uc = open_with(r0, sizeof(r0));
    OK(uc_mem_write(uc, code_start + 256, words, sizeof(words)));
    set_reg(uc, 0, code_start + 256);
    set_reg(uc, 1, 8);
    set_reg(uc, 4, 0);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(r0), 0, 0));
    /* 0x80000001 + 0x80000002 carries out: the carry is added back */
    TEST_CHECK(hook_count == 0 && (uint32_t)reg(uc, 4) == 0x00000004 &&
               reg(uc, 0) == code_start + 264 && reg(uc, 1) == 0);
    TEST_MSG("r4 0x%llx r0 0x%llx r1 0x%llx", (unsigned long long)reg(uc, 4),
             (unsigned long long)reg(uc, 0), (unsigned long long)reg(uc, 1));
    OK(uc_close(uc));

    uc = open_with(odd, sizeof(odd));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(odd), 0, 0));
    TEST_CHECK(hook_count == 1);
    OK(uc_close(uc));
}

/* LDER is an RRE instruction; the translator decoded it as RXE. */
static void test_s390x_lder(void)
{
    static const uint8_t code[] = {0xb3, 0x24, 0x00, 0x12};
    uc_engine *uc = open_with(code, sizeof(code));
    uint64_t f2 = 0x4110000012345678ULL, f1 = 0;

    OK(uc_reg_write(uc, UC_S390X_REG_F2, &f2));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_F1, &f1));
    TEST_CHECK(f1 == 0x4110000000000000ULL);
    TEST_MSG("f1 0x%llx", (unsigned long long)f1);
    OK(uc_close(uc));
}

/* RISBHG and RISBLG insert within their word; RNSBG's test-only form
 * operated on an uninitialized copy of R1. */
static void test_s390x_rotate_select(void)
{
    static const uint8_t risbhg[] = {0xec, 0x12, 0x08, 0x0f, 0x00, 0x5d};
    static const uint8_t risblg[] = {0xec, 0x12, 0x08, 0x0f, 0x00, 0x51};
    static const uint8_t rnsbg[] = {0xec, 0x12, 0x80, 0x3f, 0x00, 0x54};
    uc_engine *uc;
    uint64_t pswm = 0;

    uc = open_with(risbhg, sizeof(risbhg));
    set_reg(uc, 1, 0x1111111122222222ULL);
    set_reg(uc, 2, 0x33ab333344444444ULL);
    OK(uc_emu_start(uc, code_start, code_start + 6, 0, 0));
    TEST_CHECK(reg(uc, 1) == 0x11ab111122222222ULL);
    TEST_MSG("risbhg 0x%llx", (unsigned long long)reg(uc, 1));
    OK(uc_close(uc));

    uc = open_with(risblg, sizeof(risblg));
    set_reg(uc, 1, 0x1111111122222222ULL);
    set_reg(uc, 2, 0x3333333344cd4444ULL);
    OK(uc_emu_start(uc, code_start, code_start + 6, 0, 0));
    TEST_CHECK(reg(uc, 1) == 0x1111111122cd2222ULL);
    TEST_MSG("risblg 0x%llx", (unsigned long long)reg(uc, 1));
    OK(uc_close(uc));

    uc = open_with(rnsbg, sizeof(rnsbg));
    set_reg(uc, 1, 0xff00);
    set_reg(uc, 2, 0x0f0f);
    OK(uc_emu_start(uc, code_start, code_start + 6, 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_PSWM, &pswm));
    TEST_CHECK(reg(uc, 1) == 0xff00 && ((pswm >> 44) & 3) == 1);
    TEST_MSG("rnsbg r1 0x%llx cc %u", (unsigned long long)reg(uc, 1),
             (unsigned)((pswm >> 44) & 3));
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_cvdg", test_s390x_cvdg},
             {"test_s390x_cksm", test_s390x_cksm},
             {"test_s390x_lder", test_s390x_lder},
             {"test_s390x_rotate_select", test_s390x_rotate_select},
             {NULL, NULL}};
