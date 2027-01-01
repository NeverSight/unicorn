/* Original tests of x86 code at the end of a page, NeverD contributors,
 * 2026-12-27. Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2027-01-01: register and guest values. */
#include "test_word.h"
#include "test_x86_lanes.h"

/* The program is in the middle of a page once, and once across the end of
 * one. Nothing but its address may tell the two apart. */
enum {
    Middle = 0x101800,
    PageEnd = 0x203000,
    Data = 0x300000,
    Stack = 0x400000,
    DataSize = 0x1000,
};

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

static const int registers[] = {
    UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX,    UC_X86_REG_RBX,
    UC_X86_REG_RSP, UC_X86_REG_RBP, UC_X86_REG_RSI,    UC_X86_REG_RDI,
    UC_X86_REG_R8,  UC_X86_REG_R9,  UC_X86_REG_EFLAGS,
};

struct insn {
    unsigned char size;
    const char *bytes;
};

/* RDI points at the data, and RSI holds a small multiple of eight. */
static const struct insn insns[] = {
    {2, "\x01\xd8"},                                  /* add eax, ebx */
    {3, "\x48\x01\xd8"},                              /* add rax, rbx */
    {3, "\x48\x11\xc2"},                              /* adc rdx, rax */
    {7, "\x48\x81\xd1\x78\x56\x34\x12"},              /* adc rcx, 0x12345678 */
    {4, "\x48\x83\xd9\x05"},                          /* sbb rcx, 5 */
    {3, "\x0f\x92\xc3"},                              /* setc bl */
    {10, "\x48\xb8\xef\xcd\xab\x89\x67\x45\x23\x01"}, /* mov rax, imm64 */
    {3, "\x48\x8b\x07"},                              /* mov rax, [rdi] */
    {4, "\x48\x89\x47\x08"},                          /* mov [rdi+8], rax */
    {7, "\x48\x01\x8f\x10\x00\x00\x00"},              /* add [rdi+0x10], rcx */
    /* mov qword [rdi+rsi+0x20], 0x12345678 */
    {12, "\x48\xc7\x84\x37\x20\x00\x00\x00\x78\x56\x34\x12"},
    {6, "\xf0\x48\x0f\xc1\x47\x18"}, /* lock xadd [rdi+0x18], rax */
    {4, "\x66\x0f\xef\xc1"},         /* pxor xmm0, xmm1 */
    {5, "\x66\x0f\x70\xc8\x1b"},     /* pshufd xmm1, xmm0, 0x1b */
    {5, "\xf3\x0f\x6f\x47\x20"},     /* movdqu xmm0, [rdi+0x20] */
    {5, "\xf2\x0f\x58\x47\x40"},     /* addsd xmm0, [rdi+0x40] */
    {4, "\x48\x0f\xa3\xd8"},         /* bt rax, rbx */
    {3, "\x48\xf7\xd8"},             /* neg rax */
    {4, "\x48\x0f\xaf\xc3"},         /* imul rax, rbx */
    {6, "\x69\xc3\x78\x56\x34\x12"}, /* imul eax, ebx, 0x12345678 */
    {4, "\x48\xc1\xc0\x05"},         /* rol rax, 5 */
    {3, "\x48\xd3\xe0"},             /* shl rax, cl */
    {2, "\x75\x00"},                 /* jnz to the next one */
    {6, "\x0f\x82\x00\x00\x00\x00"}, /* jc to the next one */
    {2, "\x50\x5a"},                 /* push rax; pop rdx */
    {2, "\x9c\x58"},                 /* pushfq; pop rax */
    {1, "\x90"},                     /* nop */
    {10, "\x66\x2e\x0f\x1f\x84\x00\x00\x00\x00\x00"}, /* a long nop */
    {3, "\xc5\xf8\x77"},                              /* vzeroupper */
    {4, "\xc4\xe1\x7c\x77"},                          /* vzeroall */
    {6, "\xc4\xe3\x79\x0f\xc1\x04"}, /* vpalignr xmm0, xmm0, xmm1, 4 */
    {4, "\xc5\xf9\xef\x07"},         /* vpxor xmm0, xmm0, [rdi] */
    {2, "\x0f\x77"},                 /* emms */
    {3, "\x49\xff\xc0"},             /* inc r8 */
    {4, "\x4f\x8d\x4c\x08"},         /* lea r9, [r8+r9+disp8], and */
    {1, "\x11"},                     /* its displacement */
};
enum { LeaWithoutDisp = LENGTH(insns) - 2 };

struct state {
    uint64_t regs[LENGTH(registers)];
    uint64_t xmm[2][2];
    uint8_t data[DataSize];
};

/* What the hooks were told of, with addresses from the program's start. */
struct trace {
    uint64_t begin;
    unsigned length;
    uint64_t entries[600];
};

enum { Plain, CodeHook, MemoryHook, Counted, Stepped, Kinds };

static void add_entry(struct trace *trace, uint64_t entry)
{
    TEST_ASSERT(trace->length < LENGTH(trace->entries));
    trace->entries[trace->length++] = entry;
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    struct trace *trace = user_data;

    add_entry(trace, (address - trace->begin) << 8 | size);
}

static void on_memory(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    struct trace *trace = user_data;
    uint64_t pc;

    OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
    add_entry(trace, pc - trace->begin);
    add_entry(trace, address << 8 | size);
    add_entry(trace, type);
}

/* An engine with AVX in use. */
static uc_engine *open_engine(void)
{
    uint64_t cr4, xcr0 = 7;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_X86_HASWELL));
    OK(uc_reg_read(uc, UC_X86_REG_CR4, &cr4));
    cr4 |= 1 << 18 | 1 << 10 | 1 << 9; /* OSXSAVE, OSXMMEXCPT, OSFXSR */
    OK(uc_reg_write(uc, UC_X86_REG_CR4, &cr4));
    OK(uc_reg_write(uc, UC_X86_REG_XCR0, &xcr0));
    return uc;
}

static uint32_t next_random(uint32_t *seed)
{
    *seed = *seed * 1664525 + 1013904223;
    return *seed >> 8;
}

/* Runs the program at BEGIN. */
static void execute(uint64_t begin, const uint8_t *code, unsigned size,
                    unsigned count, int kind, struct state *state,
                    struct trace *trace)
{
    const uint64_t end = begin + size;
    uc_engine *uc = open_engine();
    uc_hook hook;

    trace->begin = begin;
    trace->length = 0;
    OK(uc_mem_map(uc, begin & ~(uint64_t)0xfff, 0x2000, UC_PROT_ALL));
    OK(uc_mem_map(uc, (begin & ~(uint64_t)0xfff) - 0x1000, 0x1000,
                  UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, DataSize, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, Stack, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, begin, code, size));
    OK(uc_mem_write(uc, Data, state->data, DataSize));
    for (unsigned i = 0; i < LENGTH(registers); i++) {
        write_word(uc, registers[i], state->regs[i],
                   registers[i] != UC_X86_REG_EFLAGS);
    }
    OK(uc_reg_write(uc, UC_X86_REG_XMM0, state->xmm[0]));
    OK(uc_reg_write(uc, UC_X86_REG_XMM1, state->xmm[1]));
    if (kind == CodeHook) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, trace, 1, 0));
    } else if (kind == MemoryHook) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       on_memory, trace, 1, 0));
    }
    if (kind == Counted) {
        OK(uc_emu_start(uc, begin, end + 1, 0, count));
    } else if (kind == Stepped) {
        uint64_t pc = begin;

        for (unsigned i = 0; i < count; i++) {
            OK(uc_emu_start(uc, pc, end, 0, 1));
            OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
        }
    } else {
        /* Once more with the blocks of the first run in the cache. */
        OK(uc_emu_start(uc, begin, end, 0, 0));
        OK(uc_emu_start(uc, begin, end, 0, 0));
    }
    OK(uc_reg_read(uc, UC_X86_REG_RIP, &trace->begin));
    TEST_CHECK(trace->begin == end);
    TEST_MSG("the run ends at 0x%" PRIx64 ", not at 0x%" PRIx64, trace->begin,
             end);
    for (unsigned i = 0; i < LENGTH(registers); i++) {
        state->regs[i] = read_word(uc, registers[i]);
    }
    OK(uc_reg_read(uc, UC_X86_REG_XMM0, state->xmm[0]));
    OK(uc_reg_read(uc, UC_X86_REG_XMM1, state->xmm[1]));
    OK(uc_mem_read(uc, Data, state->data, DataSize));
    OK(uc_close(uc));
}

static void test_x86_page_end_programs(void)
{
    static struct state first, middle, end;
    static struct trace middle_trace, end_trace;
    uint32_t seed = 20261227;

    for (int program = 0; program < 400; program++) {
        const int kind = program % Kinds;
        uint8_t code[200];
        unsigned size = 0, count = 0, before;

        for (unsigned i = 0; i < DataSize; i++) {
            first.data[i] = next_random(&seed);
        }
        for (unsigned i = 0; i < LENGTH(registers); i++) {
            first.regs[i] = (uint64_t)next_random(&seed) << 40 ^
                            (uint64_t)next_random(&seed) << 20 ^
                            next_random(&seed);
        }
        first.regs[4] = Stack + 0x800;
        first.regs[6] = 8 * (next_random(&seed) % 8);
        first.regs[7] = Data;
        first.regs[10] = 0x202 | (next_random(&seed) & 0x8d5);
        for (unsigned i = 0; i < 2; i++) {
            const double value = next_random(&seed) / 7.0;

            memcpy(&first.xmm[i][0], &value, sizeof(value));
            first.xmm[i][1] = next_random(&seed);
        }
        /* A number for the addition. */
        store_x86_le(first.data + 0x40, 8, first.xmm[1][0]);
        while (size < 40) {
            const unsigned i = next_random(&seed) % (LENGTH(insns) - 1);

            memcpy(code + size, insns[i].bytes, insns[i].size);
            size += insns[i].size;
            /* two instructions each */
            count += insns[i].bytes[0] == '\x50' || insns[i].bytes[0] == '\x9c'
                         ? 2
                         : 1;
            if (i == LeaWithoutDisp) {
                code[size++] = insns[i + 1].bytes[0];
            }
        }
        middle = end = first;
        execute(Middle, code, size, count, kind, &middle, &middle_trace);
        before = 1 + next_random(&seed) % size;
        execute(PageEnd - before, code, size, count, kind, &end, &end_trace);
        /* PUSHFQ aside no instruction can tell where it is. */
        TEST_CHECK(!memcmp(&middle, &end, sizeof(end)));
        TEST_MSG("program %d of kind %d with %u of %u bytes in the first page",
                 program, kind, before, size);
        TEST_CHECK(middle_trace.length == end_trace.length &&
                   !memcmp(middle_trace.entries, end_trace.entries,
                           end_trace.length * sizeof(end_trace.entries[0])));
        TEST_MSG("hooks of program %d of kind %d with %u of %u bytes in the "
                 "first page",
                 program, kind, before, size);
    }
}

/* Every instruction with each number of its bytes in a page that the next one
 * is missing behind: what is in front of it has run, and nothing of it. With
 * all of them there it runs. */
static void test_x86_page_end_faults(void)
{
    /* stc; adc rax, rbx; dec rdx; and then the instruction */
    static const char front[] = "\xf9\x48\x11\xd8\x48\xff\xca";
    const unsigned front_size = sizeof(front) - 1;

    for (unsigned i = 0; i < LeaWithoutDisp; i++) {
        for (unsigned head = 0; head <= insns[i].size; head++) {
            const bool whole = head == insns[i].size;
            const uint64_t at = PageEnd - head;
            uint64_t rax = 5, rbx = 7, rdx = 1, rdi = Data, rsi = 0;
            uint64_t rsp = Stack + 0x800, pc;
            uint32_t flags;
            uc_engine *uc;

            if (insns[i].bytes[0] == '\x50' || insns[i].bytes[0] == '\x9c') {
                continue; /* two instructions */
            }
            uc = open_engine();
            OK(uc_mem_map(uc, PageEnd - 0x1000, 0x1000, UC_PROT_ALL));
            OK(uc_mem_map(uc, Data, DataSize, UC_PROT_ALL));
            OK(uc_mem_map(uc, Stack, 0x1000, UC_PROT_ALL));
            OK(uc_mem_write(uc, at - front_size, front, front_size));
            OK(uc_mem_write(uc, at, insns[i].bytes, head));
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
            OK(uc_reg_write(uc, UC_X86_REG_RBX, &rbx));
            OK(uc_reg_write(uc, UC_X86_REG_RDX, &rdx));
            OK(uc_reg_write(uc, UC_X86_REG_RDI, &rdi));
            OK(uc_reg_write(uc, UC_X86_REG_RSI, &rsi));
            OK(uc_reg_write(uc, UC_X86_REG_RSP, &rsp));
            uc_assert_err(
                whole ? UC_ERR_OK : UC_ERR_FETCH_UNMAPPED,
                uc_emu_start(uc, at - front_size, at + insns[i].size, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
            OK(uc_reg_read(uc, UC_X86_REG_RDX, &rdx));
            OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
            OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
            TEST_CHECK(whole ? pc == PageEnd
                             : rax == 13 && rdx == 0 && pc == at &&
                                   (flags & 0xc5) == 0x44);
            TEST_MSG("instruction %u with %u bytes: rax %" PRIu64
                     ", rdx %" PRIu64 ", pc 0x%" PRIx64 ", flags 0x%" PRIx32,
                     i, head, rax, rdx, pc, flags);
            OK(uc_close(uc));
        }
    }
}

/* The blocks that a hook is told of: they end where the page does, or in front
 * of the instruction that goes on in the next one. */
static void test_x86_page_end_blocks(void)
{
    static const char code[] = "\x48\xff\xc0\x48\xff\xc0\x48\xff\xc0\x90"
                               "\x48\x05\x10\x00\x00\x00\x48\xff\xc0";
    const unsigned size = sizeof(code) - 1;

    for (unsigned head = 0; head <= 6; head++) {
        const uint64_t begin = PageEnd - 10 - head;
        const uint64_t cut = head == 6 ? 16 : 10;
        static struct trace trace;
        uc_engine *uc;
        uc_hook hook;

        trace.begin = begin;
        trace.length = 0;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, PageEnd - 0x1000, 0x2000, UC_PROT_ALL));
        OK(uc_mem_write(uc, begin, code, size));
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_code, &trace, 1, 0));
        OK(uc_emu_start(uc, begin, begin + size, 0, 0));
        TEST_CHECK(trace.length == 2 && trace.entries[0] == cut &&
                   trace.entries[1] == (cut << 8 | (size - cut)));
        TEST_MSG("%u bytes of the instruction in the first page: %u blocks, "
                 "the first of %u bytes",
                 head, trace.length, (unsigned)trace.entries[0]);
        OK(uc_close(uc));
    }
}

/* A block at the end of a page leads to the next one directly. It must not
 * when another page is there. */
static void test_x86_page_end_link(void)
{
    /* mov eax, 1 at the end of a page; add eax, IMM behind it */
    static const char first[] = "\xb8\x01\x00\x00\x00";
    char second[] = "\x05\x10\x00\x00\x00";
    uc_engine *uc;
    uint64_t rax;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, PageEnd - 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, PageEnd, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, PageEnd - 5, first, 5));
    OK(uc_mem_write(uc, PageEnd, second, 5));
    for (int i = 0; i < 100; i++) {
        OK(uc_emu_start(uc, PageEnd - 5, PageEnd + 5, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
        TEST_CHECK(rax == 0x11);
    }
    OK(uc_mem_unmap(uc, PageEnd, 0x1000));
    uc_assert_err(UC_ERR_FETCH_UNMAPPED,
                  uc_emu_start(uc, PageEnd - 5, PageEnd + 5, 0, 0));
    second[1] = 0x20;
    OK(uc_mem_map(uc, PageEnd, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, PageEnd, second, 5));
    OK(uc_emu_start(uc, PageEnd - 5, PageEnd + 5, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
    TEST_CHECK(rax == 0x21);
    TEST_MSG("rax 0x%" PRIx64, rax);
    OK(uc_mem_protect(uc, PageEnd, 0x1000, UC_PROT_READ));
    uc_assert_err(UC_ERR_FETCH_PROT,
                  uc_emu_start(uc, PageEnd - 5, PageEnd + 5, 0, 0));
    OK(uc_close(uc));
}

TEST_LIST = {
    {"test_x86_page_end_programs", test_x86_page_end_programs},
    {"test_x86_page_end_faults", test_x86_page_end_faults},
    {"test_x86_page_end_blocks", test_x86_page_end_blocks},
    {"test_x86_page_end_link", test_x86_page_end_link},
    {NULL, NULL}};
