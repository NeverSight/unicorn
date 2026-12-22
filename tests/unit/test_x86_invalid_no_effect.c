/* Original invalid-instruction regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_INVALID_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_invalid_no_effect.def"
#undef UC_X86_INVALID_VALUE

typedef struct {
  const char *Name;
  uint8_t Bytes[8];
  size_t Size;
} InvalidCase;

static const InvalidCase Cases[] = {
#define UC_X86_INVALID_CASE(Name, ...)                                         \
  {#Name, {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_invalid_no_effect.def"
#undef UC_X86_INVALID_CASE
};

/* The decoder may emit part of an MMX instruction, such as entering MMX
 * state, before it finds the encoding invalid. The #UD must leave the x87
 * tag word and stack top unchanged. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const InvalidCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uint16_t Tag = (uint16_t)AllEmpty, Status = (uint16_t)TopSeven;
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(uc_reg_write(UC, UC_X86_REG_FPTAG, &Tag));
    OK(uc_reg_write(UC, UC_X86_REG_FPSW, &Status));
    uc_assert_err(UC_ERR_INSN_INVALID,
                  uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_FPTAG, &Tag));
    OK(uc_reg_read(UC, UC_X86_REG_FPSW, &Status));
    TEST_CHECK(Tag == AllEmpty);
    TEST_MSG("tag %#x", Tag);
    TEST_CHECK(Status == TopSeven);
    TEST_MSG("status %#x", Status);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_INVALID_TEST(Name) {#Name, Name},
#include "x86_invalid_no_effect.def"
#undef UC_X86_INVALID_TEST
    {NULL, NULL}};
