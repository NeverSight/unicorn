/* Original rotate-through-carry flag regression, NeverD contributors,
 * 2026-12-22. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* RCL and RCR by CL. For a count above 1 the SDM leaves OF undefined; the
 * E-cores of an Intel Core i9-13900H give the one-bit rule applied to the
 * result: RCL the result's sign XOR the new CF, RCR the XOR of its two top
 * bits. The cases are E-core results, the first of each pair with a count
 * above 1 and the second with a count of 1, which the SDM defines. */
typedef struct {
    uint8_t code[3];
    uint8_t length;
    uint64_t rax, count, flags, expect_rax, expect_flags;
} rotate_case;

static const rotate_case cases[] = {
    /* rcl al, cl */
    {{0xd2, 0xd0}, 2, 0x7723ff8b088fc6b0, 2, 0x804, 0x7723ff8b088fc6c1, 0x804},
    {{0xd2, 0xd0}, 2, 0xa66bcfd0851f1e43, 1, 0x055, 0xa66bcfd0851f1e87, 0x854},
    /* rcl ax, cl */
    {{0x66, 0xd3, 0xd0}, 3, 0xd7570facdd65b753, 2, 0x890, 0xd7570facdd65dd4d, 0x890},
    {{0x66, 0xd3, 0xd0}, 3, 0x00000000ffffffff, 1, 0x040, 0x00000000fffffffe, 0x041},
    /* rcl eax, cl */
    {{0xd3, 0xd0}, 2, 0x000000007fffffff, 2, 0x055, 0x00000000fffffffe, 0x055},
    {{0xd3, 0xd0}, 2, 0xc4a95ea046048cf6, 1, 0x081, 0x000000008c0919ed, 0x880},
    /* rcl rax, cl */
    {{0x48, 0xd3, 0xd0}, 3, 0x5891cae1479be5d0, 2, 0x050, 0x62472b851e6f9740, 0x851},
    {{0x48, 0xd3, 0xd0}, 3, 0xd9676eb933241d8a, 1, 0x094, 0xb2cedd7266483b14, 0x095},
    /* rcr al, cl */
    {{0xd2, 0xd8}, 2, 0xd6511f49d0a076ef, 2, 0x804, 0xd6511f49d0a076bb, 0x805},
    {{0xd2, 0xd8}, 2, 0x455e0b2dc8abcd19, 1, 0x895, 0x455e0b2dc8abcd8c, 0x895},
    /* rcr ax, cl */
    {{0x66, 0xd3, 0xd8}, 3, 0x7fffffffffffffff, 2, 0x0d4, 0x7fffffffffffbfff, 0x8d5},
    {{0x66, 0xd3, 0xd8}, 3, 0xbd353ec32553bb3e, 1, 0x840, 0xbd353ec325535d9f, 0x840},
    /* rcr eax, cl */
    {{0xd3, 0xd8}, 2, 0x5d36d5f5da4eac63, 2, 0x0c4, 0x00000000b693ab18, 0x8c5},
    {{0xd3, 0xd8}, 2, 0xc000000000000003, 1, 0x0c1, 0x0000000080000001, 0x8c1},
    /* rcr rax, cl */
    {{0x48, 0xd3, 0xd8}, 3, 0x0000000000000000, 2, 0x005, 0x4000000000000000, 0x804},
    {{0x48, 0xd3, 0xd8}, 3, 0xffffffffffffffff, 1, 0x055, 0xffffffffffffffff, 0x055},
};

static void test_x86_rotate_through_carry_flags(void)
{
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const rotate_case *c = &cases[i];
        uc_engine *uc = NULL;
        uint64_t rax = c->rax, rcx = c->count, flags = 0x202 | c->flags;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, 0x1000, c->code, c->length));
        OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
        OK(uc_reg_write(uc, UC_X86_REG_RCX, &rcx));
        OK(uc_reg_write(uc, UC_X86_REG_RFLAGS, &flags));
        OK(uc_emu_start(uc, 0x1000, 0x1000 + c->length, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
        OK(uc_reg_read(uc, UC_X86_REG_RFLAGS, &flags));
        OK(uc_close(uc));
        TEST_CHECK(rax == c->expect_rax);
        TEST_CHECK((flags & 0x8d5) == c->expect_flags);
        TEST_MSG("case %u: rax %016llx flags %03llx", (unsigned)i,
                 (unsigned long long)rax, (unsigned long long)(flags & 0x8d5));
    }
}

TEST_LIST = {{"test_x86_rotate_through_carry_flags",
              test_x86_rotate_through_carry_flags},
             {NULL, NULL}};
