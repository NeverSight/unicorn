/* Original tests of nanoMIPS branches, NeverD contributors, 2026-12-26.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Link = 0x1234 };

/* A comparison of a register with itself or with zero decides as any other.
 * None of these branches links, and nanoMIPS has neither delay slots nor
 * slots that forbid a branch. */
static void test_nanomips_same_register(void)
{
    static const struct {
        const char *name;
        const char *code; /* with a displacement of 2 */
        size_t size;
        uint32_t a0;
        bool taken;
    } rows[] = {
        {"bnec[16] $a0, $a0", "\x41\xda", 2, 1, false},
        {"bnec[32] $a0, $a0", "\x84\xa8\x02\x00", 4, 1, false},
        {"bltc $a0, $a0", "\x84\xa8\x02\x80", 4, 1, false},
        {"bltc $zero, $zero", "\x00\xa8\x02\x80", 4, 1, false},
        {"bltc $zero, $a0", "\x80\xa8\x02\x80", 4, 1, true},
        {"bltc $zero, $a0", "\x80\xa8\x02\x80", 4, 0, false},
        {"bltc $zero, $a0", "\x80\xa8\x02\x80", 4, 0x80000000, false},
        {"bltuc $a0, $a0", "\x84\xa8\x02\xc0", 4, 1, false},
        {"bltuc $a0, $zero", "\x04\xa8\x02\xc0", 4, 1, false},
        {"bltuc $zero, $zero", "\x00\xa8\x02\xc0", 4, 1, false},
        {"bltuc $zero, $a0", "\x80\xa8\x02\xc0", 4, 1, true},
        {"bltuc $zero, $a0", "\x80\xa8\x02\xc0", 4, 0x80000000, true},
        {"bltuc $zero, $a0", "\x80\xa8\x02\xc0", 4, 0, false},
        {"bgec $a0, $a0", "\x84\x88\x02\x80", 4, 1, true},
        {"bgeuc $a0, $a0", "\x84\x88\x02\xc0", 4, 1, true},
        {"bgeuc $a0, $zero", "\x04\x88\x02\xc0", 4, 0, true},
        {"bgeuc $zero, $a0", "\x80\x88\x02\xc0", 4, 0, true},
        {"bgeuc $zero, $a0", "\x80\x88\x02\xc0", 4, 1, false},
    };
    /* bc[16] over the next, which a taken branch goes to: addiu $a1, $a1, 1;
     * addiu $a2, $a2, 1 */
    static const uint8_t behind[] = {0x02, 0x18, 0xa9, 0x90, 0xc9, 0x90};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const uint32_t end = Code + rows[i].size + sizeof(behind);
        uint32_t a0 = rows[i].a0, a1 = 0, a2 = 0, ra = Link;
        uc_engine *uc;
        uc_err err;

        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_I7200));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, rows[i].code, rows[i].size));
        OK(uc_mem_write(uc, Code + rows[i].size, behind, sizeof(behind)));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &a0));
        OK(uc_reg_write(uc, UC_MIPS_REG_RA, &ra));
        err = uc_emu_start(uc, Code, end, 0, 0);
        OK(uc_reg_read(uc, UC_MIPS_REG_A0, &a0));
        OK(uc_reg_read(uc, UC_MIPS_REG_A1, &a1));
        OK(uc_reg_read(uc, UC_MIPS_REG_A2, &a2));
        OK(uc_reg_read(uc, UC_MIPS_REG_RA, &ra));
        TEST_CHECK(err == UC_ERR_OK && a1 == rows[i].taken && a2 == 1 &&
                   ra == Link && a0 == rows[i].a0);
        TEST_MSG("%s, $a0 = %x: %s, taken %u times, $a2 = %u, $ra = %x",
                 rows[i].name, rows[i].a0, uc_strerror(err), a1, a2, ra);
        OK(uc_close(uc));
    }
}

static void on_block(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    uint32_t *first = user_data;

    (void)uc;
    if (address == Code) {
        *first = size;
    }
}

/* What is behind a branch that is always taken is no part of its block. */
static void test_nanomips_always_taken(void)
{
    static const struct {
        const char *name, *code; /* with a displacement of 2 */
    } rows[] = {
        {"bgec $a0, $a0", "\x84\x88\x02\x80"},
        {"bgeuc $a0, $a0", "\x84\x88\x02\xc0"},
        {"bgeuc $a0, $zero", "\x04\x88\x02\xc0"},
    };
    /* addiu $a1, $a1, 1, which is skipped; addiu $a2, $a2, 1 */
    static const uint8_t behind[] = {0xa9, 0x90, 0xc9, 0x90};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        for (unsigned count = 0; count < 3; count++) {
            const uint32_t end = Code + 4 + sizeof(behind);
            const uint32_t stop = count == 1 ? Code + 6 : end;
            uint32_t a1 = 0, a2 = 0, pc = 0, first = 0;
            uc_engine *uc;
            uc_hook hook;

            OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32, &uc));
            OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_I7200));
            OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
            OK(uc_mem_write(uc, Code, rows[i].code, 4));
            OK(uc_mem_write(uc, Code + 4, behind, sizeof(behind)));
            OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_block, &first, 1, 0));
            OK(uc_emu_start(uc, Code, end, 0, count));
            OK(uc_reg_read(uc, UC_MIPS_REG_A1, &a1));
            OK(uc_reg_read(uc, UC_MIPS_REG_A2, &a2));
            OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
            TEST_CHECK(first == 4 && !a1 && a2 == (count != 1) && pc == stop);
            TEST_MSG("%s, a limit of %u: a block of %u bytes, $a1 = %u, "
                     "$a2 = %u, at +%x",
                     rows[i].name, count, first, a1, a2, pc - Code);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_nanomips_same_register", test_nanomips_same_register},
             {"test_nanomips_always_taken", test_nanomips_always_taken},
             {NULL, NULL}};
