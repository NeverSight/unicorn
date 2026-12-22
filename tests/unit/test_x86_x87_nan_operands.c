/* Original x87 NaN operand regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* A single or double SNaN operand in memory stays signaling for the
 * operation: a QNaN in ST0 wins over it, and of two SNaNs the larger
 * significand wins, as for register operands. */
typedef struct {
    const char *Name;
    uint16_t Control;
    uint64_t Significand0;
    uint16_t Exponent0;
    uint16_t StatusAfter;
    uint64_t Significand0After;
    uint16_t Exponent0After;
    uint8_t Code[16];
} NanCase;

static const NanCase Cases[] = {
#define UC_X86_X87_NAN_CASE(Name, Control, S0, E0, StatusAfter, S0After,       \
                            E0After, ...)                                      \
    {#Name, Control, S0, E0, StatusAfter, S0After, E0After, {__VA_ARGS__}},
#include "x86_x87_nan_operands.def"
#undef UC_X86_X87_NAN_CASE
};

static const uint64_t Code = 0x1000;

static void NanOperands(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const NanCase *Case = &Cases[I];
        uint8_t Bytes[10];
        uint64_t Rbx = Code + 8, Significand;
        uint16_t Control = Case->Control, Status = 0, TagWord = 0, Exponent;
        uc_engine *UC = NULL;

        TEST_CASE(Case->Name);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(UC, Code, Case->Code, sizeof(Case->Code)));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_reg_write(UC, UC_X86_REG_FPCW, &Control));
        OK(uc_reg_write(UC, UC_X86_REG_FPSW, &Status));
        for (int J = 0; J < 8; J++) {
            Significand = J ? UINT64_C(0x8000000000000000) : Case->Significand0;
            Exponent = J ? 0x3fff : Case->Exponent0;
            memcpy(Bytes, &Significand, 8);
            memcpy(Bytes + 8, &Exponent, 2);
            OK(uc_reg_write(UC, UC_X86_REG_FP0 + J, Bytes));
        }
        OK(uc_reg_write(UC, UC_X86_REG_FPTAG, &TagWord));
        /* one instruction: the bytes after it are its memory operand */
        OK(uc_emu_start(UC, Code, Code + 8, 0, 1));
        OK(uc_reg_read(UC, UC_X86_REG_FPSW, &Status));
        OK(uc_reg_read(UC, UC_X86_REG_FP0 + ((Status >> 11) & 7), Bytes));
        memcpy(&Significand, Bytes, 8);
        memcpy(&Exponent, Bytes + 8, 2);
        TEST_CHECK(Status == Case->StatusAfter);
        TEST_MSG("status %04x, expected %04x", Status, Case->StatusAfter);
        TEST_CHECK(Significand == Case->Significand0After &&
                   Exponent == Case->Exponent0After);
        TEST_MSG("st0 %04x %016llx, expected %04x %016llx", Exponent,
                 (unsigned long long)Significand, Case->Exponent0After,
                 (unsigned long long)Case->Significand0After);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"NanOperands", NanOperands}, {NULL, NULL}};
