/* Modified by NeverD contributors, 2026-12-31:
 * encode and read the x87 memory image in little-endian order. */
/* Original x87 exception-flag regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

#define UC_X86_X87_FLAGS_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_x87_exception_flags.def"
#undef UC_X86_X87_FLAGS_VALUE

typedef struct {
    uint16_t Exponent;
    uint64_t Significand;
} Extended;

typedef struct {
    const char *Name;
    uint16_t Control;
    Extended Top, Next, Memory;
    uint16_t Status;
    Extended Result, MemoryAfter;
    uint8_t Bytes[8];
    size_t Size;
} FlagCase;

static const FlagCase Cases[] = {
#define UC_X86_X87_FLAGS_CASE(Name, Control, TopExp, TopSig, NextExp, NextSig, \
                              MemExp, MemSig, Status, ResultExp, ResultSig,    \
                              AfterExp, AfterSig, ...)                         \
    {#Name,                                                                    \
     Control,                                                                  \
     {TopExp, TopSig},                                                         \
     {NextExp, NextSig},                                                       \
     {MemExp, MemSig},                                                         \
     Status,                                                                   \
     {ResultExp, ResultSig},                                                   \
     {AfterExp, AfterSig},                                                     \
     {__VA_ARGS__},                                                            \
     sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_x87_exception_flags.def"
#undef UC_X86_X87_FLAGS_CASE
};

/* fninit; fldcw [rbx]; fld tword [rbx+0x10]; fld tword [rbx+0x20] */
static const uint8_t Prologue[] = {0xdb, 0xe3, 0xd9, 0x2b, 0xdb,
                                   0x6b, 0x10, 0xdb, 0x6b, 0x20};
/* fnstsw [rbx+0x40]; fstp tword [rbx+0x50] */
static const uint8_t Epilogue[] = {0xdd, 0x7b, 0x40, 0xdb, 0x7b, 0x50};

static void put_extended(uint8_t *Bytes, Extended Value)
{
    store_x86_le(Bytes, 8, Value.Significand);
    store_x86_le(Bytes + 8, 2, Value.Exponent);
}

static Extended get_extended(const uint8_t *Bytes)
{
    Extended Value;
    Value.Significand = load_x86_le(Bytes, 8);
    Value.Exponent = (uint16_t)load_x86_le(Bytes + 8, 2);
    return Value;
}

/* x87 status flags of arithmetic, compares, loads and stores, including
 * the C1 rounding direction and the priority of the denormal flag. */
static void run_cases(uint64_t Limit)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const FlagCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint8_t Program[64], Image[0x60] = {0};
        size_t Size = 0;
        uint64_t BX = Data;
        uint16_t Status;
        Extended Result, After;
        TEST_CASE(Case->Name);
        memcpy(Program, Prologue, sizeof(Prologue));
        Size += sizeof(Prologue);
        memcpy(Program + Size, Case->Bytes, Case->Size);
        Size += Case->Size;
        memcpy(Program + Size, Epilogue, sizeof(Epilogue));
        Size += sizeof(Epilogue);
        store_x86_le(Image, 2, Case->Control);
        put_extended(Image + 0x10, Case->Next);
        put_extended(Image + 0x20, Case->Top);
        put_extended(Image + 0x30, Case->Memory);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Program, Size));
        OK(uc_mem_write(UC, Data, Image, sizeof(Image)));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
        OK(uc_emu_start(UC, Code, Code + Size, Limit, 0));
        OK(uc_mem_read(UC, Data, Image, sizeof(Image)));
        Status = (uint16_t)load_x86_le(Image + 0x40, 2);
        Result = get_extended(Image + 0x50);
        After = get_extended(Image + 0x30);
        TEST_CHECK(Status == Case->Status);
        TEST_MSG("fsw %04x", Status);
        TEST_CHECK(Result.Exponent == Case->Result.Exponent &&
                   Result.Significand == Case->Result.Significand);
        TEST_MSG("st0 %04x %016llx", Result.Exponent,
                 (unsigned long long)Result.Significand);
        TEST_CHECK(After.Exponent == Case->MemoryAfter.Exponent &&
                   After.Significand == Case->MemoryAfter.Significand);
        TEST_MSG("memory %04x %016llx", After.Exponent,
                 (unsigned long long)After.Significand);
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
#define UC_X86_X87_FLAGS_TEST(Name) {#Name, Name},
#include "x86_x87_exception_flags.def"
#undef UC_X86_X87_FLAGS_TEST
    {NULL, NULL}};
