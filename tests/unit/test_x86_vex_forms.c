/* Original VEX-form regression, NeverD contributors, 2026-12-21, 2026-12-27.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_VEX_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_vex_forms.def"
#undef UC_X86_VEX_VALUE

typedef struct {
  const char *Name;
  bool Accepted;
  uint8_t Bytes[8];
  size_t Size;
} VEXCase;

static const VEXCase Cases[] = {
#define UC_X86_VEX_CASE(Name, Accepted, ...)                                   \
  {#Name, Accepted, {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_vex_forms.def"
#undef UC_X86_VEX_CASE
};

/* A VEX encoding runs only in a form the processor accepts: an unused
 * VEX.vvvv must be 1111b, VEX.L must match, register-only and memory-only
 * forms keep their operand kind, and opcodes with no VEX form raise #UD
 * instead of running their legacy SSE or MMX operation. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const VEXCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uint64_t BX = Data, Value = Control;
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(uc_mem_write(UC, Data, &Value, sizeof(Value)));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
    uc_assert_err((Case->Accepted ? UC_ERR_OK : UC_ERR_INSN_INVALID),
                  uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

/* VZEROUPPER and VZEROALL have no ModRM byte. They run as the last bytes of
 * the memory that there is. */
static void EndOfMemory(void) {
  static const struct {
    uint8_t Size, Low;
    uint8_t Bytes[4];
  } Clears[] = {{3, 7, {0xc5, 0xf8, 0x77}},
                {3, 0, {0xc5, 0xfc, 0x77}},
                {4, 7, {0xc4, 0xe1, 0x78, 0x77}}};
  for (size_t I = 0; I < sizeof(Clears) / sizeof(Clears[0]); ++I) {
    for (int Entry = 0; Entry < 2; ++Entry) {
      const uint64_t End = Code + PageBytes;
      uint64_t YMM[4] = {7, 7, 7, 7};
      uc_engine *UC = NULL;
      OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
      OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
      OK(uc_mem_write(UC, End - Clears[I].Size, Clears[I].Bytes,
                      Clears[I].Size));
      OK(uc_reg_write(UC, UC_X86_REG_YMM0, YMM));
      OK(uc_emu_start(UC, End - Clears[I].Size, End, Entry ? Timeout : 0, 0));
      OK(uc_reg_read(UC, UC_X86_REG_YMM0, YMM));
      TEST_CHECK(YMM[0] == Clears[I].Low && YMM[1] == Clears[I].Low &&
                 !YMM[2] && !YMM[3]);
      OK(uc_close(UC));
    }
  }
}

TEST_LIST = {
#define UC_X86_VEX_TEST(Name) {#Name, Name},
#include "x86_vex_forms.def"
#undef UC_X86_VEX_TEST
    {NULL, NULL}};
