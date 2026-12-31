/* Modified by NeverD contributors, 2026-12-31:
 * use little-endian memory operands. */
/* Original scalar VEX regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"

#define UC_X86_SCALAR_VALUE(Name, Value) static const uint64_t Name = Value;
#define UC_X86_SCALAR_BYTES(Name, ...)                                         \
  static const uint8_t Name[] = {__VA_ARGS__};
#include "x86_vex_scalar.def"
#undef UC_X86_SCALAR_BYTES
#undef UC_X86_SCALAR_VALUE

static const uint64_t Inputs[3][4] = {
#define UC_X86_SCALAR_INPUT(N, Q0, Q1, Q2, Q3) [N] = {Q0, Q1, Q2, Q3},
#include "x86_vex_scalar.def"
#undef UC_X86_SCALAR_INPUT
};

typedef struct {
  const char *Name;
  uint64_t Result[4];
  uint8_t Bytes[8];
  size_t Size;
} ScalarCase;

static const ScalarCase Cases[] = {
#define UC_X86_SCALAR_YMM(Name, Q0, Q1, Q2, Q3, ...)                           \
  {#Name, {Q0, Q1, Q2, Q3}, {__VA_ARGS__},                                     \
   sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_vex_scalar.def"
#undef UC_X86_SCALAR_YMM
};

static uc_engine *open_code(const uint8_t *Bytes, size_t Size) {
  uc_engine *UC = NULL;
  uint64_t BX = Data, Value = Memory;
  OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
  OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
  OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
  OK(uc_mem_write(UC, Code, Bytes, Size));
  OK(WRITE_VALUES(UC, Data, &Value, sizeof(Value)));
  OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
  for (int I = 0; I < 3; ++I) {
    OK(uc_reg_write(UC, UC_X86_REG_YMM0 + I, Inputs[I]));
  }
  return UC;
}

/* Scalar VEX operations ignore VEX.L: with VEX.L set they still compute
 * the low element, merge the rest of the low 128 bits from VEX.vvvv and
 * zero bits 255:128. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const ScalarCase *Case = &Cases[I];
    uint64_t Value[4];
    uc_engine *UC = open_code(Case->Bytes, Case->Size);
    TEST_CASE(Case->Name);
    OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_YMM0, Value));
    TEST_CHECK(Value[0] == Case->Result[0] && Value[1] == Case->Result[1] &&
               Value[2] == Case->Result[2] && Value[3] == Case->Result[3]);
    TEST_MSG("%016llx %016llx %016llx %016llx", (unsigned long long)Value[0],
             (unsigned long long)Value[1], (unsigned long long)Value[2],
             (unsigned long long)Value[3]);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
  {
    uint64_t Flags = 0;
    uc_engine *UC = open_code(CompareSingle, sizeof(CompareSingle));
    OK(uc_emu_start(UC, Code, Code + sizeof(CompareSingle), Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RFLAGS, &Flags));
    TEST_CHECK((Flags & 0x8d5) == CarryOnly);
    TEST_MSG("flags %#llx", (unsigned long long)Flags);
    OK(uc_close(UC));
  }
  {
    uint64_t AX = 0;
    uc_engine *UC = open_code(TruncateSingle, sizeof(TruncateSingle));
    OK(uc_emu_start(UC, Code, Code + sizeof(TruncateSingle), Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RAX, &AX));
    TEST_CHECK(AX == Truncated);
    TEST_MSG("rax %#llx", (unsigned long long)AX);
    OK(uc_close(UC));
  }
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_SCALAR_TEST(Name) {#Name, Name},
#include "x86_vex_scalar.def"
#undef UC_X86_SCALAR_TEST
    {NULL, NULL}};
