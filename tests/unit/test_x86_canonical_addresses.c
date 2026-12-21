/* Original canonical-address regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_CANONICAL_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_canonical_addresses.def"
#undef UC_X86_CANONICAL_VALUE

typedef struct {
  const char *Name;
  uint64_t Address;
  uint8_t Bytes[8];
  size_t Size;
} CanonicalCase;

static const CanonicalCase Cases[] = {
#define UC_X86_CANONICAL_CASE(Name, Address, ...)                              \
  {#Name, Address, {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_canonical_addresses.def"
#undef UC_X86_CANONICAL_CASE
};

static void record_vector(uc_engine *UC, uint32_t Vector, void *Data) {
  *(uint32_t *)Data = Vector;
  OK(uc_emu_stop(UC));
}

/* Long mode in Unicorn runs on flat memory, but an address outside the
 * canonical form still raises #GP rather than reaching memory or an
 * unmapped-memory callback. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const CanonicalCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uc_hook Hook;
    uint32_t Vector = UINT32_MAX;
    uint64_t BX = Case->Address, PC = 0;
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
    uc_assert_err(UC_ERR_EXCEPTION,
                  uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, record_vector, &Vector, 1, 0));
    OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &PC));
    TEST_CHECK(Vector == GeneralProtection);
    TEST_MSG("vector %u", Vector);
    TEST_CHECK(PC == Code);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

static void count_code(uc_engine *UC, uint64_t Address, uint32_t Size,
                       void *Data) {
  ++*(int *)Data;
}

/* Callers end a run by branching to a sentinel exit such as
 * 0xdeadbeefdeadbeef. Fetching there stops the run as before, whether the
 * exit comes from the until argument or an exits list, with or without a
 * code hook. */
static void ExitAddressFetch(void) {
  static const uint8_t Jump[] = {0xff, 0xe0}; /* jmp rax */
  static const char *const Names[] = {"Until", "ExitsList", "CodeHook"};
  for (int Mode = 0; Mode < 3; ++Mode) {
    uc_engine *UC = NULL;
    uc_hook Hook;
    int Count = 0;
    uint64_t AX = SentinelExit, PC = 0;
    TEST_CASE(Names[Mode]);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    if (Mode == 1) {
      OK(uc_ctl_exits_enable(UC));
      OK(uc_ctl_set_exits(UC, &AX, 1));
    }
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Jump, sizeof(Jump)));
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &AX));
    if (Mode == 2) {
      OK(uc_hook_add(UC, &Hook, UC_HOOK_CODE, count_code, &Count, 1, 0));
    }
    OK(uc_emu_start(UC, Code, SentinelExit, 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &PC));
    TEST_CHECK(PC == SentinelExit);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

TEST_LIST = {
#define UC_X86_CANONICAL_TEST(Name) {#Name, Name},
#include "x86_canonical_addresses.def"
#undef UC_X86_CANONICAL_TEST
    {NULL, NULL}};
