/* Original PPC AltiVec decode regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Bit 31 belongs to the VX-form extended opcode, and the six-bit VA-form
 * extended opcode ends in it. The decoder ignored it for most AltiVec
 * instructions, so an encoding the 7457 does not implement ran as its
 * even neighbour: vsrq as vsrb, vmsumudm as vmladduhm. vmulouw, an ISA
 * 2.07 instruction, ran on any AltiVec processor. Each of these is an
 * illegal instruction on the 7457. */

static const uint64_t code_start = 0x10000;

typedef struct {
    const char *name;
    const char *code;
    int raises;
} Case;

static const Case cases[] = {
    {"vsrb", "\x10\x01\x12\x04", 0},
    {"vsrb with bit 31 (vsrq)", "\x10\x01\x12\x05", 1},
    {"vmladduhm", "\x10\x01\x10\xe2", 0},
    {"vmladduhm with bit 31 (vmsumudm)", "\x10\x01\x10\xe3", 1},
    {"vmulouw", "\x10\x01\x10\x88", 1},
    {"mfvscr", "\x10\x00\x06\x04", 0},
    {"mfvscr with bit 31", "\x10\x00\x06\x05", 1},
    {"vcmpgtub", "\x10\x01\x12\x06", 0},
    {"vcmpgtub with bit 31", "\x10\x01\x12\x07", 1},
    {"vupkhsb", "\x10\x00\x12\x0e", 0},
    {"vupkhsb with bit 31", "\x10\x00\x12\x0f", 1},
    {"vcfux", "\x10\x01\x13\x0a", 0},
    {"vcfux with bit 31", "\x10\x01\x13\x0b", 1},
    {"vand", "\x10\x01\x14\x04", 0},
    {"vand with bit 31", "\x10\x01\x14\x05", 1},
};

static int hook_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    OK(uc_emu_stop(uc));
}

static void test_ppc_altivec_decode(void)
{
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const Case *c = &cases[i];
        uint32_t msr, pc = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, code_start, c->code, 4));
        OK(uc_reg_read(uc, UC_PPC_REG_MSR, &msr));
        msr |= 1u << 25; /* VEC */
        OK(uc_reg_write(uc, UC_PPC_REG_MSR, &msr));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
        hook_count = 0;
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        OK(uc_reg_read(uc, UC_PPC_REG_PC, &pc));
        TEST_CHECK(hook_count == c->raises);
        TEST_CHECK(pc == code_start + (c->raises ? 0 : 4));
        TEST_MSG("%s: %d interrupts, pc 0x%x", c->name, hook_count, pc);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_ppc_altivec_decode", test_ppc_altivec_decode},
             {NULL, NULL}};
