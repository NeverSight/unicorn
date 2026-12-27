/* Original CMPXCHG8B and CMPXCHG16B flag tests, NeverD contributors,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* CMPXCHG8B and CMPXCHG16B set ZF and leave the other flags alone. The helper
 * computes them all from the last instruction that set them, and used to take
 * the one that the CPU state last had been told of for it. */
enum {
    Code = 0x1000,
    Compare = 0x1100,
    Before = 0x1200,
    Data = 0x2000,
    ZF = 0x40
};

static const struct {
    const char *name;
    uc_mode mode;
    size_t size; /* of the operand */
    /* cmp ecx, ebp; the instruction with the operand at ESI */
    uint8_t code[8];
    uint8_t length;
} cases[] = {
    {"cmpxchg8b, 32-bit", UC_MODE_32, 8, {0x39, 0xe9, 0x0f, 0xc7, 0x0e}, 5},
    {"cmpxchg8b", UC_MODE_64, 8, {0x39, 0xe9, 0x0f, 0xc7, 0x0e}, 5},
    {"lock cmpxchg8b", UC_MODE_64, 8, {0x39, 0xe9, 0xf0, 0x0f, 0xc7, 0x0e}, 6},
    {"cmpxchg16b", UC_MODE_64, 16, {0x39, 0xe9, 0x48, 0x0f, 0xc7, 0x0e}, 6},
};

static void test_x86_cmpxchg_flags(void)
{
    /* add ecx, ebp and xor ecx, ebp leave another kind of result behind */
    static const uint8_t before[][2] = {{0x01, 0xe9}, {0x31, 0xe9}};
    static const uint32_t operands[][2] = {
        {1, 2}, {2, 1},    {0x80000000, 1}, {0x7fffffff, 0xffffffff},
        {5, 5}, {0x10, 1}, {0, 0x80000000}};
    const uint64_t armed = 0x402;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc;

        OK(uc_open(UC_ARCH_X86, cases[i].mode, &uc));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, cases[i].code, sizeof(cases[i].code)));
        OK(uc_mem_write(uc, Compare, cases[i].code, 2));
        OK(uc_mem_write(uc, Before, before, sizeof(before)));
        /* A breakpoint that is armed keeps cold code out of the interpreter,
         * which stores the flags of each instruction. */
        OK(uc_reg_write(uc, UC_X86_REG_DR7, &armed));
        for (unsigned k = 0; k < 16 * 7; k++) {
            const bool equal = k & 1;
            const uint8_t memory[16] = {1, 2, 3, 4, 5, 6, 7, 8};
            uint32_t ecx = operands[k / 16][0], ebp = operands[k / 16][1];
            uint32_t flags = 0, expected = 0, esi = Data;
            uint64_t low = 0, high = 0;

            memcpy(&low, memory, cases[i].size / 2);
            memcpy(&high, memory + cases[i].size / 2, cases[i].size / 2);
            low += !equal;
            OK(uc_mem_write(uc, Data, memory, sizeof(memory)));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &esi));
            OK(uc_reg_write(uc, UC_X86_REG_EBP, &ebp));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
            /* what the comparison of the registers says */
            OK(uc_emu_start(uc, Compare, Compare + 2, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &expected));
            expected = (expected & ~ZF) | (equal ? ZF : 0);
            OK(uc_emu_start(uc, Before + (k & 2), Before + (k & 2) + 2, 0, 0));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
            OK(uc_reg_write(uc,
                            cases[i].mode == UC_MODE_64 ? UC_X86_REG_RAX
                                                        : UC_X86_REG_EAX,
                            &low));
            OK(uc_reg_write(uc,
                            cases[i].mode == UC_MODE_64 ? UC_X86_REG_RDX
                                                        : UC_X86_REG_EDX,
                            &high));
            OK(uc_emu_start(uc, Code, Code + cases[i].length, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
            TEST_CHECK(flags == expected);
            TEST_MSG("%s behind cmp of %x and %x: flags %x, not %x",
                     cases[i].name, ecx, ebp, flags, expected);
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_x86_cmpxchg_flags", test_x86_cmpxchg_flags}, {NULL, NULL}};
