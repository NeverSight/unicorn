/* Original legacy-form regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_LEGACY_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_legacy_forms.def"
#undef UC_X86_LEGACY_VALUE

typedef struct {
  const char *Name;
  bool Accepted;
  uint8_t Bytes[8];
  size_t Size;
} LegacyCase;

static const LegacyCase Cases[] = {
#define UC_X86_LEGACY_CASE(Name, Accepted, ...)                                \
  {#Name, Accepted, {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_legacy_forms.def"
#undef UC_X86_LEGACY_CASE
};

/* The hint opcodes 0F 18 and 0F 0D are NOPs with a register operand too;
 * MOVNTI, FXSAVE, FXRSTOR, LDMXCSR and STMXCSR take no 66, F2 or F3
 * prefix; the MMX and SSE shifts by an immediate, MOVQ2DQ and MOVDQ2Q
 * take only a register operand; VCVTPH2PS has no legacy form. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const LegacyCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uint64_t BX = Data, AX = Accumulator, R8 = Extended;
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &AX));
    OK(uc_reg_write(UC, UC_X86_REG_R8, &R8));
    uc_assert_err((Case->Accepted ? UC_ERR_OK : UC_ERR_INSN_INVALID),
                  uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RAX, &AX));
    OK(uc_reg_read(UC, UC_X86_REG_R8, &R8));
    TEST_CHECK(AX == Accumulator && R8 == Extended);
    TEST_MSG("rax %#llx r8 %#llx", (unsigned long long)AX,
             (unsigned long long)R8);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_LEGACY_TEST(Name) {#Name, Name},
#include "x86_legacy_forms.def"
#undef UC_X86_LEGACY_TEST
    {NULL, NULL}};
