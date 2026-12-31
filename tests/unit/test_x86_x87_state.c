/* Modified by NeverD contributors, 2026-12-31:
 * encode and read the x87 memory image in little-endian order. */
/* Original x87 state regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <stdlib.h>
#include <string.h>

#define UC_X86_X87_STATE_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_x87_state.def"
#undef UC_X86_X87_STATE_VALUE

typedef struct {
    const char *Name;
    uint16_t Control, TopExponent, NextExponent;
    uint64_t TopSignificand, NextSignificand;
    const char *Operand;
    uint16_t Status, Tags;
    const char *Registers[8];
    const char *OperandAfter;
    uint8_t Bytes[24];
    size_t Size;
} StateCase;

static const StateCase Cases[] = {
#define UC_X86_X87_STATE_CASE(Name, Control, TopExp, TopSig, NextExp, NextSig, \
                              Operand, Status, Tags, R0, R1, R2, R3, R4, R5,   \
                              R6, R7, OperandAfter, ...)                       \
    {#Name,                                                                    \
     Control,                                                                  \
     TopExp,                                                                   \
     NextExp,                                                                  \
     TopSig,                                                                   \
     NextSig,                                                                  \
     Operand,                                                                  \
     Status,                                                                   \
     Tags,                                                                     \
     {R0, R1, R2, R3, R4, R5, R6, R7},                                         \
     OperandAfter,                                                             \
     {__VA_ARGS__},                                                            \
     sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_x87_state.def"
#undef UC_X86_X87_STATE_CASE
};

/* fninit; fldcw [rbx]; fld tword [rbx+0x10]; fld tword [rbx+0x20] */
static const uint8_t Prologue[] = {0xdb, 0xe3, 0xd9, 0x2b, 0xdb,
                                   0x6b, 0x10, 0xdb, 0x6b, 0x20};
/* fnstsw [rbx+0x40]; fnsave [rbx+0x80] */
static const uint8_t Epilogue[] = {0xdd, 0x7b, 0x40, 0xdd, 0xb3,
                                   0x80, 0x00, 0x00, 0x00};

static void put_extended(uint8_t *Bytes, uint16_t Exponent,
                         uint64_t Significand)
{
    store_x86_le(Bytes, 8, Significand);
    store_x86_le(Bytes + 8, 2, Exponent);
}

static void parse_bytes(const char *Text, uint8_t *Bytes, size_t Count)
{
    for (size_t I = 0; I < Count; ++I) {
        Bytes[I] = (uint8_t)strtoul(Text + 3 * I, NULL, 16);
    }
}

/* Compares one saved register, or that it is empty, with "exp:significand"
 * or "-". */
static int register_matches(const char *Expected, int Empty,
                            const uint8_t *Saved)
{
    uint16_t Exponent;
    uint64_t Significand;
    if (Expected[0] == '-') {
        return Empty;
    }
    if (Empty) {
        return 0;
    }
    Significand = load_x86_le(Saved, 8);
    Exponent = (uint16_t)load_x86_le(Saved + 8, 2);
    return Exponent == (uint16_t)strtoul(Expected, NULL, 16) &&
           Significand == strtoull(Expected + 5, NULL, 16);
}

/* x87 stack faults, constants, NaN conversions, control word loads,
 * environment formats and partial remainders as recorded on hardware. */
static void run_cases(uint64_t Limit)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const StateCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint8_t Program[64], Image[0x200] = {0}, After[10];
        size_t Size = 0;
        uint64_t BX = Data;
        uint16_t Status, Tags;
        int Top;
        TEST_CASE(Case->Name);
        memcpy(Program, Prologue, sizeof(Prologue));
        Size += sizeof(Prologue);
        memcpy(Program + Size, Case->Bytes, Case->Size);
        Size += Case->Size;
        memcpy(Program + Size, Epilogue, sizeof(Epilogue));
        Size += sizeof(Epilogue);
        store_x86_le(Image, 2, Case->Control);
        put_extended(Image + 0x10, Case->NextExponent, Case->NextSignificand);
        put_extended(Image + 0x20, Case->TopExponent, Case->TopSignificand);
        parse_bytes(Case->Operand, Image + 0x30, 10);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Program, Size));
        OK(uc_mem_write(UC, Data, Image, sizeof(Image)));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
        OK(uc_emu_start(UC, Code, Code + Size, Limit, 0));
        OK(uc_mem_read(UC, Data, Image, sizeof(Image)));
        Status = (uint16_t)load_x86_le(Image + 0x40, 2);
        Tags = (uint16_t)load_x86_le(Image + 0x88, 2);
        TEST_CHECK(Status == Case->Status);
        TEST_MSG("fsw %04x", Status);
        TEST_CHECK(Tags == Case->Tags);
        TEST_MSG("ftw %04x", Tags);
        Top = (Status >> 11) & 7;
        for (int R = 0; R < 8; ++R) {
            int Empty = ((Tags >> (2 * ((Top + R) & 7))) & 3) == 3;
            TEST_CHECK(register_matches(Case->Registers[R], Empty,
                                        Image + 0x80 + 28 + 10 * R));
            TEST_MSG("st%d, expected %s", R, Case->Registers[R]);
        }
        parse_bytes(Case->OperandAfter, After, 10);
        TEST_CHECK(memcmp(Image + 0x30, After, 10) == 0);
        TEST_MSG("operand differs from %s", Case->OperandAfter);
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
#define UC_X86_X87_STATE_TEST(Name) {#Name, Name},
#include "x86_x87_state.def"
#undef UC_X86_X87_STATE_TEST
    {NULL, NULL}};
