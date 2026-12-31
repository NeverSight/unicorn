/* Modified by NeverD contributors, 2026-12-31:
 * write vector inputs in register order. */
/* Original vector-test regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"

#define UC_X86_VTEST_VALUE(Name, Value) static const uint64_t Name = Value;
#define UC_X86_VTEST_INPUT(Name, ...)                                          \
  static const uint32_t Name[8] = {__VA_ARGS__};
#include "x86_vector_test.def"
#undef UC_X86_VTEST_INPUT
#undef UC_X86_VTEST_VALUE

typedef struct {
  const char *Name;
  bool Accepted;
  uint64_t Flags;
  uint8_t Bytes[8];
  size_t Size;
} TestCase;

static const TestCase Cases[] = {
#define UC_X86_VTEST_CASE(Name, Accepted, Flags, ...)                          \
  {#Name, Accepted, Flags, {__VA_ARGS__},                                      \
   sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_vector_test.def"
#undef UC_X86_VTEST_CASE
};

/* VTESTPS and VTESTPD take the 66 prefix and VEX.W0; VPTEST ignores
 * VEX.W. Each sets ZF and CF from the sign or every bit of the operands. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const TestCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uint64_t Flags = 0;
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(WRITE_VECTOR(UC, UC_X86_REG_YMM0, First));
    OK(WRITE_VECTOR(UC, UC_X86_REG_YMM1, Second));
    OK(uc_reg_write(UC, UC_X86_REG_RFLAGS, &Flags));
    uc_assert_err((Case->Accepted ? UC_ERR_OK : UC_ERR_INSN_INVALID),
                  uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    if (Case->Accepted) {
      OK(uc_reg_read(UC, UC_X86_REG_RFLAGS, &Flags));
      TEST_CHECK((Flags & StatusFlags) == Case->Flags);
      TEST_MSG("flags %#llx", (unsigned long long)Flags);
    }
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_VTEST_TEST(Name) {#Name, Name},
#include "x86_vector_test.def"
#undef UC_X86_VTEST_TEST
    {NULL, NULL}};
