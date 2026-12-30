/* Modified by NeverD contributors, 2026-12-30: read EIP at its width. */
/* Modified by NeverD contributors, 2026-12-29: guest stores and callback
 * edits in the active block. */
/* Original live code write regression, NeverD contributors, 2026-12-22, of an
 * invalid instruction that is repaired, 2026-12-27, and of a block that is
 * dropped and then writes over itself, 2026-12-28.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_word.h"

/* uc_mem_write from a callback during a run changes code that has already
 * been translated. A later instruction sees the new bytes without
 * uc_ctl_remove_cache, even within the same block. */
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
    pc = read_word(uc, mode == UC_MODE_64 ? UC_X86_REG_RIP : UC_X86_REG_EIP);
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

/* A callback drops the block that runs. The block goes on, and writes over an
 * instruction of its own: that one is executed as it is by then. */
enum {
    Own = 0x5000, /* two pages */
    Data = 0x9000,
    Device = 0x10000,
    Inner = 0x18000,
    PageOffset = 0x800,
    Runs = 16,
    Early = 1, /* the runs in which a callback drops the block: at once, and */
    Late = 14, /* when stores have asked for the page's code many times */
};

/* What the callback does. */
enum { Removes, WritesBehind, RemovesAndRuns, Ways };

typedef struct {
    int way;
    bool drops;
    uint64_t begin;
} dropped;

/* inc byte [edi + 40h]; jmp; mov [esi + 40h], al; jmp; inc byte [edi + 41h]:
 * accesses next to those of the block that waits. */
static const char inner[] = "\xfe\x47\x40\xeb\x00\x88\x46\x40"
                            "\xeb\x00\xfe\x47\x41";

static void drop(uc_engine *uc, dropped *d)
{
    const uint8_t value = 0x44;

    if (!d->drops) {
        return;
    }
    d->drops = false;
    if (d->way == WritesBehind) {
        OK(uc_mem_write(uc, d->begin + 7, &value, 1));
        return;
    }
    OK(uc_ctl_remove_cache(uc, d->begin, d->begin + 1));
    if (d->way == RemovesAndRuns) {
        OK(uc_emu_start(uc, Inner, Inner + sizeof(inner) - 1, 0, 0));
    }
}

static void on_dropping_store(uc_engine *uc, uc_mem_type type, uint64_t address,
                              int size, int64_t value, void *user_data)
{
    drop(uc, user_data);
}

static uint64_t device_read(uc_engine *uc, uint64_t offset, unsigned size,
                            void *user_data)
{
    return 0;
}

static void device_write(uc_engine *uc, uint64_t offset, unsigned size,
                         uint64_t value, void *user_data)
{
    drop(uc, user_data);
}

static void run_dropped(uc_mode mode, int way, bool device, bool crosses,
                        bool snapshot)
{
    /* mov [edi], eax; mov [esi], cl; mov bl, 11h; mov bh, 33h */
    static const uint8_t code[] = {0x89, 0x07, 0x88, 0x0e,
                                   0xb3, 0x11, 0xb7, 0x33};
    /* The first instruction can begin in the page in front of the others. */
    const uint64_t begin = Own + (crosses ? 0x1000 - 1 : 0x100);
    const uint32_t edi = device ? Device : Data, eax = 1;
    dropped d = {way, false, begin};
    uc_context *context = NULL;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_X86, mode, &uc));
    if (snapshot) {
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_context_alloc(uc, &context));
    }
    OK(uc_mem_map(uc, Own, 0x2000, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, Inner, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Inner, inner, sizeof(inner) - 1));
    /* While there is a device all code is translated, from the first run. */
    OK(uc_mmio_map(uc, Device, 0x1000, device_read, NULL, device_write, &d));
    if (!device) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, on_dropping_store, &d,
                       Data, Data + 3));
    }
    for (unsigned i = 0; i < Runs; i++) {
        const bool changes = i == Early || i == Late;
        /* The immediate of the next instruction, or of the one behind it, or
         * a byte of the same page. */
        const unsigned at = !changes ? PageOffset : i == Early ? 5 : 7;
        const uint32_t page = Own + (crosses ? 0x1000 : 0);
        const uint32_t esi = (at == PageOffset ? page : (uint32_t)begin) + at;
        const uint32_t ecx = 0x60 + i;
        uint32_t bl = 0x11, bh = 0x33, ebx = 0;

        OK(uc_mem_write(uc, begin, code, sizeof(code)));
        if (snapshot) {
            OK(uc_context_save(uc, context));
        }
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &edi));
        OK(uc_reg_write(uc, UC_X86_REG_ESI, &esi));
        d.drops = changes;
        OK(uc_emu_start(uc, begin, begin + sizeof(code), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EBX, &ebx));
        if (changes) {
            /* The callback changes BH's immediate. A later guest store
             * may overwrite that change or replace BL's immediate. */
            bh = way == WritesBehind ? 0x44 : bh;
            bl = at == 5 ? ecx : bl;
            bh = at == 7 ? ecx : bh;
        }
        TEST_CHECK((ebx & 0xffff) == (bh << 8 | bl));
        TEST_MSG("%d bits, way %d%s%s%s, run %u: BX %04x, not %02x%02x",
                 mode == UC_MODE_64 ? 64 : 32, way, device ? ", device" : "",
                 crosses ? ", two pages" : "", snapshot ? ", snapshot" : "", i,
                 ebx & 0xffff, bh, bl);
        if (snapshot) {
            OK(uc_context_restore(uc, context));
        }
    }
    if (snapshot) {
        OK(uc_context_free(context));
    }
    OK(uc_close(uc));
}

static void test_dropped_block_changes_itself(void)
{
    for (int i = 0; i < 16; i++) {
        for (int way = 0; way < Ways; way++) {
            run_dropped(i & 1 ? UC_MODE_64 : UC_MODE_32, way, i & 2, i & 4,
                        i & 8);
        }
    }
}

/* Only the low byte changes. The high end of the unaligned operand is
 * part of the running block, so a restart after writing the low byte
 * would add a second time. */
typedef struct {
    unsigned reads, writes, after_reads, after_writes;
} access_counts;

static void count_access(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                         int64_t value, void *opaque)
{
    access_counts *counts = opaque;

    switch (type) {
    case UC_MEM_READ:
        counts->reads++;
        break;
    case UC_MEM_WRITE:
        counts->writes++;
        break;
    case UC_MEM_READ_AFTER:
        counts->after_reads++;
        break;
    case UC_MEM_WRITE_AFTER:
        counts->after_writes++;
        break;
    default:
        TEST_CHECK(false);
        break;
    }
}

static void test_store_into_own_block(void)
{
    /* nop; add qword ptr [rdi],1; nop */
    static const uint8_t code[] = {0x90, 0x48, 0x83, 0x07, 1, 0x90};

    for (unsigned n = 0; n < 32; n++) {
        bool cross = n & 1, watch = n & 2, counted = n & 4;
        bool snapshot = n & 8, alias = n & 16;
        const uint64_t begin = Own + (cross ? 0x1000 : PageOffset);
        const uint64_t dest = begin - 3 + (alias ? Data - Own : 0);
        const uint8_t initial[] = {0x33, 0x44, 0x55};
        uint8_t *buffer = calloc(2, 0x1000);
        uint8_t got[sizeof(initial) + sizeof(code)];
        uc_context *context = NULL;
        access_counts counts = {0};
        uc_engine *uc;
        uc_hook hook;
        uint64_t pc;

        TEST_ASSERT(buffer != NULL);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map_ptr(uc, Own, 0x2000, UC_PROT_ALL, buffer));
        if (alias) {
            OK(uc_mem_map_ptr(uc, Data, 0x2000, UC_PROT_READ | UC_PROT_WRITE,
                              buffer));
        }
        OK(uc_mem_write(uc, begin - 3, initial, sizeof(initial)));
        OK(uc_mem_write(uc, begin, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &dest));
        if (watch) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE |
                                         UC_HOOK_MEM_READ_AFTER |
                                         UC_HOOK_MEM_WRITE_AFTER,
                           count_access, &counts, dest, dest + 7));
        }
        if (snapshot) {
            OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU |
                                           UC_CTL_CONTEXT_MEMORY));
            OK(uc_context_alloc(uc, &context));
            OK(uc_context_save(uc, context));
        }

        OK(uc_emu_start(uc, begin, begin + sizeof(code), 0, counted ? 3 : 0));
        OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
        OK(uc_mem_read(uc, dest, got, sizeof(got)));
        TEST_CHECK(got[0] == initial[0] + 1 &&
                   memcmp(got + 1, initial + 1, sizeof(initial) - 1) == 0 &&
                   memcmp(got + sizeof(initial), code, sizeof(code)) == 0 &&
                   pc == begin + sizeof(code));
        TEST_MSG("case %u, first byte %x, PC %llx", n, (unsigned)got[0],
                 (unsigned long long)pc);
        TEST_CHECK(counts.reads == watch && counts.writes == watch &&
                   counts.after_reads == watch && counts.after_writes == watch);
        TEST_MSG("case %u, reads %u/%u, writes %u/%u", n, counts.reads,
                 counts.after_reads, counts.writes, counts.after_writes);

        if (snapshot) {
            OK(uc_context_restore(uc, context));
            OK(uc_mem_read(uc, dest, got, sizeof(initial)));
            TEST_CHECK(memcmp(got, initial, sizeof(initial)) == 0);
            OK(uc_context_free(context));
        }
        OK(uc_close(uc));
        free(buffer);
    }
}

/* The low bytes go to a device, the high bytes to the executing page.
 * A retry of the store must not send the low bytes twice. */
static void device_bytes(uc_engine *uc, uint64_t offset, unsigned size,
                         uint64_t value, void *opaque)
{
    unsigned *bytes = opaque;

    *bytes += size;
}

static void test_device_before_code(void)
{
    static const struct {
        unsigned width, length;
        uint8_t insn[4];
    } stores[] = {
        {4, 2, {0x89, 7}},             /* mov [rdi],eax */
        {8, 3, {0x48, 0x89, 7}},       /* mov [rdi],rax */
        {16, 4, {0xf3, 0x0f, 0x7f, 7}} /* movdqu [rdi],xmm0 */
    };
    const uint64_t rax = 0x9090909090909090ULL;
    uint8_t nops[16];

    memset(nops, 0x90, sizeof(nops));
    for (unsigned i = 0; i < sizeof(stores) / sizeof(stores[0]); i++) {
        const uint64_t end = Own + 1 + stores[i].length + 1;

        for (unsigned n = 1; n < stores[i].width; n++) {
            const uint64_t dest = Own - n;
            uint8_t got[sizeof(nops)];
            unsigned bytes = 0;
            uc_engine *uc;
            uint64_t pc;

            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
            OK(uc_mem_map(uc, Own, 0x1000, UC_PROT_ALL));
            OK(uc_mmio_map(uc, Own - 0x1000, 0x1000, NULL, NULL, device_bytes,
                           &bytes));
            OK(uc_mem_write(uc, Own, nops, sizeof(nops)));
            OK(uc_mem_write(uc, Own + 1, stores[i].insn, stores[i].length));
            OK(uc_reg_write(uc, UC_X86_REG_RDI, &dest));
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
            OK(uc_reg_write(uc, UC_X86_REG_XMM0, nops));
            OK(uc_emu_start(uc, Own, end, 0, n & 1 ? 3 : 0));
            OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
            OK(uc_mem_read(uc, Own, got, sizeof(got)));
            TEST_CHECK(bytes == n && pc == end &&
                       memcmp(got, nops, stores[i].width - n) == 0);
            TEST_MSG("width %u, split %u, sent %u, PC %llx", stores[i].width,
                     n, bytes, (unsigned long long)pc);
            OK(uc_close(uc));
        }
    }
}

static void count_committed(uc_engine *uc, uc_mem_type type, uint64_t at,
                            int size, int64_t value, void *opaque)
{
    unsigned *bytes = opaque;

    TEST_CHECK(type == UC_MEM_WRITE_AFTER);
    TEST_CHECK(at == Own - 8 + *bytes);
    *bytes += size;
}

/* The first half of MOVDQU reaches ordinary RAM. Only the second half
 * invalidates the running block. No pre-store hook is installed. */
static void test_after_hook_before_code(void)
{
    /* nop; movdqu [rdi],xmm0; nop */
    const uint8_t code[] = {0x90, 0xf3, 0x0f, 0x7f, 7, 0x90};
    const uint64_t dest = Own - 8;
    uint8_t nops[16], got[16];

    memset(nops, 0x90, sizeof(nops));
    for (unsigned count = 0; count <= 3; count += 3) {
        unsigned bytes = 0;
        uint64_t pc;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Own - 0x1000, 0x2000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Own, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &dest));
        OK(uc_reg_write(uc, UC_X86_REG_XMM0, nops));
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE_AFTER, count_committed,
                       &bytes, 1, 0));
        OK(uc_emu_start(uc, Own, Own + sizeof(code), 0, count));
        OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
        OK(uc_mem_read(uc, dest, got, sizeof(got)));
        TEST_CHECK(pc == Own + sizeof(code));
        TEST_CHECK(bytes == sizeof(nops));
        TEST_CHECK(!memcmp(got, nops, sizeof(got)));
        TEST_MSG("count %u, reported %u bytes", count, bytes);
        OK(uc_close(uc));
    }
}

static void test_cmpxchg_into_own_block(void)
{
    /* nop; cmpxchg16b [rdi]; nop; nop; nop. A retry after storing RBX
     * would turn a successful exchange into a failed comparison. */
    const uint8_t code[] = {0x90, 0x48, 0x0f, 0xc7, 0x0f, 0x90, 0x90, 0x90};
    const uint64_t dest = Own + PageOffset;
    const uint64_t high = 0x9090900fc70f4890ULL;
    const uint64_t rbx = 0x5555555555555555ULL, rcx = 0x9090909090909090ULL;
    uint8_t got[16], expected[16] = {0};
    uint64_t pc, flags, rax = 0;
    uc_engine *uc;

    memset(expected, 0x55, 8);
    memset(expected + 8, 0x90, 8);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Own, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, dest + 8, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &dest));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
    OK(uc_reg_write(uc, UC_X86_REG_RDX, &high));
    OK(uc_reg_write(uc, UC_X86_REG_RBX, &rbx));
    OK(uc_reg_write(uc, UC_X86_REG_RCX, &rcx));
    OK(uc_emu_start(uc, dest + 8, dest + 16, 0, 5));
    OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
    OK(uc_reg_read(uc, UC_X86_REG_RFLAGS, &flags));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
    OK(uc_mem_read(uc, dest, got, sizeof(got)));
    TEST_CHECK(pc == dest + 16 && (flags & 0x40) && rax == 0);
    TEST_CHECK(memcmp(got, expected, sizeof(got)) == 0);
    OK(uc_close(uc));
}

/* The immediate of the next instruction changes during this one. A callback
 * starts a nested run or revokes execute permission before the next fetch. */
typedef struct {
    bool nested, revoke, stop;
    unsigned writes, fetches;
} next_write;

static void after_change(uc_engine *uc, uc_mem_type type, uint64_t at,
                         int size, int64_t value, void *opaque)
{
    next_write *w = opaque;

    ++w->writes;
    if (w->nested) {
        OK(uc_emu_start(uc, Inner, Inner + 2, 0, 0));
    }
    if (w->revoke) {
        OK(uc_mem_protect(uc, Own, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    }
    if (w->stop) {
        OK(uc_emu_stop(uc));
    }
}

static bool allow_next(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                       int64_t value, void *opaque)
{
    next_write *w = opaque;

    ++w->fetches;
    OK(uc_mem_protect(uc, Own, 0x1000, UC_PROT_ALL));
    return true;
}

static void test_changed_successor(void)
{
    /* nop; inc byte ptr [rdi]; mov eax,7; nop */
    static const uint8_t code[] = {0x90, 0xfe, 7, 0xb8, 7, 0, 0, 0, 0x90};
    static const unsigned limits[] = {0, 2, 3, 4, 5};
    const uint64_t target = Own + 4, end = Own + sizeof(code);

    for (unsigned n = 0; n < 40; n++) {
        const unsigned count = limits[n / 8];
        next_write w = {!!(n & 1), !!(n & 2), !!(n & 4)};
        const uint64_t expect = (w.stop || count == 2) ? Own + 3
                                : count == 3 ? Own + 8 : end;
        uint64_t pc, result;
        uc_engine *uc;
        uc_hook writes, fetches;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Own, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Inner, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Own, code, sizeof(code)));
        OK(uc_mem_write(uc, Inner, "\x90\x90", 2));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &target));
        OK(uc_hook_add(uc, &writes, UC_HOOK_MEM_WRITE_AFTER, after_change, &w,
                       target, target));
        OK(uc_hook_add(uc, &fetches, UC_HOOK_MEM_FETCH_PROT, allow_next, &w,
                       1, 0));
        OK(uc_emu_start(uc, Own, end, 0, count));
        OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
        OK(uc_reg_read(uc, UC_X86_REG_RAX, &result));
        TEST_CHECK(pc == expect && result == (expect == Own + 3 ? 0 : 8));
        TEST_MSG("case %u, PC %llx, RAX %llu", n, (unsigned long long)pc,
                 (unsigned long long)result);
        if (pc != end) {
            OK(uc_emu_start(uc, pc, end, 0, 0));
        }
        OK(uc_reg_read(uc, UC_X86_REG_RAX, &result));
        TEST_CHECK(result == 8 && w.writes == 1 && w.fetches == w.revoke);
        TEST_MSG("case %u, RAX %llu, writes %u, fetches %u", n,
                 (unsigned long long)result, w.writes, w.fetches);
        OK(uc_close(uc));
    }
}

/* The running instruction has already been reported. Finish it once and
 * take the next instruction from the new code, including in a counted TB. */
enum edit_from {
    CodeHook,
    BlockHook,
    CountHook,
    ReadHook,
    AfterStore,
    DeviceHook,
    MissingPage,
    PageFill,
    NestedStore,
    RestorePage,
    RemapPage,
    InsnHook,
    EditCount
};

typedef struct {
    enum edit_from from;
    unsigned calls;
    uc_context *saved;
} edit;

static void edit_next(uc_engine *uc, edit *e)
{
    const uint8_t two = 2;

    if (++e->calls != 1) {
        OK(uc_emu_stop(uc));
        return;
    }
    if (e->from == NestedStore) {
        OK(uc_emu_start(uc, Inner, Inner + 3, 0, 0));
    } else if (e->from == RestorePage) {
        OK(uc_context_restore(uc, e->saved));
    } else if (e->from == RemapPage) {
        uint8_t replacement[9];

        OK(uc_mem_read(uc, Own, replacement, sizeof(replacement)));
        OK(uc_mem_unmap(uc, Own, 0x1000));
        OK(uc_mem_map(uc, Own, 0x1000, UC_PROT_ALL));
        replacement[3] = two;
        OK(uc_mem_write(uc, Own, replacement, sizeof(replacement)));
    } else {
        OK(uc_mem_write(uc, Own + 3, &two, 1));
    }
}

static void edit_trace(uc_engine *uc, uint64_t at, uint32_t size, void *data)
{
    edit_next(uc, data);
}

static int edit_cpuid(uc_engine *uc, void *data)
{
    edit_next(uc, data);
    return 1;
}

static void edit_access(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                        int64_t value, void *data)
{
    edit_next(uc, data);
}

static uint64_t edit_device(uc_engine *uc, uint64_t offset, unsigned size,
                            void *data)
{
    edit_next(uc, data);
    return 7;
}

static void map_data(uc_engine *uc)
{
    const uint8_t seven = 7;

    OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Data, &seven, 1));
}

static bool edit_missing(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                         int64_t value, void *data)
{
    edit_next(uc, data);
    map_data(uc);
    return true;
}

static bool edit_fill(uc_engine *uc, uint64_t at, uc_mem_type type,
                      uc_tlb_entry *entry, void *data)
{
    entry->paddr = at;
    entry->perms = UC_PROT_ALL;
    if (at == Data) {
        edit_next(uc, data);
    }
    return true;
}

static void run_edit(enum edit_from from, unsigned count)
{
    /* mov eax,[rdi] (or mov [rdi],eax or cpuid); mov ecx,1; inc edx */
    uint8_t code[] = {0x8b, 7, 0xb9, 1, 0, 0, 0, 0xff, 0xc2};
    const uint64_t end = Own + sizeof(code), rdi = Data, initial = Own + 3;
    const uint64_t expect = count == 1 ? Own + 2 : count == 2 ? Own + 7 : end;
    const uint64_t zero = 0;
    edit e = {from, 0, NULL};
    uint64_t pc, a, c, d;
    uc_engine *uc;
    uc_hook hook;

    TEST_CASE_("callback %u, count %u", (unsigned)from, count);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    if (from == PageFill) {
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    }
    if (from == InsnHook) {
        code[0] = 0x0f;
        code[1] = 0xa2;
    } else if (from == AfterStore) {
        code[0] = 0x89;
    }
    OK(uc_mem_map(uc, Own, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Own, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &rdi));
    if (from == DeviceHook) {
        OK(uc_mmio_map(uc, Data, 0x1000, edit_device, &e, NULL, NULL));
    } else if (from != MissingPage) {
        map_data(uc);
    }
    if (from == PageFill) {
        /* Install the handler after the translation is warm. A retry
         * must use its entry without asking for the page a second time. */
        OK(uc_emu_start(uc, Own, end, 0, count));
        OK(uc_ctl_flush_tlb(uc));
        OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, edit_fill, &e, 1, 0));
    } else if (from == MissingPage) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ_UNMAPPED, edit_missing, &e,
                       Data, Data));
    } else if (from == InsnHook) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_INSN, edit_cpuid, &e, Own, Own,
                       UC_X86_INS_CPUID));
    } else if (from <= CountHook) {
        const int type = from == CodeHook    ? UC_HOOK_CODE
                         : from == BlockHook ? UC_HOOK_BLOCK
                                             : UC_HOOK_BLOCK_ICOUNT;
        OK(uc_hook_add(uc, &hook, type, edit_trace, &e, Own, Own));
    } else if (from != DeviceHook) {
        const int type =
            from == AfterStore ? UC_HOOK_MEM_WRITE_AFTER : UC_HOOK_MEM_READ;
        OK(uc_hook_add(uc, &hook, type, edit_access, &e, Data, Data));
    }
    if (from == NestedStore) {
        /* mov byte ptr [rax],2 */
        OK(uc_mem_map(uc, Inner, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Inner, "\xc6\x00\x02", 3));
    } else if (from == RestorePage) {
        const uint8_t two = 2;
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY));
        OK(uc_context_alloc(uc, &e.saved));
        OK(uc_mem_write(uc, Own + 3, &two, 1));
        OK(uc_context_save(uc, e.saved));
        OK(uc_mem_write(uc, Own + 3, code + 3, 1));
    }
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &initial));
    OK(uc_reg_write(uc, UC_X86_REG_RCX, &zero));
    OK(uc_reg_write(uc, UC_X86_REG_RDX, &zero));
    OK(uc_emu_start(uc, Own, end, 0, count));
    OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &a));
    OK(uc_reg_read(uc, UC_X86_REG_RCX, &c));
    OK(uc_reg_read(uc, UC_X86_REG_RDX, &d));
    TEST_CHECK(pc == expect && e.calls == 1);
    TEST_CHECK(a == (from == AfterStore || from == InsnHook ? initial : 7));
    TEST_CHECK(c == (count == 1 ? 0 : 2) && d == (expect == end));
    TEST_MSG("PC %llx, RAX %llu, RCX %llu, RDX %llu, %u calls",
             (unsigned long long)pc, (unsigned long long)a,
             (unsigned long long)c, (unsigned long long)d, e.calls);
    if (from == AfterStore) {
        uint32_t value;

        OK(uc_mem_read(uc, Data, &value, sizeof(value)));
        TEST_CHECK(LEINT32(value) == initial);
    }
    if (e.saved) {
        OK(uc_context_free(e.saved));
    }
    OK(uc_close(uc));
}

static void test_edit_next_instruction(void)
{
    for (unsigned from = 0; from < EditCount; ++from) {
        for (unsigned count = 0; count <= 4; ++count) {
            run_edit((enum edit_from)from, count);
        }
    }
}

TEST_LIST = {
    {"test_edit_next_instruction", test_edit_next_instruction},
    {"test_device_before_code", test_device_before_code},
    {"test_after_hook_before_code", test_after_hook_before_code},
    {"test_cmpxchg_into_own_block", test_cmpxchg_into_own_block},
    {"test_changed_successor", test_changed_successor},
    {"test_store_into_own_block", test_store_into_own_block},
    {"test_dropped_block_changes_itself", test_dropped_block_changes_itself},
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
