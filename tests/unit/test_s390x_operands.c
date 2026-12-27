/* Original s390x operand and decoding regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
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
    uint64_t r2 = code_start;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    OK(uc_reg_write(uc, UC_S390X_REG_R2, &r2));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    return uc;
}

static uint64_t run(uc_engine *uc, size_t len, uint32_t *cc)
{
    uint64_t r1 = 0, pswm = 0;

    OK(uc_emu_start(uc, code_start, code_start + len, 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_R1, &r1));
    OK(uc_reg_read(uc, UC_S390X_REG_PSWM, &pswm));
    if (cc) {
        *cc = (pswm >> 44) & 3;
    }
    return r1;
}

/* LZRF is E33B; E3EB, where the translator had it, is unassigned. */
static void test_s390x_lzrf(void)
{
    static const uint8_t lzrf[] = {0xe3, 0x10, 0x21, 0x00, 0x00, 0x3b};
    static const uint8_t old[] = {0xe3, 0x10, 0x21, 0x00, 0x00, 0xeb};
    static const uint8_t word[] = {0x11, 0x22, 0x33, 0x44};
    uint64_t r1 = 0x5555555500000000ULL;
    uc_engine *uc = open_with(lzrf, sizeof(lzrf));

    OK(uc_mem_write(uc, code_start + 256, word, sizeof(word)));
    OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
    r1 = run(uc, sizeof(lzrf), NULL);
    TEST_CHECK(hook_count == 0 && r1 == 0x5555555511223300ULL);
    TEST_MSG("r1 0x%llx", (unsigned long long)r1);
    OK(uc_close(uc));

    uc = open_with(old, sizeof(old));
    run(uc, sizeof(old), NULL);
    TEST_CHECK(hook_count == 1);
    OK(uc_close(uc));
}

/* CHRL and CGHRL compare with a halfword; they loaded a word and a
 * doubleword. */
static void test_s390x_chrl_cghrl(void)
{
    /* chrl %r1, .+16 and cghrl %r1, .+16 */
    static const uint8_t chrl[] = {0xc6, 0x15, 0x00, 0x00, 0x00, 0x08};
    static const uint8_t cghrl[] = {0xc6, 0x14, 0x00, 0x00, 0x00, 0x08};
    static const uint8_t half[] = {0x80, 0x00, 0x12, 0x34};
    uint64_t r1;
    uint32_t cc;
    uc_engine *uc;

    uc = open_with(chrl, sizeof(chrl));
    OK(uc_mem_write(uc, code_start + 16, half, sizeof(half)));
    r1 = 0xffff8000;
    OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
    run(uc, sizeof(chrl), &cc);
    TEST_CHECK(hook_count == 0 && cc == 0);
    TEST_MSG("chrl cc %u", cc);
    OK(uc_close(uc));

    uc = open_with(cghrl, sizeof(cghrl));
    OK(uc_mem_write(uc, code_start + 16, half, sizeof(half)));
    r1 = (uint64_t)-32768;
    OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
    run(uc, sizeof(cghrl), &cc);
    TEST_CHECK(hook_count == 0 && cc == 0);
    TEST_MSG("cghrl cc %u", cc);
    OK(uc_close(uc));
}

/* LOCFHR loads the high word of R2; it loaded the low word. */
static void test_s390x_locfhr(void)
{
    static const uint8_t code[] = {0xb9, 0xe0, 0xf0, 0x12};
    uint64_t r1 = 0x1111111122222222ULL, r2 = 0x3333333344444444ULL;
    uc_engine *uc = open_with(code, sizeof(code));

    OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
    OK(uc_reg_write(uc, UC_S390X_REG_R2, &r2));
    r1 = run(uc, sizeof(code), NULL);
    TEST_CHECK(r1 == 0x3333333322222222ULL);
    TEST_MSG("r1 0x%llx", (unsigned long long)r1);
    OK(uc_close(uc));
}

/* The relative-long word and doubleword accesses need natural alignment. */
static void test_s390x_relative_long_alignment(void)
{
    /* lrl %r1, .+2 and lrl %r1, .+16 */
    static const uint8_t odd[] = {0xc4, 0x1d, 0x00, 0x00, 0x00, 0x01};
    static const uint8_t even[] = {0xc4, 0x1d, 0x00, 0x00, 0x00, 0x08};
    static const uint8_t word[] = {0x01, 0x02, 0x03, 0x04};
    uint64_t r1;
    uc_engine *uc;

    uc = open_with(odd, sizeof(odd));
    run(uc, sizeof(odd), NULL);
    TEST_CHECK(hook_count == 1);
    OK(uc_close(uc));

    uc = open_with(even, sizeof(even));
    OK(uc_mem_write(uc, code_start + 16, word, sizeof(word)));
    r1 = run(uc, sizeof(even), NULL);
    TEST_CHECK(hook_count == 0 && (uint32_t)r1 == 0x01020304);
    OK(uc_close(uc));
}

/* ICM's condition code looks at the inserted bytes only; with a zero mask
 * ICM and CLM still access one byte. */
static void test_s390x_icm_clm(void)
{
    /* icm %r1, 10, 256(%r2) */
    static const uint8_t icm[] = {0xbf, 0x1a, 0x21, 0x00};
    /* icm %r1, 0, 0(%r3) and clm %r1, 0, 0(%r3) */
    static const uint8_t icm0[] = {0xbf, 0x10, 0x30, 0x00};
    static const uint8_t clm0[] = {0xbd, 0x10, 0x30, 0x00};
    static const uint8_t zeros[2] = {0, 0};
    uint64_t r1 = 0x8000000000000000ULL, r3 = 0x20000000;
    uint32_t cc;
    uc_engine *uc;

    uc = open_with(icm, sizeof(icm));
    OK(uc_mem_write(uc, code_start + 256, zeros, sizeof(zeros)));
    OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
    run(uc, sizeof(icm), &cc);
    TEST_CHECK(cc == 0);
    TEST_MSG("icm cc %u", cc);
    OK(uc_close(uc));

    uc = open_with(icm0, sizeof(icm0));
    OK(uc_reg_write(uc, UC_S390X_REG_R3, &r3));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_close(uc));

    uc = open_with(clm0, sizeof(clm0));
    OK(uc_reg_write(uc, UC_S390X_REG_R3, &r3));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_close(uc));
}

/* LCBB writes bits 32-63 of R1 only. */
static void test_s390x_lcbb(void)
{
    /* lcbb %r1, 4088(%r2), 0: 8 bytes to the 64-byte boundary */
    static const uint8_t code[] = {0xe7, 0x10, 0x2f, 0xf8, 0x00, 0x27};
    uint64_t r1 = 0x7777777700000000ULL;
    uint32_t cc;
    uc_engine *uc = open_with(code, sizeof(code));

    OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
    r1 = run(uc, sizeof(code), &cc);
    TEST_CHECK(r1 == 0x7777777700000008ULL && cc == 3);
    TEST_MSG("r1 0x%llx cc %u", (unsigned long long)r1, cc);
    OK(uc_close(uc));
}

/* CDSG names two pairs of registers: an odd number is a specification
 * exception. It used to go on with the register behind, and behind register 15
 * with half of a vector register. */
static void test_s390x_cdsg_odd_registers(void)
{
    static const uint8_t pairs[][2] = {
        {4, 6}, {5, 6}, {4, 7}, {15, 6}, {4, 15}};
    static const uint8_t old[16] = {1, 2, 3, 4, 5, 6, 7, 8};

    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        /* cdsg %r<first>, %r<second>, 256(%r2) */
        const uint8_t code[] = {0xeb, (uint8_t)(pairs[i][0] << 4 | pairs[i][1]),
                                0x21, 0x00, 0x00, 0x3e};
        bool even = !((pairs[i][0] | pairs[i][1]) & 1);
        uint64_t before[16], after[16];
        uc_engine *uc = open_with(code, sizeof(code));

        OK(uc_mem_write(uc, code_start + 256, old, sizeof(old)));
        for (int r = 0; r < 16; r++) {
            OK(uc_reg_read(uc, UC_S390X_REG_R0 + r, &before[r]));
        }
        run(uc, sizeof(code), NULL);
        TEST_CHECK(hook_count == !even);
        TEST_MSG("cdsg %%r%u, %%r%u: %d exceptions", pairs[i][0], pairs[i][1],
                 hook_count);
        for (int r = 0; r < 16; r++) {
            /* The comparison fails, which loads the first pair. */
            uint64_t want = even && r == 4   ? 0x0102030405060708ULL
                            : even && r == 5 ? 0
                                             : before[r];

            OK(uc_reg_read(uc, UC_S390X_REG_R0 + r, &after[r]));
            TEST_CHECK(after[r] == want);
            TEST_MSG("cdsg %%r%u, %%r%u: r%d is %llx", pairs[i][0], pairs[i][1],
                     r, (unsigned long long)after[r]);
        }
        OK(uc_close(uc));
    }
}

/* COMPARE AND SWAP AND STORE stores 1 to 16 bytes, which have to be aligned to
 * their size. Almost no address was good enough for a single byte. */
static void test_s390x_csst_alignment(void)
{
    /* csst 256(%r2), 0(%r4), %r6 */
    static const uint8_t code[] = {0xc8, 0x62, 0x21, 0x00, 0x40, 0x00};
    uint8_t list[32];

    for (size_t i = 0; i < sizeof(list); i++) {
        list[i] = (uint8_t)(0x40 + i);
    }
    for (unsigned size = 0; size < 5; size++) {
        for (unsigned offset = 0; offset < 32; offset++) {
            /* function code 0, which compares and swaps a word */
            uint64_t r0 = size << 8, r1 = code_start + 512, r6 = 0;
            uint64_t r4 = code_start + 768 + offset;
            bool aligned = offset % (1u << size) == 0;
            uint8_t word[4], stored[64], want[64] = {0};
            uc_engine *uc = open_with(code, sizeof(code));

            OK(uc_mem_write(uc, r1, list, sizeof(list)));
            OK(uc_reg_write(uc, UC_S390X_REG_R0, &r0));
            OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
            OK(uc_reg_write(uc, UC_S390X_REG_R4, &r4));
            OK(uc_reg_write(uc, UC_S390X_REG_R6, &r6));
            run(uc, sizeof(code), NULL);
            OK(uc_mem_read(uc, code_start + 256, word, sizeof(word)));
            OK(uc_mem_read(uc, code_start + 768, stored, sizeof(stored)));
            if (aligned) {
                memcpy(want + offset, list + 16, 1u << size);
            }
            TEST_CHECK(hook_count == !aligned &&
                       memcmp(stored, want, sizeof(want)) == 0 &&
                       memcmp(word, aligned ? list : want + 60, 4) == 0);
            TEST_MSG("%u bytes at offset %u: %d exceptions", 1u << size, offset,
                     hook_count);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_s390x_lzrf", test_s390x_lzrf},
             {"test_s390x_chrl_cghrl", test_s390x_chrl_cghrl},
             {"test_s390x_locfhr", test_s390x_locfhr},
             {"test_s390x_relative_long_alignment",
              test_s390x_relative_long_alignment},
             {"test_s390x_icm_clm", test_s390x_icm_clm},
             {"test_s390x_lcbb", test_s390x_lcbb},
             {"test_s390x_cdsg_odd_registers", test_s390x_cdsg_odd_registers},
             {"test_s390x_csst_alignment", test_s390x_csst_alignment},
             {NULL, NULL}};
