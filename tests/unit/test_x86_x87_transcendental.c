/* Modified by NeverD contributors, 2026-12-31:
 * encode and read the x87 memory image in little-endian order. */
/* Original x87 transcendental regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

#define UC_X86_X87T_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_x87_transcendental.def"
#undef UC_X86_X87T_VALUE

typedef struct {
    uint16_t Exponent;
    uint64_t Significand;
} Extended;

typedef struct {
    const char *Name;
    uint16_t Control;
    Extended Top, Next;
    uint16_t Status;
    Extended First, Second;
    uint8_t Bytes[2];
} TranscendentalCase;

static const TranscendentalCase Cases[] = {
#define UC_X86_X87T_CASE(Name, Control, TopExp, TopSig, NextExp, NextSig,      \
                         Status, FirstExp, FirstSig, SecondExp, SecondSig, B0, \
                         B1)                                                   \
    {#Name,                                                                    \
     Control,                                                                  \
     {TopExp, TopSig},                                                         \
     {NextExp, NextSig},                                                       \
     Status,                                                                   \
     {FirstExp, FirstSig},                                                     \
     {SecondExp, SecondSig},                                                   \
     {B0, B1}},
#include "x86_x87_transcendental.def"
#undef UC_X86_X87T_CASE
};

/* FNINIT; FLDCW [rbx]; FLD m80 [rbx+0x10]; FLD m80 [rbx+0x20] */
static const uint8_t Prologue[] = {0xdb, 0xe3, 0xd9, 0x2b, 0xdb,
                                   0x6b, 0x10, 0xdb, 0x6b, 0x20};
/* FNSTSW [rbx+0x40]; FSTP m80 [rbx+0x50]; FSTP m80 [rbx+0x60] */
static const uint8_t Epilogue[] = {0xdd, 0x7b, 0x40, 0xdb, 0x7b,
                                   0x50, 0xdb, 0x7b, 0x60};

static void put_extended(uint8_t *Bytes, Extended Value)
{
    store_x86_le(Bytes, 8, Value.Significand);
    store_x86_le(Bytes + 8, 2, Value.Exponent);
}

static bool same_extended(const uint8_t *Bytes, Extended Value)
{
    Extended Got;

    Got.Significand = load_x86_le(Bytes, 8);
    Got.Exponent = (uint16_t)load_x86_le(Bytes + 8, 2);
    return Got.Exponent == Value.Exponent &&
           Got.Significand == Value.Significand;
}

/* F2XM1, FYL2X, FYL2XP1, FPATAN, FSIN, FCOS, FSINCOS and FPTAN return the
 * processor's results, status flags and condition codes. */
static void Transcendentals(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const TranscendentalCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint8_t Program[32], Image[0x80] = {0};
        size_t Size = 0;
        uint64_t BX = Data;
        uint16_t Status;

        TEST_CASE(Case->Name);
        memcpy(Program, Prologue, sizeof(Prologue));
        Size += sizeof(Prologue);
        memcpy(Program + Size, Case->Bytes, sizeof(Case->Bytes));
        Size += sizeof(Case->Bytes);
        memcpy(Program + Size, Epilogue, sizeof(Epilogue));
        Size += sizeof(Epilogue);
        store_x86_le(Image, 2, Case->Control);
        put_extended(Image + 0x10, Case->Next);
        put_extended(Image + 0x20, Case->Top);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Program, Size));
        OK(uc_mem_write(UC, Data, Image, sizeof(Image)));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
        OK(uc_emu_start(UC, Code, Code + Size, 0, 0));
        OK(uc_mem_read(UC, Data, Image, sizeof(Image)));
        Status = (uint16_t)load_x86_le(Image + 0x40, 2);
        TEST_CHECK(Status == Case->Status);
        TEST_MSG("fsw %04x", Status);
        TEST_CHECK(same_extended(Image + 0x50, Case->First));
        TEST_MSG("first %04x %016llx", (unsigned)load_x86_le(Image + 0x58, 2),
                 (unsigned long long)load_x86_le(Image + 0x50, 8));
        TEST_CHECK(same_extended(Image + 0x60, Case->Second));
        TEST_MSG("second %04x %016llx", (unsigned)load_x86_le(Image + 0x68, 2),
                 (unsigned long long)load_x86_le(Image + 0x60, 8));
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {
#define UC_X86_X87T_TEST(Name) {#Name, Name},
#include "x86_x87_transcendental.def"
#undef UC_X86_X87T_TEST
    {NULL, NULL}};
