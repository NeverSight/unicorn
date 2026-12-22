/* Original explicit-length string compare regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_STRING_LENGTH_VALUE(Name, Value)                                \
    static const uint64_t Name = Value;
#include "x86_string_lengths.def"
#undef UC_X86_STRING_LENGTH_VALUE

typedef struct {
    const char *Name;
    uint64_t AX, DX;
    bool Mask;
    uint64_t Flags, CX, High, Low;
    uint8_t Bytes[8];
    size_t Size;
} LengthCase;

static const LengthCase Cases[] = {
#define UC_X86_STRING_LENGTH_CASE(Name, AX, DX, Mask, Flags, CX, High, Low,    \
                                  ...)                                         \
    {#Name, AX,   DX,  Mask,          Flags,                                   \
     CX,    High, Low, {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_string_lengths.def"
#undef UC_X86_STRING_LENGTH_CASE
};

/* PCMPESTRI and PCMPESTRM clamp the magnitude of each explicit length to
 * the element count, reading all 64 bits under REX.W or VEX.W. */
static void run_cases(uint64_t Limit)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const LengthCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint8_t Left[16], Right[16];
        uint64_t Value[2], CX = 0, Flags = 0, AX = Case->AX, DX = Case->DX;
        TEST_CASE(Case->Name);
        for (int B = 0; B < 16; ++B) {
            Left[B] = (uint8_t)(0x41 + B % 5);
            Right[B] = (uint8_t)(0x41 + B % 3);
        }
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
        OK(uc_reg_write(UC, UC_X86_REG_XMM0, Left));
        OK(uc_reg_write(UC, UC_X86_REG_XMM1, Right));
        OK(uc_reg_write(UC, UC_X86_REG_RAX, &AX));
        OK(uc_reg_write(UC, UC_X86_REG_RDX, &DX));
        OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
        OK(uc_reg_read(UC, UC_X86_REG_RFLAGS, &Flags));
        TEST_CHECK((Flags & FlagMask) == Case->Flags);
        TEST_MSG("flags %03llx", (unsigned long long)(Flags & FlagMask));
        if (Case->Mask) {
            OK(uc_reg_read(UC, UC_X86_REG_XMM0, Value));
            TEST_CHECK(Value[0] == Case->Low && Value[1] == Case->High);
            TEST_MSG("xmm0 %016llx%016llx", (unsigned long long)Value[1],
                     (unsigned long long)Value[0]);
        } else {
            OK(uc_reg_read(UC, UC_X86_REG_RCX, &CX));
            TEST_CHECK(CX == Case->CX);
            TEST_MSG("rcx %llx", (unsigned long long)CX);
        }
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

static void GenericEntry(void)
{
    run_cases(Timeout);
}

static void ResidentEntry(void)
{
    run_cases(0);
}

TEST_LIST = {
#define UC_X86_STRING_LENGTH_TEST(Name) {#Name, Name},
#include "x86_string_lengths.def"
#undef UC_X86_STRING_LENGTH_TEST
    {NULL, NULL}};
