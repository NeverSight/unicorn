/* Original tests of SPARC's additions and subtractions with a carry,
 * NeverD contributors, 2026-12-26. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000 };

/* ADDXCC and SUBXCC set the carry from their own operation, also behind an
 * instruction that always clears it. */
static void test_sparc_carry_behind_none(void)
{
    static const struct {
        const char *name;
        uint32_t clears; /* the instruction that clears the carry */
        uint32_t insn;   /* with %i0 and %i1 into %o0 */
        bool subtracts;
    } rows[] = {
        {"andcc; addxcc", 0x808e0019, 0x90c60019, false},
        {"andcc; subxcc", 0x808e0019, 0x90e60019, true},
        {"udivcc; addxcc", 0x80f6801b, 0x90c60019, false},
        {"udivcc; subxcc", 0x80f6801b, 0x90e60019, true},
    };
    static const uint32_t operands[] = {0, 1, 0x7fffffff, 0x80000000,
                                        0xffffffff};
    static const int modes[] = {UC_MODE_SPARC32, UC_MODE_SPARC64};
    enum { Operands = sizeof(operands) / sizeof(operands[0]) };
    enum { Rows = sizeof(rows) / sizeof(rows[0]) };

    for (size_t i = 0; i < 2 * Rows * Operands * Operands; i++) {
        const size_t row = i / 2 % Rows, pair = i / 2 / Rows;
        const uint32_t a = operands[pair % Operands];
        const uint32_t b = operands[pair / Operands];
        /* the second instruction, and addx %g0, 0, %o1 */
        const uint32_t code[] = {rows[row].clears, rows[row].insn, 0x92402000};
        const uint32_t result = rows[row].subtracts ? a - b : a + b;
        const uint32_t carry = rows[row].subtracts ? a < b : result < a;
        uint64_t value;
        uint32_t o0 = 0, o1 = 0;
        uc_engine *uc;
        uc_err err;

        OK(uc_open(UC_ARCH_SPARC, modes[i % 2] | UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_mem_map(uc, Code, 0x2000, UC_PROT_ALL));
        for (size_t n = 0; n < sizeof(code) / sizeof(code[0]); n++) {
            const uint8_t bytes[] = {code[n] >> 24, code[n] >> 16, code[n] >> 8,
                                     code[n]};

            OK(uc_mem_write(uc, Code + 4 * n, bytes, sizeof(bytes)));
        }
        value = a;
        OK(uc_reg_write(uc, UC_SPARC_REG_I0, &value));
        value = b;
        OK(uc_reg_write(uc, UC_SPARC_REG_I1, &value));
        value = 6;
        OK(uc_reg_write(uc, UC_SPARC_REG_I2, &value));
        value = 3;
        OK(uc_reg_write(uc, UC_SPARC_REG_I3, &value));

        err = uc_emu_start(uc, Code, Code + sizeof(code), 0, 0);
        value = 0;
        OK(uc_reg_read(uc, UC_SPARC_REG_O0, &value));
        o0 = (uint32_t)value;
        value = 0;
        OK(uc_reg_read(uc, UC_SPARC_REG_O1, &value));
        o1 = (uint32_t)value;
        TEST_CHECK(err == UC_ERR_OK && o0 == result && o1 == carry);
        TEST_MSG("SPARC%d %s of %08x and %08x: %s, %08x and carry %u, not "
                 "%08x and %u",
                 i % 2 ? 64 : 32, rows[row].name, a, b, uc_strerror(err), o0,
                 o1, result, carry);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_sparc_carry_behind_none", test_sparc_carry_behind_none},
             {NULL, NULL}};
