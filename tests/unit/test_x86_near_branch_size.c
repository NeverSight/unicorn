/* Original near-branch operand-size regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_BRANCH_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_near_branch_size.def"
#undef UC_X86_BRANCH_VALUE

typedef struct {
  const char *Name;
  uint64_t StackAfter;
  uint8_t Bytes[8];
  size_t Size;
} BranchCase;

static const BranchCase Cases[] = {
#define UC_X86_BRANCH_CASE(Name, StackAfter, ...)                              \
  {#Name, StackAfter, {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_near_branch_size.def"
#undef UC_X86_BRANCH_CASE
};

/* In long mode an Intel processor ignores 66H on near CALL, RET and
 * indirect JMP: they keep a 64-bit target and push or pop 8 bytes. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const BranchCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uint64_t SP = Stack, AX = Target, PC = 0, Slot[2] = {Target, 0x1111};
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_map(UC, StackBase, StackBytes, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(uc_mem_write(UC, Stack, Slot, sizeof(Slot)));
    OK(uc_reg_write(UC, UC_X86_REG_RSP, &SP));
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &AX));
    OK(uc_emu_start(UC, Code, Target, Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &PC));
    OK(uc_reg_read(UC, UC_X86_REG_RSP, &SP));
    TEST_CHECK(PC == Target);
    TEST_MSG("rip %#llx", (unsigned long long)PC);
    TEST_CHECK(SP == Case->StackAfter);
    TEST_MSG("rsp %#llx, expected %#llx", (unsigned long long)SP,
             (unsigned long long)Case->StackAfter);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_BRANCH_TEST(Name) {#Name, Name},
#include "x86_near_branch_size.def"
#undef UC_X86_BRANCH_TEST
    {NULL, NULL}};
