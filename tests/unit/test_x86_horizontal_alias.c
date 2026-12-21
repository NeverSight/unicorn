/* Original horizontal-operation regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

#define UC_X86_HORIZONTAL_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_horizontal_alias.def"
#undef UC_X86_HORIZONTAL_VALUE

typedef struct {
  const char *Name;
  int Register;
  uint64_t Input[2], Result[2];
  uint8_t Bytes[8];
  size_t Size;
} VectorCase;

typedef struct {
  const char *Name;
  int Register;
  uint64_t Input, Result;
  uint8_t Bytes[8];
  size_t Size;
} MMXCase;

static const VectorCase VectorCases[] = {
#define UC_X86_HORIZONTAL_XMM(Name, Register, InLow, InHigh, OutLow, OutHigh,  \
                              ...)                                             \
  {#Name, Register, {InLow, InHigh}, {OutLow, OutHigh}, {__VA_ARGS__},         \
   sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_horizontal_alias.def"
#undef UC_X86_HORIZONTAL_XMM
};

static const MMXCase MMXCases[] = {
#define UC_X86_HORIZONTAL_MMX(Name, Register, Input, Result, ...)              \
  {#Name, Register, Input, Result, {__VA_ARGS__},                              \
   sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_horizontal_alias.def"
#undef UC_X86_HORIZONTAL_MMX
};

static uc_engine *open_code(const uint8_t *Bytes, size_t Size) {
  uc_engine *UC = NULL;
  OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
  OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
  OK(uc_mem_write(UC, Code, Bytes, Size));
  return UC;
}

/* PHADD and PHSUB read every lane of both operands. With the source as the
 * destination, as in PHADDD XMM0, XMM0, results must come from the original
 * lanes, not from lanes the instruction has already written. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(VectorCases) / sizeof(VectorCases[0]); ++I) {
    const VectorCase *Case = &VectorCases[I];
    uint64_t Value[2];
    uc_engine *UC = open_code(Case->Bytes, Case->Size);
    TEST_CASE(Case->Name);
    memcpy(Value, Case->Input, sizeof(Value));
    OK(uc_reg_write(UC, Case->Register, Value));
    OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_reg_read(UC, Case->Register, Value));
    TEST_CHECK(Value[0] == Case->Result[0] && Value[1] == Case->Result[1]);
    TEST_MSG("%016llx%016llx", (unsigned long long)Value[1],
             (unsigned long long)Value[0]);
    OK(uc_close(UC));
  }
  for (size_t I = 0; I < sizeof(MMXCases) / sizeof(MMXCases[0]); ++I) {
    const MMXCase *Case = &MMXCases[I];
    uint8_t Raw[10];
    uint16_t Exponent = UINT16_MAX;
    uint64_t Value;
    uc_engine *UC = open_code(Case->Bytes, Case->Size);
    TEST_CASE(Case->Name);
    /* MMX register N is the significand of physical x87 register N. */
    memcpy(Raw, &Case->Input, 8);
    memcpy(Raw + 8, &Exponent, 2);
    OK(uc_reg_write(UC, UC_X86_REG_FP0 + Case->Register, Raw));
    OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_FP0 + Case->Register, Raw));
    memcpy(&Value, Raw, 8);
    TEST_CHECK(Value == Case->Result);
    TEST_MSG("%016llx", (unsigned long long)Value);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_HORIZONTAL_TEST(Name) {#Name, Name},
#include "x86_horizontal_alias.def"
#undef UC_X86_HORIZONTAL_TEST
    {NULL, NULL}};
