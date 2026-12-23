/* Original SPARC V9 decoding, ASI and VIS regression tests, NeverD
 * contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
static const uint64_t data_start = 0x20000;

static uc_engine *open_sparc64(const uint8_t *code, size_t size)
{
    uc_engine *uc;
    uint64_t pstate = 0, fprs = 4;

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL)); /* 8 KB pages */
    OK(uc_mem_map(uc, data_start, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, code, size));
    /* The FPU on: PSTATE.PEF and FPRS.FEF */
    OK(uc_reg_read(uc, UC_SPARC_REG_PSTATE, &pstate));
    pstate |= 0x10;
    OK(uc_reg_write(uc, UC_SPARC_REG_PSTATE, &pstate));
    OK(uc_reg_write(uc, UC_SPARC_REG_FPRS, &fprs));
    return uc;
}

static uc_err run_one(const uint8_t insn[4])
{
    uc_engine *uc = open_sparc64(insn, 4);
    uc_err err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);

    OK(uc_close(uc));
    return err;
}

/* V9 reserves fields that V8 ignores. An encoding with one set is an
 * illegal instruction, as are LDQF without quad support on the
 * UltraSPARC III and register 15 writes other than SIR. */
static void test_sparc64_reserved_fields(void)
{
    static const uint8_t add_ok[4] = {0x86, 0x00, 0x40, 0x02};    /* add %g1, %g2, %g3 */
    static const uint8_t add_bit5[4] = {0x86, 0x00, 0x40, 0x22};  /* ... bit 5 set */
    static const uint8_t ldq[4] = {0xc1, 0x12, 0x00, 0x00};       /* ldq [%o0], %f0 */
    static const uint8_t sir[4] = {0x9f, 0x80, 0x20, 0x01};       /* sir 1 */
    static const uint8_t wr15[4] = {0x9f, 0x80, 0x60, 0x01};      /* wr %g1, 1, %asr15 */
    static const uint8_t fitod_rs1[4] = {0x85, 0xa0, 0x59, 0x01}; /* fitod, rs1 = 1 */
    static const uint8_t fone_rs1[4] = {0x85, 0xb0, 0x4f, 0xc0};  /* fone, rs1 = 1 */

    TEST_CHECK(run_one(add_ok) == UC_ERR_OK);
    TEST_CHECK(run_one(add_bit5) == UC_ERR_INSN_INVALID);
    TEST_CHECK(run_one(ldq) == UC_ERR_INSN_INVALID);
    TEST_CHECK(run_one(sir) == UC_ERR_OK);
    TEST_CHECK(run_one(wr15) == UC_ERR_INSN_INVALID);
    TEST_CHECK(run_one(fitod_rs1) == UC_ERR_INSN_INVALID);
    TEST_CHECK(run_one(fone_rs1) == UC_ERR_INSN_INVALID);
}

static void hook_trap(uc_engine *uc, uint32_t intno, void *user_data)
{
    *(uint32_t *)user_data = intno;
    uc_emu_stop(uc);
}

/* An ASI the processor does not define read as 0 with the D-MMU off; a
 * no-fault load with the D-MMU off raised a D-MMU miss even for mapped
 * memory. */
static void test_sparc64_asi_accesses(void)
{
    static const uint8_t lda_93[4] = {0xd2, 0x82, 0x12, 0x60}; /* lda [%o0] 0x93, %o1 */
    static const uint8_t ldxa_pnf[4] = {0xd2, 0xda, 0x10, 0x40}; /* ldxa [%o0] #ASI_PNF, %o1 */
    static const uint8_t value[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
    uc_engine *uc;
    uc_hook hook;
    uint32_t trap = 0;
    uint64_t o0 = data_start, o1 = 0x5555;

    uc = open_sparc64(lda_93, 4);
    OK(uc_mem_write(uc, data_start, value, sizeof(value)));
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    OK(uc_reg_write(uc, UC_SPARC_REG_O1, &o1));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, hook_trap, &trap, 1, 0));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK(trap == 0x32);
    TEST_MSG("trap %x", trap);
    OK(uc_reg_read(uc, UC_SPARC_REG_O1, &o1));
    TEST_CHECK(o1 == 0x5555);
    OK(uc_close(uc));

    uc = open_sparc64(ldxa_pnf, 4);
    OK(uc_mem_write(uc, data_start, value, sizeof(value)));
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_SPARC_REG_O1, &o1));
    TEST_CHECK(o1 == 0x0123456789abcdefULL);
    OK(uc_close(uc));

    /* unmapped memory is reported as for any other load */
    uc = open_sparc64(ldxa_pnf, 4);
    o0 = 0x40000;
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    TEST_CHECK(uc_emu_start(uc, code_start, code_start + 4, 0, 0) == UC_ERR_READ_UNMAPPED);
    OK(uc_close(uc));
}

/* SLL shifts all 64 bits of rs1 (SPARC V9 A.48); only SRL and SRA take
 * the low 32 bits. */
static void test_sparc64_sll_all_bits(void)
{
    static const uint8_t sll[4] = {0x93, 0x2a, 0x20, 0x08}; /* sll %o0, 8, %o1 */
    uc_engine *uc = open_sparc64(sll, 4);
    uint64_t o0 = 0x47bca476, o1 = 0;

    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_SPARC_REG_O1, &o1));
    TEST_CHECK(o1 == 0x47bca47600ULL);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_sparc64_reserved_fields", test_sparc64_reserved_fields},
             {"test_sparc64_asi_accesses", test_sparc64_asi_accesses},
             {"test_sparc64_sll_all_bits", test_sparc64_sll_all_bits},
             {NULL, NULL}};
