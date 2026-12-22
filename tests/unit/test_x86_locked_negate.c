/* Original locked NEG regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_LOCKED_NEG_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_locked_negate.def"
#undef UC_X86_LOCKED_NEG_VALUE

typedef struct {
    int Bits;
    uint64_t Before, After, Flags;
} NegCase;

static const NegCase Cases[] = {
#define UC_X86_LOCKED_NEG_CASE(Bits, Before, After, Flags)                     \
    {Bits, Before, After, Flags},
#include "x86_locked_negate.def"
#undef UC_X86_LOCKED_NEG_CASE
};

/* LOCK NEG stores the negation and sets the flags of that result, not of
 * the value it read. */
static void LockedNegate(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const NegCase *Case = &Cases[I];
        /* lock neg byte/word/dword/qword [rbx] */
        static const uint8_t Byte[] = {0xf0, 0xf6, 0x1b};
        static const uint8_t Word[] = {0x66, 0xf0, 0xf7, 0x1b};
        static const uint8_t Dword[] = {0xf0, 0xf7, 0x1b};
        static const uint8_t Qword[] = {0xf0, 0x48, 0xf7, 0x1b};
        const uint8_t *Bytes = Case->Bits == 8    ? Byte
                               : Case->Bits == 16 ? Word
                               : Case->Bits == 32 ? Dword
                                                  : Qword;
        size_t Size = Case->Bits == 8    ? sizeof(Byte)
                      : Case->Bits == 16 ? sizeof(Word)
                      : Case->Bits == 32 ? sizeof(Dword)
                                         : sizeof(Qword);
        uc_engine *UC = NULL;
        uint64_t BX = Data, Value = Case->Before, Flags = 0;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Bytes, Size));
        OK(uc_mem_write(UC, Data, &Value, sizeof(Value)));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
        OK(uc_emu_start(UC, Code, Code + Size, 0, 0));
        OK(uc_mem_read(UC, Data, &Value, sizeof(Value)));
        OK(uc_reg_read(UC, UC_X86_REG_RFLAGS, &Flags));
        TEST_CHECK(Value == Case->After);
        TEST_MSG("%d bits of %016llx: %016llx", Case->Bits,
                 (unsigned long long)Case->Before, (unsigned long long)Value);
        TEST_CHECK((Flags & FlagMask) == Case->Flags);
        TEST_MSG("%d bits of %016llx: flags %03llx", Case->Bits,
                 (unsigned long long)Case->Before,
                 (unsigned long long)(Flags & FlagMask));
        OK(uc_close(UC));
    }
}

TEST_LIST = {
#define UC_X86_LOCKED_NEG_TEST(Name) {#Name, Name},
#include "x86_locked_negate.def"
#undef UC_X86_LOCKED_NEG_TEST
    {NULL, NULL}};
