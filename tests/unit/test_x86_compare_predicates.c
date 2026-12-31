/* Modified by NeverD contributors, 2026-12-31:
 * transfer vector lanes in register order. */
/* Original compare-predicate regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"

#define UC_X86_COMPARE_VALUE(Name, Value) static const uint64_t Name = Value;
#define UC_X86_COMPARE_INPUT(Name, ...)                                        \
  static const uint32_t Name[8] = {__VA_ARGS__};
#include "x86_compare_predicates.def"
#undef UC_X86_COMPARE_INPUT
#undef UC_X86_COMPARE_VALUE

typedef struct {
  const char *Name;
  uint32_t Result[8];
  uint32_t Control;
  uint8_t Bytes[8];
  size_t Size;
} CompareCase;

static const CompareCase Cases[] = {
#define UC_X86_COMPARE_CASE(Name, L0, L1, L2, L3, L4, L5, L6, L7, Control,     \
                            ...)                                               \
  {#Name,         {L0, L1, L2, L3, L4, L5, L6, L7},                            \
   Control,       {__VA_ARGS__},                                               \
   sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_compare_predicates.def"
#undef UC_X86_COMPARE_CASE
};

/* CMPPS uses the low three predicate bits and VCMPPS the low five; the
 * processor ignores the rest. Predicates 8 to 31 pick their own relations,
 * and bit 4 swaps whether a quiet NaN signals invalid. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const CompareCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uint32_t Value[8], Status = (uint32_t)Control;
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(WRITE_VECTOR(UC, UC_X86_REG_YMM0, First));
    OK(WRITE_VECTOR(UC, UC_X86_REG_YMM1, Second));
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Status));
    OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(READ_VECTOR(UC, UC_X86_REG_YMM0, Value));
    OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Status));
    for (int L = 0; L < 8; ++L) {
      TEST_CHECK(Value[L] == Case->Result[L]);
      TEST_MSG("lane %d: %#x, expected %#x", L, Value[L], Case->Result[L]);
    }
    TEST_CHECK(Status == Case->Control);
    TEST_MSG("mxcsr %#x, expected %#x", Status, Case->Control);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_COMPARE_TEST(Name) {#Name, Name},
#include "x86_compare_predicates.def"
#undef UC_X86_COMPARE_TEST
    {NULL, NULL}};
