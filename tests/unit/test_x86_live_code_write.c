/* Original live code write regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* uc_mem_write from a callback during a run changes code that has already
 * been translated: the next block that starts there runs the new bytes,
 * as on the processor, without uc_ctl_remove_cache. */
#define LOADER 0x7c00
#define RELOCATED 0x0600

typedef struct {
    int calls;
    uint64_t at;
    uint8_t byte;
} rewrite;

/* The "BIOS" replaces the code at LOADER with a single HLT. */
static void on_interrupt(uc_engine *uc, uint32_t vector, void *user_data)
{
    rewrite *r = user_data;

    if (vector != 0x13 || ++r->calls > 1) {
        OK(uc_emu_stop(uc));
        return;
    }
    OK(uc_mem_write(uc, r->at, &r->byte, 1));
}

/* Code at LOADER runs and jumps to RELOCATED, which calls INT 13h and
 * jumps back to LOADER: the hook has made that code a HLT by then. */
static void run_loader(uc_mode mode, const uint8_t *loader, size_t loader_size,
                       const uint8_t *relocated, size_t relocated_size)
{
    rewrite r = {0, LOADER, 0xf4};
    uc_engine *uc;
    uc_hook hook;
    uint64_t pc = 0;

    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, LOADER, loader, loader_size));
    OK(uc_mem_write(uc, RELOCATED, relocated, relocated_size));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &r, 1, 0));
    OK(uc_emu_start(uc, LOADER, 0xffff, 0, 0));
    OK(uc_reg_read(uc, mode == UC_MODE_64 ? UC_X86_REG_RIP : UC_X86_REG_EIP,
                   &pc));
    if (mode == UC_MODE_16) {
        pc &= 0xffff;
    }
    TEST_CHECK(r.calls == 1);
    TEST_MSG("%d interrupts: the old code ran again", r.calls);
    TEST_CHECK(pc == LOADER + 1);
    TEST_MSG("stopped at %#llx", (unsigned long long)pc);
    OK(uc_close(uc));
}

static void test_live_write_from_interrupt_hook_16(void)
{
    static const uint8_t loader[] = {0x90, 0xea, 0x00, 0x06, 0x00, 0x00};
    static const uint8_t relocated[] = {0xcd, 0x13, 0xea, 0x00,
                                        0x7c, 0x00, 0x00};

    run_loader(UC_MODE_16, loader, sizeof(loader), relocated,
               sizeof(relocated));
}

static void test_live_write_from_interrupt_hook_32(void)
{
    static const uint8_t loader[] = {0x90, 0xb8, 0x00, 0x06,
                                     0x00, 0x00, 0xff, 0xe0};
    static const uint8_t relocated[] = {0xcd, 0x13, 0xb8, 0x00, 0x7c,
                                        0x00, 0x00, 0xff, 0xe0};

    run_loader(UC_MODE_32, loader, sizeof(loader), relocated,
               sizeof(relocated));
}

static void test_live_write_from_interrupt_hook_64(void)
{
    static const uint8_t loader[] = {0x90, 0xb8, 0x00, 0x06,
                                     0x00, 0x00, 0xff, 0xe0};
    static const uint8_t relocated[] = {0xcd, 0x13, 0xb8, 0x00, 0x7c,
                                        0x00, 0x00, 0xff, 0xe0};

    run_loader(UC_MODE_64, loader, sizeof(loader), relocated,
               sizeof(relocated));
}

/* A loop calls a routine at ROUTINE twice. Before the second call, a hook
 * rewrites the routine's immediate: the second call returns the new one. */
#define CODE 0x1000
#define ROUTINE 0x1100
#define STACK 0x8000

typedef struct {
    int stores;
    uint32_t value;
} patch;

static void patch_routine(uc_engine *uc, patch *p)
{
    uint8_t imm = (uint8_t)p->value;

    /* mov eax, imm32 at ROUTINE: the immediate starts at ROUTINE + 1. */
    OK(uc_mem_write(uc, ROUTINE + 1, &imm, 1));
}

static void on_marker(uc_engine *uc, uint64_t address, uint32_t size,
                      void *user_data)
{
    patch_routine(uc, user_data);
}

static void on_store(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    patch *p = user_data;

    if (++p->stores == 1) {
        patch_routine(uc, p);
    }
}

static uc_engine *open_routine(void)
{
    /* call ROUTINE; mov ebx, eax; marker: nop; mov [0x3000], eax;
     * call ROUTINE; hlt */
    static const uint8_t code[] = {0xe8, 0xfb, 0x00, 0x00, 0x00, /* call */
                                   0x89, 0xc3,                   /* mov */
                                   0x90,                         /* nop */
                                   0xa3, 0x00, 0x30, 0x00, 0x00, /* store */
                                   0xe8, 0xee, 0x00, 0x00, 0x00, /* call */
                                   0xf4};
    /* mov eax, 1; ret */
    static const uint8_t routine[] = {0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3};
    const uint32_t esp = STACK;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x3000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, STACK - 0x1000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, CODE, code, sizeof(code)));
    OK(uc_mem_write(uc, ROUTINE, routine, sizeof(routine)));
    OK(uc_reg_write(uc, UC_X86_REG_ESP, &esp));
    return uc;
}

static void check_calls(uc_engine *uc, uint32_t first, uint32_t second)
{
    uint32_t eax = 0, ebx = 0;

    OK(uc_reg_read(uc, UC_X86_REG_EBX, &ebx));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(ebx == first && eax == second);
    TEST_MSG("calls returned %u then %u, expected %u then %u", ebx, eax,
             first, second);
}

/* The routine ran once and is translated when a code hook rewrites it. */
static void test_live_write_from_code_hook(void)
{
    patch p = {0, 7};
    uc_engine *uc = open_routine();
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_marker, &p, CODE + 7,
                   CODE + 7));
    OK(uc_emu_start(uc, CODE, CODE + 18, 0, 0));
    check_calls(uc, 1, 7);
    OK(uc_close(uc));
}

/* The same rewrite from a memory hook on the store before the call. */
static void test_live_write_from_memory_hook(void)
{
    patch p = {0, 9};
    uc_engine *uc = open_routine();
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, on_store, &p, 0x3000,
                   0x3fff));
    OK(uc_emu_start(uc, CODE, CODE + 18, 0, 0));
    TEST_CHECK(p.stores == 1);
    check_calls(uc, 1, 9);
    OK(uc_close(uc));
}

TEST_LIST = {
    {"test_live_write_from_interrupt_hook_16",
     test_live_write_from_interrupt_hook_16},
    {"test_live_write_from_interrupt_hook_32",
     test_live_write_from_interrupt_hook_32},
    {"test_live_write_from_interrupt_hook_64",
     test_live_write_from_interrupt_hook_64},
    {"test_live_write_from_code_hook", test_live_write_from_code_hook},
    {"test_live_write_from_memory_hook", test_live_write_from_memory_hook},
    {NULL, NULL}};
