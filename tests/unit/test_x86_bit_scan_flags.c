/* Original bit-scan flag regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* BSF and BSR set ZF when the source is zero and PF from the low byte the
 * destination ends up with, the index or, for a zero source, the unchanged
 * destination, and clear CF, OF, AF and SF. ANDN sets ZF and SF from its
 * result and clears the rest; BEXTR sets ZF alone. A 32-bit BEXTR reads
 * the low half of its source register only. */
typedef struct {
    const char *Name;
    uint64_t Rax, Rcx, Rdx;
    uint32_t Flags;
    uint64_t RaxAfter;
    uint32_t FlagsAfter;
    uint8_t Code[8];
    size_t Size;
} BitCase;

static const BitCase Cases[] = {
#define UC_X86_BIT_FLAGS_CASE(Name, Rax, Rcx, Rdx, Flags, RaxAfter,           \
                              FlagsAfter, ...)                                \
    {#Name,       Rax,          Rcx,                                          \
     Rdx,         Flags,        RaxAfter,                                     \
     FlagsAfter,  {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_bit_scan_flags.def"
#undef UC_X86_BIT_FLAGS_CASE
};

static const uint64_t Code = 0x1000;

static void BitScanFlags(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const BitCase *Case = &Cases[I];
        uint64_t Rax = Case->Rax, Rcx = Case->Rcx, Rdx = Case->Rdx;
        uint64_t Flags = Case->Flags;
        uc_engine *UC = NULL;

        TEST_CASE(Case->Name);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(UC, Code, Case->Code, Case->Size));
        OK(uc_reg_write(UC, UC_X86_REG_RAX, &Rax));
        OK(uc_reg_write(UC, UC_X86_REG_RCX, &Rcx));
        OK(uc_reg_write(UC, UC_X86_REG_RDX, &Rdx));
        OK(uc_reg_write(UC, UC_X86_REG_RFLAGS, &Flags));
        OK(uc_emu_start(UC, Code, Code + Case->Size, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_RAX, &Rax));
        OK(uc_reg_read(UC, UC_X86_REG_RFLAGS, &Flags));
        TEST_CHECK(Rax == Case->RaxAfter);
        TEST_MSG("rax %016llx, expected %016llx", (unsigned long long)Rax,
                 (unsigned long long)Case->RaxAfter);
        TEST_CHECK((Flags & 0x8d5) == Case->FlagsAfter);
        TEST_MSG("flags %03llx, expected %03x",
                 (unsigned long long)(Flags & 0x8d5), Case->FlagsAfter);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"BitScanFlags", BitScanFlags}, {NULL, NULL}};
