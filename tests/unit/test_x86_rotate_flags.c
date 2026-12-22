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

/* SHRD of 64 bits by more than one bit, E-core results: OF compares the
 * result's sign with that of the value one step before, whose top bits
 * came from the source, as the engine does for 16 and 32 bits. */
typedef struct {
    uint8_t code[5];
    uint8_t length;
    uint64_t rax, rdx, count, flags, expect_rax, expect_flags;
} double_shift_case;

static const double_shift_case double_shifts[] = {
    /* shrd rax, rdx, cl */
    {{0x48, 0x0f, 0xad, 0xd0}, 4, 0xdab2a6bc352c3271, 0x08dd707c0134fced, 2,
     0x800, 0x76aca9af0d4b0c9c, 0x804},
    {{0x48, 0x0f, 0xad, 0xd0}, 4, 0xba2852886471348a, 0x59129788a2aefe4b, 2,
     0x085, 0xee8a14a2191c4d22, 0x085},
    /* shrd rax, rdx, 2 */
    {{0x48, 0x0f, 0xac, 0xd0, 0x02}, 5, 0x5383d0e01e7e4c36, 0xffe2ab2185116f99,
     0, 0x054, 0x54e0f438079f930d, 0x801},
};

static void test_x86_double_shift_flags(void)
{
    for (size_t i = 0; i < sizeof(double_shifts) / sizeof(double_shifts[0]);
         i++) {
        const double_shift_case *c = &double_shifts[i];
        uc_engine *uc = NULL;
        uint64_t rax = c->rax, rdx = c->rdx, rcx = c->count;
        uint64_t flags = 0x202 | c->flags;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, 0x1000, c->code, c->length));
        OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
        OK(uc_reg_write(uc, UC_X86_REG_RDX, &rdx));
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
             {"test_x86_double_shift_flags", test_x86_double_shift_flags},
             {NULL, NULL}};
