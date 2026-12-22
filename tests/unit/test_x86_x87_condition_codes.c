/* Original x87 condition-code regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* Where the SDM leaves condition codes undefined, the processor keeps
 * them, and FCOMI, FUCOMI and FCMOVcc keep C1 too. An empty source is a
 * stack underflow even when a push would overflow; a stack fault clears C2
 * for FSIN, FCOS, FSINCOS and FPTAN, and C2 and C1 for FPREM and FPREM1,
 * which keep C3 and C0 for any NaN result. D9 D8+i stores and pops but
 * finds no fault in an empty ST0. A pseudo-denormal has the value it would
 * have with exponent 1; an encoding whose integer bit is clear under a
 * nonzero exponent is unsupported. */
typedef struct {
    const char *Name;
    uint16_t Control;
    uint16_t Status;
    uint8_t Tags;
    uint64_t Significand0;
    uint16_t Exponent0;
    uint64_t Significand1;
    uint16_t Exponent1;
    int Rest;
    uint16_t StatusAfter;
    uint8_t TagsAfter;
    uint64_t Significand0After;
    uint16_t Exponent0After;
    uint64_t Significand1After;
    uint16_t Exponent1After;
    uint32_t FlagsAfter;
    uint8_t Code[4];
    size_t Size;
} ConditionCase;

static const ConditionCase Cases[] = {
#define UC_X86_X87_CC_CASE(Name, Control, Status, Tags, S0, E0, S1, E1, Rest,  \
                           StatusAfter, TagsAfter, S0After, E0After, S1After, \
                           E1After, FlagsAfter, ...)                          \
    {#Name,      Control,    Status,     Tags,       S0,                      \
     E0,         S1,         E1,         Rest,       StatusAfter,             \
     TagsAfter,  S0After,    E0After,    S1After,    E1After,                 \
     FlagsAfter, {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_x87_condition_codes.def"
#undef UC_X86_X87_CC_CASE
};

static const uint64_t Code = 0x1000;
static const uint32_t ArithmeticFlags = 0x8d5;

static void put_register(uc_engine *UC, int Index, uint64_t Significand,
                         uint16_t Exponent)
{
    uint8_t Bytes[10];

    memcpy(Bytes, &Significand, 8);
    memcpy(Bytes + 8, &Exponent, 2);
    OK(uc_reg_write(UC, UC_X86_REG_FP0 + Index, Bytes));
}

static void get_register(uc_engine *UC, int Index, uint64_t *Significand,
                         uint16_t *Exponent)
{
    uint8_t Bytes[10];

    OK(uc_reg_read(UC, UC_X86_REG_FP0 + Index, Bytes));
    memcpy(Significand, Bytes, 8);
    memcpy(Exponent, Bytes + 8, 2);
}

static void ConditionCodes(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const ConditionCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint16_t Control = Case->Control, Status = Case->Status, TagWord = 0;
        uint16_t Exponent;
        uint64_t Significand, Flags = 0x202;
        uint8_t Tags = 0;
        int Top;

        TEST_CASE(Case->Name);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(UC, Code, Case->Code, Case->Size));
        OK(uc_reg_write(UC, UC_X86_REG_RFLAGS, &Flags));
        OK(uc_reg_write(UC, UC_X86_REG_FPCW, &Control));
        OK(uc_reg_write(UC, UC_X86_REG_FPSW, &Status));
        /* TOP is 0, so physical register j is ST(j). */
        for (int J = 0; J < 8; J++) {
            if (!((Case->Tags >> J) & 1)) {
                TagWord |= (uint16_t)(3 << (2 * J));
            }
            if (Case->Rest == 0) {
                put_register(UC, J,
                             (J & 1) ? UINT64_C(0xa000000000000000)
                                     : UINT64_C(0xc000000000000000),
                             (J & 1) ? 0x4001 : 0x3fff);
            } else {
                put_register(UC, J, UINT64_C(0x8000000000000000), 0x3fff);
            }
        }
        OK(uc_reg_write(UC, UC_X86_REG_FPTAG, &TagWord));
        put_register(UC, 0, Case->Significand0, Case->Exponent0);
        put_register(UC, 1, Case->Significand1, Case->Exponent1);
        OK(uc_emu_start(UC, Code, Code + Case->Size, 0, 0));

        OK(uc_reg_read(UC, UC_X86_REG_FPSW, &Status));
        OK(uc_reg_read(UC, UC_X86_REG_FPTAG, &TagWord));
        for (int J = 0; J < 8; J++) {
            if (((TagWord >> (2 * J)) & 3) != 3) {
                Tags |= (uint8_t)(1 << J);
            }
        }
        TEST_CHECK(Status == Case->StatusAfter && Tags == Case->TagsAfter);
        TEST_MSG("status %04x tags %02x, expected %04x %02x", Status, Tags,
                 Case->StatusAfter, Case->TagsAfter);
        Top = (Status >> 11) & 7;
        get_register(UC, Top, &Significand, &Exponent);
        TEST_CHECK(Significand == Case->Significand0After &&
                   Exponent == Case->Exponent0After);
        TEST_MSG("st0 %04x %016llx, expected %04x %016llx", Exponent,
                 (unsigned long long)Significand, Case->Exponent0After,
                 (unsigned long long)Case->Significand0After);
        get_register(UC, (Top + 1) & 7, &Significand, &Exponent);
        TEST_CHECK(Significand == Case->Significand1After &&
                   Exponent == Case->Exponent1After);
        TEST_MSG("st1 %04x %016llx, expected %04x %016llx", Exponent,
                 (unsigned long long)Significand, Case->Exponent1After,
                 (unsigned long long)Case->Significand1After);
        OK(uc_reg_read(UC, UC_X86_REG_RFLAGS, &Flags));
        TEST_CHECK((Flags & ArithmeticFlags) == Case->FlagsAfter);
        TEST_MSG("flags %03llx, expected %03x",
                 (unsigned long long)(Flags & ArithmeticFlags),
                 Case->FlagsAfter);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"ConditionCodes", ConditionCodes}, {NULL, NULL}};
