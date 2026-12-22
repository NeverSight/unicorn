/* Original 32-bit branch regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

typedef struct {
    const char *Name;
    uint32_t Start;
    uint8_t Bytes[8];
    size_t Size;
    uint32_t Flags, Ecx;
} BranchCase;

/* Each branch's target lies below address zero and wraps to the top of
 * the 32-bit space. */
static const BranchCase Cases[] = {
    /* jo rel32 at 0x1000, taken, to 0xfffff000 */
    {"ConditionalNear",
     0x1000,
     {0x0f, 0x80, 0xfa, 0xdf, 0xff, 0xff},
     6,
     0x802,
     0},
    /* jnz rel8 at 0, taken, to 0xfffffff2 */
    {"ConditionalShort", 0x0, {0x75, 0xf0}, 2, 0x2, 0},
    /* jmp rel8 at 0, to 0xfffffff2 */
    {"JumpShort", 0x0, {0xeb, 0xf0}, 2, 0x2, 0},
    /* loop at 0 with ECX 2, taken, to 0xfffffff2 */
    {"Loop", 0x0, {0xe2, 0xf0}, 2, 0x2, 2},
};

static uint32_t target_of(const BranchCase *Case)
{
    return Case->Start ? 0xfffff000u : 0xfffffff2u;
}

/* Outside 64-bit mode EIP wraps at 32 bits after a relative branch, so a
 * run whose end is the target stops there rather than fetching from it. */
static void WrappedTargets(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const BranchCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint32_t Eip = 0, Flags = Case->Flags, Ecx = Case->Ecx;
        uint64_t Target = target_of(Case);
        uc_err Err;

        TEST_CASE(Case->Name);
        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &UC));
        OK(uc_mem_map(UC, Case->Start & ~0xfffu, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(UC, Case->Start, Case->Bytes, Case->Size));
        OK(uc_reg_write(UC, UC_X86_REG_EFLAGS, &Flags));
        OK(uc_reg_write(UC, UC_X86_REG_ECX, &Ecx));
        Err = uc_emu_start(UC, Case->Start, Target, 0, 0);
        TEST_CHECK(Err == UC_ERR_OK);
        TEST_MSG("%s", uc_strerror(Err));
        OK(uc_reg_read(UC, UC_X86_REG_EIP, &Eip));
        TEST_CHECK(Eip == (uint32_t)Target);
        TEST_MSG("eip %08x", Eip);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"WrappedTargets", WrappedTargets}, {NULL, NULL}};
