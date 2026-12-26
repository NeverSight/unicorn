/* Original tests of the s390x TRANSLATE ONE and TWO instructions, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Source = 0x20000, Dest = 0x21000, Table = 0x40000 };
enum { Characters = 6 };

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static uint8_t *put(uint8_t *p, unsigned value, unsigned size)
{
    if (size == 2) {
        *p++ = (uint8_t)(value >> 8);
    }
    *p++ = (uint8_t)value;
    return p;
}

/* R1 names two registers, the result's address and the length of the source
 * in bytes, and has to be even. */
static void test_s390x_translate_registers(void)
{
    static const struct {
        const char *name;
        uint8_t opcode;
        unsigned from, to; /* the bytes of a character */
    } rows[] = {
        {"trtt", 0x90, 2, 2},
        {"trto", 0x91, 2, 1},
        {"trot", 0x92, 1, 2},
        {"troo", 0x93, 1, 1},
    };

    for (unsigned i = 0; i < 2 * sizeof(rows) / sizeof(rows[0]); i++) {
        const bool odd = i % 2;
        const unsigned from = rows[i / 2].from, to = rows[i / 2].to;
        /* TR.. %r4, %r8 or %r5, %r8, which ends at the character in %r0 */
        const uint8_t code[] = {0xb9, rows[i / 2].opcode, 0x00,
                                odd ? 0x58 : 0x48};
        const uint64_t length = Characters * from;
        const uint64_t regs[][2] = {
            {UC_S390X_REG_R0, 0x0f},   {UC_S390X_REG_R1, Table},
            {UC_S390X_REG_R4, Dest},   {UC_S390X_REG_R5, odd ? Dest : length},
            {UC_S390X_REG_R6, length}, {UC_S390X_REG_R8, Source},
        };
        static uint8_t table[0x20000];
        uint8_t source[2 * Characters], want[2 * Characters] = {0};
        uint8_t got[2 * Characters], *p = source, *q = want;
        const unsigned done = 4; /* the fifth one gives 0x0f */
        uint64_t pc;
        uc_engine *uc;
        uc_err err;

        for (unsigned c = 0; c < sizeof(table) / to; c++) {
            put(table + c * to, c * 3, to);
        }
        for (unsigned c = 0; c < Characters; c++) {
            p = put(p, c + 1, from);
            if (c < done && !odd) {
                q = put(q, (c + 1) * 3, to);
            }
        }
        OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Source, 0x2000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Table, sizeof(table), UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_mem_write(uc, Source, source, sizeof(source)));
        OK(uc_mem_write(uc, Table, table, sizeof(table)));
        for (size_t k = 0; k < sizeof(regs) / sizeof(regs[0]); k++) {
            OK(uc_reg_write(uc, (int)regs[k][0], &regs[k][1]));
        }

        err = uc_emu_start(uc, Code, Code + sizeof(code), 0, 0);
        pc = read_reg(uc, UC_S390X_REG_PC);
        OK(uc_mem_read(uc, Dest, got, sizeof(got)));
        TEST_CHECK(err == (odd ? UC_ERR_EXCEPTION : UC_ERR_OK));
        TEST_CHECK(!memcmp(got, want, sizeof(got)));
        TEST_MSG("%s %%r%d: %s, PC +%x, %02x%02x%02x%02x, not %02x%02x%02x%02x",
                 rows[i / 2].name, odd ? 5 : 4, uc_strerror(err),
                 (unsigned)(pc - Code), got[0], got[1], got[2], got[3], want[0],
                 want[1], want[2], want[3]);
        for (size_t k = 0; k < sizeof(regs) / sizeof(regs[0]); k++) {
            const uint64_t is = read_reg(uc, (int)regs[k][0]);
            uint64_t expected = regs[k][1];

            if (!odd && regs[k][0] == UC_S390X_REG_R4) {
                expected += done * to;
            } else if (!odd && regs[k][0] == UC_S390X_REG_R5) {
                expected -= done * from;
            } else if (!odd && regs[k][0] == UC_S390X_REG_R8) {
                expected += done * from;
            }
            TEST_CHECK(is == expected);
            TEST_MSG("%s %%r%d: register %u is %llx, not %llx",
                     rows[i / 2].name, odd ? 5 : 4,
                     (unsigned)(regs[k][0] - UC_S390X_REG_R0),
                     (unsigned long long)is, (unsigned long long)expected);
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_s390x_translate_registers", test_s390x_translate_registers},
             {NULL, NULL}};
