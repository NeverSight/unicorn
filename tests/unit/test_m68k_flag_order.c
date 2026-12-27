/* Original tests of when m68k instructions set the condition codes, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Data = 0x20000, Size = 0x1000 };
enum { C = 1, V = 2, Z = 4, N = 8, X = 16, Codes = 31 };

static uint32_t read_reg(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static struct {
    unsigned calls;
    uint32_t seen; /* a bit for each value of the codes */
} h;

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                      int64_t value, void *user_data)
{
    h.calls++;
    h.seen |= 1u << (read_reg(uc, UC_M68K_REG_SR) & Codes);
}

/* An instruction sets the codes when its accesses are done: a hook of any of
 * them sees the ones that the instruction has begun with. */
static void test_m68k_flags_behind_accesses(void)
{
    static const struct {
        const char *name;
        const char *code;
        uint32_t codes; /* that it sets */
        bool keeps_x;
    } rows[] = {
        {"addq.b #5, (%a0)", "\x5a\x10", 0, false},
        {"subq.w #1, (%a0)", "\x53\x50", 0, false},
        {"add.l %d0, (%a0)", "\xd1\x90", 0, false},
        {"eor.w %d0, (%a0)", "\xb1\x50", 0, true},
        {"neg.w (%a0)", "\x44\x50", C | N | X, false},
        {"clr.l (%a0)", "\x42\x90", Z, true},
        {"move.b (%a0), (%a1)", "\x12\x90", 0, true},
    };

    for (size_t i = 0; i < 2 * sizeof(rows) / sizeof(rows[0]); i++) {
        const uint32_t begun = i % 2 ? Codes : 0;
        const uint32_t sr = 0x2700 | begun, data = Data, other = Data + 0x100;
        const uint32_t one = 1;
        const uint32_t expected =
            rows[i / 2].codes | (rows[i / 2].keeps_x ? begun & X : 0);
        uint32_t codes;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68040));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, rows[i / 2].code, 2));
        OK(uc_mem_write(uc, Data, "\x12\x34\x56\x78", 4));
        OK(uc_reg_write(uc, UC_M68K_REG_A0, &data));
        OK(uc_reg_write(uc, UC_M68K_REG_A1, &other));
        OK(uc_reg_write(uc, UC_M68K_REG_D0, &one));
        OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
        OK(uc_hook_add(uc, &hook,
                       UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE |
                           UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER,
                       on_access, NULL, 1, 0));
        memset(&h, 0, sizeof(h));
        OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
        codes = read_reg(uc, UC_M68K_REG_SR) & Codes;
        TEST_CHECK(h.calls && h.seen == 1u << begun && codes == expected);
        TEST_MSG("%s with the codes %x: %u hook calls, seen %x, then %x, not "
                 "%x",
                 rows[i / 2].name, begun, h.calls, h.seen, codes, expected);
        OK(uc_close(uc));
    }
}

/* add.l %d1, %d0; move %ccr, %d2 or nop; bset #3, %d4; bra +2; nop;
 * move %ccr, %d5: the bit instruction changes Z alone, also where the block
 * ends behind it and has not worked out the codes of the ADD yet. */
static void test_m68k_bit_test_keeps_flags(void)
{
    static const uint32_t values[][3] = {
        {0x7fffffff, 1, N | V},
        {0xffffffff, 1, C | X},
        {0x80000000, 0x80000000, C | X | V},
        {5, 6, 0},
        {0xfffffff0, 1, N},
        {0, 0, 0},
    };
    static const char *const codes[] = {
        "\xd0\x81\x42\xc2\x08\xc4\0\3\x60\2\x4e\x71\x42\xc5",
        "\xd0\x81\x4e\x71\x08\xc4\0\3\x60\2\x4e\x71\x42\xc5"};

    for (size_t i = 0; i < 2 * sizeof(values) / sizeof(values[0]); i++) {
        const uint32_t *v = values[i / 2];
        const uint32_t zero = 0;
        uint32_t ccr;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68040));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, codes[i % 2], 14));
        OK(uc_reg_write(uc, UC_M68K_REG_D0, &v[0]));
        OK(uc_reg_write(uc, UC_M68K_REG_D1, &v[1]));
        OK(uc_reg_write(uc, UC_M68K_REG_D4, &zero));
        OK(uc_emu_start(uc, Code, Code + 14, 0, 0));
        ccr = read_reg(uc, UC_M68K_REG_D5) & Codes;
        TEST_CHECK(ccr == (v[2] | Z));
        TEST_MSG("%x + %x, %s: the codes are %x, not %x", v[0], v[1],
                 i % 2 ? "not read" : "read in between", ccr, v[2] | Z);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_m68k_flags_behind_accesses", test_m68k_flags_behind_accesses},
    {"test_m68k_bit_test_keeps_flags", test_m68k_bit_test_keeps_flags},
    {NULL, NULL}};
