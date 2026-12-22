/* Original rounding-precision regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_ROUND_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_round_precision.def"
#undef UC_X86_ROUND_VALUE

typedef struct {
  const char *Name;
  uint32_t Before, After;
  uint8_t Bytes[8];
  size_t Size;
} RoundCase;

static const RoundCase Cases[] = {
#define UC_X86_ROUND_CASE(Name, Before, After, ...)                            \
  {#Name, Before, After, {__VA_ARGS__},                                        \
   sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_round_precision.def"
#undef UC_X86_ROUND_CASE
};

/* Bit 3 of a ROUND* immediate suppresses the precision exception that the
 * instruction raises, but a precision flag already in MXCSR stays set. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const RoundCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uint64_t Source[2] = {OneAndHalf, 0};
    uint32_t Control = Case->Before;
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Control));
    OK(uc_reg_write(UC, UC_X86_REG_XMM1, Source));
    OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Control));
    TEST_CHECK(Control == Case->After);
    TEST_MSG("mxcsr %#x, expected %#x", Control, Case->After);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_ROUND_TEST(Name) {#Name, Name},
#include "x86_round_precision.def"
#undef UC_X86_ROUND_TEST
    {NULL, NULL}};
