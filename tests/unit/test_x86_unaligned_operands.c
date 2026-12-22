/* Original unaligned-operand regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

#define UC_X86_UNALIGNED_VALUE(Name, Value) static const uint64_t Name = Value;
#define UC_X86_UNALIGNED_BYTES(Name, ...)                                      \
  static const uint8_t Name[] = {__VA_ARGS__};
#include "x86_unaligned_operands.def"
#undef UC_X86_UNALIGNED_BYTES
#undef UC_X86_UNALIGNED_VALUE

static uc_engine *open_code(const uint8_t *Bytes, size_t Size) {
  uc_engine *UC = NULL;
  OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
  OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
  OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
  OK(uc_mem_write(UC, Code, Bytes, Size));
  return UC;
}

/* CVTTPS2PI reads only an m64, which need not be aligned: the last 8 bytes
 * of a page before an unmapped one are enough. */
static void truncate_singles(uint64_t Limit) {
  uint64_t Value = Singles, BX = Data + PageBytes - 8;
  uint8_t Raw[10];
  uc_engine *UC = open_code(TruncateSingles, sizeof(TruncateSingles));
  OK(uc_mem_write(UC, BX, &Value, sizeof(Value)));
  OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
  OK(uc_emu_start(UC, Code, Code + sizeof(TruncateSingles), Limit, 0));
  OK(uc_reg_read(UC, UC_X86_REG_FP0, Raw));
  memcpy(&Value, Raw, sizeof(Value));
  TEST_CHECK(Value == Truncated);
  TEST_MSG("mm0 %#llx", (unsigned long long)Value);
  OK(uc_close(UC));
}

/* PCMPxSTRx accept an unaligned memory operand. */
static void compare_strings(uint64_t Limit) {
  static const char Haystack[32] = "xxhelloyyyyyyyyyyyyyyyyy";
  static const char Needle[16] = "hello";
  uint64_t BX = Data + 1, CX = 0;
  uc_engine *UC = open_code(CompareStrings, sizeof(CompareStrings));
  OK(uc_mem_write(UC, Data, Haystack, sizeof(Haystack)));
  OK(uc_reg_write(UC, UC_X86_REG_XMM0, Needle));
  OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
  OK(uc_emu_start(UC, Code, Code + sizeof(CompareStrings), Limit, 0));
  OK(uc_reg_read(UC, UC_X86_REG_RCX, &CX));
  TEST_CHECK(CX == MatchIndex);
  TEST_MSG("rcx %llu", (unsigned long long)CX);
  OK(uc_close(UC));
}

static void GenericEntry(void) {
  truncate_singles(Timeout);
  compare_strings(Timeout);
}
static void ResidentEntry(void) {
  truncate_singles(0);
  compare_strings(0);
}

TEST_LIST = {
#define UC_X86_UNALIGNED_TEST(Name) {#Name, Name},
#include "x86_unaligned_operands.def"
#undef UC_X86_UNALIGNED_TEST
    {NULL, NULL}};
