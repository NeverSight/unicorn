/* Original SPARC V9 decoding, ASI and VIS regression tests, NeverD
 * contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: check UltraSPARC III
 * nonfaulting loads with the data MMU enabled and disabled. */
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

/* Write and read double-precision %f0..%f30 through their single halves. */
static void write_d(uc_engine *uc, int even, uint64_t v)
{
    uint32_t hi = (uint32_t)(v >> 32), lo = (uint32_t)v;

    OK(uc_reg_write(uc, UC_SPARC_REG_F0 + even, &hi));
    OK(uc_reg_write(uc, UC_SPARC_REG_F0 + even + 1, &lo));
}

static uint64_t read_d(uc_engine *uc, int even)
{
    uint32_t hi = 0, lo = 0;

    OK(uc_reg_read(uc, UC_SPARC_REG_F0 + even, &hi));
    OK(uc_reg_read(uc, UC_SPARC_REG_F0 + even + 1, &lo));
    return ((uint64_t)hi << 32) | lo;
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

/* Read a D-MMU register using ldxa [%o0] ASI_DMMU, %o1. */
static uint64_t read_dmmu(uc_engine *uc, uint64_t pc, uint64_t offset)
{
    uint64_t value = 0;

    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &offset));
    OK(uc_emu_start(uc, pc, pc + 4, 0, 0));
    OK(uc_reg_read(uc, UC_SPARC_REG_O1, &value));
    return value;
}

static void count_data_reads(uc_engine *uc, uc_mem_type type, uint64_t address,
                             int size, int64_t value, void *user_data)
{
    unsigned *reads = user_data;

    ++*reads;
}

/* UltraSPARC III, implementation dependency 117. A nonfaulting load with
 * the D-MMU disabled traps even on mapped RAM. The application-provided
 * virtual TLB still reads that RAM. Exercise both on the same engine. */
static void test_sparc64_nonfaulting_disabled_dmmu(void)
{
    static const uint8_t code[] = {
        0xd2, 0xda, 0x10, 0x40, /* ldxa [%o0] ASI_PNF, %o1 */
        0xd2, 0xda, 0x10, 0x60, /* ldxa [%o0] ASI_SNF, %o1 */
        0xd2, 0xda, 0x11, 0x40, /* ldxa [%o0] ASI_PNFL, %o1 */
        0xd2, 0xda, 0x11, 0x60, /* ldxa [%o0] ASI_SNFL, %o1 */
        0xd2, 0xda, 0x0b, 0x00, /* ldxa [%o0] ASI_DMMU, %o1 */
    };
    static const uint8_t bytes[] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint64_t address = data_start + 0x128;
    const uint64_t read_pc = code_start + sizeof(code) - 4;
    const uint64_t priv = 4;
    uint32_t trap = 0;
    unsigned reads = 0;
    uc_engine *uc;
    uc_hook hook, read_hook;

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_SPARC64_SUN_ULTRASPARC_III));
    OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
    OK(uc_mem_write(uc, address, bytes, sizeof(bytes)));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, hook_trap, &trap, 1, 0));
    OK(uc_hook_add(uc, &read_hook, UC_HOOK_MEM_READ, count_data_reads, &reads,
                   address, address + sizeof(bytes) - 1));

    for (unsigned i = 0; i < 8; ++i) {
        const uint64_t pc = code_start + 4 * (i % 4);
        const uint64_t pstate = i < 4 ? 0 : priv;
        const uint64_t asi = (i & 2 ? 0x8a : 0x82) + (i & 1);
        /* NF, ASI, FT=2, E, context, PR, OW and FV (JPS1 table F-12). */
        const uint64_t status = (1ULL << 24) | (asi << 16) | (2 << 7) |
                                (1 << 6) | ((i & 1) << 4) | (pstate << 1) |
                                (i ? 2 : 0) | 1;
        uint64_t value = 0x5555, stopped = 0;

        TEST_CASE_("ASI 0x%x, PSTATE 0x%x", (unsigned)asi, (unsigned)pstate);
        trap = 0;
        reads = 0;
        OK(uc_ctl_tlb_mode(uc, UC_TLB_CPU));
        OK(uc_reg_write(uc, UC_SPARC_REG_PSTATE, &pstate));
        OK(uc_reg_write(uc, UC_SPARC_REG_O0, &address));
        OK(uc_reg_write(uc, UC_SPARC_REG_O1, &value));
        OK(uc_emu_start(uc, pc, pc + 4, 0, 0));
        TEST_CHECK(trap == 0x30);
        TEST_CHECK(reads == 0);
        OK(uc_reg_read(uc, UC_SPARC_REG_PC, &stopped));
        TEST_CHECK(stopped == pc);
        OK(uc_reg_read(uc, UC_SPARC_REG_O1, &value));
        TEST_CHECK(value == 0x5555);

        OK(uc_reg_write(uc, UC_SPARC_REG_PSTATE, &priv));
        TEST_CHECK(read_dmmu(uc, read_pc, 0x18) == status);
        TEST_CHECK(read_dmmu(uc, read_pc, 0x20) == address);
        TEST_CHECK((read_dmmu(uc, read_pc, 0x30) & ~0x1fffULL) == data_start);

        trap = 0;
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_reg_write(uc, UC_SPARC_REG_PSTATE, &pstate));
        OK(uc_reg_write(uc, UC_SPARC_REG_O0, &address));
        OK(uc_emu_start(uc, pc, pc + 4, 0, 0));
        TEST_CHECK(trap == 0);
        TEST_CHECK(reads == 1);
        OK(uc_reg_read(uc, UC_SPARC_REG_O1, &value));
        TEST_CHECK(value ==
                   (asi & 8 ? 0x0807060504030201ULL : 0x0102030405060708ULL));
    }
    OK(uc_close(uc));
}

/* Set the D-MMU tag, insert the TTE and enable the D-MMU with three
 * privileged stores. The next load uses the secondary context. */
static void store_asi(uc_engine *uc, uint64_t pc, uint64_t offset,
                      uint64_t value)
{
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &offset));
    OK(uc_reg_write(uc, UC_SPARC_REG_O1, &value));
    OK(uc_emu_start(uc, pc, pc + 4, 0, 0));
}

static void test_sparc64_nonfaulting_tte(void)
{
    static const uint8_t code[] = {
        0xd2, 0xf2, 0x0b, 0x00, /* stxa %o1, [%o0] ASI_DMMU */
        0xd2, 0xf2, 0x0b, 0x80, /* stxa %o1, [%o0] ASI_DTLB_DATA_IN */
        0xd2, 0xf2, 0x08, 0xa0, /* stxa %o1, [%o0] ASI_LSU_CONTROL */
        0xd2, 0xda, 0x11, 0x60, /* ldxa [%o0] ASI_SNFL, %o1 */
        0xd2, 0xda, 0x11, 0x20, /* ldxa [%o0] ASI_SL, %o1 */
        0xd2, 0xda, 0x0b, 0x00, /* ldxa [%o0] ASI_DMMU, %o1 */
    };
    static const uint8_t bytes[] = {1, 2, 3, 4, 5, 6, 7, 8};
    static const uint8_t virt[] = {9, 10, 11, 12, 13, 14, 15, 16};
    const uint64_t page = data_start + 0x4000;
    const uint64_t offset = 0x128, address = page + offset;
    const uint64_t priv = 4, context = 0xe4;
    const uint64_t valid = 1ULL << 63, nfo = 1ULL << 60, invert = 1ULL << 59;
    const uint64_t side_effect = 8;
    const uint64_t attributes[] = {nfo, nfo | invert, side_effect};

    for (unsigned i = 0; i < sizeof(attributes) / sizeof(attributes[0]); ++i) {
        const uint64_t attr = attributes[i];
        const uint64_t tte = valid | data_start | attr;
        const uint64_t nf_pc = code_start + 12, read_pc = code_start + 20;
        uint64_t value = 0x5555;
        uint32_t trap = 0;
        unsigned reads = 0;
        uc_engine *uc;
        uc_hook hook, read_hook;

        TEST_CASE_("TTE.NFO=%d, TTE.IE=%d, TTE.E=%d", !!(attr & nfo),
                   !!(attr & invert), !!(attr & side_effect));
        OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_SPARC64_SUN_ULTRASPARC_III));
        OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
        OK(uc_mem_map(uc, data_start, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_map(uc, page, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, code_start, code, sizeof(code)));
        OK(uc_mem_write(uc, data_start + offset, bytes, sizeof(bytes)));
        OK(uc_mem_write(uc, address, virt, sizeof(virt)));
        OK(uc_reg_write(uc, UC_SPARC_REG_PSTATE, &priv));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, hook_trap, &trap, 1, 0));
        OK(uc_hook_add(uc, &read_hook, UC_HOOK_MEM_READ, count_data_reads,
                       &reads, data_start + offset, data_start + offset + 7));
        store_asi(uc, code_start, 0x10, context);
        store_asi(uc, code_start, 0x30, page | context);
        store_asi(uc, code_start + 4, 0, tte);
        store_asi(uc, code_start + 8, 0, 8);
        TEST_ASSERT(trap == 0);

        OK(uc_reg_write(uc, UC_SPARC_REG_O0, &address));
        OK(uc_reg_write(uc, UC_SPARC_REG_O1, &value));
        OK(uc_emu_start(uc, nf_pc, nf_pc + 4, 0, 0));
        OK(uc_reg_read(uc, UC_SPARC_REG_O1, &value));
        if (attr & nfo) {
            TEST_CHECK(trap == 0);
            TEST_CHECK(reads == 1);
            TEST_CHECK(value == (attr & invert ? 0x0102030405060708ULL
                                               : 0x0807060504030201ULL));
            /* The successful load must not grant ordinary read access. */
            trap = 0;
            OK(uc_emu_start(uc, nf_pc + 4, nf_pc + 8, 0, 0));
            TEST_CHECK(trap == 0x30);
            TEST_CHECK(reads == 1);
            TEST_CHECK(((read_dmmu(uc, read_pc, 0x18) >> 7) & 0x1f) == 0x10);
        } else {
            TEST_CHECK(trap == 0x30);
            TEST_CHECK(reads == 0);
            TEST_CHECK(value == 0x5555);
            /* NF, ASI_SNFL, FT=2, E, secondary, privileged and valid. */
            TEST_CHECK(read_dmmu(uc, read_pc, 0x18) == 0x018b0159);
            TEST_CHECK(read_dmmu(uc, read_pc, 0x20) == address);
        }

        /* The virtual TLB uses the application's mapping even while the
         * guest D-MMU is enabled. No TTE permissions or inversion apply. */
        trap = 0;
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_reg_write(uc, UC_SPARC_REG_O0, &address));
        OK(uc_emu_start(uc, nf_pc, nf_pc + 4, 0, 0));
        TEST_CHECK(trap == 0);
        OK(uc_reg_read(uc, UC_SPARC_REG_O1, &value));
        TEST_CHECK(value == 0x100f0e0d0c0b0a09ULL);
        OK(uc_close(uc));
    }
}

/* A floating-point load through a twin ASI, which only ldda and stda
 * use, checks its alignment and then raises the data access trap. */
static void test_sparc64_fp_twin_asi_loads(void)
{
    static const struct {
        uint8_t insn[4];
        uint64_t offset;
        uint32_t trap;
    } cases[] = {
        {{0xc1, 0x9a, 0x1c, 0x40}, 4, 0x34}, /* ldda [%o0] 0xe2, %f0 */
        {{0xc1, 0x9a, 0x1c, 0x40}, 0, 0x32},
        {{0xc3, 0x82, 0x1c, 0x40}, 2, 0x34}, /* lda [%o0] 0xe2, %f1 */
        {{0xc3, 0x82, 0x1c, 0x40}, 0, 0x32},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_sparc64(cases[i].insn, 4);
        uc_hook hook;
        uint32_t trap = 0;
        uint64_t o0 = data_start + cases[i].offset;

        OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, hook_trap, &trap, 1, 0));
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        TEST_CHECK(trap == cases[i].trap);
        TEST_MSG("case %u: trap %x", (unsigned)i, trap);
        OK(uc_close(uc));
    }
}

/* FPSUB16 computed rs2 - rs1, and the partitioned compares were
 * unsigned. */
static void test_sparc64_vis_partitioned(void)
{
    static const uint8_t code[] = {
        0x89, 0xb0, 0x0a, 0x82, /* fpsub16 %f0, %f2, %f4 */
        0x91, 0xb0, 0x05, 0x02, /* fcmpgt16 %f0, %f2, %o0 */
    };
    uc_engine *uc = open_sparc64(code, sizeof(code));
    uint64_t o0 = 0;

    write_d(uc, 0, 0x7fff800000010005ULL);
    write_d(uc, 2, 0x00000000ffff0007ULL);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    TEST_CHECK(read_d(uc, 4) == 0x7fff80000002fffeULL);
    TEST_MSG("f4 %llx", (unsigned long long)read_d(uc, 4));
    /* signed: 0x7fff > 0 and 1 > -1; 0x8000 and 5 are not greater */
    OK(uc_reg_read(uc, UC_SPARC_REG_O0, &o0));
    TEST_CHECK(o0 == 0xa);
    TEST_MSG("o0 %llx", (unsigned long long)o0);
    OK(uc_close(uc));
}

/* EDGE cleared the low bits of both source registers and applied the
 * right edge only when the addresses were in different blocks. */
static void test_sparc64_vis_edge(void)
{
    static const uint8_t edge8[4] = {0x95, 0xb2, 0x00, 0x09}; /* edge8 %o0, %o1, %o2 */
    static const struct {
        uint64_t s1, s2, mask;
    } cases[] = {
        {0x1003, 0x1005, 0x1c}, /* one block: both edges */
        {0x1003, 0x1010, 0x1f}, /* different blocks: the left edge */
        {0x0000, 0x0000, 0x80},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_sparc64(edge8, 4);
        uint64_t o0 = cases[i].s1, o1 = cases[i].s2, o2 = 0;

        OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
        OK(uc_reg_write(uc, UC_SPARC_REG_O1, &o1));
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        OK(uc_reg_read(uc, UC_SPARC_REG_O0, &o0));
        OK(uc_reg_read(uc, UC_SPARC_REG_O1, &o1));
        OK(uc_reg_read(uc, UC_SPARC_REG_O2, &o2));
        TEST_CHECK(o0 == cases[i].s1 && o1 == cases[i].s2);
        TEST_CHECK(o2 == cases[i].mask);
        TEST_MSG("case %u: %llx", (unsigned)i, (unsigned long long)o2);
        OK(uc_close(uc));
    }
}

/* ARRAY8 used all of R[rs2] as the size and took the upper X field in the
 * wrong bit order, which leaked rs1 bits 17:16 even for size 0. */
static void test_sparc64_vis_array(void)
{
    static const uint8_t array8[4] = {0x95, 0xb2, 0x02, 0x09}; /* array8 %o0, %o1, %o2 */
    static const struct {
        uint64_t size, result;
    } cases[] = {
        {0, 0x1e3},
        {6, 0x3e01e3}, /* treated as 5 */
        {5, 0x3e01e3},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_sparc64(array8, 4);
        uint64_t o0 = 0x7ffULL << 11, o1 = cases[i].size, o2 = 0;

        OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
        OK(uc_reg_write(uc, UC_SPARC_REG_O1, &o1));
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        OK(uc_reg_read(uc, UC_SPARC_REG_O2, &o2));
        TEST_CHECK(o2 == cases[i].result);
        TEST_MSG("size %u: %llx", (unsigned)cases[i].size, (unsigned long long)o2);
        OK(uc_close(uc));
    }
}

/* The 8x16 multiplies, FPMERGE and FEXPAND read their single-precision
 * sources as doubles, and AU and AL used the opposite halves of rs2. */
static void test_sparc64_vis_single_sources(void)
{
    static const struct {
        uint8_t insn[4];
        uint64_t result;
    } cases[] = {
        {{0x89, 0xb0, 0x46, 0x63}, 0x0010002000400080ULL}, /* fmul8x16au %f1, %f3, %f4 */
        {{0x89, 0xb0, 0x46, 0xa3}, 0xfff0ffe0ffc0ff80ULL}, /* fmul8x16al %f1, %f3, %f4 */
        {{0x89, 0xb0, 0x09, 0xa1}, 0x0100020004000800ULL}, /* fexpand %f1, %f4 */
        {{0x89, 0xb0, 0x49, 0x63}, 0x1001200040ff8000ULL}, /* fpmerge %f1, %f3, %f4 */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_sparc64(cases[i].insn, 4);
        uint32_t f1 = 0x10204080, f3 = 0x0100ff00; /* 256 above, -256 below */

        write_d(uc, 0, 0x5a5a5a5a00000000ULL);
        write_d(uc, 2, 0xa5a5a5a500000000ULL);
        OK(uc_reg_write(uc, UC_SPARC_REG_F1, &f1));
        OK(uc_reg_write(uc, UC_SPARC_REG_F3, &f3));
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        TEST_CHECK(read_d(uc, 4) == cases[i].result);
        TEST_MSG("case %u: %llx", (unsigned)i, (unsigned long long)read_d(uc, 4));
        OK(uc_close(uc));
    }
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
             {"test_sparc64_nonfaulting_disabled_dmmu",
              test_sparc64_nonfaulting_disabled_dmmu},
             {"test_sparc64_nonfaulting_tte", test_sparc64_nonfaulting_tte},
             {"test_sparc64_fp_twin_asi_loads", test_sparc64_fp_twin_asi_loads},
             {"test_sparc64_vis_partitioned", test_sparc64_vis_partitioned},
             {"test_sparc64_vis_edge", test_sparc64_vis_edge},
             {"test_sparc64_vis_array", test_sparc64_vis_array},
             {"test_sparc64_vis_single_sources", test_sparc64_vis_single_sources},
             {"test_sparc64_sll_all_bits", test_sparc64_sll_all_bits},
             {NULL, NULL}};
