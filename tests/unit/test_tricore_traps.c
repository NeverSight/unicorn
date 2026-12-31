/* Modified by NeverD contributors, 2026-12-31: TriCore memory byte order. */
/* TriCore traps and context lists, NeverD contributors, 2026-12-26.
 * Licensed under the same terms as the Unicorn unit tests. Expected values
 * follow the TriCore TC1.6P/E architecture manual, volumes 1 and 2. */
#include "test_guest_values.h"

#define CODE_AT 0x80000000u
#define DATA_AT 0xd0000000u
#define PC0 (CODE_AT + 0x1000)
#define BTV (CODE_AT + 0x2000)
#define ISP (DATA_AT + 0x1000)
#define CSA (DATA_AT + 0x20000)
/* Supervisor mode, call depth counting off */
#define PSW0 0x00000b7fu

/* The entry of the handler of a trap class. */
#define HANDLER(class) (BTV + ((class) << 5))

typedef struct {
    int reg;
    uint32_t value;
} RegValue;

/* The link word of a context save area, in the format of FCX. */
static uint32_t csa_link(uint32_t addr)
{
    return ((addr >> 28) & 0xf) << 16 | ((addr & 0x0fffffff) >> 6);
}

/* INSNS at PC0, the trap vectors at BTV, eight free context save areas with
 * LCX at the seventh, and the given registers. */
static uc_engine *prepare_model(int model, const uint32_t *insns, size_t len,
                                const RegValue *regs, size_t nregs)
{
    const RegValue all[] = {{UC_TRICORE_REG_PSW, PSW0},
                            {UC_TRICORE_REG_BTV, BTV},
                            {UC_TRICORE_REG_ISP, ISP},
                            {UC_TRICORE_REG_FCX, csa_link(CSA)},
                            {UC_TRICORE_REG_LCX, csa_link(CSA + 64 * 6)}};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, CODE_AT, 0x10000, UC_PROT_ALL));
    OK(uc_mem_map(uc, DATA_AT, 0x40000, UC_PROT_ALL));
    if (len == sizeof(uint16_t)) {
        /* The short form occupies the low half of a table entry. */
        const uint16_t half = (uint16_t)*insns;

        guest_write_le_halfwords(uc, PC0, &half, 1);
    } else {
        TEST_ASSERT(len % sizeof(*insns) == 0);
        guest_write_le_words(uc, PC0, insns, len / sizeof(*insns));
    }
    for (int i = 0; i < 7; i++) {
        const uint32_t next = csa_link(CSA + 64 * (i + 1));

        guest_write_le32(uc, CSA + 64 * i, next);
    }
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        OK(uc_reg_write(uc, all[i].reg, &all[i].value));
    }
    for (size_t i = 0; i < nregs; i++) {
        OK(uc_reg_write(uc, regs[i].reg, &regs[i].value));
    }
    return uc;
}

static uc_engine *prepare(const uint32_t *insns, size_t len,
                          const RegValue *regs, size_t nregs)
{
    return prepare_model(UC_CPU_TRICORE_TC27X, insns, len, regs, nregs);
}

static uint32_t reg(uc_engine *uc, int id)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, id, &value));
    return value;
}

/* Compares registers, and names those that differ. */
static void check_regs(uc_engine *uc, const char *name, const RegValue *want,
                       size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const uint32_t got = reg(uc, want[i].reg);

        TEST_CHECK(got == want[i].value);
        TEST_MSG("%s: register %d is %08x, not %08x", name, want[i].reg, got,
                 want[i].value);
    }
}

#define CHECK_REGS(uc, name, ...)                                              \
    check_regs(uc, name, (const RegValue[]){__VA_ARGS__},                      \
               sizeof((const RegValue[]){__VA_ARGS__}) / sizeof(RegValue))

/* trapv and trapsv trap if PSW.V and PSW.SV are set, with TIN 1 and 2 of class
 * 5, and are done with if the flag is clear. */
static void test_tricore_trapv(void)
{
#define V (1u << 30)
#define SV (1u << 29)
    static const struct {
        const char *name;
        uint32_t insn, flags, tin;
    } rows[] = {{"trapv, V", 0x0500000d, V, 1},
                {"trapv, SV", 0x0500000d, SV, 0},
                {"trapv", 0x0500000d, 0, 0},
                {"trapsv, SV", 0x0540000d, SV, 2},
                {"trapsv, V", 0x0540000d, V, 0},
                {"trapsv", 0x0540000d, 0, 0},
                {"trapsv, V and SV", 0x0540000d, V | SV, 2}};
#undef V
#undef SV

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const uint8_t mov_d2_7[] = {0x82, 0x72};
        const RegValue psw = {UC_TRICORE_REG_PSW, PSW0 | rows[i].flags};
        uc_engine *uc = prepare(&rows[i].insn, 4, &psw, 1);

        OK(uc_mem_write(uc, PC0 + 4, mov_d2_7, sizeof(mov_d2_7)));
        OK(uc_emu_start(uc, PC0, HANDLER(5), 0, 2));
        if (rows[i].tin) {
            CHECK_REGS(uc, rows[i].name, {UC_TRICORE_REG_PC, HANDLER(5)},
                       {UC_TRICORE_REG_D15, rows[i].tin},
                       {UC_TRICORE_REG_A11, PC0});
        } else {
            CHECK_REGS(uc, rows[i].name, {UC_TRICORE_REG_PC, PC0 + 6},
                       {UC_TRICORE_REG_D2, 7});
        }
        OK(uc_close(uc));
    }
}

/* An instruction or a trap that saves a context in the area LCX names is
 * completed, and then the FCD trap is taken (class 3, TIN 1). Its return
 * address is where the instruction or the trap has led to, so that rfe goes on
 * there: at the called function, behind svlcx and bisr, or at the handler that
 * was to be entered. */
static void test_tricore_context_depletion(void)
{
    const uint32_t callee = PC0 + 0x20;
    const struct {
        const char *name;
        uint32_t insn, len, reached, a11, type;
    } rows[] = {{"call", 0x0010006d, 4, callee, PC0 + 4, 1},
                {"call, 16 bits", 0x105c, 2, callee, PC0 + 2, 1},
                {"calla", 0x081080ed, 4, callee, PC0 + 4, 1},
                {"calli a4", 0x0000042d, 4, callee, PC0 + 4, 1},
                {"svlcx", 0x0200000d, 4, PC0 + 4, 0x1234, 0},
                {"bisr 5", 0x000050ad, 4, PC0 + 4, 0x1234, 0},
                {"bisr 5, 16 bits", 0x05e0, 2, PC0 + 2, 0x1234, 0},
                {"syscall 9", 0x008090ad, 4, HANDLER(6), PC0 + 4, 1}};
    const uint32_t rfe = 0x01c0000d;

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const RegValue regs[] = {{UC_TRICORE_REG_LCX, csa_link(CSA)},
                                 {UC_TRICORE_REG_A4, callee},
                                 {UC_TRICORE_REG_A11, 0x1234}};
        const char *name = rows[i].name;
        uc_engine *uc = prepare(&rows[i].insn, rows[i].len, regs, 3);
        uint32_t a11;

        guest_write_le32(uc, HANDLER(3), rfe);
        OK(uc_emu_start(uc, PC0, HANDLER(3), 0, 1));
        CHECK_REGS(uc, name, {UC_TRICORE_REG_PC, HANDLER(3)},
                   {UC_TRICORE_REG_D15, 1},
                   {UC_TRICORE_REG_A11, rows[i].reached},
                   {UC_TRICORE_REG_SYSCON, 1}, /* FCDSF */
                   {UC_TRICORE_REG_FCX, csa_link(CSA + 128)});
        /* The second context is that of the place reached. */
        a11 = guest_read_le32(uc, CSA + 64 + 12);
        TEST_CHECK(a11 == rows[i].a11);
        TEST_MSG("%s: A11 is %08x in the second context", name, a11);

        OK(uc_emu_start(uc, HANDLER(3), 0, 0, 1));
        CHECK_REGS(uc, name, {UC_TRICORE_REG_PC, rows[i].reached},
                   {UC_TRICORE_REG_A11, rows[i].a11},
                   {UC_TRICORE_REG_FCX, csa_link(CSA + 64)});
        TEST_CHECK((reg(uc, UC_TRICORE_REG_PCXI) & 0x1fffff) ==
                   (rows[i].type << 20 | csa_link(CSA)));
        OK(uc_close(uc));
    }
}

/* With no area at all for the second context an FCU trap (class 3, TIN 4)
 * takes the place of the FCD trap. A list of free areas that leads back to its
 * limit does not trap for ever: with PCXI in it that used up the stack of the
 * host. */
static void test_tricore_context_list_end(void)
{
    static const struct {
        const char *name;
        bool loop, linked;
        uint32_t tin;
    } rows[] = {{"no second area", false, false, 4},
                {"a loop", true, false, 1},
                {"a loop in PCXI", true, true, 1}};
    const uint32_t call = 0x0010006d;

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const uint32_t self = csa_link(CSA);
        const uint32_t next = rows[i].loop ? self : 0;
        const RegValue regs[] = {
            {UC_TRICORE_REG_LCX, self},
            {UC_TRICORE_REG_PCXI, rows[i].linked ? 1u << 20 | self : 0}};
        uc_engine *uc = prepare(&call, sizeof(call), regs, 2);

        guest_write_le32(uc, CSA, next);
        OK(uc_emu_start(uc, PC0, HANDLER(3), 0, 1));
        CHECK_REGS(uc, rows[i].name, {UC_TRICORE_REG_PC, HANDLER(3)},
                   {UC_TRICORE_REG_D15, rows[i].tin});
        OK(uc_close(uc));
    }
}

/* A handler runs in supervisor mode (PSW.IO = 2) whatever mode the trap was
 * taken in, and rfe gives that one back. */
static void test_tricore_trap_mode(void)
{
    static const char *const names[] = {"user-0", "user-1", "supervisor"};
    const uint32_t syscall = 0x008090ad, rfe = 0x01c0000d;

    for (uint32_t mode = 0; mode < 3; mode++) {
        const RegValue psw = {UC_TRICORE_REG_PSW,
                              (PSW0 & ~(3u << 10)) | mode << 10};
        uc_engine *uc = prepare(&syscall, sizeof(syscall), &psw, 1);

        guest_write_le32(uc, HANDLER(6), rfe);
        OK(uc_emu_start(uc, PC0, HANDLER(6), 0, 1));
        /* The interrupt stack, call depth counting from zero */
        CHECK_REGS(uc, names[mode], {UC_TRICORE_REG_PSW, 0xa80});
        OK(uc_emu_start(uc, HANDLER(6), 0, 0, 1));
        CHECK_REGS(uc, names[mode], {UC_TRICORE_REG_PC, PC0 + 4}, psw);
        OK(uc_close(uc));
    }
}

/* The PSW that a call saves has the call depth count from before the call and
 * always PSW.CDE. The return gives back all of it but the rounding mode, which
 * only TriCore 1.3 takes from there. */
static void test_tricore_call_psw(void)
{
#define CDE (1u << 7)
    static const struct {
        const char *name;
        int model;
        uint32_t rm, count, saved, called, returned_rm;
    } rows[] = {
        {"counted", UC_CPU_TRICORE_TC27X, 0, CDE | 5, CDE | 5, CDE | 6, 3},
        {"not counted", UC_CPU_TRICORE_TC27X, 0, 5, CDE | 5, CDE | 5, 3},
        {"mode 1", UC_CPU_TRICORE_TC27X, 1, CDE | 5, CDE | 5, CDE | 6, 3},
        {"mode 1, 1.3.1", UC_CPU_TRICORE_TC1797, 1, 5, CDE | 5, CDE | 5, 3},
        {"mode 1, 1.3", UC_CPU_TRICORE_TC1796, 1, 5, CDE | 5, CDE | 5, 1}};
#undef CDE
    const uint32_t call = 0x0010006d, ret = 0x0180000d, callee = PC0 + 0x20;

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const char *name = rows[i].name;
        const uint32_t before = rows[i].rm << 24 | 0xb00;
        const uint32_t in_callee = 3u << 24 | 0xb00 | rows[i].called;
        const RegValue psw = {UC_TRICORE_REG_PSW, before | rows[i].count};
        uc_engine *uc =
            prepare_model(rows[i].model, &call, sizeof(call), &psw, 1);
        uint32_t saved;

        guest_write_le32(uc, callee, ret);
        OK(uc_emu_start(uc, PC0, 0, 0, 1));
        CHECK_REGS(uc, name, {UC_TRICORE_REG_PC, callee},
                   {UC_TRICORE_REG_PSW, before | rows[i].called});
        saved = guest_read_le32(uc, CSA + 4);
        TEST_CHECK(saved == (before | rows[i].saved));
        TEST_MSG("%s: the saved PSW is %08x", name, saved);

        /* The function sets another rounding mode. */
        OK(uc_reg_write(uc, UC_TRICORE_REG_PSW, &in_callee));
        OK(uc_emu_start(uc, callee, 0, 0, 1));
        CHECK_REGS(uc, name, {UC_TRICORE_REG_PC, PC0 + 4},
                   {UC_TRICORE_REG_PSW,
                    rows[i].returned_rm << 24 | 0xb00 | rows[i].saved});
        OK(uc_close(uc));
    }
}

/* ret traps if PCXI names a lower context (class 3, TIN 6). The handler finds
 * the call depth count of the instruction in the saved PSW, whether calls are
 * counted (PSW.CDE) or not. */
static void test_tricore_ret_context_type(void)
{
    const uint32_t ret = 0x0180000d;

    for (uint32_t cde = 0; cde < 2; cde++) {
        const uint32_t psw = 0xb00 | cde << 7 | 5;
        const RegValue regs[] = {{UC_TRICORE_REG_PSW, psw},
                                 {UC_TRICORE_REG_PCXI, csa_link(CSA + 64 * 7)}};
        uc_engine *uc = prepare(&ret, sizeof(ret), regs, 2);
        uint32_t saved;

        OK(uc_emu_start(uc, PC0, HANDLER(3), 0, 1));
        CHECK_REGS(uc, "ret", {UC_TRICORE_REG_PC, HANDLER(3)},
                   {UC_TRICORE_REG_D15, 6}, {UC_TRICORE_REG_A11, PC0});
        saved = guest_read_le32(uc, CSA + 4);
        TEST_CHECK(saved == psw);
        TEST_MSG("CDE %u: the saved PSW is %08x, not %08x", cde, saved, psw);
        OK(uc_close(uc));
    }
}

static void count_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                        int size, int64_t value, void *user_data)
{
    ++*(int *)user_data;
}

/* The instructions that restore a context write its link word, once. If that
 * is refused nothing has changed yet, and the instruction does the same as
 * ever once the page can be written. */
static void test_tricore_restore_refused(void)
{
    static const struct {
        const char *name;
        uint32_t insn, type;
    } rows[] = {{"ret", 0x0180000d, 1},
                {"rfe", 0x01c0000d, 1},
                {"rslcx", 0x0240000d, 0}};
    static const int ids[] = {
        UC_TRICORE_REG_PC,  UC_TRICORE_REG_PSW, UC_TRICORE_REG_PCXI,
        UC_TRICORE_REG_ICR, UC_TRICORE_REG_FCX, UC_TRICORE_REG_A2,
        UC_TRICORE_REG_A7,  UC_TRICORE_REG_A10, UC_TRICORE_REG_A11,
        UC_TRICORE_REG_A15, UC_TRICORE_REG_D0,  UC_TRICORE_REG_D7,
        UC_TRICORE_REG_D8,  UC_TRICORE_REG_D15};
    enum { N = sizeof(ids) / sizeof(ids[0]) };
    const uint32_t area = CSA + 0x8000;

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const char *name = rows[i].name;
        uint32_t words[16];
        RegValue want[N];

        for (uint32_t k = 0; k < 16; k++) {
            words[k] = 0x9000 + 4 * k;
        }
        words[0] = 1u << 20 | csa_link(CSA + 0x4000);
        words[1] = 0xb85;
        for (int refuse = 0; refuse < 2; refuse++) {
            const uint32_t pcxi = 9u << 22 | 1u << 21 | rows[i].type << 20;
            const RegValue regs[] = {
                {UC_TRICORE_REG_PCXI, pcxi | csa_link(area)},
                {UC_TRICORE_REG_A11, PC0 + 0x40},
                {UC_TRICORE_REG_ICR, 3}};
            uc_engine *uc = prepare(&rows[i].insn, 4, regs, 3);
            uint32_t link = 0;
            int writes = 0;
            uc_hook hook;

            guest_write_le_words(uc, area, words,
                                 sizeof(words) / sizeof(*words));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, count_write, &writes,
                           1, 0));
            if (refuse) {
                OK(uc_mem_protect(uc, area, 0x4000, UC_PROT_READ));
                uc_assert_err(UC_ERR_WRITE_PROT,
                              uc_emu_start(uc, PC0, 0, 0, 1));
                CHECK_REGS(uc, name, {UC_TRICORE_REG_PC, PC0},
                           {UC_TRICORE_REG_A11, PC0 + 0x40});
                OK(uc_mem_protect(uc, area, 0x4000, UC_PROT_ALL));
                writes = 0;
            }
            OK(uc_emu_start(uc, PC0, 0, 0, 1));
            TEST_CHECK(writes == 1);
            TEST_MSG("%s: %d writes", name, writes);
            link = guest_read_le32(uc, area);
            TEST_CHECK(link == csa_link(CSA));
            if (refuse) {
                check_regs(uc, name, want, N);
            } else {
                for (int k = 0; k < N; k++) {
                    want[k].reg = ids[k];
                    want[k].value = reg(uc, ids[k]);
                }
            }
            OK(uc_close(uc));
        }
    }
}

/* rfm does nothing if debugging is disabled (DBGSR.DE = 0). Otherwise it goes
 * to A11 with ICR out of PCXI, and loads PCXI, PSW, A10 and A11 from DCX. If
 * the third word is refused nothing has changed yet. */
static void test_tricore_rfm(void)
{
    const uint32_t code[] = {
        0x0fd001cd, /* mtcr #0xfd00, d1: DBGSR */
        0x0fd442cd, /* mtcr #0xfd44, d2: DCX */
        0x0140000d, /* rfm */
    };
    const uint32_t dcx = DATA_AT + 0x40000 - 8, back = PC0 + 0x40;
    const uint32_t words[] = {0x00100abc, 0xb85, 0x1010, 0x1111};

    for (uint32_t enabled = 0; enabled < 2; enabled++) {
        const RegValue regs[] = {{UC_TRICORE_REG_D1, enabled},
                                 {UC_TRICORE_REG_D2, dcx},
                                 {UC_TRICORE_REG_A11, back},
                                 {UC_TRICORE_REG_ICR, 3},
                                 {UC_TRICORE_REG_PCXI, 9u << 22 | 1u << 21}};
        uc_engine *uc = prepare(code, sizeof(code), regs, 5);

        guest_write_le_words(uc, dcx, words, 2);
        OK(uc_emu_start(uc, PC0, 0, 0, 2));
        if (!enabled) {
            OK(uc_emu_start(uc, PC0 + 8, 0, 0, 1));
            CHECK_REGS(uc, "rfm, disabled", {UC_TRICORE_REG_PC, PC0 + 12},
                       regs[2], regs[3], regs[4]);
            OK(uc_close(uc));
            continue;
        }
        uc_assert_err(UC_ERR_READ_UNMAPPED, uc_emu_start(uc, PC0 + 8, 0, 0, 1));
        CHECK_REGS(uc, "rfm, refused", {UC_TRICORE_REG_PC, PC0 + 8}, regs[2],
                   regs[3], regs[4]);
        OK(uc_mem_map(uc, DATA_AT + 0x40000, 0x4000, UC_PROT_ALL));
        guest_write_le_words(uc, dcx + 8, &words[2], 2);
        OK(uc_emu_start(uc, PC0 + 8, 0, 0, 1));
        CHECK_REGS(
            uc, "rfm", {UC_TRICORE_REG_PC, back},
            {UC_TRICORE_REG_ICR, 1u << 15 | 9}, {UC_TRICORE_REG_PCXI, words[0]},
            {UC_TRICORE_REG_PSW, words[1]}, {UC_TRICORE_REG_A10, words[2]},
            {UC_TRICORE_REG_A11, words[3]});
        OK(uc_close(uc));
    }
}

/* An odd register number for E[n] or P[n] is an invalid operand (class 2, TIN
 * 3): nothing else happens, and an invalid circular buffer in the same
 * instruction, here one without a length, comes second. */
static void test_tricore_odd_pair(void)
{
    static const struct {
        const char *name;
        uint32_t insn;
    } rows[] = {{"div e5, d4, d6", 0x5201644b},
                {"div e15, d4, d6", 0xf201644b},
                {"div.u e5, d4, d6", 0x5211644b},
                {"dvinit.u e5, d4, d6", 0x50a0644b},
                {"mov e5, #1", 0x15d2},
                {"imask e5, d4, d6, #3", 0x56234057},
                {"msub.u e5, e2, d4, d6", 0x52686423},
                {"msub.u e4, e3, d4, d6", 0x43686423},
                {"cmpswap.w [a2]0, e5", 0x08c02549},
                {"cmpswap.w [a2+]4, e5", 0x00c42549},
                {"cmpswap.w [+a2]4, e5", 0x04c42549},
                {"cmpswap.w [p2+r], e5", 0x00c02569},
                {"cmpswap.w [p2+c]4, e5", 0x04c42569},
                {"swapmsk.w [a2]0, e5", 0x08802549},
                {"swapmsk.w [a2+]4, e5", 0x00842549},
                {"swapmsk.w [+a2]4, e5", 0x04842549},
                {"swapmsk.w [p2+r], e5", 0x00802569},
                {"swapmsk.w [p2+c]4, e5", 0x04842569},
                {"ldmst [a2]0, e5", 0x08402549},
                {"ldmst [a2+]4, e5", 0x00442549},
                {"ldmst [+a2]4, e5", 0x04442549},
                {"ldmst [p2+r], e5", 0x00402569},
                {"ldmst [p2+c]4, e5", 0x04442569},
                {"ld.d e5, [p2+c]8", 0x05482529},
                {"ld.da p5, [p2+c]8", 0x05c82529},
                {"st.d [p2+c]8, e5", 0x054825a9},
                {"st.da [p2+c]8, p5", 0x05c825a9}};
    const RegValue regs[] = {
        {UC_TRICORE_REG_A2, DATA_AT + 0x100}, {UC_TRICORE_REG_A3, 0},
        {UC_TRICORE_REG_A5, 0x50a5},          {UC_TRICORE_REG_A6, 0x60a6},
        {UC_TRICORE_REG_D4, 0x40d4},          {UC_TRICORE_REG_D5, 0x50d5},
        {UC_TRICORE_REG_D6, 0x60d6},          {UC_TRICORE_REG_D7, 0x70d7}};
    enum { N = sizeof(regs) / sizeof(regs[0]) };

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        uc_engine *uc = prepare(&rows[i].insn, 4, regs, N);
        uint32_t word = 0;

        OK(uc_emu_start(uc, PC0, HANDLER(2), 0, 1));
        CHECK_REGS(uc, rows[i].name, {UC_TRICORE_REG_PC, HANDLER(2)},
                   {UC_TRICORE_REG_D15, 3}, {UC_TRICORE_REG_A11, PC0});
        check_regs(uc, rows[i].name, regs, N);
        word = guest_read_le32(uc, DATA_AT + 0x100);
        TEST_CHECK(word == 0);
        OK(uc_close(uc));
    }
}

/* Data of a half-word or more lies on a half-word boundary, whatever its size;
 * an address register, and a word that one instruction reads and writes, on a
 * word boundary; a context on a 16-word boundary. Another address is an ALN
 * trap (class 2, TIN 4) before anything has changed, and no memory hook hears
 * of it. */
static void data_access_cb(uc_engine *uc, uc_mem_type type, uint64_t address,
                           int size, int64_t value, void *user_data)
{
    ++*(int *)user_data;
}

static void test_tricore_alignment(void)
{
    static const struct {
        const char *name;
        uint32_t insn, boundary;
        int base;
    } rows[] = {{"ld.h d4, [a2]", 0x08802409, 2, UC_TRICORE_REG_A2},
                {"ld.q d4, [a2]", 0x0a002409, 2, UC_TRICORE_REG_A2},
                {"ld.w d4, [a2]", 0x09002409, 2, UC_TRICORE_REG_A2},
                {"ld.d e4, [a2]", 0x09402409, 2, UC_TRICORE_REG_A2},
                {"ld.a a4, [a2]", 0x09802409, 4, UC_TRICORE_REG_A2},
                {"ld.da p4, [a2]", 0x09c02409, 4, UC_TRICORE_REG_A2},
                {"st.h [a2], d4", 0x08802489, 2, UC_TRICORE_REG_A2},
                {"st.q [a2], d4", 0x0a002489, 2, UC_TRICORE_REG_A2},
                {"st.w [a2], d4", 0x09002489, 2, UC_TRICORE_REG_A2},
                {"st.d [a2], e4", 0x09402489, 2, UC_TRICORE_REG_A2},
                {"st.a [a2], a4", 0x09802489, 4, UC_TRICORE_REG_A2},
                {"st.da [a2], p4", 0x09c02489, 4, UC_TRICORE_REG_A2},
                {"ld.w d4, [a2+]4", 0x01042409, 2, UC_TRICORE_REG_A2},
                {"ld.a a4, [+a2]4", 0x05842409, 4, UC_TRICORE_REG_A2},
                {"swap.w [a2], d4", 0x08002449, 4, UC_TRICORE_REG_A2},
                {"ldmst [a2], e4", 0x08402449, 4, UC_TRICORE_REG_A2},
                {"cmpswap.w [a2], e4", 0x08c02449, 4, UC_TRICORE_REG_A2},
                {"swapmsk.w [a2], e4", 0x08802449, 4, UC_TRICORE_REG_A2},
                {"ldlcx [a2]", 0x09002049, 64, UC_TRICORE_REG_A2},
                {"lducx [a2]", 0x09402049, 64, UC_TRICORE_REG_A2},
                {"stlcx [a2]", 0x09802049, 64, UC_TRICORE_REG_A2},
                {"stucx [a2]", 0x09c02049, 64, UC_TRICORE_REG_A2},
                {"fcall", 0x00080061, 4, UC_TRICORE_REG_A10},
                {"fret", 0x00c0000d, 4, UC_TRICORE_REG_A10}};
    uint8_t before[0x200], after[sizeof(before)];

    for (size_t i = 0; i < sizeof(before); i++) {
        before[i] = (uint8_t)(i * 7 + 1);
    }
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        for (int k = 1; k <= 2; k++) {
            const RegValue regs[] = {
                {UC_TRICORE_REG_A2, DATA_AT + 0x40},
                {UC_TRICORE_REG_A4, 0x40a4},
                {UC_TRICORE_REG_A5, 0x50a5},
                {UC_TRICORE_REG_D4, 0x40d4},
                {UC_TRICORE_REG_D5, 0x50d5},
                {rows[i].base, DATA_AT + 0x80 + k * rows[i].boundary / 2}};
            enum { N = sizeof(regs) / sizeof(regs[0]) };
            /* The last value given for the base register is the one it has. */
            const int skip = rows[i].base == UC_TRICORE_REG_A2;
            uc_engine *uc = prepare(&rows[i].insn, 4, regs, N);
            uc_hook hook;
            int calls = 0;
            uint32_t pc;

            OK(uc_mem_write(uc, DATA_AT, before, sizeof(before)));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                           data_access_cb, &calls, DATA_AT, DATA_AT + 0xfff));
            OK(uc_emu_start(uc, PC0, HANDLER(2), 0, 1));
            if (k == 2) {
                pc = reg(uc, UC_TRICORE_REG_PC);
                TEST_CHECK(pc != HANDLER(2) && calls > 0);
                TEST_MSG("%s: aligned, but pc %08x and %d calls", rows[i].name,
                         pc, calls);
                OK(uc_close(uc));
                continue;
            }
            CHECK_REGS(uc, rows[i].name, {UC_TRICORE_REG_PC, HANDLER(2)},
                       {UC_TRICORE_REG_D15, 4}, {UC_TRICORE_REG_A11, PC0});
            check_regs(uc, rows[i].name, regs + skip, N - skip);
            OK(uc_mem_read(uc, DATA_AT, after, sizeof(after)));
            TEST_CHECK(memcmp(before, after, sizeof(before)) == 0);
            TEST_CHECK(calls == 0);
            TEST_MSG("%s: %d calls of the memory hook", rows[i].name, calls);
            OK(uc_close(uc));
        }
    }
}

/* An instruction is an illegal opcode (class 2, TIN 1) for the cores that came
 * before it: the TC1796 has TriCore 1.3, the TC1797 1.3.1 and the TC27x
 * 1.6.1. */
static void test_tricore_core_versions(void)
{
    static const struct {
        const char *name;
        uint32_t insn;
        int first;
    } rows[] = {{"ftou d4, d2", 0x4121024b, UC_CPU_TRICORE_TC1796},
                {"ftoq31 d4, d2, d3", 0x4111324b, UC_CPU_TRICORE_TC1796},
                {"ftoiz d4, d2", 0x4131024b, UC_CPU_TRICORE_TC1797},
                {"ftouz d4, d2", 0x4171024b, UC_CPU_TRICORE_TC1797},
                {"ftoq31z d4, d2, d3", 0x4181324b, UC_CPU_TRICORE_TC1797},
                {"cachei.w [a2]0", 0x0ac02089, UC_CPU_TRICORE_TC1797},
                {"cachei.i [a2]0", 0x0a802089, UC_CPU_TRICORE_TC27X},
                {"disable d4", 0x03c0040d, UC_CPU_TRICORE_TC27X},
                {"restore d4", 0x0380040d, UC_CPU_TRICORE_TC27X},
                {"div e4, d2, d3", 0x4201324b, UC_CPU_TRICORE_TC27X},
                {"fcall", 0x00080061, UC_CPU_TRICORE_TC27X},
                {"fcalla", 0x040000e1, UC_CPU_TRICORE_TC27X},
                {"fcalli a4", 0x0010042d, UC_CPU_TRICORE_TC27X},
                {"fret", 0x00c0000d, UC_CPU_TRICORE_TC27X},
                {"fret, 16 bits", 0x7000, UC_CPU_TRICORE_TC27X},
                {"cmpswap.w [a2]0, e4", 0x08c02449, UC_CPU_TRICORE_TC27X},
                {"cmpswap.w [p2+r], e4", 0x00c02469, UC_CPU_TRICORE_TC27X},
                {"swapmsk.w [a2]0, e4", 0x08802449, UC_CPU_TRICORE_TC27X},
                {"swapmsk.w [p2+c]0, e4", 0x04802469, UC_CPU_TRICORE_TC27X},
                {"wait", 0x0580000d, UC_CPU_TRICORE_TC27X}};
    const RegValue regs[] = {
        {UC_TRICORE_REG_D3, 5},           {UC_TRICORE_REG_D15, 0},
        {UC_TRICORE_REG_A2, DATA_AT},     {UC_TRICORE_REG_A3, 0x100000},
        {UC_TRICORE_REG_A4, PC0 + 0x100}, {UC_TRICORE_REG_A10, DATA_AT + 0x80}};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        for (int model = UC_CPU_TRICORE_TC1796; model <= UC_CPU_TRICORE_TC27X;
             model++) {
            uc_engine *uc = prepare_model(model, &rows[i].insn, 4, regs,
                                          sizeof(regs) / sizeof(regs[0]));
            bool illegal;

            OK(uc_emu_start(uc, PC0, HANDLER(2), 0, 1));
            illegal = reg(uc, UC_TRICORE_REG_PC) == HANDLER(2) &&
                      reg(uc, UC_TRICORE_REG_D15) == 1;
            TEST_CHECK(illegal == (model < rows[i].first));
            TEST_MSG("%s, model %d: %s", rows[i].name, model,
                     illegal ? "illegal" : "legal");
            OK(uc_close(uc));
        }
    }
}

/* Each value of the second opcode, with the values that the manual defines. A
 * word with another one is an illegal opcode (class 2, TIN 1), also with an odd
 * register where the defined ones need a pair (rows 29, 69 and a9), which is
 * the trap of less priority. */
static void test_tricore_undefined_opcodes(void)
{
    static const struct {
        uint32_t word;
        int shift, bits, ndefined;
        uint8_t defined[24];
    } rows[] = {
        {0x00003529,
         22,
         6,
         18,
         {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x10, 0x11,
          0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18}},
        {0x0000242f, 22, 6, 1, {0x00}},
        {0x0000d445, 26, 2, 1, {0x00}},
        {0x00000446, 12, 4, 1, {0x00}},
        /* bits 17:16 are a third opcode of 4b and 6b */
        {0x4000004b,
         20,
         8,
         11,
         {0x01, 0x02, 0x03, 0x08, 0x09, 0x0a, 0x1a, 0x2a, 0x3a, 0x4a, 0x5a}},
        {0x4001004b,
         20,
         8,
         16,
         {0x00, 0x04, 0x05, 0x0c, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16,
          0x17, 0x18, 0x19, 0x20, 0x21}},
        {0x4002004b, 20, 8, 0, {0}},
        {0x4003004b, 20, 8, 0, {0}},
        {0x0000d465, 26, 2, 1, {0x00}},
        {0x40002467, 21, 2, 2, {0x00, 0x01}},
        {0x00003569,
         22,
         6,
         8,
         {0x00, 0x01, 0x02, 0x03, 0x10, 0x11, 0x12, 0x13}},
        {0x4000006b,
         20,
         4,
         8,
         {0x00, 0x08, 0x09, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f}},
        {0x4001006b, 20, 4, 4, {0x02, 0x03, 0x06, 0x07}},
        {0x4002006b, 20, 4, 0, {0}},
        {0x4003006b, 20, 4, 0, {0}},
        {0x40002477, 21, 2, 1, {0x00}},
        {0x40002497, 21, 3, 1, {0x00}},
        {0x000035a9, 22, 6, 20, {0x00, 0x02, 0x04, 0x05, 0x06, 0x07, 0x08,
                                 0x0c, 0x0d, 0x0e, 0x10, 0x12, 0x14, 0x15,
                                 0x16, 0x17, 0x18, 0x1c, 0x1d, 0x1e}},
        {0x0000d4c5, 26, 2, 1, {0x00}},
        {0x0000d4d5, 26, 2, 1, {0x00}},
        {0x000004dc, 12, 4, 1, {0x00}}};
    const RegValue regs[] = {{UC_TRICORE_REG_D15, 0},
                             {UC_TRICORE_REG_A2, DATA_AT},
                             {UC_TRICORE_REG_A3, 0x100000},
                             {UC_TRICORE_REG_A4, PC0 + 0x100}};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        for (uint32_t op2 = 0; op2 < 1u << rows[i].bits; op2++) {
            const uint32_t insn = rows[i].word | op2 << rows[i].shift;
            uc_engine *uc = prepare(&insn, sizeof(insn), regs,
                                    sizeof(regs) / sizeof(regs[0]));
            bool defined = false;
            bool illegal;

            for (int d = 0; d < rows[i].ndefined; d++) {
                defined |= rows[i].defined[d] == op2;
            }
            OK(uc_emu_start(uc, PC0, HANDLER(2), 0, 1));
            illegal = reg(uc, UC_TRICORE_REG_PC) == HANDLER(2) &&
                      reg(uc, UC_TRICORE_REG_D15) == 1;
            TEST_CHECK(illegal == !defined);
            TEST_MSG("%08x: %s", insn, illegal ? "illegal" : "legal");
            OK(uc_close(uc));
        }
    }
}

/* An instruction outside its privilege levels traps (class 1, TIN 1) and does
 * nothing else. PSW.IO is 0 for User-0, 1 for User-1 and 2 for Supervisor mode;
 * SYSCON.U1_IED takes ENABLE and its like from User-1 mode. The levels of one
 * engine take turns on the same code. */
static void test_tricore_privileges(void)
{
    enum { Any, User1, Supervisor };
    static const struct {
        const char *name;
        uint32_t insn;
        int from;
    } rows[] = {{"mtcr btv, d2", 0x0fe242cd, Supervisor},
                {"mtcr psw, d2", 0x0fe042cd, Supervisor},
                {"mtcr icr, d2", 0x0fe2c2cd, Supervisor},
                {"bisr 5", 0x000050ad, Supervisor},
                {"bisr 5, 16 bits", 0x05e0, Supervisor},
                {"rfm", 0x0140000d, Supervisor},
                {"cachei.i [a2]0", 0x0a802089, Supervisor},
                {"cachea.i [a2]0", 0x0b802089, Supervisor},
                {"cachea.i [a2+]4", 0x03842089, Supervisor},
                {"cachea.i [+a2]4", 0x07842089, Supervisor},
                {"cachea.i [p2+r]", 0x038020a9, Supervisor},
                {"cachea.i [p2+c]4", 0x078420a9, Supervisor},
                {"enable", 0x0300000d, User1},
                {"disable", 0x0340000d, User1},
                {"disable d4", 0x03c0040d, User1},
                {"restore d4", 0x0380040d, User1},
                {"mfcr d4, psw", 0x4fe0404d, Any},
                {"cachea.wi [a2]0", 0x0b402089, Any},
                {"cachei.w [a2]0", 0x0ac02089, Any},
                {"rstv", 0x0000002f, Any},
                {"isync", 0x04c0000d, Any}};
    static const uint32_t levels[] = {2, 0, 1, 2, 3, 0};

    for (size_t i = 0; i < 2 * sizeof(rows) / sizeof(rows[0]); i++) {
        const int from = rows[i / 2].from;
        const uint32_t syscon = i % 2 ? 0x10000 : 0;
        uc_engine *uc = prepare(&rows[i / 2].insn, 4, NULL, 0);

        for (size_t k = 0; k < sizeof(levels) / sizeof(levels[0]); k++) {
            const uint32_t io = levels[k];
            const bool allowed =
                io == 2 || from == Any || (io == 1 && from == User1 && !syscon);
            const RegValue regs[] = {
                {UC_TRICORE_REG_PSW, (PSW0 & ~0xc00) | io << 10},
                {UC_TRICORE_REG_SYSCON, syscon},
                {UC_TRICORE_REG_BTV, BTV},
                {UC_TRICORE_REG_ICR, 0x25},
                {UC_TRICORE_REG_FCX, csa_link(CSA)},
                {UC_TRICORE_REG_D2, PSW0},
                {UC_TRICORE_REG_D4, 1},
                {UC_TRICORE_REG_D15, 0},
                {UC_TRICORE_REG_A2, DATA_AT},
                {UC_TRICORE_REG_A3, 0x100000},
                {UC_TRICORE_REG_A11, 0}};
            const uint32_t next = csa_link(CSA + 64);
            uint32_t pc, tin, back, a2, icr;

            guest_write_le32(uc, CSA, next);
            for (size_t r = 0; r < sizeof(regs) / sizeof(regs[0]); r++) {
                OK(uc_reg_write(uc, regs[r].reg, &regs[r].value));
            }
            OK(uc_emu_start(uc, PC0, CODE_AT, 0, 1));
            pc = reg(uc, UC_TRICORE_REG_PC);
            tin = reg(uc, UC_TRICORE_REG_D15);
            back = reg(uc, UC_TRICORE_REG_A11);
            a2 = reg(uc, UC_TRICORE_REG_A2);
            icr = reg(uc, UC_TRICORE_REG_ICR);
            if (allowed) {
                TEST_CHECK(pc != HANDLER(1) && tin == 0);
            } else {
                TEST_CHECK(pc == HANDLER(1) && tin == 1 && back == PC0 &&
                           a2 == DATA_AT && icr == 0x25);
            }
            TEST_MSG("%s, level %u, SYSCON %x: PC %x, D15 %x, A11 %x, A2 %x, "
                     "ICR %x",
                     rows[i / 2].name, io, syscon, pc, tin, back, a2, icr);
        }
        OK(uc_close(uc));
    }
}

/* The level that MTCR and RFE set is that of the next instruction. */
static void test_tricore_privilege_changes(void)
{
    /* mtcr psw, d2; enable; mfcr d4, psw */
    static const uint32_t insns[] = {0x0fe042cd, 0x0300000d, 0x4fe0404d};
    /* enable; lea a11, [a11]4; rfe: behind the trapping instruction */
    static const uint32_t handler[] = {0x0300000d, 0x0004bbd9, 0x01c0000d};
    const RegValue regs[] = {{UC_TRICORE_REG_D2, PSW0 & ~0xc00},
                             {UC_TRICORE_REG_ICR, 0x25}};
    uc_engine *uc = prepare(insns, sizeof(insns), regs, 2);

    OK(uc_emu_start(uc, PC0, CODE_AT, 0, 2));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == HANDLER(1));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D15) == 1);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_A11) == PC0 + 4);
    TEST_CHECK((reg(uc, UC_TRICORE_REG_PSW) & 0xc00) == 0x800);
    OK(uc_close(uc));

    uc = prepare(insns, sizeof(insns), regs, 2);
    guest_write_le_words(uc, HANDLER(1), handler,
                         sizeof(handler) / sizeof(*handler));
    OK(uc_emu_start(uc, PC0, PC0 + 12, 0, 6));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == PC0 + 12);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == (PSW0 & ~0xc00));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_ICR) == 0x25);
    OK(uc_close(uc));
}

static void count_access(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                         int64_t value, void *user_data)
{
    ++*(int *)user_data;
}

/* With PSW.GW clear an instruction that writes A0, A1, A8 or A9 traps (class 1,
 * TIN 7) and does nothing else, also when it would write the value that the
 * register has. */
static void test_tricore_global_registers(void)
{
    static const int global[] = {UC_TRICORE_REG_A0, UC_TRICORE_REG_A1,
                                 UC_TRICORE_REG_A8, UC_TRICORE_REG_A9};
    static const struct {
        const char *name;
        uint32_t insn;
        bool writes;
    } rows[] = {{"mov.a a0, d2", 0x06302001, true},
                {"mov.a a1, d2, 16 bits", 0x2160, true},
                {"mov.aa a8, a2", 0x80002001, true},
                {"mov.aa a9, a9, 16 bits", 0x9940, true},
                {"movh.a a0, 0x1234", 0x01234091, true},
                {"addih.a a1, a1, 0", 0x10000111, true},
                {"add.a a8, a2, a4", 0x80104201, true},
                {"add.a a8, 0, 16 bits", 0x08b0, true},
                {"sub.a a9, a2, a4", 0x90204201, true},
                {"addsc.a a0, a2, d2, 1", 0x06012201, true},
                {"lea a0, [a2]4", 0x000420d9, true},
                {"lea a1, 0xd0000000", 0x0000d1c5, true},
                {"ld.a a8, [a2]0", 0x09802809, true},
                {"ld.da p0, [a2]0", 0x09c02009, true},
                {"ld.w d4, [a8+]4", 0x01048409, true},
                {"ld.w d4, [a8+]0", 0x01008409, true},
                {"ld.w d4, [a8+], 16 bits", 0x8444, true},
                {"st.w [+a8]4, d4", 0x05048489, true},
                {"st.w [p8+c]4, d4", 0x050484a9, true},
                {"ld.w d4, [p8+r]", 0x01008429, true},
                {"swap.w [a8+]4, d4", 0x00048449, true},
                {"cachea.wi [a8+]4", 0x03448089, true},
                {"loop a8, 8", 0x000480fd, true},
                {"ld.w d4, [a8]4", 0x09048409, false},
                {"st.a [a2]0, a8", 0x09802889, false},
                {"mov.aa a2, a8", 0x20008001, false},
                {"mov.d d4, a8", 0x44c08001, false},
                {"jnz.a a8, 8", 0x800408bd, false},
                {"loopu 8", 0x800400fd, false}};
    const RegValue regs[] = {
        {UC_TRICORE_REG_D2, 0x111},          {UC_TRICORE_REG_D15, 0},
        {UC_TRICORE_REG_A0, DATA_AT + 0x40}, {UC_TRICORE_REG_A1, DATA_AT},
        {UC_TRICORE_REG_A2, DATA_AT + 0x80}, {UC_TRICORE_REG_A4, 0x20},
        {UC_TRICORE_REG_A8, DATA_AT + 0xc0}, {UC_TRICORE_REG_A9, 0x400000}};

    for (size_t i = 0; i < 2 * sizeof(rows) / sizeof(rows[0]); i++) {
        const bool allowed = i % 2;
        uc_engine *uc =
            prepare(&rows[i / 2].insn, 4, regs, sizeof(regs) / sizeof(regs[0]));
        const uint32_t psw = allowed ? PSW0 : PSW0 & ~0x100;
        uint32_t before[4], pc, tin;
        int accesses = 0;
        bool kept = true;
        uc_hook hook;

        for (int k = 0; k < 4; k++) {
            before[k] = reg(uc, global[k]);
        }
        OK(uc_reg_write(uc, UC_TRICORE_REG_PSW, &psw));
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       count_access, &accesses, DATA_AT, DATA_AT + 0x1000));
        OK(uc_emu_start(uc, PC0, CODE_AT, 0, 1));
        pc = reg(uc, UC_TRICORE_REG_PC);
        tin = reg(uc, UC_TRICORE_REG_D15);
        for (int k = 0; k < 4; k++) {
            kept &= before[k] == reg(uc, global[k]);
        }
        if (allowed || !rows[i / 2].writes) {
            TEST_CHECK(pc > PC0 && pc <= PC0 + 8 && tin == 0);
        } else {
            TEST_CHECK(pc == HANDLER(1) && tin == 7 && kept && accesses == 0);
        }
        TEST_MSG("%s, PSW %x: PC %x, D15 %x, %d accesses%s", rows[i / 2].name,
                 psw, pc, tin, accesses, kept ? "" : ", written");
        OK(uc_close(uc));
    }
}

static uint64_t read_device(uc_engine *uc, uint64_t at, unsigned size,
                            void *user_data)
{
    ++*(int *)user_data;
    return 5;
}

static void write_device(uc_engine *uc, uint64_t at, unsigned size,
                         uint64_t value, void *user_data)
{
    ++*(int *)user_data;
}

/* Segments E and F are the peripheral space. A data access in User-0 mode traps
 * (class 1, TIN 5) in front of the access, also where Supervisor mode has just
 * been, and code cannot run there (class 4, TIN 1). */
static void test_tricore_peripheral_space(void)
{
    static const struct {
        const char *name;
        uint32_t insn;
        int accesses;
    } rows[] = {
        {"ld.w d4, [a2]0", 0x09002409, 1},  {"ld.bu d4, [a2]0", 0x08402409, 1},
        {"ld.a a4, [a2]0", 0x09802409, 1},  {"ld.w d4, [a2+]4", 0x01042409, 1},
        {"st.w [a2]0, d4", 0x09002489, 1},  {"ldmst [a2]0, e4", 0x08402449, 2},
        {"ldlcx [a2]0", 0x09002049, 16},    {"lducx [a2]0", 0x09402049, 16},
        {"stlcx [a2]0", 0x09802049, 16},    {"stucx [a2]0", 0x09c02049, 16},
        {"swap.w [a2]0, d4", 0x08002449, 2}};
    static const uint32_t places[] = {0xe0000000, 0xf0000000, 0xffffc000};
    static const uint32_t levels[] = {2, 0, 1, 0, 2};

    for (size_t i = 0; i < 3 * sizeof(rows) / sizeof(rows[0]); i++) {
        const uint32_t a2 = places[i % 3];
        uc_engine *uc = prepare(&rows[i / 3].insn, 4, NULL, 0);
        int accesses = 0;

        OK(uc_mmio_map(uc, a2, 0x4000, read_device, &accesses, write_device,
                       &accesses));
        for (size_t k = 0; k < sizeof(levels) / sizeof(levels[0]); k++) {
            const RegValue regs[] = {
                {UC_TRICORE_REG_PSW, (PSW0 & ~0xc00) | levels[k] << 10},
                {UC_TRICORE_REG_FCX, csa_link(CSA)},
                {UC_TRICORE_REG_A2, a2},
                {UC_TRICORE_REG_D15, 0}};
            const uint32_t next = csa_link(CSA + 64);
            uint32_t pc, tin;

            guest_write_le32(uc, CSA, next);
            for (size_t r = 0; r < sizeof(regs) / sizeof(regs[0]); r++) {
                OK(uc_reg_write(uc, regs[r].reg, &regs[r].value));
            }
            accesses = 0;
            OK(uc_emu_start(uc, PC0, CODE_AT, 0, 1));
            pc = reg(uc, UC_TRICORE_REG_PC);
            tin = reg(uc, UC_TRICORE_REG_D15);
            if (levels[k]) {
                TEST_CHECK(pc == PC0 + 4 && accesses == rows[i / 3].accesses);
            } else {
                TEST_CHECK(pc == HANDLER(1) && tin == 5 && !accesses &&
                           reg(uc, UC_TRICORE_REG_A11) == PC0 &&
                           reg(uc, UC_TRICORE_REG_A2) == a2);
            }
            TEST_MSG("%s at %x, level %u: PC %x, D15 %x, %d accesses",
                     rows[i / 3].name, a2, levels[k], pc, tin, accesses);
        }
        OK(uc_close(uc));
    }

    /* The core saves and restores contexts itself: there the level of the code
     * has no part in it. enable is not allowed in User-0 mode. */
    for (int k = 0; k < 2; k++) {
        static const uint32_t enable = 0x0300000d;
        const RegValue regs[] = {{UC_TRICORE_REG_PSW, PSW0 & ~0xc00},
                                 {UC_TRICORE_REG_FCX, csa_link(places[k])},
                                 {UC_TRICORE_REG_D15, 0}};
        const uint32_t next = csa_link(CSA);
        uc_engine *uc = prepare(&enable, sizeof(enable), regs, 3);

        OK(uc_mem_map(uc, places[k], 0x4000, UC_PROT_READ | UC_PROT_WRITE));
        guest_write_le32(uc, places[k], next);
        OK(uc_emu_start(uc, PC0, CODE_AT, 0, 1));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == HANDLER(1));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_D15) == 1);
        TEST_CHECK(reg(uc, UC_TRICORE_REG_FCX) == csa_link(CSA));
        OK(uc_close(uc));
    }
}

/* Code cannot be fetched from segments E and F (class 4, TIN 1), also where a
 * load from the page has been before. If the handlers are there too, the run
 * ends with an error: a trap in front of the fetch would have no end. */
static void test_tricore_no_code_in_peripheral_space(void)
{
    static const uint32_t places[] = {0xe0000000, 0xf0000000};
    /* ld.w d4, [a2]0; ji a4 */
    static const uint32_t load_ji[] = {0x09002409, 0x0030042d};

    for (int k = 0; k < 8; k++) {
        const uint32_t place = places[k & 1];
        const int load = k >> 1 & 1, no_handler = k >> 2;
        const uc_err want = no_handler ? UC_ERR_FETCH_PROT : UC_ERR_OK;
        const RegValue regs[] = {{UC_TRICORE_REG_A2, place},
                                 {UC_TRICORE_REG_A4, place},
                                 {UC_TRICORE_REG_BTV, no_handler ? place : BTV},
                                 {UC_TRICORE_REG_D15, 0}};
        uc_engine *uc = prepare(load_ji, sizeof(load_ji), regs, 4);

        if (load) {
            OK(uc_mem_map(uc, place, 0x4000, UC_PROT_ALL));
        }
        uc_assert_err(
            want, uc_emu_start(uc, load ? PC0 : PC0 + 4, HANDLER(4), 0, 10));
        if (no_handler) {
            CHECK_REGS(uc, "no handler", {UC_TRICORE_REG_PC, place},
                       {UC_TRICORE_REG_D15, 0},
                       {UC_TRICORE_REG_FCX, csa_link(CSA)});
        } else {
            CHECK_REGS(uc, load ? "a load first" : "no load",
                       {UC_TRICORE_REG_PC, HANDLER(4)}, {UC_TRICORE_REG_D15, 1},
                       {UC_TRICORE_REG_FCX, csa_link(CSA + 64)},
                       {UC_TRICORE_REG_A11, place});
        }
        OK(uc_close(uc));
    }

    /* enable in User-0 mode is a trap whose handler is there. A run can end at
     * it, and does not get behind. */
    for (int k = 0; k < 4; k++) {
        static const uint32_t enable = 0x0300000d;
        const uint32_t handler = places[k & 1] | 1 << 5;
        const uint32_t until = k & 2 ? handler : CODE_AT;
        const uc_err want = k & 2 ? UC_ERR_OK : UC_ERR_FETCH_PROT;
        const RegValue regs[] = {{UC_TRICORE_REG_PSW, PSW0 & ~0xc00},
                                 {UC_TRICORE_REG_BTV, places[k & 1]},
                                 {UC_TRICORE_REG_D15, 0}};
        uc_engine *uc = prepare(&enable, sizeof(enable), regs, 3);

        uc_assert_err(want, uc_emu_start(uc, PC0, until, 0, 10));
        CHECK_REGS(uc, "enable", {UC_TRICORE_REG_PC, handler},
                   {UC_TRICORE_REG_D15, 1}, {UC_TRICORE_REG_A11, PC0},
                   {UC_TRICORE_REG_FCX, csa_link(CSA + 64)});
        OK(uc_close(uc));
    }

    /* The second half of an instruction is there. The one in front of it is
     * executed. */
    {
        const uint32_t code = 0x503b7282; /* mov d2, 7 and half an instruction */
        const uint32_t end = places[0];
        const RegValue d15 = {UC_TRICORE_REG_D15, 0};
        uc_engine *uc = prepare(&code, sizeof(code), &d15, 1);

        OK(uc_mem_map(uc, end - 0x4000, 0x8000, UC_PROT_ALL));
        guest_write_le32(uc, end - 4, code);
        OK(uc_emu_start(uc, end - 4, HANDLER(4), 0, 10));
        CHECK_REGS(uc, "two halves", {UC_TRICORE_REG_PC, HANDLER(4)},
                   {UC_TRICORE_REG_D2, 7}, {UC_TRICORE_REG_D15, 1},
                   {UC_TRICORE_REG_A11, end - 2});
        OK(uc_close(uc));
    }

    /* A cache request enters no handler: it leaves the registers, and the
     * memory for contexts, as they are. */
    for (int k = 0; k < 4; k++) {
        const RegValue regs[] = {
            {UC_TRICORE_REG_PSW, k & 2 ? PSW0 : PSW0 & ~0xc00},
            {UC_TRICORE_REG_PC, PC0},
            {UC_TRICORE_REG_D15, 0},
            {UC_TRICORE_REG_FCX, csa_link(CSA)}};
        const uint32_t next = csa_link(CSA + 64);
        uint32_t area[16];
        uc_tb tb;
        uc_engine *uc = prepare(load_ji, sizeof(load_ji), regs, 4);

        OK(uc_mem_map(uc, places[k & 1], 0x4000, UC_PROT_ALL));
        uc_assert_err(UC_ERR_EXCEPTION,
                      uc_ctl_request_cache(uc, places[k & 1], &tb));
        check_regs(uc, "request", regs, 4);
        OK(uc_mem_read(uc, CSA, area, sizeof(area)));
        TEST_CHECK(LEINT32(area[0]) == next && !area[1] && !area[15]);
        OK(uc_close(uc));
    }
}

typedef struct {
    uint32_t pc;
    int calls, wrong;
} SeenPC;

static void see_pc(uc_engine *uc, uc_mem_type type, uint64_t addr, int size,
                   int64_t value, void *data)
{
    SeenPC *seen = data;

    seen->calls++;
    seen->wrong += reg(uc, UC_TRICORE_REG_PC) != seen->pc;
}

/* An instruction that saves or restores a context, behind others in its block:
 * the PC is its own where an access fails, and in the hooks of its accesses. */
static void test_tricore_context_pc(void)
{
#define UNMAPPED 0x50000400u
#define UPPER (1u << 20)
    static const struct {
        const char *name;
        uint32_t insn;
        int reg;
        bool link, upper, stores;
    } rows[] = {{"call", 0x0010006d, UC_TRICORE_REG_FCX, true, false, false},
                {"bisr", 0x000000ad, UC_TRICORE_REG_FCX, true, false, false},
                {"svlcx", 0x0200000d, UC_TRICORE_REG_FCX, true, false, false},
                {"ret", 0x0180000d, UC_TRICORE_REG_PCXI, true, true, false},
                {"rfe", 0x01c0000d, UC_TRICORE_REG_PCXI, true, true, false},
                {"rslcx", 0x0240000d, UC_TRICORE_REG_PCXI, true, false, false},
                {"ldlcx", 0x09004049, UC_TRICORE_REG_A4, false, false, false},
                {"lducx", 0x09404049, UC_TRICORE_REG_A4, false, false, false},
                {"stlcx", 0x09804049, UC_TRICORE_REG_A4, false, false, true},
                {"stucx", 0x09c04049, UC_TRICORE_REG_A4, false, false, true}};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        /* mov %d1, 1; mov %d2, 2; mov %d3, 3 */
        const uint32_t insns[] = {0x1000103b, 0x2000203b, 0x3000303b,
                                  rows[i].insn};

        for (int mapped = 0; mapped < 2; mapped++) {
            const uint32_t at = mapped ? CSA : UNMAPPED;
            const uint32_t value =
                rows[i].link ? csa_link(at) | (rows[i].upper ? UPPER : 0) : at;
            uc_engine *uc = prepare(insns, sizeof(insns),
                                    &(const RegValue){rows[i].reg, value}, 1);
            SeenPC seen = {PC0 + 12};
            uc_hook hook;
            uc_err err;

            if (mapped) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                               see_pc, &seen, 1, 0));
            }
            err = uc_emu_start(uc, PC0, 0xffffffff, 0, mapped ? 4 : 0);
            TEST_CHECK(err == (mapped           ? UC_ERR_OK
                               : rows[i].stores ? UC_ERR_WRITE_UNMAPPED
                                                : UC_ERR_READ_UNMAPPED));
            TEST_MSG("%s: %s", rows[i].name, uc_strerror(err));
            if (mapped) {
                TEST_CHECK(seen.calls >= 16 && !seen.wrong);
                TEST_MSG("%s: %d of %d hooks saw another PC", rows[i].name,
                         seen.wrong, seen.calls);
            } else {
                CHECK_REGS(uc, rows[i].name, {UC_TRICORE_REG_PC, PC0 + 12},
                           {UC_TRICORE_REG_D3, 3});
            }
            OK(uc_close(uc));
        }
    }
#undef UNMAPPED
#undef UPPER
}

TEST_LIST = {{"test_tricore_trapv", test_tricore_trapv},
             {"test_tricore_context_depletion", test_tricore_context_depletion},
             {"test_tricore_context_list_end", test_tricore_context_list_end},
             {"test_tricore_trap_mode", test_tricore_trap_mode},
             {"test_tricore_call_psw", test_tricore_call_psw},
             {"test_tricore_ret_context_type", test_tricore_ret_context_type},
             {"test_tricore_restore_refused", test_tricore_restore_refused},
             {"test_tricore_rfm", test_tricore_rfm},
             {"test_tricore_odd_pair", test_tricore_odd_pair},
             {"test_tricore_alignment", test_tricore_alignment},
             {"test_tricore_core_versions", test_tricore_core_versions},
             {"test_tricore_undefined_opcodes", test_tricore_undefined_opcodes},
             {"test_tricore_privileges", test_tricore_privileges},
             {"test_tricore_privilege_changes", test_tricore_privilege_changes},
             {"test_tricore_global_registers", test_tricore_global_registers},
             {"test_tricore_peripheral_space", test_tricore_peripheral_space},
             {"test_tricore_no_code_in_peripheral_space",
              test_tricore_no_code_in_peripheral_space},
             {"test_tricore_context_pc", test_tricore_context_pc},
             {NULL, NULL}};
