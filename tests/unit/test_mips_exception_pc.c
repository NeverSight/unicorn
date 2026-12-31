/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original MIPS exception PC regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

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

static void on_bad_base(uc_engine *uc, uint32_t intno, void *user_data)
{
    const uint32_t good = *(const uint32_t *)user_data;

    hook_count++;
    OK(uc_reg_write(uc, UC_MIPS_REG_A0, &good));
}

/* A hook that gives the access another address deals with its exception: the
 * run goes on, and returns no error. Without a hook the run ends with one. */
static void test_mips_handled_access(void)
{
    /* lw $t0, ($a0) or sw $t0, ($a0); addiu $t1, $zero, 5 */
    static const uint32_t insns[2][2] = {{0x8c880000, 0x24090005},
                                         {0xac880000, 0x24090005}};
    static const struct {
        uint32_t base;
        uc_err errors[2];
    } bases[] = {
        /* an address that is not aligned; one that needs an entry of the TLB */
        {0x11002, {UC_ERR_READ_UNALIGNED, UC_ERR_WRITE_UNALIGNED}},
        {0xc0000000, {UC_ERR_READ_UNMAPPED, UC_ERR_WRITE_UNMAPPED}}};

    for (unsigned i = 0; i < 8; i++) {
        const unsigned store = i & 1, hooked = i >> 1 & 1, b = i >> 2;
        const uint32_t good = 0x11000, word = 0x12345678, value = 0x9abcdef0;
        const uc_err want = hooked ? UC_ERR_OK : bases[b].errors[store];
        uint32_t t0 = 0, t1 = 0, memory = 0;
        uc_engine *uc;
        uc_hook hook;
        uc_err err;

        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
        OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
        guest_write_le_words(uc, code_start, insns[store], 2);
        guest_write_le32(uc, good, word);
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &bases[b].base));
        OK(uc_reg_write(uc, UC_MIPS_REG_T0, &value));
        if (hooked) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_bad_base, (void *)&good,
                           1, 0));
        }
        hook_count = 0;
        err = uc_emu_start(uc, code_start, code_start + 8, 0, 0);
        OK(uc_reg_read(uc, UC_MIPS_REG_T0, &t0));
        OK(uc_reg_read(uc, UC_MIPS_REG_T1, &t1));
        memory = guest_read_le32(uc, good);
        TEST_CHECK(err == want);
        TEST_MSG("%s %08x, %s: %s", store ? "sw" : "lw", bases[b].base,
                 hooked ? "hooked" : "not hooked", uc_strerror(err));
        TEST_CHECK(hook_count == (int)hooked);
        TEST_CHECK(t0 == (hooked && !store ? word : value));
        TEST_CHECK(memory == (hooked && store ? value : word));
        TEST_CHECK(t1 == (hooked ? 5 : 0));
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_mips_exception_pc", test_mips_exception_pc},
             {"test_mips_handled_access", test_mips_handled_access},
             {NULL, NULL}};
