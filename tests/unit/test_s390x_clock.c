/* Original s390x clock and condition code tests, NeverD contributors,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum {
    Code = 0x10000,
    Data = 0x20000,
    Unmapped = 0x40000,
    Facilities = 200, /* where STORE FACILITY LIST stores */
};

static uc_engine *machine(const char *code, size_t size)
{
    const uint64_t data = Data;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, size));
    OK(uc_reg_write(uc, UC_S390X_REG_R1, &data));
    return uc;
}

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

/* The clocks tell what they were set to; this one stands still. SET CLOCK
 * used to store the operand of another instruction, or to crash. */
static void test_s390x_set_clock(void)
{
    static const uint8_t value[8] = {0xd0, 0x11, 0x22, 0x33,
                                     0x44, 0x55, 0x66, 0x70};
    static const uint8_t comparator[8] = {0xe0, 1, 2, 3, 4, 5, 6, 7};
    /* sck 0(%r1); stck 16(%r1); ipm %r2; stckf 24(%r1); sckc 8(%r1);
     * stckc 32(%r1) */
    static const char code[] = "\xb2\x04\x10\x00\xb2\x05\x10\x10\xb2\x22\x00"
                               "\x20\xb2\x7c\x10\x18\xb2\x06\x10\x08\xb2\x07"
                               "\x10\x20";
    uc_engine *uc = machine(code, sizeof(code) - 1);
    uint8_t stored[8];

    OK(uc_mem_write(uc, Data, value, sizeof(value)));
    OK(uc_mem_write(uc, Data + 8, comparator, sizeof(comparator)));
    OK(uc_emu_start(uc, Code, Code + sizeof(code) - 1, 0, 0));
    TEST_CHECK((read_reg(uc, UC_S390X_REG_R2) >> 28 & 3) == 0);
    for (int i = 2; i < 5; i++) {
        const uint8_t *const expected = i < 4 ? value : comparator;

        OK(uc_mem_read(uc, Data + 8 * i, stored, sizeof(stored)));
        TEST_CHECK(memcmp(stored, expected, sizeof(stored)) == 0);
        TEST_MSG("clock %d: %02x%02x%02x%02x, not %02x%02x%02x%02x", i,
                 stored[0], stored[1], stored[2], stored[3], expected[0],
                 expected[1], expected[2], expected[3]);
    }
    OK(uc_close(uc));
}

static void on_store(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    unsigned *stores = user_data;

    TEST_CHECK(address == Facilities && size == 4);
    ++*stores;
}

/* STORE FACILITY LIST is a store like others: it can fail, and hooks see
 * it. */
static void test_s390x_store_facilities(void)
{
    uc_engine *uc = machine("\xb2\xb1\x00\x00", 4);
    unsigned stores = 0;
    uc_hook hook;

    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  uc_emu_start(uc, Code, Code + 4, 0, 0));
    OK(uc_mem_map(uc, 0, 0x1000, UC_PROT_ALL));
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, on_store, &stores, 1, 0));
    OK(uc_emu_start(uc, Code, Code + 4, 0, 0));
    TEST_CHECK(stores == 1);
    TEST_CHECK(read_reg(uc, UC_S390X_REG_PC) == Code + 4);
    OK(uc_close(uc));
}

/* What the condition code is behind an instruction, for one that follows in
 * the same block and behind a fault, whichever instruction set it. */
static void test_s390x_condition_code(void)
{
    static const struct {
        const char *name;
        const char *code;
        size_t size;
        int cc;
        bool fails; /* the access of the last instruction */
    } cases[] = {
        /* ahi %r7, 1 with %r7 = 5: 2; tr 0(1,%r1), 0(%r1); ipm %r2 */
        {"tr", "\xa7\x7a\x00\x01\xdc\x00\x10\x00\x10\x00\xb2\x22\x00\x20", 14,
         2, false},
        /* ...; csp %r4, %r1 with an equal word: 0; ipm %r2 */
        {"csp, equal", "\xa7\x7a\x00\x01\xb2\x50\x00\x41\xb2\x22\x00\x20", 12,
         0, false},
        /* ...; csp %r8, %r1 with another word: 1; ipm %r2 */
        {"csp, unequal", "\xa7\x7a\x00\x01\xb2\x50\x00\x81\xb2\x22\x00\x20", 12,
         1, false},
        /* ...; stck 0(%r3) */
        {"stck", "\xa7\x7a\x00\x01\xb2\x05\x30\x00", 8, 2, true},
        /* ...; stoch %r4, 0(%r3), which stores with a condition code of 2 */
        {"stoc", "\xa7\x7a\x00\x01\xeb\x42\x30\x00\x00\xf3", 10, 2, true},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const uint64_t five = 5, zero = 0, other = 0x99, unmapped = Unmapped;
        uc_engine *uc = machine(cases[i].code, cases[i].size);
        int cc;

        OK(uc_reg_write(uc, UC_S390X_REG_R7, &five));
        OK(uc_reg_write(uc, UC_S390X_REG_R4, &zero));
        OK(uc_reg_write(uc, UC_S390X_REG_R8, &other));
        OK(uc_reg_write(uc, UC_S390X_REG_R3, &unmapped));
        uc_assert_err((cases[i].fails ? UC_ERR_WRITE_UNMAPPED : UC_ERR_OK),
                      uc_emu_start(uc, Code, Code + cases[i].size, 0, 0));
        if (cases[i].fails) {
            cc = read_reg(uc, UC_S390X_REG_PSWM) >> 44 & 3;
        } else {
            cc = read_reg(uc, UC_S390X_REG_R2) >> 28 & 3;
        }
        TEST_CHECK(cc == cases[i].cc);
        TEST_MSG("%s: condition code %d, not %d", cases[i].name, cc,
                 cases[i].cc);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_s390x_set_clock", test_s390x_set_clock},
             {"test_s390x_store_facilities", test_s390x_store_facilities},
             {"test_s390x_condition_code", test_s390x_condition_code},
             {NULL, NULL}};
