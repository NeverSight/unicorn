/* Original m68k operand and instruction set tests, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
static const uint32_t data_addr = 0x20100;
static int last_intno;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    last_intno = (int)intno;
    OK(uc_emu_stop(uc));
}

/* Runs one instruction in user mode with A0 and A1 pointing at data and D0
 * and D1 set; returns the interrupt number raised, or -1. */
static int run_one(int model, const uint16_t *words, size_t n, uint32_t *d,
                   uint32_t *a, uc_engine **out)
{
    uc_engine *uc;
    uc_hook hook;
    uint8_t code[16] = {0};
    uint32_t sr = 0, sp = 0x21000;
    static const int dregs[2] = {UC_M68K_REG_D0, UC_M68K_REG_D1};
    static const int aregs[2] = {UC_M68K_REG_A0, UC_M68K_REG_A1};

    for (size_t i = 0; i < n; i++) {
        code[2 * i] = words[i] >> 8;
        code[2 * i + 1] = words[i] & 0xff;
    }
    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
    OK(uc_reg_write(uc, UC_M68K_REG_A7, &sp));
    for (int i = 0; i < 2; i++) {
        uint32_t dv = d ? d[i] : 0, av = a ? a[i] : data_addr;

        OK(uc_reg_write(uc, dregs[i], &dv));
        OK(uc_reg_write(uc, aregs[i], &av));
    }
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    last_intno = -1;
    OK(uc_emu_start(uc, code_start, code_start + 2 * n, 0, 1));
    for (int i = 0; i < 2; i++) {
        if (d) {
            OK(uc_reg_read(uc, dregs[i], &d[i]));
        }
        if (a) {
            OK(uc_reg_read(uc, aregs[i], &a[i]));
        }
    }
    if (out) {
        *out = uc;
    } else {
        OK(uc_close(uc));
    }
    return last_intno;
}

/* Operands an instruction does not take made words the processor rejects
 * run as instructions: address registers as data, (An)+ and -(An) for
 * LEA and jumps, PC-relative destinations. They are illegal instructions
 * (4); the valid neighbours still run. */
static void test_m68k_operand_classes(void)
{
    static const struct {
        int model;
        uint16_t words[3];
        size_t n;
        int intno;
    } cases[] = {
        {UC_CPU_M68K_M68040, {0x0008, 0x0001}, 2, 4},         /* ori.b #1, %a0 */
        {UC_CPU_M68K_M68040, {0x003c, 0x0001}, 2, -1},        /* ori #1, %ccr */
        {UC_CPU_M68K_M68040, {0x00bc, 0, 1}, 3, 4},           /* ori.l #1, #imm */
        {UC_CPU_M68K_M68040, {0x4408}, 1, 4},                 /* neg.b %a0 */
        {UC_CPU_M68K_M68040, {0x1008}, 1, 4},                 /* move.b %a0, %d0 */
        {UC_CPU_M68K_M68040, {0x3008}, 1, -1},                /* move.w %a0, %d0 */
        {UC_CPU_M68K_M68040, {0x1240}, 1, 4},                 /* movea.b %d0, %a1 */
        {UC_CPU_M68K_M68040, {0x2240}, 1, -1},                /* movea.l %d0, %a1 */
        {UC_CPU_M68K_M68040, {0x43d8}, 1, 4},                 /* lea (%a0)+, %a1 */
        {UC_CPU_M68K_M68040, {0x4ee0}, 1, 4},                 /* jmp -(%a0) */
        {UC_CPU_M68K_M68040, {0x4878, 0x0100}, 2, -1},        /* pea 0x100.w */
        {UC_CPU_M68K_M68040, {0x48fa, 0x0001, 0x0010}, 3, 4}, /* movem.l %d0, (16,%pc) */
        {UC_CPU_M68K_M68040, {0x4cd8, 0x0001}, 2, -1},        /* movem.l (%a0)+, %d0 */
        {UC_CPU_M68K_M68040, {0x4a08}, 1, 4},                 /* tst.b %a0 */
        {UC_CPU_M68K_M68040, {0x4a48}, 1, -1},                /* tst.w %a0 */
        {UC_CPU_M68K_M68000, {0x4a48}, 1, 4},                 /* not on the 68000 */
        {UC_CPU_M68K_M68040, {0x0c7a, 0x0001, 0x0010}, 3, -1},/* cmpi.w #1, (16,%pc) */
        {UC_CPU_M68K_M68000, {0x0c7a, 0x0001, 0x0010}, 3, 4},
        {UC_CPU_M68K_M68040, {0xe0c0}, 1, 4},                 /* asr.w of %d0 */
        {UC_CPU_M68K_M68040, {0xe0d0}, 1, -1},                /* asr.w (%a0) */
        {UC_CPU_M68K_M68040, {0xc180}, 1, 4},                 /* exg opmode 10000 */
        {UC_CPU_M68K_M68040, {0x80c8}, 1, 4},                 /* divu.w %a0, %d0 */
        {UC_CPU_M68K_M68040, {0x083c, 0x0001, 0x00ff}, 3, 4}, /* btst #1, #imm */
        {UC_CPU_M68K_M68040, {0x013c, 0x00ff}, 2, -1},        /* btst %d0, #imm */
        {UC_CPU_M68K_M68040, {0x0afa, 0x0000, 0x0010}, 3, 4}, /* cas.b (16,%pc) */
        {UC_CPU_M68K_M68040, {0xeefa, 0x0008, 0x0010}, 3, 4}, /* bfset (16,%pc) */
        {UC_CPU_M68K_M68040, {0xe8fa, 0x0008, 0x0010}, 3, -1},/* bftst (16,%pc) */
        {UC_CPU_M68K_M68040, {0xd088}, 1, -1},                /* add.l %a0, %d0 */
        {UC_CPU_M68K_M68040, {0x5248}, 1, -1},                /* addq.w #1, %a0 */
        {UC_CPU_M68K_M68040, {0x5208}, 1, 4},                 /* addq.b #1, %a0 */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int intno = run_one(cases[i].model, cases[i].words, cases[i].n, NULL,
                            NULL, NULL);

        TEST_CHECK(intno == cases[i].intno);
        TEST_MSG("case %u (%04x): intno %d", (unsigned)i, cases[i].words[0],
                 intno);
    }
}

/* The 68000 ran instructions of the 68010 and 68020: MOVES, MOVEC, MOVE
 * from CCR, LINK.L, EXTB.L, and with a size field of 11 the immediate
 * instructions, as byte operations. CHK2 and CMP2 of words and long words
 * were illegal on the 68020 and later. */
static void test_m68k_model_instructions(void)
{
    static const struct {
        int model;
        uint16_t words[3];
        size_t n;
        int intno;
    } cases[] = {
        {UC_CPU_M68K_M68000, {0x0e10, 0x0000}, 2, 4},         /* moves.b (%a0), %d0 */
        {UC_CPU_M68K_M68040, {0x0e10, 0x0000}, 2, 8},         /* privileged */
        {UC_CPU_M68K_M68000, {0x4e7a, 0x0801}, 2, 4},         /* movec %vbr, %d0 */
        {UC_CPU_M68K_M68040, {0x4e7a, 0x0801}, 2, 8},
        {UC_CPU_M68K_M68000, {0x42c0}, 1, 4},                 /* move %ccr, %d0 */
        {UC_CPU_M68K_M68040, {0x42c0}, 1, -1},
        {UC_CPU_M68K_M68000, {0x4808, 0, 0}, 3, 4},           /* link.l %a0, #0 */
        {UC_CPU_M68K_M68040, {0x4808, 0, 0}, 3, -1},
        {UC_CPU_M68K_M68000, {0x49c0}, 1, 4},                 /* extb.l %d0 */
        {UC_CPU_M68K_M68040, {0x49c0}, 1, -1},
        {UC_CPU_M68K_M68000, {0x00c0, 0x0000}, 2, 4},         /* size 11 of ori */
        {UC_CPU_M68K_M68000, {0x0ac0, 0x0000}, 2, 4},         /* of eori */
        {UC_CPU_M68K_M68000, {0x0cc0, 0x0000}, 2, 4},         /* of cmpi */
        {UC_CPU_M68K_M68040, {0x02d0, 0x1000}, 2, -1},        /* cmp2.w (%a0), %d1 */
        {UC_CPU_M68K_M68040, {0x04d0, 0x1000}, 2, -1},        /* cmp2.l (%a0), %d1 */
        {UC_CPU_M68K_M68000, {0x8140, 0x0000}, 2, 4},         /* pack */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int intno = run_one(cases[i].model, cases[i].words, cases[i].n, NULL,
                            NULL, NULL);

        TEST_CHECK(intno == cases[i].intno);
        TEST_MSG("case %u (%04x): intno %d", (unsigned)i, cases[i].words[0],
                 intno);
    }
}

/* PACK and UNPK ran as OR. */
static void test_m68k_pack_unpk(void)
{
    uc_engine *uc;
    uint32_t d[2], a[2], ccr = 0;
    uint8_t mem[2];
    static const uint8_t digits[2] = {0x31, 0x32}; /* "12" */
    static const uint16_t pack_reg[] = {0x8340, 0xcfd0};   /* pack %d0, %d1, #-0x3030 */
    static const uint16_t unpk_reg[] = {0x8380, 0x3030};   /* unpk %d0, %d1, #0x3030 */
    static const uint16_t pack_mem[] = {0x8348, 0xcfd0};   /* pack -(%a0), -(%a1), #-0x3030 */
    static const uint16_t unpk_mem[] = {0x8388, 0x3030};   /* unpk -(%a0), -(%a1), #0x3030 */

    d[0] = 0x3132;
    d[1] = 0xaabbccdd;
    TEST_CHECK(run_one(UC_CPU_M68K_M68040, pack_reg, 2, d, NULL, &uc) == -1);
    TEST_CHECK(d[1] == 0xaabbcc12);
    TEST_MSG("pack: d1 %x", d[1]);
    OK(uc_reg_read(uc, UC_M68K_REG_SR, &ccr));
    TEST_CHECK((ccr & 0x1f) == 0);
    OK(uc_close(uc));

    d[0] = 0x12;
    d[1] = 0xaabbccdd;
    TEST_CHECK(run_one(UC_CPU_M68K_M68040, unpk_reg, 2, d, NULL, NULL) == -1);
    TEST_CHECK(d[1] == 0xaabb3132);
    TEST_MSG("unpk: d1 %x", d[1]);

    /* "12" at data_addr; A0 just past it */
    a[0] = data_addr + 2;
    a[1] = data_addr + 0x10;
    {
        uc_engine *u2;
        uc_hook hook;
        uint8_t code[4] = {pack_mem[0] >> 8, pack_mem[0] & 0xff,
                           pack_mem[1] >> 8, pack_mem[1] & 0xff};
        uint32_t sr = 0, sp = 0x21000;

        OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &u2));
        OK(uc_ctl_set_cpu_model(u2, UC_CPU_M68K_M68040));
        OK(uc_mem_map(u2, code_start, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(u2, 0x20000, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(u2, code_start, code, sizeof(code)));
        OK(uc_mem_write(u2, data_addr, digits, sizeof(digits)));
        OK(uc_reg_write(u2, UC_M68K_REG_SR, &sr));
        OK(uc_reg_write(u2, UC_M68K_REG_A7, &sp));
        OK(uc_reg_write(u2, UC_M68K_REG_A0, &a[0]));
        OK(uc_reg_write(u2, UC_M68K_REG_A1, &a[1]));
        OK(uc_hook_add(u2, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
        last_intno = -1;
        OK(uc_emu_start(u2, code_start, code_start + 4, 0, 1));
        TEST_CHECK(last_intno == -1);
        OK(uc_reg_read(u2, UC_M68K_REG_A0, &a[0]));
        OK(uc_reg_read(u2, UC_M68K_REG_A1, &a[1]));
        OK(uc_mem_read(u2, data_addr + 0xf, mem, 1));
        TEST_CHECK(a[0] == data_addr && a[1] == data_addr + 0xf);
        TEST_CHECK(mem[0] == 0x12);
        TEST_MSG("pack -(a0),-(a1): a0 %x a1 %x byte %02x", a[0], a[1], mem[0]);

        /* unpk the byte back: A0 just past it, A1 past a free word */
        code[0] = unpk_mem[0] >> 8;
        code[1] = unpk_mem[0] & 0xff;
        code[2] = unpk_mem[1] >> 8;
        code[3] = unpk_mem[1] & 0xff;
        OK(uc_mem_write(u2, code_start, code, sizeof(code)));
        a[0] = data_addr + 0x10;
        a[1] = data_addr + 0x22;
        OK(uc_reg_write(u2, UC_M68K_REG_SR, &sr));
        OK(uc_reg_write(u2, UC_M68K_REG_A0, &a[0]));
        OK(uc_reg_write(u2, UC_M68K_REG_A1, &a[1]));
        last_intno = -1;
        OK(uc_emu_start(u2, code_start, code_start + 4, 0, 1));
        TEST_CHECK(last_intno == -1);
        OK(uc_reg_read(u2, UC_M68K_REG_A0, &a[0]));
        OK(uc_reg_read(u2, UC_M68K_REG_A1, &a[1]));
        OK(uc_mem_read(u2, data_addr + 0x20, mem, 2));
        TEST_CHECK(a[0] == data_addr + 0xf && a[1] == data_addr + 0x20);
        TEST_CHECK(mem[0] == 0x31 && mem[1] == 0x32);
        TEST_MSG("unpk -(a0),-(a1): a0 %x a1 %x bytes %02x %02x", a[0], a[1],
                 mem[0], mem[1]);
        OK(uc_close(u2));
    }
}

/* The 68000 knows no scale and no full format of an index, and takes no
 * notice of the bits that select them. */
static void test_m68k_index_bits_of_68000(void)
{
    /* move.b (4,%a0,%d0.w),%d1 with each value of bits 10 to 8 */
    static const uint8_t bytes[] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
                                    0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc};

    for (uint16_t bits = 0; bits < 8; bits++) {
        const uint16_t code[] = {0x1230, (uint16_t)(bits << 8 | 4)};
        uint8_t raw[4] = {code[0] >> 8, code[0] & 0xff, code[1] >> 8,
                          code[1] & 0xff};
        uint32_t d0 = 2, d1 = 0, a0 = (uint32_t)data_addr;
        uint32_t sr = 0;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68000));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, 0x20000, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, code_start, raw, sizeof(raw)));
        OK(uc_mem_write(uc, data_addr, bytes, sizeof(bytes)));
        OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
        OK(uc_reg_write(uc, UC_M68K_REG_D0, &d0));
        OK(uc_reg_write(uc, UC_M68K_REG_A0, &a0));
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        OK(uc_reg_read(uc, UC_M68K_REG_D1, &d1));
        TEST_CHECK(d1 == 0x77);
        TEST_MSG("bits %d: d1 is %x", bits, d1);
        OK(uc_close(uc));
    }
}

/* The high byte of the word with a bit number is not looked at. */
static void test_m68k_bit_number_word(void)
{
    static const int models[] = {UC_CPU_M68K_M68000, UC_CPU_M68K_M68020,
                                 UC_CPU_M68K_M68030, UC_CPU_M68K_M68040,
                                 UC_CPU_M68K_M68060};

    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        for (uint32_t high = 0; high < 0x10000; high += 0x1100) {
            const uint16_t bset[] = {0x08c0, (uint16_t)(high | 0x25)};
            uint32_t d[2] = {0, 0};
            int intno = run_one(models[i], bset, 2, d, NULL, NULL);

            TEST_CHECK(intno == -1 && d[0] == 0x20);
            TEST_MSG("model %d, word %04x: interrupt %d, d0 is %x", models[i],
                     bset[1], intno, d[0]);
        }
    }
}

/* A product of 64 bits into one register: the 68020 and the 68030 leave its
 * high half there, the 68040 the low one. */
static void test_m68k_product_into_one_register(void)
{
    static const struct {
        int model;
        uint32_t signed_product, unsigned_product;
    } cases[] = {
        {UC_CPU_M68K_M68020, 0xffffffff, 1},
        {UC_CPU_M68K_M68030, 0xffffffff, 1},
        {UC_CPU_M68K_M68040, 0xfffffffe, 0xfffffffe},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int sign = 0; sign < 2; sign++) {
            /* mulu.l %d0,%d1:%d1 or muls.l */
            const uint16_t code[] = {0x4c00, (uint16_t)(0x1401 | sign << 11)};
            const uint32_t want =
                sign ? cases[i].signed_product : cases[i].unsigned_product;
            uint32_t d[2] = {2, 0xffffffff}, sr = 0;
            uc_engine *uc;

            TEST_CHECK(run_one(cases[i].model, code, 2, d, NULL, &uc) == -1);
            TEST_CHECK(d[1] == want);
            TEST_MSG("model %d, signed %d: d1 is %x", cases[i].model, sign,
                     d[1]);
            /* The flags are those of the 64 bits. */
            OK(uc_reg_read(uc, UC_M68K_REG_SR, &sr));
            TEST_CHECK((sr & 0xf) == (sign ? 8 : 0));
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_m68k_operand_classes", test_m68k_operand_classes},
             {"test_m68k_model_instructions", test_m68k_model_instructions},
             {"test_m68k_pack_unpk", test_m68k_pack_unpk},
             {"test_m68k_index_bits_of_68000", test_m68k_index_bits_of_68000},
             {"test_m68k_bit_number_word", test_m68k_bit_number_word},
             {"test_m68k_product_into_one_register",
              test_m68k_product_into_one_register},
             {NULL, NULL}};
