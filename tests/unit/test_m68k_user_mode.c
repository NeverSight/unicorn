/* Original m68k user-mode instruction tests, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
static const uint64_t stack_top = 0x21000;
static int last_intno;
static uint32_t trap_pc;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    last_intno = (int)intno;
    OK(uc_reg_read(uc, UC_M68K_REG_PC, &trap_pc));
    OK(uc_emu_stop(uc));
}

/* Runs the code in user mode with the given CCR; returns the interrupt
 * number raised, or -1. */
static int run_user(int model, const uint16_t *words, size_t n, uint32_t ccr,
                    uc_engine **out)
{
    uc_engine *uc;
    uc_hook hook;
    uint8_t code[32];
    uint32_t sr = ccr, sp = (uint32_t)stack_top;

    for (size_t i = 0; i < n; i++) {
        code[2 * i] = words[i] >> 8;
        code[2 * i + 1] = words[i] & 0xff;
    }
    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, code, 2 * n));
    /* user mode first: SR selects the stack pointer a7 names */
    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
    OK(uc_reg_write(uc, UC_M68K_REG_A7, &sp));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    last_intno = -1;
    OK(uc_emu_start(uc, code_start, code_start + 2 * n, 0, 0));
    if (out) {
        *out = uc;
    } else {
        OK(uc_close(uc));
    }
    return last_intno;
}

/* MOVE from SR is privileged from the 68010 on; it ran in user mode on
 * every 680x0 model. */
static void test_m68k_move_from_sr_privilege(void)
{
    static const uint16_t move_sr_d0[] = {0x40c0}; /* move %sr, %d0 */
    uc_engine *uc;
    uint32_t d0 = 0;

    TEST_CHECK(run_user(UC_CPU_M68K_M68040, move_sr_d0, 1, 0x1f, NULL) == 8);
    TEST_CHECK(run_user(UC_CPU_M68K_M68020, move_sr_d0, 1, 0x1f, NULL) == 8);
    TEST_CHECK(run_user(UC_CPU_M68K_CFV4E, move_sr_d0, 1, 0x1f, NULL) == 8);
    TEST_CHECK(run_user(UC_CPU_M68K_M68000, move_sr_d0, 1, 0x1f, &uc) == -1);
    OK(uc_reg_read(uc, UC_M68K_REG_D0, &d0));
    TEST_CHECK((d0 & 0xffff) == 0x1f);
    OK(uc_close(uc));
}

/* TRAPV, TRAPcc and TPF were illegal instructions; the immediate forms of
 * TRAPcc ran as Scc with an invalid operand, taking the wrong length. The
 * trap exception, number 7, reports the PC of the next instruction. */
static void test_m68k_trapcc(void)
{
    static const struct {
        int model;
        uint16_t words[3];
        size_t n;
        uint32_t ccr;
        int intno;
    } cases[] = {
        {UC_CPU_M68K_M68040, {0x4e76}, 1, 0x02, 7},                  /* trapv, V set */
        {UC_CPU_M68K_M68040, {0x4e76}, 1, 0x00, -1},                 /* trapv, V clear */
        {UC_CPU_M68K_M68000, {0x4e76}, 1, 0x02, 7},
        {UC_CPU_M68K_M68040, {0x57fa, 0x1234}, 2, 0x04, 7},          /* trapeq.w, Z set */
        {UC_CPU_M68K_M68040, {0x57fa, 0x1234}, 2, 0x00, -1},         /* trapeq.w, Z clear */
        {UC_CPU_M68K_M68040, {0x57fb, 0x1234, 0x5678}, 3, 0x04, 7},  /* trapeq.l */
        {UC_CPU_M68K_M68040, {0x57fb, 0x1234, 0x5678}, 3, 0x00, -1},
        {UC_CPU_M68K_M68040, {0x57fc}, 1, 0x04, 7},                  /* trapeq */
        {UC_CPU_M68K_M68040, {0x50fc}, 1, 0x00, 7},                  /* trapt */
        {UC_CPU_M68K_M68040, {0x51fc}, 1, 0x1f, -1},                 /* trapf */
        {UC_CPU_M68K_CFV4E, {0x51fa, 0x1234}, 2, 0x1f, -1},          /* tpf.w */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc;
        uint32_t pc = 0;
        int intno = run_user(cases[i].model, cases[i].words, cases[i].n,
                             cases[i].ccr, &uc);

        TEST_CHECK(intno == cases[i].intno);
        TEST_MSG("case %u: intno %d", (unsigned)i, intno);
        if (intno == 7) {
            TEST_CHECK(trap_pc == code_start + 2 * cases[i].n);
            TEST_MSG("case %u: trap pc %x", (unsigned)i, trap_pc);
        } else if (intno < 0) {
            OK(uc_reg_read(uc, UC_M68K_REG_PC, &pc));
            TEST_CHECK(pc == code_start + 2 * cases[i].n);
        }
        OK(uc_close(uc));
    }
}

/* RTR was an illegal instruction: it pops the condition codes, then the
 * PC. */
static void test_m68k_rtr(void)
{
    static const uint8_t frame[6] = {0x00, 0x1b, 0x00, 0x01, 0x01, 0x00};
    static const uint8_t rtr[2] = {0x4e, 0x77};
    uc_engine *uc;
    uc_hook hook;
    uint32_t sr = 0, sp = 0x20ff0, pc = 0;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68040));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, rtr, sizeof(rtr)));
    OK(uc_mem_write(uc, sp, frame, sizeof(frame)));
    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
    OK(uc_reg_write(uc, UC_M68K_REG_A7, &sp));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    last_intno = -1;
    OK(uc_emu_start(uc, code_start, code_start + 0x100, 0, 0));
    TEST_CHECK(last_intno == -1);
    OK(uc_reg_read(uc, UC_M68K_REG_PC, &pc));
    OK(uc_reg_read(uc, UC_M68K_REG_SR, &sr));
    OK(uc_reg_read(uc, UC_M68K_REG_A7, &sp));
    TEST_CHECK(pc == code_start + 0x100);
    TEST_CHECK((sr & 0x1f) == 0x1b && !(sr & 0x2000));
    TEST_CHECK(sp == 0x20ff6);
    OK(uc_close(uc));
}

/* CMP2 was an illegal instruction: it sets Z and C as CHK2 does, without
 * the exception. A CHK2 trap reported the PC four bytes on whatever the
 * instruction's length; an operand that is not a control address used a
 * null address, and is now an illegal instruction. */
static void test_m68k_cmp2_chk2(void)
{
    static const uint8_t bounds[2] = {0x10, 0x20};
    static const struct {
        uint16_t words[3];
        size_t n;
        uint32_t d1;
        int intno;
        uint32_t ccr;
    } cases[] = {
        {{0x00d0, 0x1000}, 2, 0x15, -1, 0x00},          /* cmp2.b (%a0), %d1 */
        {{0x00d0, 0x1000}, 2, 0x20, -1, 0x04},
        {{0x00d0, 0x1000}, 2, 0x30, -1, 0x01},
        {{0x00d0, 0x1800}, 2, 0x30, 6, 0x01},           /* chk2.b (%a0), %d1 */
        {{0x00e8, 0x1800, 0x0010}, 3, 0x05, 6, 0x01},   /* chk2.b (16,%a0), %d1 */
        {{0x00c0, 0x1800}, 2, 0x05, 4, 0x00},           /* chk2.b %d0, %d1 */
        {{0x00d2, 0x9000}, 2, 0x15, -1, 0x00},          /* cmp2.b (%a2), %a1 */
        {{0x00d2, 0x9800}, 2, 0x15, -1, 0x00},          /* chk2.b (%a2), %a1 */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc;
        uc_hook hook;
        uint8_t code[8];
        uint32_t sr = 0, sp = (uint32_t)stack_top, a0 = 0x20100, ccr = 0;
        uint32_t a1 = 0x15, a2 = 0x20100, regs[3];

        for (size_t k = 0; k < cases[i].n; k++) {
            code[2 * k] = cases[i].words[k] >> 8;
            code[2 * k + 1] = cases[i].words[k] & 0xff;
        }
        OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68040));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, 0x20000, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, code_start, code, 2 * cases[i].n));
        OK(uc_mem_write(uc, a0, bounds, sizeof(bounds)));
        OK(uc_mem_write(uc, a0 + 16, bounds, sizeof(bounds)));
        OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
        OK(uc_reg_write(uc, UC_M68K_REG_A7, &sp));
        OK(uc_reg_write(uc, UC_M68K_REG_A0, &a0));
        OK(uc_reg_write(uc, UC_M68K_REG_D1, &cases[i].d1));
        OK(uc_reg_write(uc, UC_M68K_REG_A1, &a1));
        OK(uc_reg_write(uc, UC_M68K_REG_A2, &a2));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
        last_intno = -1;
        OK(uc_emu_start(uc, code_start, code_start + 2 * cases[i].n, 0, 0));
        /* the base and compared registers are only read */
        OK(uc_reg_read(uc, UC_M68K_REG_A0, &regs[0]));
        OK(uc_reg_read(uc, UC_M68K_REG_A1, &regs[1]));
        OK(uc_reg_read(uc, UC_M68K_REG_A2, &regs[2]));
        TEST_CHECK(regs[0] == a0 && regs[1] == a1 && regs[2] == a2);
        TEST_MSG("case %u: a0 %x a1 %x a2 %x", (unsigned)i, regs[0], regs[1],
                 regs[2]);
        TEST_CHECK(last_intno == cases[i].intno);
        TEST_MSG("case %u: intno %d", (unsigned)i, last_intno);
        if (last_intno == 6) {
            TEST_CHECK(trap_pc == code_start + 2 * cases[i].n);
            TEST_MSG("case %u: trap pc %x", (unsigned)i, trap_pc);
        }
        if (last_intno != 4) {
            OK(uc_reg_read(uc, UC_M68K_REG_SR, &ccr));
            TEST_CHECK((ccr & 0x1f) == cases[i].ccr);
            TEST_MSG("case %u: ccr %x", (unsigned)i, ccr & 0x1f);
        }
        OK(uc_close(uc));
    }
}

static int code_reads;

static void on_code_read(uc_engine *uc, uc_mem_type type, uint64_t address,
                         int size, int64_t value, void *user_data)
{
    code_reads++;
}

/* PC-relative and immediate operands are not alterable, nor is an address
 * register for TAS. Stores through them ran, writing the code; an immediate
 * destination was skipped as if stored; TAS An set bit 7 of An. They are
 * illegal instructions, line F for the FPU, raised before any operand is
 * read. */
static void test_m68k_unalterable_operands(void)
{
    static const struct {
        int model;
        uint16_t words[3];
        size_t n;
    } cases[] = {
        {UC_CPU_M68K_M68040, {0x25c0, 0x0010}, 2},          /* move.l %d0, (16,%pc) */
        {UC_CPU_M68K_M68040, {0x27c0, 0x0810}, 2},          /* move.l %d0, (16,%pc,%d0.l) */
        {UC_CPU_M68K_M68040, {0xd1ba, 0x0010}, 2},          /* add.l %d0, (16,%pc) */
        {UC_CPU_M68K_M68040, {0x4aba, 0x0010}, 2},          /* tst.l (16,%pc) is valid */
        {UC_CPU_M68K_M68040, {0x46ba, 0x0010}, 2},          /* not.l (16,%pc) */
        {UC_CPU_M68K_M68040, {0x4ac8}, 1},                  /* tas %a0 */
        {UC_CPU_M68K_M68040, {0x4afa, 0x0010}, 2},          /* tas (16,%pc) */
        {UC_CPU_M68K_M68000, {0x57fc, 0x1234}, 2},          /* seq #imm */
        {UC_CPU_M68K_M68040, {0xf23a, 0x6000, 0x0010}, 3},  /* fmove.l %fp0, (16,%pc) */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc;
        uc_hook intr, reads;
        uint8_t code[8], after[8];
        uint32_t sr = 0, sp = (uint32_t)stack_top, a0 = 0x1234, pc = 0;
        bool valid = cases[i].words[0] == 0x4aba;

        for (size_t k = 0; k < cases[i].n; k++) {
            code[2 * k] = cases[i].words[k] >> 8;
            code[2 * k + 1] = cases[i].words[k] & 0xff;
        }
        OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, cases[i].model));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, 0x20000, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, code_start, code, 2 * cases[i].n));
        OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
        OK(uc_reg_write(uc, UC_M68K_REG_A7, &sp));
        OK(uc_reg_write(uc, UC_M68K_REG_A0, &a0));
        OK(uc_hook_add(uc, &intr, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
        OK(uc_hook_add(uc, &reads, UC_HOOK_MEM_READ, on_code_read, NULL,
                       code_start, code_start + 0xfff));
        last_intno = -1;
        code_reads = 0;
        OK(uc_emu_start(uc, code_start, code_start + 2 * cases[i].n, 0, 0));
        OK(uc_mem_read(uc, code_start, after, 2 * cases[i].n));
        OK(uc_reg_read(uc, UC_M68K_REG_PC, &pc));
        OK(uc_reg_read(uc, UC_M68K_REG_A0, &a0));
        if (valid) {
            TEST_CHECK(last_intno == -1 && code_reads == 1);
        } else {
            TEST_CHECK(last_intno == (cases[i].words[0] >= 0xf000 ? 11 : 4));
            TEST_MSG("case %u: intno %d", (unsigned)i, last_intno);
            TEST_CHECK(pc == code_start && code_reads == 0 && a0 == 0x1234);
            TEST_MSG("case %u: pc %x, %d reads, a0 %x", (unsigned)i, pc,
                     code_reads, a0);
            TEST_CHECK(memcmp(code, after, 2 * cases[i].n) == 0);
        }
        OK(uc_close(uc));
    }
}

/* BKPT raised a debug exit that the run loop answered by running BKPT
 * again: uc_emu_start never returned. With no debugger it takes the
 * illegal instruction exception. The timeout bounds the old behavior. */
static void test_m68k_bkpt(void)
{
    static const uint16_t bkpt[] = {0x4848, 0x484f}; /* bkpt #0, bkpt #7 */

    for (size_t i = 0; i < 2; i++) {
        uc_engine *uc;
        uc_hook hook;
        uint8_t code[2] = {bkpt[i] >> 8, bkpt[i] & 0xff};
        uint32_t sr = 0, sp = (uint32_t)stack_top, pc = 0;

        OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68040));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, 0x20000, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, code_start, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
        OK(uc_reg_write(uc, UC_M68K_REG_A7, &sp));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
        last_intno = -1;
        OK(uc_emu_start(uc, code_start, code_start + 2, 2 * 1000 * 1000, 0));
        OK(uc_reg_read(uc, UC_M68K_REG_PC, &pc));
        TEST_CHECK(last_intno == 4 && pc == code_start);
        TEST_MSG("bkpt %04x: intno %d, pc %x", bkpt[i], last_intno, pc);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_m68k_move_from_sr_privilege", test_m68k_move_from_sr_privilege},
             {"test_m68k_bkpt", test_m68k_bkpt},
             {"test_m68k_unalterable_operands", test_m68k_unalterable_operands},
             {"test_m68k_cmp2_chk2", test_m68k_cmp2_chk2},
             {"test_m68k_trapcc", test_m68k_trapcc},
             {"test_m68k_rtr", test_m68k_rtr},
             {NULL, NULL}};
