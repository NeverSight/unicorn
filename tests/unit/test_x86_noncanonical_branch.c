/* Original branch-target regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <inttypes.h>

#define UC_X86_NONCANONICAL_VALUE(Name, Value)                                 \
    static const uint64_t Name = Value;
#include "x86_noncanonical_branch.def"
#undef UC_X86_NONCANONICAL_VALUE

typedef struct {
    const char *Name;
    uint64_t Offset;
    int64_t StackChange;
    uint8_t Bytes[32];
    size_t Size;
} BranchCase;

static const BranchCase Cases[] = {
#define UC_X86_NONCANONICAL_CASE(Name, Offset, StackChange, ...)               \
    {#Name,                                                                    \
     Offset,                                                                   \
     StackChange,                                                              \
     {__VA_ARGS__},                                                            \
     sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_noncanonical_branch.def"
#undef UC_X86_NONCANONICAL_CASE
};

static void record_vector(uc_engine *UC, uint32_t Vector, void *Data)
{
    *(uint32_t *)Data = Vector;
    OK(uc_emu_stop(UC));
}

static uc_engine *open_case(const BranchCase *Case, uint64_t Target)
{
    uc_engine *UC = NULL;
    uint64_t AX = Target, BX = Data, SP = StackTop;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(UC, Stack, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
    OK(uc_mem_write(UC, Data, &Target, sizeof(Target)));
    OK(uc_mem_write(UC, StackTop, &Target, sizeof(Target)));
    if (Case->Size > LinkedCaseBytes) {
        /* The linked case starts by jumping to its own second block. */
        AX = Code + 0x10;
    }
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &AX));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
    OK(uc_reg_write(UC, UC_X86_REG_RSP, &SP));
    return UC;
}

/* A near branch checks its target before it changes RIP or RSP, so #GP
 * reports the branch itself, whichever way the translation predicted. */
static void run_cases(uint64_t Limit)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const BranchCase *Case = &Cases[I];
        uc_engine *UC;
        uc_hook Hook;
        uint32_t Vector = UINT32_MAX;
        uint64_t PC = 0, SP = 0;
        TEST_CASE(Case->Name);
        UC = open_case(Case, NonCanonical);
        uc_assert_err(UC_ERR_EXCEPTION,
                      uc_emu_start(UC, Code, Code + PageBytes - 1, Limit, 0));
        OK(uc_close(UC));
        UC = open_case(Case, NonCanonical);
        OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, record_vector, &Vector, 1, 0));
        OK(uc_emu_start(UC, Code, Code + PageBytes - 1, Limit, 0));
        OK(uc_reg_read(UC, UC_X86_REG_RIP, &PC));
        OK(uc_reg_read(UC, UC_X86_REG_RSP, &SP));
        TEST_CHECK(Vector == GeneralProtection);
        TEST_MSG("vector %u", Vector);
        TEST_CHECK(PC == Code + Case->Offset);
        TEST_MSG("rip 0x%" PRIx64, PC);
        TEST_CHECK(SP == StackTop + Case->StackChange);
        TEST_MSG("rsp 0x%" PRIx64, SP);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

static void GenericEntry(void)
{
    run_cases(Timeout);
}
static void ResidentEntry(void)
{
    run_cases(0);
}

/* A run's exit address is a valid target even when it is not canonical:
 * callers end runs by returning to such sentinels. */
static void ExitTargetStops(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const BranchCase *Case = &Cases[I];
        uc_engine *UC;
        uint64_t PC = 0;
        TEST_CASE(Case->Name);
        UC = open_case(Case, NonCanonical);
        OK(uc_emu_start(UC, Code, NonCanonical, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_RIP, &PC));
        TEST_CHECK(PC == NonCanonical);
        TEST_MSG("rip 0x%" PRIx64, PC);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

/* The highest canonical page is a valid target: the branch completes and
 * the fetch there finds no memory. */
static void CanonicalTargetFetches(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const BranchCase *Case = &Cases[I];
        uc_engine *UC;
        uint64_t PC = 0;
        TEST_CASE(Case->Name);
        UC = open_case(Case, LastLowerPage);
        uc_assert_err(UC_ERR_FETCH_UNMAPPED,
                      uc_emu_start(UC, Code, Code + PageBytes - 1, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_RIP, &PC));
        TEST_CHECK(PC == LastLowerPage);
        TEST_MSG("rip 0x%" PRIx64, PC);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {
#define UC_X86_NONCANONICAL_TEST(Name) {#Name, Name},
#include "x86_noncanonical_branch.def"
#undef UC_X86_NONCANONICAL_TEST
    {NULL, NULL}};
