/* Modified by NeverD contributors, 2026-12-31:
 * encode the float lanes for registers and guest memory. */
/* Original 32-bit VEX regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

#define UC_X86_VEX32_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_vex_compat.def"
#undef UC_X86_VEX32_VALUE

typedef struct {
    const char *Name;
    bool Undefined;
    uint32_t Xmm0[4];
    uint32_t Eax;
    uint8_t Bytes[8];
    size_t Size;
} VexCase;

static const VexCase Cases[] = {
#define UC_X86_VEX32_CASE(Name, Undefined, X0, X1, X2, X3, Eax, ...)           \
    {#Name, Undefined,     {X0, X1, X2, X3},                                   \
     Eax,   {__VA_ARGS__}, sizeof((uint8_t[]){__VA_ARGS__})},
#include "x86_vex_compat.def"
#undef UC_X86_VEX32_CASE
};

/* Outside 64-bit mode the processor ignores VEX.B, the top bit of a VEX.vvvv
 * or is4 register and VEX.W for the GPR forms of VMOVD, VPEXTRD and VPINSRD,
 * but an unused VEX.vvvv must still be 1111b. */
static void CompatibilityModeVex(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const VexCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint32_t Eax = (uint32_t)EaxIn, Ecx = (uint32_t)EcxIn,
                 Ebx = (uint32_t)Data;
        float Memory[4] = {5, 6, 7, 8};
        uint32_t Xmm0[4];
        uc_err Err;

        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
        OK(WRITE_VALUES(UC, Data, Memory, sizeof(Memory)));
        for (int Reg = 0; Reg < 8; ++Reg) {
            float Lanes[4];
            for (int Lane = 0; Lane < 4; ++Lane) {
                Lanes[Lane] = (float)((Reg + 1) * (1 << Lane));
                if (Reg == 3 && Lane % 2 == 0) {
                    Lanes[Lane] = -Lanes[Lane];
                }
            }
            OK(WRITE_VECTOR(UC, UC_X86_REG_XMM0 + Reg, Lanes));
        }
        OK(uc_reg_write(UC, UC_X86_REG_EAX, &Eax));
        OK(uc_reg_write(UC, UC_X86_REG_ECX, &Ecx));
        OK(uc_reg_write(UC, UC_X86_REG_EBX, &Ebx));
        Err = uc_emu_start(UC, Code, Code + Case->Size, 0, 0);
        TEST_CHECK(Err == (Case->Undefined ? UC_ERR_INSN_INVALID : UC_ERR_OK));
        TEST_MSG("%s: %s", Case->Name, uc_strerror(Err));
        if (!Case->Undefined) {
            OK(READ_VECTOR(UC, UC_X86_REG_XMM0, Xmm0));
            OK(uc_reg_read(UC, UC_X86_REG_EAX, &Eax));
            TEST_CHECK(memcmp(Xmm0, Case->Xmm0, sizeof(Xmm0)) == 0);
            TEST_MSG("%s: xmm0 %08x %08x %08x %08x", Case->Name, Xmm0[0],
                     Xmm0[1], Xmm0[2], Xmm0[3]);
            TEST_CHECK(Eax == Case->Eax);
            TEST_MSG("%s: eax %08x", Case->Name, Eax);
        }
        OK(uc_close(UC));
    }
}

TEST_LIST = {
#define UC_X86_VEX32_TEST(Name) {#Name, Name},
#include "x86_vex_compat.def"
#undef UC_X86_VEX32_TEST
    {NULL, NULL}};
