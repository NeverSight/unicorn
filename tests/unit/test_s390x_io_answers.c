/* Original tests of the s390x I/O instructions in an engine that has nothing
 * they could reach, NeverD contributors, 2026-12-26. Licensed under the same
 * terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Data = 0x20000 };

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

/* The condition code is the instruction's, whatever instruction gave the one
 * before, whose code the translator computes only when it is asked for. */
static void test_s390x_condition_codes(void)
{
    static const struct {
        const char *name;
        uint8_t code[6];
        uint8_t size;
        uint8_t cc;
    } rows[] = {
        /* What is named is not operational. */
        {"xsch", {0xb2, 0x76, 0x00, 0x00}, 4, 3},
        {"csch", {0xb2, 0x30, 0x00, 0x00}, 4, 3},
        {"hsch", {0xb2, 0x31, 0x00, 0x00}, 4, 3},
        {"msch 0(%r2)", {0xb2, 0x32, 0x20, 0x00}, 4, 3},
        {"ssch 0(%r2)", {0xb2, 0x33, 0x20, 0x00}, 4, 3},
        {"stsch 0(%r2)", {0xb2, 0x34, 0x20, 0x00}, 4, 3},
        {"tsch 0(%r2)", {0xb2, 0x35, 0x20, 0x00}, 4, 3},
        {"rsch", {0xb2, 0x38, 0x00, 0x00}, 4, 3},
        {"rchp", {0xb2, 0x3b, 0x00, 0x00}, 4, 3},
        {"siga 0", {0xb2, 0x74, 0x00, 0x00}, 4, 3},
        {"chsc %r2", {0xb2, 0x5f, 0x00, 0x20}, 4, 3},
        {"clp %r2", {0xb9, 0xa0, 0x00, 0x02}, 4, 3},
        {"pcistg %r4, %r6", {0xb9, 0xd0, 0x00, 0x46}, 4, 3},
        {"pcilg %r4, %r6", {0xb9, 0xd2, 0x00, 0x46}, 4, 3},
        {"rpcit %r4, %r6", {0xb9, 0xd3, 0x00, 0x46}, 4, 3},
        {"pcistb %r4, %r6, 0(%r2)", {0xeb, 0x46, 0x20, 0x00, 0x00, 0xd0}, 6, 3},
        {"mpcifc %r4, 0(%r2)", {0xe3, 0x40, 0x20, 0x00, 0x00, 0xd0}, 6, 3},
        {"stpcifc %r4, 0(%r2)", {0xe3, 0x40, 0x20, 0x00, 0x00, 0xd4}, 6, 3},
        /* Nothing is pending. */
        {"stcrw 0(%r2)", {0xb2, 0x39, 0x20, 0x00}, 4, 1},
        {"tpi 0(%r2)", {0xb2, 0x36, 0x20, 0x00}, 4, 0},
    };
    static const uint8_t compare[] = {0x19, 0x45};          /* cr %r4, %r5 */
    static const uint8_t ipm[] = {0xb2, 0x22, 0x00, 0x70}; /* ipm %r7 */
    const uint64_t data = Data;

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        for (uint64_t r5 = 0; r5 < 3; r5++) {
            const uint64_t r4 = 1;
            uint8_t code[16];
            size_t size = 0;
            uint64_t r7;
            uc_engine *uc;
            uc_err err;

            memcpy(code, compare, sizeof(compare));
            size += sizeof(compare);
            memcpy(code + size, rows[i].code, rows[i].size);
            size += rows[i].size;
            memcpy(code + size, ipm, sizeof(ipm));
            size += sizeof(ipm);
            OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
            OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
            OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
            OK(uc_mem_write(uc, Code, code, size));
            OK(uc_reg_write(uc, UC_S390X_REG_R2, &data));
            OK(uc_reg_write(uc, UC_S390X_REG_R4, &r4));
            OK(uc_reg_write(uc, UC_S390X_REG_R5, &r5));
            err = uc_emu_start(uc, Code, Code + size, 0, 0);
            r7 = read_reg(uc, UC_S390X_REG_R7);
            TEST_CHECK(err == UC_ERR_OK && (r7 >> 28 & 3) == rows[i].cc);
            TEST_MSG("%s behind a comparison of 1 and %d: %s, condition code "
                     "%d, not %d",
                     rows[i].name, (int)r5, uc_strerror(err),
                     (int)(r7 >> 28 & 3), rows[i].cc);
            OK(uc_close(uc));
        }
    }
}

/* STORE CHANNEL REPORT WORD stores zeros when no report is pending, and TEST
 * PENDING INTERRUPTION nothing when no interruption is. Both have an operand
 * at a word boundary. */
static void test_s390x_nothing_pending(void)
{
    static const struct {
        const char *name;
        uint8_t code[4];
        bool stores;
    } rows[] = {
        {"stcrw 0(%r2)", {0xb2, 0x39, 0x20, 0x00}, true},
        {"tpi 0(%r2)", {0xb2, 0x36, 0x20, 0x00}, false},
    };

    for (size_t i = 0; i < 4 * sizeof(rows) / sizeof(rows[0]); i++) {
        const unsigned at = i % 4;
        const uint64_t address = Data + 4 + at;
        uint8_t is[12], want[12];
        uc_engine *uc;
        uc_err err;

        memset(want, 0xa5, sizeof(want));
        OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, rows[i / 4].code, sizeof(rows[0].code)));
        OK(uc_mem_write(uc, Data, want, sizeof(want)));
        OK(uc_reg_write(uc, UC_S390X_REG_R2, &address));
        if (!at && rows[i / 4].stores) {
            memset(want + 4, 0, 4);
        }

        err = uc_emu_start(uc, Code, Code + sizeof(rows[0].code), 0, 0);
        OK(uc_mem_read(uc, Data, is, sizeof(is)));
        TEST_CHECK(err == (at ? UC_ERR_EXCEPTION : UC_ERR_OK) &&
                   !memcmp(is, want, sizeof(is)));
        TEST_MSG("%s at a word + %u: %s, %02x%02x%02x%02x in the word",
                 rows[i / 4].name, at, uc_strerror(err), is[4], is[5], is[6],
                 is[7]);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_s390x_condition_codes", test_s390x_condition_codes},
             {"test_s390x_nothing_pending", test_s390x_nothing_pending},
             {NULL, NULL}};
