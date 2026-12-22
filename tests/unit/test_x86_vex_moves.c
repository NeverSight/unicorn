/* Original VEX move regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_MOVES_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_vex_moves.def"
#undef UC_X86_MOVES_VALUE

static const uint64_t Inputs[3][4] = {
#define UC_X86_MOVES_INPUT(N, Q0, Q1, Q2, Q3) [N] = {Q0, Q1, Q2, Q3},
#include "x86_vex_moves.def"
#undef UC_X86_MOVES_INPUT
};

typedef struct {
  const char *Name;
  uint64_t Result[4];
  uint8_t Bytes[8];
  size_t Size;
} MoveCase;

static const MoveCase Cases[] = {
#define UC_X86_MOVES_CASE(Name, Q0, Q1, Q2, Q3, ...)                           \
  {#Name, {Q0, Q1, Q2, Q3}, {__VA_ARGS__},                                     \
   sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_vex_moves.def"
#undef UC_X86_MOVES_CASE
};

/* A 128-bit VEX instruction zeroes bits 255:128 of its destination. The
 * register forms of VMOVSS and VMOVSD stores, and VCVTSI2SS and VCVTSI2SD,
 * take the rest of the low 128 bits from VEX.vvvv. The 256-bit VSHUFPD
 * selects each lane's elements with that lane's immediate bits. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
    const MoveCase *Case = &Cases[I];
    uc_engine *UC = NULL;
    uint64_t Value[4], AX = Integer;
    TEST_CASE(Case->Name);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    for (int R = 0; R < 3; ++R) {
      OK(uc_reg_write(UC, UC_X86_REG_YMM0 + R, Inputs[R]));
    }
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &AX));
    OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_YMM0, Value));
    TEST_CHECK(Value[0] == Case->Result[0] && Value[1] == Case->Result[1] &&
               Value[2] == Case->Result[2] && Value[3] == Case->Result[3]);
    TEST_MSG("%016llx %016llx %016llx %016llx", (unsigned long long)Value[0],
             (unsigned long long)Value[1], (unsigned long long)Value[2],
             (unsigned long long)Value[3]);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_MOVES_TEST(Name) {#Name, Name},
#include "x86_vex_moves.def"
#undef UC_X86_MOVES_TEST
    {NULL, NULL}};
