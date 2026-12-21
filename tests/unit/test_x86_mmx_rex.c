/* Original MMX REX regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

#define UC_X86_MMX_VALUE(Name, Value) static const uint64_t Name = Value;
#define UC_X86_MMX_BYTES(Name, ...) static const uint8_t Name[] = {__VA_ARGS__};
#include "x86_mmx_rex.def"
#undef UC_X86_MMX_BYTES
#undef UC_X86_MMX_VALUE

/* MMX register N is the significand of physical x87 register N; an MMX
 * write sets its exponent field to all ones. */
static void write_mmx(uc_engine *UC, int N, uint64_t Value) {
  uint8_t Raw[10];
  uint16_t Exponent = UINT16_MAX;
  memcpy(Raw, &Value, sizeof(Value));
  memcpy(Raw + 8, &Exponent, sizeof(Exponent));
  OK(uc_reg_write(UC, UC_X86_REG_FP0 + N, Raw));
}

static uint64_t read_mmx(uc_engine *UC, int N) {
  uint8_t Raw[10];
  uint64_t Value;
  OK(uc_reg_read(UC, UC_X86_REG_FP0 + N, Raw));
  memcpy(&Value, Raw, sizeof(Value));
  return Value;
}

/* An SSSE3 MMX instruction with REX.R or REX.B used to index MMX registers
 * 8 to 15, past the x87 registers, and wrote the SSE floating-point status
 * beside them: the next ADDPS returned the default NaN instead of passing
 * its quiet NaN operand through. */
static void run(const uint8_t *Bytes, size_t Size, uint64_t Expected,
                uint64_t Limit) {
  uc_engine *UC = NULL;
  uint32_t Lanes[4] = {(uint32_t)QuietNaN, 0, 0, 0};
  uint32_t Ones[4] = {(uint32_t)One, (uint32_t)One, (uint32_t)One,
                      (uint32_t)One};
  uint32_t Control = (uint32_t)DefaultControl;
  OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
  OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Control));
  OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
  OK(uc_mem_write(UC, Code, Bytes, Size));
  write_mmx(UC, 3, Destination);
  write_mmx(UC, 1, Source);
  OK(uc_reg_write(UC, UC_X86_REG_XMM0, Lanes));
  OK(uc_reg_write(UC, UC_X86_REG_XMM1, Ones));
  OK(uc_emu_start(UC, Code, Code + Size, Limit, 0));
  TEST_CHECK(read_mmx(UC, 3) == Expected);
  TEST_MSG("mm3 %#llx, expected %#llx", (unsigned long long)read_mmx(UC, 3),
           (unsigned long long)Expected);
  TEST_CHECK(read_mmx(UC, 1) == Source);
  OK(uc_reg_read(UC, UC_X86_REG_XMM0, Lanes));
  TEST_CHECK(Lanes[0] == QuietNaN);
  TEST_MSG("addps lane 0 %#x", Lanes[0]);
  OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Control));
  TEST_CHECK(Control == DefaultControl);
  TEST_MSG("mxcsr %#x", Control);
  OK(uc_close(UC));
}

static void AddWordsGeneric(void) {
  run(AddWords, sizeof(AddWords), AddedWords, Timeout);
}
static void AddWordsResident(void) {
  run(AddWords, sizeof(AddWords), AddedWords, 0);
}
static void AlignBytesGeneric(void) {
  run(AlignBytes, sizeof(AlignBytes), AlignedBytes, Timeout);
}
static void AlignBytesResident(void) {
  run(AlignBytes, sizeof(AlignBytes), AlignedBytes, 0);
}

TEST_LIST = {
#define UC_X86_MMX_TEST(Name) {#Name, Name},
#include "x86_mmx_rex.def"
#undef UC_X86_MMX_TEST
    {NULL, NULL}};
