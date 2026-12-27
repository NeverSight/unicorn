/* Original live code write regression, NeverD contributors, 2026-12-22, and of
 * an invalid instruction that is repaired, 2026-12-27.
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

typedef struct {
    uint64_t at;
    uint8_t byte;
    int calls;
} repair;

static bool on_invalid(uc_engine *uc, void *user_data)
{
    repair *r = user_data;

    if (++r->calls > 1) {
        return false;
    }
    OK(uc_mem_write(uc, r->at, &r->byte, 1));
    return true;
}

/* An instruction can be invalid for a byte behind those that the decoder has
 * taken. The one that takes its place there is executed: in the next run, and
 * in the same one if the hook of invalid instructions has written it. */
static void test_invalid_instruction_repaired(void)
{
    static const struct {
        const char *name;
        uint8_t code[8];
        unsigned size, at; /* of the byte that makes it valid */
        uint8_t byte;
    } rows[] = {
        /* lock add eax, eax; add [edi], eax */
        {"LOCK, ModRM", {0xf0, 0x01, 0xc0}, 3, 2, 0x07},
        /* no instruction; lock xadd [edi], eax */
        {"LOCK, second opcode byte", {0xf0, 0x0f, 0xb8, 0x07}, 4, 2, 0xc1},
        /* vbroadcastf128 ymm0, xmm1, which there is not; ymm0, [ecx] */
        {"VEX, ModRM", {0xc4, 0xe2, 0x7d, 0x1a, 0xc1}, 5, 4, 0x01},
        /* no instruction; vpsignw xmm0, xmm5, [edi + 2] */
        {"VEX, opcode", {0xc4, 0xe2, 0x51, 0x21, 0x47, 0x02}, 6, 3, 0x09},
    };
    const uint32_t cr4 = 0x40600, data = 0x3000, one = 1;
    const uint64_t xcr0 = 7;

    /* All of it in one page, or the byte in the next one. */
    for (size_t i = 0; i < 4 * sizeof(rows) / sizeof(rows[0]); i++) {
        const bool hooked = i & 1, crosses = i & 2;
        const uint64_t begin = CODE + 0x1000 - (crosses ? rows[i / 4].at : 8);
        const uint64_t end = begin + rows[i / 4].size;
        repair r = {begin + rows[i / 4].at, rows[i / 4].byte, 0};
        uint32_t pc = 0;
        uc_engine *uc;
        uc_hook hook;
        uc_err err;

        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
        OK(uc_mem_map(uc, CODE, 0x2000, UC_PROT_ALL));
        OK(uc_mem_map(uc, data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, begin, rows[i / 4].code, rows[i / 4].size));
        OK(uc_reg_write(uc, UC_X86_REG_CR4, &cr4));
        OK(uc_reg_write(uc, UC_X86_REG_XCR0, &xcr0));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &data));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &data));
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &one));
        if (hooked) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_INSN_INVALID, on_invalid, &r, 1,
                           0));
        } else {
            uc_assert_err(UC_ERR_INSN_INVALID,
                          uc_emu_start(uc, begin, end, 0, 0));
            OK(uc_mem_write(uc, r.at, &r.byte, 1));
        }
        err = uc_emu_start(uc, begin, end, 0, 0);
        OK(uc_reg_read(uc, UC_X86_REG_EIP, &pc));
        TEST_CHECK(err == UC_ERR_OK && pc == end && r.calls == hooked);
        TEST_MSG("%s%s, repaired %s: %s, PC %+d, %d calls", rows[i / 4].name,
                 crosses ? " in the next page" : "",
                 hooked ? "by the hook" : "between two runs", uc_strerror(err),
                 (int)(pc - begin), r.calls);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_invalid_instruction_repaired", test_invalid_instruction_repaired},
    {"test_live_write_from_interrupt_hook_16",
     test_live_write_from_interrupt_hook_16},
    {"test_live_write_from_interrupt_hook_32",
     test_live_write_from_interrupt_hook_32},
    {"test_live_write_from_interrupt_hook_64",
     test_live_write_from_interrupt_hook_64},
    {"test_live_write_from_code_hook", test_live_write_from_code_hook},
    {"test_live_write_from_memory_hook", test_live_write_from_memory_hook},
    {NULL, NULL}};
