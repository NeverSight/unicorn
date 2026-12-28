/* Original m68k RTE regressions, NeverD contributors, 2026-12-22 and
 * 2026-12-26. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* RTE pops its exception frame and returns. It was reported to interrupt
 * hooks as an exception instead, again on every attempt, so the run
 * never got past it. */

static const uint64_t code_start = 0x1000;
static const uint64_t return_pc = 0x1234;
static const uint64_t stack = 0x8000;

static void check_rte(int model, const char *frame, size_t len,
                      uint32_t a7_after, uint32_t sr_after)
{
    static const char rte[] = "\x4e\x73";
    static const char nop[] = "\x4e\x71";
    uc_engine *uc;
    uint32_t sr = 0x2700, a7 = (uint32_t)stack, pc = 0;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    if (model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, model));
    }
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, rte, 2));
    OK(uc_mem_write(uc, return_pc, nop, 2));
    OK(uc_mem_write(uc, stack, frame, len));
    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
    OK(uc_reg_write(uc, UC_M68K_REG_A7, &a7));
    OK(uc_emu_start(uc, code_start, return_pc + 2, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_PC, &pc));
    OK(uc_reg_read(uc, UC_M68K_REG_A7, &a7));
    OK(uc_reg_read(uc, UC_M68K_REG_SR, &sr));
    TEST_CHECK(pc == return_pc + 2);
    TEST_CHECK(a7 == a7_after);
    TEST_CHECK(sr == sr_after);
    TEST_MSG("pc 0x%x a7 0x%x sr 0x%x", pc, a7, sr);
    OK(uc_close(uc));
}

/* The default ColdFire V4e: a format, vector and SR longword, then PC. */
static void test_m68k_rte_coldfire(void)
{
    check_rte(-1, "\x41\x00\x27\x00\x00\x00\x12\x34", 8, 0x8008, 0x2700);
}

/* The 68000: SR, then PC. */
static void test_m68k_rte_68000(void)
{
    check_rte(UC_CPU_M68K_M68000, "\x27\x04\x00\x00\x12\x34", 6, 0x8006,
              0x2704);
}

/* The 68040: SR, PC, then a format 0 word. */
static void test_m68k_rte_68040(void)
{
    check_rte(UC_CPU_M68K_M68040, "\x27\x04\x00\x00\x12\x34\x00\x00", 8, 0x8008,
              0x2704);
}

/* An RTE stands at code_start with its frame at STACK_AT. */
static const struct {
    int model;
    const char *frame;
    size_t len;
    int reads;
} rte_models[] = {
    {-1, "\x40\x00\x27\x00\x00\x00\x12\x34", 8, 2},
    {UC_CPU_M68K_M68000, "\x27\x04\x00\x00\x12\x34", 6, 2},
    {UC_CPU_M68K_M68020, "\x27\x04\x00\x00\x12\x34\x00\x00", 8, 3},
    {UC_CPU_M68K_M68040, "\x27\x04\x00\x00\x12\x34\x00\x00", 8, 3},
};

#define RTE_MODELS (sizeof(rte_models) / sizeof(rte_models[0]))

static uc_engine *open_rte(size_t model, uint32_t stack_at)
{
    /* addq.l #1,d0 behind the RTE's target, addq.l #1,d1 at 0x3000 */
    static const char code[] = "\x52\x80\x4e\x71", other[] = "\x52\x81\x4e\x71";
    uc_engine *uc;
    uint32_t sr = 0x2710;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    if (rte_models[model].model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, rte_models[model].model));
    }
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, "\x4e\x73", 2));
    OK(uc_mem_write(uc, return_pc, code, 4));
    OK(uc_mem_write(uc, 0x3000, other, 4));
    if (stack_at <= 0x10000 - rte_models[model].len) {
        OK(uc_mem_write(uc, stack_at, rte_models[model].frame,
                        rte_models[model].len));
    }
    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
    OK(uc_reg_write(uc, UC_M68K_REG_A7, &stack_at));
    return uc;
}

static uint32_t read_reg(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

/* Nothing of an RTE has happened. */
static void check_untouched(uc_engine *uc, uint32_t stack_at)
{
    const uint32_t pc = read_reg(uc, UC_M68K_REG_PC);
    const uint32_t a7 = read_reg(uc, UC_M68K_REG_A7);
    const uint32_t sr = read_reg(uc, UC_M68K_REG_SR);

    TEST_CHECK(pc == code_start && a7 == stack_at && sr == 0x2710);
    TEST_MSG("pc 0x%x a7 0x%x sr 0x%x", pc, a7, sr);
}

typedef struct FrameReads {
    int action;
    int at;
    int seen;
    int wrong_pc;
} FrameReads;

enum { COUNT_READS, STOP_RUN, WRITE_PC, NEST_RUN };

static void on_frame_read(uc_engine *uc, uc_mem_type type, uint64_t address,
                          int size, int64_t value, void *user_data)
{
    FrameReads *reads = user_data;
    const uint32_t other = 0x3000;

    reads->wrong_pc += read_reg(uc, UC_M68K_REG_PC) != code_start;
    if (reads->seen++ != reads->at) {
        return;
    }
    if (reads->action == STOP_RUN) {
        OK(uc_emu_stop(uc));
    } else if (reads->action == WRITE_PC) {
        OK(uc_reg_write(uc, UC_M68K_REG_PC, &other));
    } else if (reads->action == NEST_RUN) {
        OK(uc_emu_start(uc, other, other + 2, 0, 0));
    }
}

/* A frame that cannot be read ended the RTE with an exception it raised
 * again on every attempt: the run never returned. */
static void test_m68k_rte_unreadable_frame(void)
{
    static const uint32_t stacks[] = {0xfffe, 0xfffc, 0x20000, 0xfffffffc};
    size_t model, i;

    for (model = 0; model < RTE_MODELS; model++) {
        for (i = 0; i < sizeof(stacks) / sizeof(stacks[0]); i++) {
            uc_engine *uc = open_rte(model, stacks[i]);

            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(uc, code_start, return_pc + 2, 0, 0));
            check_untouched(uc, stacks[i]);
            OK(uc_close(uc));
        }
    }
}

/* A frame that a callback maps is read then. */
static bool on_unmapped(uc_engine *uc, uc_mem_type type, uint64_t address,
                        int size, int64_t value, void *user_data)
{
    const size_t model = *(size_t *)user_data;

    OK(uc_mem_map(uc, 0x20000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x20000, rte_models[model].frame,
                    rte_models[model].len));
    return true;
}

static void test_m68k_rte_mapped_frame(void)
{
    size_t model;

    for (model = 0; model < RTE_MODELS; model++) {
        uc_engine *uc = open_rte(model, 0x20000);
        uc_hook hook;

        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ_UNMAPPED, on_unmapped,
                       &model, 1, 0));
        OK(uc_emu_start(uc, code_start, return_pc + 2, 0, 0));
        TEST_CHECK(read_reg(uc, UC_M68K_REG_PC) == return_pc + 2);
        TEST_CHECK(read_reg(uc, UC_M68K_REG_D0) == 1);
        TEST_CHECK(read_reg(uc, UC_M68K_REG_A7) ==
                   0x20000 + rte_models[model].len);
        OK(uc_close(uc));
    }
}

/* Callbacks of the reads stop the run, write a PC, or run other code. */
static void test_m68k_rte_frame_callbacks(void)
{
    size_t model;
    int action, at;

    for (model = 0; model < RTE_MODELS; model++) {
        for (action = STOP_RUN; action <= NEST_RUN; action++) {
            for (at = 0; at < rte_models[model].reads; at++) {
                uc_engine *uc = open_rte(model, (uint32_t)stack);
                FrameReads reads = {action, at, 0, 0};
                uint32_t pc;
                uc_hook hook;

                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, on_frame_read,
                               &reads, 1, 0));
                OK(uc_emu_start(uc, code_start,
                                action == WRITE_PC ? 0x3002 : return_pc + 2, 0,
                                0));
                TEST_CHECK(reads.wrong_pc == 0);
                if (action == STOP_RUN) {
                    TEST_CHECK(reads.seen == at + 1);
                    check_untouched(uc, (uint32_t)stack);
                    reads.action = COUNT_READS;
                    reads.seen = 0;
                    OK(uc_emu_start(uc, code_start, return_pc + 2, 0, 0));
                }
                pc = read_reg(uc, UC_M68K_REG_PC);
                if (action == WRITE_PC) {
                    TEST_CHECK(pc == 0x3002 && reads.seen == at + 1);
                    TEST_CHECK(read_reg(uc, UC_M68K_REG_A7) == stack);
                    TEST_CHECK(read_reg(uc, UC_M68K_REG_D1) == 1);
                    TEST_CHECK(read_reg(uc, UC_M68K_REG_D0) == 0);
                } else {
                    TEST_CHECK(pc == return_pc + 2);
                    TEST_CHECK(reads.seen == rte_models[model].reads);
                    TEST_CHECK(read_reg(uc, UC_M68K_REG_A7) ==
                               stack + rte_models[model].len);
                    TEST_CHECK(read_reg(uc, UC_M68K_REG_D0) == 1);
                    TEST_CHECK(read_reg(uc, UC_M68K_REG_D1) ==
                               (action == NEST_RUN));
                }
                OK(uc_close(uc));
            }
        }
    }
}

/* Behind a throwaway frame, format 1, the CPU takes the next one from the
 * stack that the SR of the throwaway frame selects: an interrupt in master
 * mode leaves the first on the interrupt stack and the real one on the
 * master stack. The frame behind the first was taken instead. */
static void test_m68k_rte_throwaway_frame(void)
{
    static const struct {
        const char *first;
        uint32_t isp, msp, usp;
        int readable;
    } cases[] = {
        /* the real frame on the master stack */
        {"\x37\x00\x00\x00\x20\x00\x10\x00", 0x8008, 0x9008, 0xa000, 1},
        /* on the interrupt stack as well */
        {"\x27\x00\x00\x00\x20\x00\x10\x00", 0x8010, 0x9000, 0xa000, 1},
        /* on the user stack */
        {"\x07\x00\x00\x00\x20\x00\x10\x00", 0x8008, 0x9000, 0xa008, 1},
        /* on the master stack, which cannot be read */
        {"\x37\x00\x00\x00\x20\x00\x10\x00", 0x8000, 0x20000, 0xa000, 0},
    };
    static const char trap[] = "\x27\x00\x00\x00\x12\x34\x00\x00";
    size_t i;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_rte(3, 0x8000);
        uint32_t msp = cases[i].readable ? 0x9000 : 0x20000, usp = 0xa000;

        OK(uc_mem_write(uc, 0x8000, cases[i].first, 8));
        OK(uc_mem_write(uc, 0x8008, trap, 8));
        OK(uc_mem_write(uc, 0x9000, trap, 8));
        OK(uc_mem_write(uc, 0xa000, trap, 8));
        /* only the frame of the right stack leads to return_pc */
        if (cases[i].isp != 0x8010) {
            OK(uc_mem_write(uc, 0x800a, "\x00\x00\x30\x00", 4));
        }
        if (cases[i].msp != 0x9008) {
            OK(uc_mem_write(uc, 0x9002, "\x00\x00\x30\x00", 4));
        }
        if (cases[i].usp != 0xa008) {
            OK(uc_mem_write(uc, 0xa002, "\x00\x00\x30\x00", 4));
        }
        OK(uc_reg_write(uc, UC_M68K_REG_CR_MSP, &msp));
        OK(uc_reg_write(uc, UC_M68K_REG_CR_USP, &usp));
        uc_assert_err(cases[i].readable ? UC_ERR_OK : UC_ERR_READ_UNMAPPED,
                      uc_emu_start(uc, code_start, return_pc + 2, 0, 2));
        if (cases[i].readable) {
            TEST_CHECK(read_reg(uc, UC_M68K_REG_PC) == return_pc + 2);
            TEST_CHECK(read_reg(uc, UC_M68K_REG_SR) == 0x2700);
            TEST_CHECK(read_reg(uc, UC_M68K_REG_A7) == cases[i].isp);
        } else {
            check_untouched(uc, 0x8000);
        }
        TEST_CHECK(read_reg(uc, UC_M68K_REG_CR_ISP) == cases[i].isp);
        TEST_CHECK(read_reg(uc, UC_M68K_REG_CR_MSP) == cases[i].msp);
        TEST_CHECK(read_reg(uc, UC_M68K_REG_CR_USP) == cases[i].usp);
        TEST_MSG("case %d: isp 0x%x msp 0x%x usp 0x%x", (int)i,
                 read_reg(uc, UC_M68K_REG_CR_ISP),
                 read_reg(uc, UC_M68K_REG_CR_MSP),
                 read_reg(uc, UC_M68K_REG_CR_USP));
        OK(uc_close(uc));
    }
}

typedef struct Interrupts {
    uint32_t intno;
    uint32_t pc;
    int count;
} Interrupts;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    Interrupts *seen = user_data;

    seen->intno = intno;
    seen->pc = read_reg(uc, UC_M68K_REG_PC);
    seen->count++;
    OK(uc_emu_stop(uc));
}

/* A frame of a format that the model does not have is exception 14 at the
 * RTE, which has changed nothing. RTE popped 8 bytes and returned, also from
 * the longer frames 9, 10 and 11 of the 68020. */
static void test_m68k_rte_formats(void)
{
    static const struct {
        int model;
        uint8_t popped[16]; /* format 1 has a frame of format 0 behind it */
    } models[] = {
        {-1, {0, 0, 0, 0, 8, 9, 10, 11}},
        {UC_CPU_M68K_M5208, {0, 0, 0, 0, 8, 9, 10, 11}},
        {UC_CPU_M68K_M68020, {8, 16, 12, 0, 0, 0, 0, 0, 0, 20, 32, 92}},
        {UC_CPU_M68K_M68030, {8, 16, 12, 0, 0, 0, 0, 0, 0, 20, 32, 92}},
        {UC_CPU_M68K_M68040, {8, 16, 12, 12, 16, 0, 0, 60}},
        {UC_CPU_M68K_M68060, {8, 0, 12, 12, 16}},
    };
    static const char rte[] = "\x4e\x73", nop[] = "\x4e\x71";
    static const uint32_t stacks[] = {0x8000, 0x8002};
    size_t i, at;
    int format;

    for (i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        const bool coldfire = models[i].popped[0] == 0;

        for (at = 0; at < 2; at++) {
            for (format = 0; format < 16; format++) {
                const uint8_t top = (uint8_t)(format << 4);
                const uint8_t cf[] = {top, 0, 0x27, 0x10, 0, 0, 0x12, 0x34};
                const uint8_t mc[] = {0x27, 0x10, 0, 0, 0x12, 0x34, top, 0,
                                      0x27, 0x10, 0, 0, 0x12, 0x34, 0,   0};
                const uint8_t popped = models[i].popped[format];
                Interrupts seen = {0, 0, 0};
                uint32_t sr = 0x2710, a7 = stacks[at], pc;
                uc_engine *uc;
                uc_hook hook;

                OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
                if (models[i].model >= 0) {
                    OK(uc_ctl_set_cpu_model(uc, models[i].model));
                }
                OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
                OK(uc_mem_write(uc, code_start, rte, 2));
                OK(uc_mem_write(uc, return_pc, nop, 2));
                OK(uc_mem_write(uc, a7, coldfire ? cf : mc,
                                coldfire ? sizeof(cf) : sizeof(mc)));
                OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
                OK(uc_reg_write(uc, UC_M68K_REG_A7, &a7));
                OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &seen, 1,
                               0));
                OK(uc_emu_start(uc, code_start, return_pc + 2, 0, 0));
                pc = read_reg(uc, UC_M68K_REG_PC);
                a7 = read_reg(uc, UC_M68K_REG_A7);
                if (popped) {
                    TEST_CHECK(seen.count == 0 && pc == return_pc + 2 &&
                               a7 == stacks[at] + popped);
                } else {
                    TEST_CHECK(seen.count == 1 && seen.intno == 14 &&
                               seen.pc == code_start && pc == code_start &&
                               a7 == stacks[at] &&
                               read_reg(uc, UC_M68K_REG_SR) == 0x2710);
                }
                TEST_MSG("model %d, format %d: %d interrupts, last %u at 0x%x, "
                         "then pc 0x%x a7 0x%x",
                         models[i].model, format, seen.count, seen.intno,
                         seen.pc, pc, a7);
                OK(uc_close(uc));
            }
        }
    }
}

TEST_LIST = {{"test_m68k_rte_coldfire", test_m68k_rte_coldfire},
             {"test_m68k_rte_68000", test_m68k_rte_68000},
             {"test_m68k_rte_68040", test_m68k_rte_68040},
             {"test_m68k_rte_unreadable_frame", test_m68k_rte_unreadable_frame},
             {"test_m68k_rte_mapped_frame", test_m68k_rte_mapped_frame},
             {"test_m68k_rte_frame_callbacks", test_m68k_rte_frame_callbacks},
             {"test_m68k_rte_throwaway_frame", test_m68k_rte_throwaway_frame},
             {"test_m68k_rte_formats", test_m68k_rte_formats},
             {NULL, NULL}};
