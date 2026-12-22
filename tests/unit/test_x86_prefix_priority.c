/* Original prefix-priority regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

#define UC_X86_PREFIX_VALUE(Name, Value) static const uint64_t Name = Value;
#define UC_X86_PREFIX_BYTES(Name, ...)                                         \
  static const uint8_t Name[] = {__VA_ARGS__};
#include "x86_prefix_priority.def"
#undef UC_X86_PREFIX_BYTES
#undef UC_X86_PREFIX_VALUE

typedef struct {
  const char *Name;
  uint64_t Result[2];
  uint8_t Bytes[8];
  size_t Size;
} VectorCase;

static const VectorCase VectorCases[] = {
#define UC_X86_PREFIX_VECTOR(Name, Low, High, ...)                             \
  {#Name, {Low, High}, {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_prefix_priority.def"
#undef UC_X86_PREFIX_VECTOR
};

static uc_engine *open_code(const uint8_t *Bytes, size_t Size) {
  uc_engine *UC = NULL;
  OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
  OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
  OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
  OK(uc_mem_write(UC, Code, Bytes, Size));
  return UC;
}

/* F3 or F2 selects an SSE operation even when 66 is present, and of F2 and
 * F3 the prefix nearer the opcode takes effect. 66 then only sets the
 * operand size where the operation has one. */
static void vector_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(VectorCases) / sizeof(VectorCases[0]); ++I) {
    const VectorCase *Case = &VectorCases[I];
    uint64_t Destination[2] = {DestinationLow, DestinationHigh};
    uint64_t Source[2] = {SourceLow, SourceHigh};
    uc_engine *UC = open_code(Case->Bytes, Case->Size);
    TEST_CASE(Case->Name);
    OK(uc_reg_write(UC, UC_X86_REG_XMM0, Destination));
    OK(uc_reg_write(UC, UC_X86_REG_XMM1, Source));
    OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_XMM0, Destination));
    TEST_CHECK(Destination[0] == Case->Result[0] &&
               Destination[1] == Case->Result[1]);
    TEST_MSG("%016llx%016llx", (unsigned long long)Destination[1],
             (unsigned long long)Destination[0]);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void undefined_store(uint64_t Limit) {
  uint64_t BX = Data;
  uc_engine *UC = open_code(UndefinedStore, sizeof(UndefinedStore));
  OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
  uc_assert_err(UC_ERR_INSN_INVALID,
                uc_emu_start(UC, Code, Code + sizeof(UndefinedStore), Limit,
                             0));
  OK(uc_close(UC));
}

static void word_crc(uint64_t Limit) {
  uint64_t AX = Checksum, CX = Word;
  uc_engine *UC = open_code(WordCrc, sizeof(WordCrc));
  OK(uc_reg_write(UC, UC_X86_REG_RAX, &AX));
  OK(uc_reg_write(UC, UC_X86_REG_RCX, &CX));
  OK(uc_emu_start(UC, Code, Code + sizeof(WordCrc), Limit, 0));
  OK(uc_reg_read(UC, UC_X86_REG_RAX, &AX));
  TEST_CHECK(AX == WordChecksum);
  TEST_MSG("crc %#llx", (unsigned long long)AX);
  OK(uc_close(UC));
}

/* Compares "aab" with "aac": REPE stops after three bytes, REPNE after
 * the first, equal, one. */
static void repeat(const uint8_t *Bytes, size_t Size, uint64_t Compares,
                   uint64_t Limit) {
  static const char Left[] = "aab", Right[] = "aac";
  uint64_t SI = Data, DI = Data + 0x10, CX = CompareCount;
  uc_engine *UC = open_code(Bytes, Size);
  OK(uc_mem_write(UC, SI, Left, sizeof(Left)));
  OK(uc_mem_write(UC, DI, Right, sizeof(Right)));
  OK(uc_reg_write(UC, UC_X86_REG_RSI, &SI));
  OK(uc_reg_write(UC, UC_X86_REG_RDI, &DI));
  OK(uc_reg_write(UC, UC_X86_REG_RCX, &CX));
  OK(uc_emu_start(UC, Code, Code + Size, Limit, 0));
  OK(uc_reg_read(UC, UC_X86_REG_RCX, &CX));
  TEST_CHECK(CompareCount - CX == Compares);
  TEST_MSG("%llu compares", (unsigned long long)(CompareCount - CX));
  OK(uc_close(UC));
}

static void run_all(uint64_t Limit) {
  vector_cases(Limit);
  undefined_store(Limit);
  word_crc(Limit);
  repeat(RepeatWhileUnequal, sizeof(RepeatWhileUnequal), 1, Limit);
  repeat(RepeatWhileEqual, sizeof(RepeatWhileEqual), CompareCount, Limit);
}

static void GenericEntry(void) { run_all(Timeout); }
static void ResidentEntry(void) { run_all(0); }

TEST_LIST = {
#define UC_X86_PREFIX_TEST(Name) {#Name, Name},
#include "x86_prefix_priority.def"
#undef UC_X86_PREFIX_TEST
    {NULL, NULL}};
