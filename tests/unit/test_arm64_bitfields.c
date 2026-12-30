/* Bit fields of ARM64 at every position and of every width. NeverD
 * contributors, 2026-12-28. Licensed under the same terms as the Unicorn unit
 * tests.
 *
 * The emulator has a way of its own for fields that begin at bit 0, for those
 * that end at the last bit and for those between them. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

#define CODE 0x100000
#define DATA 0x200000
#define SIZE 0x20000

/* BFM: bits IMMR to IMMS of SOURCE go to bit 0 on, or, with IMMS below IMMR,
 * bits 0 to IMMS go to bit WIDTH - IMMR on. */
static uint64_t inserted(uint64_t target, uint64_t source, unsigned immr,
                         unsigned imms, unsigned width)
{
    const unsigned count = imms >= immr ? imms - immr + 1 : imms + 1;
    const unsigned from = imms >= immr ? immr : 0;
    const unsigned to = imms >= immr ? 0 : width - immr;
    unsigned i;

    for (i = 0; i < count; i++) {
        target &= ~(1ULL << (to + i));
        target |= (source >> (from + i) & 1) << (to + i);
    }
    return width == 64 ? target : (uint32_t)target;
}

/* EXTR: WIDTH bits of HIGH:LOW from bit LSB on */
static uint64_t extracted(uint64_t high, uint64_t low, unsigned lsb,
                          unsigned width)
{
    uint64_t value = 0;
    unsigned i;

    for (i = 0; i < width; i++) {
        const uint64_t from = lsb + i < width ? low : high;

        value |= (from >> ((lsb + i) % width) & 1) << i;
    }
    return value;
}

static const uint64_t operands[][2] = {
    {0, UINT64_MAX},
    {UINT64_MAX, 0},
    {0x0123456789abcdef, 0xfedcba9876543210},
    {0x8000000080000001, 0x7ffffffe7fffffff},
    {0xa5c3f00f12345678, 0x5a3c0ff0edcba987},
};

/* CODE stores x2 after each instruction, x3 counts up. */
static void run(uc_engine *uc, const uint32_t *code, size_t count,
                const uint64_t *operand, uint64_t *results, size_t cases)
{
    uint64_t x3 = DATA;

    arm_write_words(uc, CODE, code, count);
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &operand[0]));
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &operand[1]));
    OK(uc_reg_write(uc, UC_ARM64_REG_X3, &x3));
    OK(uc_emu_start(uc, CODE, CODE + count * 4, 0, 0));
    OK(uc_mem_read(uc, DATA, results, cases * 8));
    for (size_t i = 0; i < cases; i++) {
        results[i] = LEINT64(results[i]);
    }
}

static void test_arm64_bfm(void)
{
    static uint32_t code[64 * 64 * 3];
    static uint64_t results[64 * 64];
    unsigned width, immr, imms;
    size_t i;

    for (width = 32; width <= 64; width += 32) {
        const uint32_t bfm = width == 64 ? 0xb3400022 : 0x33000022;
        size_t n = 0;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
        OK(uc_mem_map(uc, CODE, SIZE, UC_PROT_ALL));
        OK(uc_mem_map(uc, DATA, SIZE, UC_PROT_ALL));
        for (immr = 0; immr < width; immr++) {
            for (imms = 0; imms < width; imms++) {
                code[n++] = 0xaa0003e2;                    /* mov x2, x0 */
                code[n++] = bfm | immr << 16 | imms << 10; /* bfm x2, x1 */
                code[n++] = 0xf8008462; /* str x2, [x3], #8 */
            }
        }
        for (i = 0; i < sizeof(operands) / sizeof(operands[0]); i++) {
            run(uc, code, n, operands[i], results, (size_t)width * width);
            for (immr = 0; immr < width; immr++) {
                for (imms = 0; imms < width; imms++) {
                    const uint64_t got = results[immr * width + imms];
                    const uint64_t want = inserted(
                        operands[i][0], operands[i][1], immr, imms, width);

                    if (!TEST_CHECK(got == want)) {
                        TEST_MSG("bfm %u, #%u, #%u of %016llx and %016llx: "
                                 "%016llx, not %016llx",
                                 width, immr, imms,
                                 (unsigned long long)operands[i][0],
                                 (unsigned long long)operands[i][1],
                                 (unsigned long long)got,
                                 (unsigned long long)want);
                    }
                }
            }
        }
        OK(uc_close(uc));
    }
}

static void test_arm64_extr(void)
{
    uint32_t code[64 * 2];
    uint64_t results[64];
    unsigned width, lsb;
    size_t i;

    for (width = 32; width <= 64; width += 32) {
        const uint32_t extr = width == 64 ? 0x93c10002 : 0x13810002;
        size_t n = 0;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
        OK(uc_mem_map(uc, CODE, SIZE, UC_PROT_ALL));
        OK(uc_mem_map(uc, DATA, SIZE, UC_PROT_ALL));
        for (lsb = 0; lsb < width; lsb++) {
            code[n++] = extr | lsb << 10; /* extr x2, x0, x1, #lsb */
            code[n++] = 0xf8008462;       /* str x2, [x3], #8 */
        }
        for (i = 0; i < sizeof(operands) / sizeof(operands[0]); i++) {
            run(uc, code, n, operands[i], results, width);
            for (lsb = 0; lsb < width; lsb++) {
                const uint64_t want =
                    extracted(operands[i][0], operands[i][1], lsb, width);

                TEST_CHECK(results[lsb] == want);
                TEST_MSG("extr %u, #%u of %016llx and %016llx: %016llx, not "
                         "%016llx",
                         width, lsb, (unsigned long long)operands[i][0],
                         (unsigned long long)operands[i][1],
                         (unsigned long long)results[lsb],
                         (unsigned long long)want);
            }
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_arm64_bfm", test_arm64_bfm},
             {"test_arm64_extr", test_arm64_extr},
             {NULL, NULL}};
