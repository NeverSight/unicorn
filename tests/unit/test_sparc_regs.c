/* Modified by NeverD contributors, 2026-12-30: packed register buffers. */
/* Modified by NeverD contributors, 2026-12-30: packed window buffers. */
/* Original SPARC register access test, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_register_buffer.h"

static const uint64_t code_start = 0x10000;

/* Y, the floating-point registers, FSR, NPC, FCC and the condition codes
 * were in the register list but neither read nor written. */
static void test_sparc64_regs(void)
{
    static const uint8_t code[] = {
        0x85, 0xa0, 0x08, 0x21, /* fadds %f0, %f1, %f2 */
        0x8b, 0xa0, 0xc8, 0x43, /* faddd %f34, %f34, %f36 */
        0x91, 0x40, 0x00, 0x00, /* rd %y, %o0 */
        0x93, 0x40, 0x80, 0x00, /* rd %ccr, %o1 */
    };
    uc_engine *uc;
    uint32_t one = 0x3f800000, tiny = 0x30800000, f2 = 0, icc = 4, xcc = 8;
    uint32_t fcc2 = 2, got32 = 0;
    uint64_t two = 0x4000000000000000ULL, f36 = 0, y = 0x12345678, o = 0;
    uint64_t fsr = 0x80000000; /* round toward +infinity */
    uint64_t pstate = 0, fprs = 4;

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL)); /* 8 KB pages */
    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
    /* The FPU on: PSTATE.PEF and FPRS.FEF */
    OK(uc_reg_read(uc, UC_SPARC_REG_PSTATE, &pstate));
    pstate |= 0x10;
    OK(uc_reg_write(uc, UC_SPARC_REG_PSTATE, &pstate));
    OK(uc_reg_write(uc, UC_SPARC_REG_FPRS, &fprs));
    OK(uc_reg_write(uc, UC_SPARC_REG_F0, &one));
    OK(uc_reg_write(uc, UC_SPARC_REG_F1, &tiny));
    OK(uc_reg_write(uc, UC_SPARC_REG_F34, &two));
    OK(uc_reg_write(uc, UC_SPARC_REG_FSR, &fsr));
    OK(uc_reg_write(uc, UC_SPARC_REG_Y, &y));
    OK(uc_reg_write(uc, UC_SPARC_REG_ICC, &icc));
    OK(uc_reg_write(uc, UC_SPARC_REG_XCC, &xcc));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));

    OK(uc_reg_read(uc, UC_SPARC_REG_F2, &f2));
    TEST_CHECK(f2 == 0x3f800001);
    OK(uc_reg_read(uc, UC_SPARC_REG_F36, &f36));
    TEST_CHECK(f36 == 0x4010000000000000ULL);
    OK(uc_reg_read(uc, UC_SPARC_REG_O0, &o));
    TEST_CHECK(o == 0x12345678);
    OK(uc_reg_read(uc, UC_SPARC_REG_O1, &o));
    TEST_CHECK(o == 0x84);
    /* inexact accrued; the exact FADDD after it left no current one */
    OK(uc_reg_read(uc, UC_SPARC_REG_FSR, &fsr));
    TEST_CHECK((fsr & 0xc0000021ULL) == 0x80000020ULL);
    TEST_MSG("fsr %llx", (unsigned long long)fsr);
    OK(uc_reg_write(uc, UC_SPARC_REG_FCC2, &fcc2));
    OK(uc_reg_read(uc, UC_SPARC_REG_FSR, &fsr));
    TEST_CHECK(((fsr >> 34) & 3) == 2);
    OK(uc_reg_read(uc, UC_SPARC_REG_FCC2, &got32));
    TEST_CHECK(got32 == 2);
    OK(uc_reg_read(uc, UC_SPARC_REG_NPC, &o));
    TEST_CHECK(o == code_start + sizeof(code) + 4);
    OK(uc_close(uc));
}

static void test_sparc32_regs(void)
{
    static const uint8_t code[] = {
        0x85, 0xa0, 0x08, 0x21, /* fadds %f0, %f1, %f2 */
        0x91, 0x40, 0x00, 0x00, /* rd %y, %o0 */
        0x93, 0x48, 0x00, 0x00, /* rd %psr, %o1 */
    };
    uc_engine *uc;
    uint32_t one = 0x3f800000, tiny = 0x30800000, f2 = 0, icc = 0xa;
    uint32_t psr = 0, y = 0x87654321, o = 0, fsr = 0x40000000; /* to zero */

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
    OK(uc_reg_read(uc, UC_SPARC_REG_PSR, &psr));
    psr |= (1u << 12) | (1u << 7); /* EF: the FPU on; S: supervisor */
    OK(uc_reg_write(uc, UC_SPARC_REG_PSR, &psr));
    OK(uc_reg_write(uc, UC_SPARC_REG_F0, &one));
    OK(uc_reg_write(uc, UC_SPARC_REG_F1, &tiny));
    OK(uc_reg_write(uc, UC_SPARC_REG_FSR, &fsr));
    OK(uc_reg_write(uc, UC_SPARC_REG_Y, &y));
    OK(uc_reg_write(uc, UC_SPARC_REG_ICC, &icc));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));

    OK(uc_reg_read(uc, UC_SPARC_REG_F2, &f2));
    TEST_CHECK(f2 == 0x3f800000); /* rounded toward zero */
    OK(uc_reg_read(uc, UC_SPARC_REG_O0, &o));
    TEST_CHECK(o == 0x87654321);
    OK(uc_reg_read(uc, UC_SPARC_REG_O1, &o));
    TEST_CHECK(((o >> 20) & 0xf) == 0xa);
    OK(uc_reg_read(uc, UC_SPARC_REG_ICC, &o));
    TEST_CHECK(o == 0xa);
    OK(uc_reg_read(uc, UC_SPARC_REG_FSR, &fsr));
    TEST_CHECK((fsr & 0xc0000021u) == 0x40000021u);
    TEST_MSG("fsr %x", fsr);
    OK(uc_close(uc));
}

/* Give every window slot its own pattern. Keep the register buffers
 * one byte past an aligned address, including the two stack aliases. */
static void test_sparc_window_buffers(void)
{
    enum { Slots = 24 };
    const int modes[] = {UC_MODE_SPARC32, UC_MODE_SPARC64};
    const int groups[] = {UC_SPARC_REG_O0, UC_SPARC_REG_L0, UC_SPARC_REG_I0};
    union {
        uint64_t align;
        uint8_t bytes[sizeof(uint64_t) + 2];
    } src[Slots], dst[Slots];

    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_context *ctx;
        size_t width = m ? sizeof(uint64_t) : sizeof(uint32_t);
        int ids[Slots];
        const void *values[Slots];
        size_t sizes[Slots];

        OK(uc_open(UC_ARCH_SPARC, modes[m] | UC_MODE_BIG_ENDIAN, &uc));
        memset(src, 0x55, sizeof(src));
        memset(dst, 0x55, sizeof(dst));
        for (unsigned i = 0; i < Slots; ++i) {
            ids[i] = groups[i / 8] + i % 8;
            sizes[i] = width;
            values[i] = src[i].bytes + 1;
            for (unsigned j = 0; j < width; ++j) {
                src[i].bytes[1 + j] = (uint8_t)(0x81 + 5 * i + 9 * j);
            }
        }
        OK(uc_reg_write_batch2(uc, ids, values, sizes, Slots));
        OK(uc_context_alloc(uc, &ctx));
        OK(uc_context_save(uc, ctx));
        for (unsigned i = 0; i < Slots; ++i) {
            size_t size = sizeof(dst[i].bytes) - 1;

            OK(uc_context_reg_read2(ctx, ids[i], dst[i].bytes + 1, &size));
            TEST_CHECK(size == width && sizes[i] == width);
            TEST_CHECK(!memcmp(dst[i].bytes, src[i].bytes,
                               sizeof(src[i].bytes)));
        }
        OK(uc_context_free(ctx));
        OK(uc_close(uc));
    }
}

static void test_sparc_register_buffers(void)
{
    const uint32_t single = 0x89abcdef, cc = 13, pc32 = 0x2340;
    const uint64_t dbl = 0x123456789abcdef0ULL, pc64 = 0x100002340ULL;

    for (unsigned wide = 0; wide < 2; wide++) {
        const int mode = wide ? UC_MODE_SPARC64 : UC_MODE_SPARC32;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_SPARC, mode | UC_MODE_BIG_ENDIAN, &uc));
        check_register_buffer(uc, UC_SPARC_REG_F1, &single, sizeof(single));
        check_register_buffer(uc, UC_SPARC_REG_ICC, &cc, sizeof(cc));
        if (wide) {
            check_register_buffer(uc, UC_SPARC_REG_F62, &dbl, sizeof(dbl));
            check_register_buffer(uc, UC_SPARC_REG_PC, &pc64, sizeof(pc64));
        } else {
            check_register_buffer(uc, UC_SPARC_REG_PC, &pc32, sizeof(pc32));
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_sparc_register_buffers", test_sparc_register_buffers},
             {"test_sparc_window_buffers", test_sparc_window_buffers},
             {"test_sparc64_regs", test_sparc64_regs},
             {"test_sparc32_regs", test_sparc32_regs},
             {NULL, NULL}};
