/* Original code-segment write regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. Which accesses
 * fault was recorded from a 32-bit process on both core types of an Intel
 * Core i9-13900H. */
#include "unicorn_test.h"

typedef struct {
    const char *Name;
    uint8_t Bytes[8];
    size_t Size;
    bool Faults;
} SegmentCase;

static const SegmentCase Cases[] = {
    {"Store", {0x2e, 0x89, 0x03}, 3, true}, /* mov cs:[ebx], eax */
    {"Add", {0x2e, 0x01, 0x03}, 3, true},   /* add cs:[ebx], eax */
    {"SetIfEqual", {0x2e, 0x0f, 0x94, 0x03}, 4, true},
    {"StoreNonTemporal", {0x2e, 0x0f, 0xc3, 0x03}, 4, true},
    {"Load", {0x2e, 0x8b, 0x03}, 3, false},       /* mov eax, cs:[ebx] */
    {"PushLoaded", {0x2e, 0xff, 0x33}, 3, false}, /* push dword cs:[ebx] */
};

static const uint32_t Code = 0x1000, Data = 0x2000, Stack = 0x3000;

static void on_interrupt(uc_engine *UC, uint32_t Number, void *User)
{
    *(uint32_t *)User = Number;
    uc_emu_stop(UC);
}

/* In 32-bit protected mode CS describes a code segment, which is never
 * writable: a store through a CS override raises #GP(0) and changes
 * nothing, while loads through CS and stores elsewhere work. */
static void CodeSegmentWrites(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const SegmentCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uc_hook Hook;
        uint32_t Interrupt = UINT32_MAX, Value = 0x11223344, Eip = 0;
        uint32_t Eax = 0x88776655, Ebx = Data, Esp = Stack + 0x800;

        TEST_CASE(Case->Name);
        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &UC));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, Stack, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
        OK(uc_mem_write(UC, Data, &Value, sizeof(Value)));
        OK(uc_reg_write(UC, UC_X86_REG_EAX, &Eax));
        OK(uc_reg_write(UC, UC_X86_REG_EBX, &Ebx));
        OK(uc_reg_write(UC, UC_X86_REG_ESP, &Esp));
        OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, on_interrupt, &Interrupt, 1,
                       0));
        OK(uc_emu_start(UC, Code, Code + Case->Size, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_EIP, &Eip));
        OK(uc_mem_read(UC, Data, &Value, sizeof(Value)));
        if (Case->Faults) {
            TEST_CHECK(Interrupt == 13 && Eip == Code);
            TEST_MSG("interrupt %u eip %08x", Interrupt, Eip);
        } else {
            TEST_CHECK(Interrupt == UINT32_MAX && Eip == Code + Case->Size);
            TEST_MSG("interrupt %u eip %08x", Interrupt, Eip);
        }
        TEST_CHECK(Value == 0x11223344);
        TEST_MSG("data %08x", Value);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"CodeSegmentWrites", CodeSegmentWrites}, {NULL, NULL}};
