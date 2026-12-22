/* Original helper-store fault regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

#define UC_X86_FAULT_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_helper_store_faults.def"
#undef UC_X86_FAULT_VALUE

typedef struct {
  const char *Name;
  uint8_t Bytes[8];
  size_t Size;
} FaultCase;

static const FaultCase Cases[] = {
#define UC_X86_FAULT_CASE(Name, ...)                                           \
  {#Name, {__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_helper_store_faults.def"
#undef UC_X86_FAULT_CASE
};

static const uint8_t SetMarker[] = {0xb8, 0x01, 0x00, 0x00, 0x00};

/* An instruction whose helper stores to unmapped memory stops at that
 * instruction: the run reports the fault with RIP at it and the next
 * instruction does not run. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const FaultCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uint8_t Program[16];
    uint64_t Address = Unmapped, AX = Marker, PC = 0;
    uint64_t Ones[2] = {UINT64_MAX, UINT64_MAX};
    TEST_CASE(Case->Name);
    memcpy(Program, Case->Bytes, Case->Size);
    memcpy(Program + Case->Size, SetMarker, sizeof(SetMarker));
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Program, Case->Size + sizeof(SetMarker)));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Address));
    OK(uc_reg_write(UC, UC_X86_REG_RDI, &Address));
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &AX));
    OK(uc_reg_write(UC, UC_X86_REG_XMM1, Ones));
    /* MM1 is the significand of x87 register 1: an all-ones mask. */
    {
      uint8_t Raw[10];
      memset(Raw, 0xff, sizeof(Raw));
      OK(uc_reg_write(UC, UC_X86_REG_FP1, Raw));
    }
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  uc_emu_start(UC, Code,
                               Code + Case->Size + sizeof(SetMarker), Limit,
                               0));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &PC));
    OK(uc_reg_read(UC, UC_X86_REG_RAX, &AX));
    TEST_CHECK(PC == Code);
    TEST_MSG("rip %#llx", (unsigned long long)PC);
    TEST_CHECK(AX == Marker);
    TEST_MSG("rax %#llx", (unsigned long long)AX);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_FAULT_TEST(Name) {#Name, Name},
#include "x86_helper_store_faults.def"
#undef UC_X86_FAULT_TEST
    {NULL, NULL}};
