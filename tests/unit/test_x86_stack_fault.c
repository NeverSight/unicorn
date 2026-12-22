/* Original non-canonical stack fault regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. The
 * vectors were recorded from a 64-bit process on both core types of an Intel
 * Core i9-13900H. */
#include "unicorn_test.h"

/* A 64-bit address outside the canonical form raises #SS(0) when the access
 * goes through SS: implicit stack accesses and memory operands whose base is
 * RSP or RBP, whose CS, DS, ES and SS overrides 64-bit mode ignores. Every
 * other access raises #GP(0), including those an FS or GS override makes. */
typedef struct {
    const char *Name;
    uint8_t Bytes[12];
    size_t Size;
    uint64_t Rsp, Rbp, Rbx, Rsi, R13;
    uint32_t Vector;
} StackCase;

#define BAD 0x4f442b1d60003a78ULL
#define STACK 0x10800ULL
#define DATA 0x10100ULL

static const StackCase Cases[] = {
    {"Push", {0x50}, 1, BAD, 0, 0, 0, 0, 12},
    {"PushImmediate", {0x6a, 0x01}, 2, BAD, 0, 0, 0, 0, 12},
    {"PushFlags", {0x9c}, 1, BAD, 0, 0, 0, 0, 12},
    {"PopFlags", {0x9d}, 1, BAD, 0, 0, 0, 0, 12},
    {"Call", {0xe8, 0, 0, 0, 0}, 5, BAD, 0, 0, 0, 0, 12},
    {"Return", {0xc3}, 1, BAD, 0, 0, 0, 0, 12},
    {"ReturnImmediate", {0xc2, 0x08, 0x00}, 3, BAD, 0, 0, 0, 0, 12},
    {"InterruptReturn", {0x48, 0xcf}, 2, BAD, 0, 0, 0, 0, 12},
    {"PushCrossing", {0x50}, 1, 0x800000000004ULL, 0, 0, 0, 0, 12},
    {"Leave", {0xc9}, 1, STACK, BAD, 0, 0, 0, 12},
    {"EnterLevel2", {0xc8, 0x08, 0x00, 0x02}, 4, STACK, BAD, 0, 0, 0, 12},
    {"LoadRbp", {0x48, 0x8b, 0x45, 0x00}, 4, STACK, BAD, 0, 0, 0, 12},
    {"StoreRbp16", {0x66, 0x89, 0x45, 0xf8}, 4, STACK, BAD, 0, 0, 0, 12},
    {"LoadRsp", {0x48, 0x8b, 0x04, 0x24}, 4, BAD, 0, 0, 0, 0, 12},
    {"LoadRbpRbxIndex",
     {0x48, 0x8b, 0x44, 0x1d, 0x00},
     5,
     STACK,
     BAD,
     BAD,
     0,
     0,
     12},
    {"LoadRbxRbpIndex", {0x48, 0x8b, 0x04, 0x2b}, 4, STACK, BAD, BAD, 0, 0, 13},
    {"LoadRbx", {0x48, 0x8b, 0x03}, 3, STACK, 0, BAD, 0, 0, 13},
    {"LoadR13", {0x49, 0x8b, 0x45, 0x00}, 4, STACK, 0, 0, 0, BAD, 13},
    {"DsOverrideRbp",
     {0x3e, 0x48, 0x8b, 0x45, 0x00},
     5,
     STACK,
     BAD,
     0,
     0,
     0,
     12},
    {"SsOverrideRbx", {0x36, 0x48, 0x8b, 0x03}, 4, STACK, 0, BAD, 0, 0, 13},
    {"FsOverrideRbp",
     {0x64, 0x48, 0x8b, 0x45, 0x00},
     5,
     STACK,
     BAD,
     0,
     0,
     0,
     13},
    {"ExchangeRbp", {0x48, 0x87, 0x45, 0x00}, 4, STACK, BAD, 0, 0, 0, 12},
    {"LockedAddRbp", {0xf0, 0x01, 0x45, 0x00}, 4, STACK, BAD, 0, 0, 0, 12},
    {"SseLoadRbp", {0xf3, 0x0f, 0x6f, 0x45, 0x00}, 5, STACK, BAD, 0, 0, 0, 12},
    {"X87LoadRbp", {0xdb, 0x6d, 0x00}, 3, STACK, BAD, 0, 0, 0, 12},
    {"PushMemoryStack", {0xff, 0x33}, 2, BAD, 0, DATA, 0, 0, 12},
    {"PushMemoryOperand", {0xff, 0x33}, 2, STACK, 0, BAD, 0, 0, 13},
    {"PopMemoryStack", {0x8f, 0x03}, 2, BAD, 0, DATA, 0, 0, 12},
    {"PopMemoryOperand", {0x8f, 0x03}, 2, STACK, 0, BAD, 0, 0, 13},
    {"CallMemoryStack", {0xff, 0x13}, 2, BAD, 0, DATA, 0, 0, 12},
    {"CallMemoryOperand", {0xff, 0x13}, 2, STACK, 0, BAD, 0, 0, 13},
    {"LoadString", {0xac}, 1, STACK, 0, 0, BAD, 0, 13},
    {"LoadStringSsOverride", {0x36, 0xac}, 2, STACK, 0, 0, BAD, 0, 13},
};

static const uint64_t Code = 0x1000, Data = 0x10000;

static void on_interrupt(uc_engine *UC, uint32_t Number, void *User)
{
    *(uint32_t *)User = Number;
    uc_emu_stop(UC);
}

static void NonCanonicalStackFaults(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const StackCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uc_hook Hook;
        uint32_t Interrupt = UINT32_MAX;
        uint64_t Rsp = Case->Rsp, Rbp = Case->Rbp, Rbx = Case->Rbx;
        uint64_t Rsi = Case->Rsi, R13 = Case->R13, Rip = 0;
        uint64_t Target = Code + 0x800;

        TEST_CASE(Case->Name);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
        OK(uc_mem_write(UC, DATA, &Target, sizeof(Target)));
        OK(uc_reg_write(UC, UC_X86_REG_RSP, &Rsp));
        OK(uc_reg_write(UC, UC_X86_REG_RBP, &Rbp));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_reg_write(UC, UC_X86_REG_RSI, &Rsi));
        OK(uc_reg_write(UC, UC_X86_REG_R13, &R13));
        OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, on_interrupt, &Interrupt, 1,
                       0));
        OK(uc_emu_start(UC, Code, Code + Case->Size, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
        OK(uc_reg_read(UC, UC_X86_REG_RSP, &Rsp));
        OK(uc_reg_read(UC, UC_X86_REG_RBP, &Rbp));
        TEST_CHECK(Interrupt == Case->Vector);
        TEST_MSG("interrupt %u, expected %u", Interrupt, Case->Vector);
        /* The fault leaves the instruction unexecuted. */
        TEST_CHECK(Rip == Code && Rsp == Case->Rsp && Rbp == Case->Rbp);
        TEST_MSG("rip %llx rsp %llx rbp %llx", (unsigned long long)Rip,
                 (unsigned long long)Rsp, (unsigned long long)Rbp);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"NonCanonicalStackFaults", NonCanonicalStackFaults},
             {NULL, NULL}};
