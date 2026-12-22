/* Original LOCK-prefix regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_LOCK_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_lock_prefix.def"
#undef UC_X86_LOCK_VALUE

typedef struct {
  const char *Name;
  bool Accepted;
  uint64_t Result;
  uint8_t Bytes[8];
  size_t Size;
} LockCase;

static const LockCase Cases[] = {
#define UC_X86_LOCK_CASE(Name, Accepted, Result, ...)                          \
  {#Name, Accepted, Result, {__VA_ARGS__},                                     \
   sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_lock_prefix.def"
#undef UC_X86_LOCK_CASE
};

static void observe(uc_engine *UC, uint64_t Address, uint32_t Size,
                    void *Data) {}

/* LOCK is valid only on the listed read-modify-write instructions with a
 * memory destination. Any other form raises #UD before it changes memory,
 * including the register forms of BTS/BTR/BTC that used to abort the code
 * generator. Every entry runs each case. */
static void run_cases(uint64_t Limit, bool Observed) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const LockCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uc_hook Hook;
    uint64_t Value = Seed, AX = Accumulator, DI = BitIndex, BX = Data;
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(uc_mem_write(UC, Data, &Value, sizeof(Value)));
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &AX));
    OK(uc_reg_write(UC, UC_X86_REG_RDI, &DI));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
    if (Observed) {
      OK(uc_hook_add(UC, &Hook, UC_HOOK_CODE, observe, NULL, 1, 0));
    }
    uc_assert_err((Case->Accepted ? UC_ERR_OK : UC_ERR_INSN_INVALID),
                  uc_emu_start(UC, Code, Code + Case->Size, Limit,
                               Observed ? 1 : 0));
    OK(uc_mem_read(UC, Data, &Value, sizeof(Value)));
    TEST_CHECK(Value == Case->Result);
    TEST_MSG("data %#llx, expected %#llx", (unsigned long long)Value,
             (unsigned long long)Case->Result);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout, false); }
static void ResidentEntry(void) { run_cases(0, false); }
static void ObservedEntry(void) { run_cases(0, true); }

TEST_LIST = {
#define UC_X86_LOCK_TEST(Name) {#Name, Name},
#include "x86_lock_prefix.def"
#undef UC_X86_LOCK_TEST
    {NULL, NULL}};
