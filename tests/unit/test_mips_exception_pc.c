/* Original MIPS exception PC regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* After an exception reaches the interrupt hooks, the PC of a system call
 * is that of the next instruction, so the hook can emulate it and resume.
 * Any other exception keeps the PC of the instruction that raised it. The
 * PC used to move past those too, or on MIPS to the successor of the last
 * system call, or to 0. */

static const uint64_t code_start = 0x10000;

typedef struct {
    const char *name;
    const char *code;
    size_t len;
    uint64_t at;      /* offset of the instruction that raises */
    int syscall;
} Case;

static const Case cases[] = {
    /* nop; break */
    {"break", "\x00\x00\x00\x00\x0d\x00\x00\x00", 8, 4, 0},
    /* nop; a reserved instruction */
    {"reserved", "\x00\x00\x00\x00\xff\xff\xff\xff", 8, 4, 0},
    /* syscall continues after itself */
    {"syscall", "\x0c\x00\x00\x00", 4, 0, 1},
};

static uint32_t hook_pc;
static int hook_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    OK(uc_reg_read(uc, UC_MIPS_REG_PC, &hook_pc));
    OK(uc_emu_stop(uc));
}

static void test_mips_exception_pc(void)
{
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const Case *c = &cases[i];
        uint64_t expect = code_start + c->at + (c->syscall ? 4 : 0);
        uint32_t pc = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
        OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
        OK(uc_mem_write(uc, code_start, c->code, c->len));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
        hook_pc = 0;
        hook_count = 0;
        OK(uc_emu_start(uc, code_start, code_start + c->len, 0, 0));
        OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
        TEST_CHECK(hook_count == 1);
        TEST_CHECK(hook_pc == expect);
        TEST_MSG("%s: hook pc 0x%llx, expected 0x%llx", c->name,
                 (unsigned long long)hook_pc, (unsigned long long)expect);
        TEST_CHECK(pc == expect);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_mips_exception_pc", test_mips_exception_pc},
             {NULL, NULL}};
