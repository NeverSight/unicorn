/* Modified by NeverD contributors, 2026-12-30:
 * use guest code order and register widths. */
/* Original tests of loops that go through memory in steps, NeverD contributors,
 * 2026-12-27. Licensed under the same terms as the Unicorn unit tests.
 *
 * The library runs such a loop on the memory of the host as long as it stays in
 * a window of pages, and by its translated block where that would not pay. Here
 * each loop is made by two engines: one of them has a hook for each instruction
 * and does neither. Whatever a run ends with has to be the same in both. */
#include "test_word.h"

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum {
    Code = 0x10000,
    Loop_space = 0x100, /* between the loops */
    Data = 0x400000,
    Data_size = 0x1000000,
    Page = 0x1000,
    Part = 4 * Page, /* of the data's second half, see part_storage() */
};

/* What a loop does with the memory at rdi, which then moves by rsi. */
static const struct {
    const char *name;
    unsigned size;
    const char *bytes; /* without the REX.W prefixes of the 64-bit form */
    unsigned width;    /* of the access */
    bool down;
} bodies[] = {
    {"mov al, [rdi]", 2, "\x8a\x07", 1, false},
    {"add rax, [rdi]", 2, "\x03\x07", 8, false},
    {"mov [rdi], rax", 2, "\x89\x07", 8, false},
    {"inc [rdi]", 2, "\xff\x07", 8, false},
    {"add [rdi], rax", 2, "\x01\x07", 8, false},
    {"add rax, [rdi], down", 2, "\x03\x07", 8, true},
    {"mov [rdi], rax, down", 2, "\x89\x07", 8, true},
    {"xor rax, [rdi]; add rdx, rax", 4, "\x33\x07\x01\xc2", 8, false},
    {"mov rax, [rdi]; mov [rdi + 8], rax", 5, "\x8b\x07\x89\x47\x08", 16,
     false},
};

static uint32_t seed;

static unsigned random_below(unsigned limit)
{
    seed = seed * 1664525 + 1013904223;
    return (seed >> 8) % limit;
}

/* The two engines, their memory, and what is compared. */
struct side {
    uc_engine *uc;
    uint8_t *data;
    unsigned told;
};

static const int registers[] = {
    UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX,    UC_X86_REG_RDI,
    UC_X86_REG_RSI, UC_X86_REG_RIP, UC_X86_REG_RFLAGS,
};
static const int registers32[] = {
    UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX,    UC_X86_REG_EDI,
    UC_X86_REG_ESI, UC_X86_REG_EIP, UC_X86_REG_EFLAGS,
};
enum { Rax, Rcx, Rdx, Rdi, Rsi, Rip, Rflags };

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
}

/* The loop of BODY at Code + BODY * Loop_space. Returns where it ends. */
static uint64_t put_loop(uc_engine *uc, unsigned body, bool code64)
{
    const uint64_t begin = Code + body * Loop_space;
    uint8_t code[32];
    unsigned n = 0, i = 0;

    while (i < bodies[body].size) {
        /* Each operation has its opcode, a ModRM byte and perhaps the 8. */
        const unsigned size =
            bodies[body].size - i > 2 && bodies[body].bytes[i + 2] == 8 ? 3 : 2;

        if (code64 && bodies[body].width > 1) {
            code[n++] = 0x48;
        }
        memcpy(code + n, bodies[body].bytes + i, size);
        n += size;
        i += size;
    }
    if (code64) {
        code[n++] = 0x48;
    }
    code[n++] = bodies[body].down ? 0x29 : 0x01; /* sub or add rdi, rsi */
    code[n++] = 0xf7;
    if (code64) {
        code[n++] = 0x48;
    }
    code[n++] = 0xff; /* dec rcx */
    code[n++] = 0xc9;
    code[n++] = 0x75; /* jnz */
    code[n] = 0x100 - (n + 1);
    n++;
    OK(uc_mem_write(uc, begin, code, n));
    return begin + n;
}

static uint8_t *storage(const struct side *side)
{
    return side->data + (Page - ((uintptr_t)side->data & (Page - 1)));
}

/* The first half of the data is one piece for the host as well. The second one
 * has the storage of each two neighbours exchanged: what follows a part for the
 * program does not follow it for the host. */
static size_t part_storage(size_t offset)
{
    return offset < Data_size / 2 ? offset : offset ^ Part;
}

static void open_side(struct side *side, bool code64, bool single)
{
    uc_hook hook;

    side->told = 0;
    side->data = calloc(1, Data_size + 2 * Page);
    TEST_ASSERT(side->data != NULL);
    OK(uc_open(UC_ARCH_X86, code64 ? UC_MODE_64 : UC_MODE_32, &side->uc));
    OK(uc_mem_map(side->uc, Code, 0x4000, UC_PROT_ALL));
    OK(uc_mem_map_ptr(side->uc, Data, Data_size / 2,
                      UC_PROT_READ | UC_PROT_WRITE, storage(side)));
    for (size_t part = Data_size / 2; part < Data_size; part += Part) {
        OK(uc_mem_map_ptr(side->uc, Data + part, Part,
                          UC_PROT_READ | UC_PROT_WRITE,
                          storage(side) + part_storage(part)));
    }
    if (single) {
        OK(uc_hook_add(side->uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    }
}

static void close_side(struct side *side)
{
    OK(uc_close(side->uc));
    free(side->data);
}

static void set(struct side *sides, bool code64, int which, uint64_t value)
{
    for (int i = 0; i < 2; i++) {
        write_word(sides[i].uc, code64 ? registers[which] : registers32[which],
                   value, code64);
    }
}

/* Whether the registers are the same, and the memory from FIRST to LAST. */
static bool agree(struct side *sides, bool code64, uint64_t values[7],
                  uint64_t first, uint64_t last)
{
    for (int i = 0; i < 7; i++) {
        const int id = code64 ? registers[i] : registers32[i];
        const uint64_t value = read_word(sides[0].uc, id);
        const uint64_t single = read_word(sides[1].uc, id);

        values[i] = value;
        if (value != single) {
            return false;
        }
    }
    last = last > Data + Data_size ? Data + Data_size : last;
    for (size_t offset = first - Data; offset < last - Data;) {
        const size_t part = Part - offset % Part;
        const size_t left = last - Data - offset;
        const size_t size = part < left ? part : left;

        if (memcmp(storage(&sides[0]) + part_storage(offset),
                   storage(&sides[1]) + part_storage(offset), size)) {
            return false;
        }
        offset += size;
    }
    return true;
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    ++*(unsigned *)user_data;
    OK(uc_emu_stop(uc));
}

enum ends { Whole, Counted, Stopped };

/* What was looped over, to be looped over again. */
struct place {
    unsigned body, count;
    uint64_t stride, first;
};

static struct place random_place(unsigned body)
{
    static const unsigned strides[] = {1,    8,    8,    24,   64,   200,
                                       512,  1000, 1024, 2048, 4096, 4096,
                                       5000, 8192, 8200, 16384};
    static const unsigned turns[] = {70, 80, 90, 170, 300, 700, 3000, 9000};
    struct place place;
    unsigned most;

    place.body = body;
    place.stride = strides[random_below(LENGTH(strides))];
    place.count = turns[random_below(LENGTH(turns))];
    most = Data_size / 2 / place.stride;
    place.count = place.count < most ? place.count : most;
    place.first = Data + random_below(Data_size / 2);
    if (random_below(16) == 0) {
        /* This one may run out of the memory that there is. */
        place.first += Data_size / 2;
    }
    return place;
}

/* Loops of random strides and lengths, in pieces that end after a number of
 * instructions, or at an access that a hook stops. */
static void check_loops(bool code64, enum ends ends, unsigned loops)
{
    struct place places[4];
    uint64_t end[LENGTH(bodies)], values[7];
    struct side sides[2];

    seed = 5 + ends + 10 * code64;
    for (int i = 0; i < 2; i++) {
        open_side(&sides[i], code64, i == 1);
        for (unsigned body = 0; body < LENGTH(bodies); body++) {
            end[body] = put_loop(sides[i].uc, body, code64);
        }
    }
    for (unsigned n = 0; n < loops; n++) {
        struct place *place = &places[n % LENGTH(places)];

        /* The same ones some times in turn, as in a program. */
        if (n / LENGTH(places) % 4 == 0) {
            *place = random_place(n % LENGTH(bodies));
        }

        const uint64_t length = place->stride * place->count;
        const uint64_t first = place->first, last = first + length + 32;
        uint64_t pc = Code + place->body * Loop_space;
        uint64_t watched = first + random_below((unsigned)length);
        uint32_t watched_size = 256;
        uc_hook hooks[2] = {0};

        if (random_below(2)) {
            watched &= -(uint64_t)Page; /* from the first byte of a page on */
            watched_size = Page * (1 + random_below(2));
        }
        set(sides, code64, Rax, n);
        set(sides, code64, Rcx, place->count);
        set(sides, code64, Rdx, 0);
        set(sides, code64, Rsi, place->stride);
        set(sides, code64, Rdi,
            bodies[place->body].down ? last - 32 - place->stride : first);
        if (ends == Stopped && random_below(4)) {
            for (int i = 0; i < 2; i++) {
                sides[i].told = 0;
                OK(uc_hook_add(sides[i].uc, &hooks[i],
                               UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, on_access,
                               &sides[i].told, watched,
                               watched + watched_size - 1));
            }
        }
        for (int piece = 0;; piece++) {
            const size_t limit =
                ends == Counted ? 1 + random_below(5 * place->count) : 0;
            const uc_err error =
                uc_emu_start(sides[0].uc, pc, end[place->body], 0, limit);
            const uc_err single =
                uc_emu_start(sides[1].uc, pc, end[place->body], 0, limit);
            const bool same = agree(sides, code64, values, first, last);

            if (!TEST_CHECK(error == single && same &&
                            sides[0].told == sides[1].told)) {
                TEST_MSG("%s, stride %u, %u turns, loop %u, piece %d: \"%s\", "
                         "not \"%s\", rcx %llx, rdi %llx, rip %llx, told %u, "
                         "not %u",
                         bodies[place->body].name, (unsigned)place->stride,
                         place->count, n, piece, uc_strerror(error),
                         uc_strerror(single), (unsigned long long)values[Rcx],
                         (unsigned long long)values[Rdi],
                         (unsigned long long)values[Rip], sides[0].told,
                         sides[1].told);
                n = loops;
                break;
            }
            if (error || values[Rip] == end[place->body]) {
                break;
            }
            pc = values[Rip];
            if (hooks[0] && sides[0].told > 5) {
                /* on to the end without the hook */
                for (int i = 0; i < 2; i++) {
                    OK(uc_hook_del(sides[i].uc, hooks[i]));
                    hooks[i] = 0;
                }
            }
        }
        for (int i = 0; i < 2; i++) {
            sides[i].told = 0;
            if (hooks[i]) {
                OK(uc_hook_del(sides[i].uc, hooks[i]));
            }
        }
    }
    close_side(&sides[0]);
    close_side(&sides[1]);
}

static void test_whole_loops(void)
{
    check_loops(true, Whole, 400);
    check_loops(false, Whole, 400);
}

static void test_counted_loops(void)
{
    check_loops(true, Counted, 300);
    check_loops(false, Counted, 300);
}

static void test_stopped_loops(void)
{
    check_loops(true, Stopped, 300);
    check_loops(false, Stopped, 300);
}

/* Rows that get shorter by one: mov r9, N; 2: mov rcx, r9; mov r10, rdi;
 * 1: add rax, [r10]; add r10, 8; dec rcx; jnz 1b; add rdi, 0x5000; dec r9;
 * jnz 2b. A new row is not what is left of the last one. */
static void test_rows(void)
{
    static const char code[] =
        "\x49\xc7\xc1\x40\x00\x00\x00\x4c\x89\xc9\x49\x89\xfa\x49\x03\x02\x49"
        "\x83\xc2\x08\x48\xff\xc9\x75\xf4\x48\x81\xc7\x00\x50\x00\x00\x49\xff"
        "\xc9\x75\xe2";
    struct side sides[2];
    uint64_t values[7];

    for (int i = 0; i < 2; i++) {
        open_side(&sides[i], true, i == 1);
        OK(uc_mem_write(sides[i].uc, Code, code, sizeof(code) - 1));
        for (unsigned at = 0; at < 64 * 0x5000; at += 4) {
            const uint32_t value = LEINT32(at * 0x9e3779b1u);

            OK(uc_mem_write(sides[i].uc, Data + at, &value, sizeof(value)));
        }
    }
    for (int round = 0; round < 20; round++) {
        set(sides, true, Rdi, Data);
        for (int i = 0; i < 2; i++) {
            OK(uc_emu_start(sides[i].uc, Code, Code + sizeof(code) - 1, 0, 0));
        }
        TEST_CHECK(agree(sides, true, values, Data, Data + 64 * 0x5000));
        TEST_MSG("round %d: rax %llx", round, (unsigned long long)values[Rax]);
    }
    close_side(&sides[0]);
    close_side(&sides[1]);
}

static uint64_t run_from(uc_engine *uc, uint64_t begin, size_t size,
                         uint64_t rax, uint64_t rcx, uint64_t rdi)
{
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
    OK(uc_reg_write(uc, UC_X86_REG_RCX, &rcx));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &rdi));
    OK(uc_emu_start(uc, begin, begin + size, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
    return rax;
}

/* A loop that stores next to code, and is made again when more code has been
 * translated on the page: it must not take that for the free memory that it was
 * before. */
static void test_code_beside_the_window(void)
{
    /* 1: mov [rdi], rax; add rdi, 8; dec rcx; jnz 1b */
    static const char store[] = "\x48\x89\x07\x48\x83\xc7\x08\x48\xff\xc9"
                                "\x75\xf4";
    /* 1: add eax, N; dec ecx; jnz 1b; a nop. Both have eight bytes, and both
     * make enough turns to be translated. */
    static const char fives[] = "\x83\xc0\x05\xff\xc9\x75\xf9\x90";
    static const char ones[] = "\xff\xc0\xff\xc9\x75\xfa\x66\x90";
    enum {
        Shared = 0x12000,
        Stores = Shared + 0x200,
        Turns = 400,
        Second = Stores + 8 * 300, /* the turns before are not only those that
                                      are interpreted */
    };
    uint64_t word;
    uc_engine *uc;

    memcpy(&word, ones, sizeof(word));
    word = LEINT64(word);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, 0x4000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, store, sizeof(store) - 1));
    /* Code at the page's start leaves the rest of it to the loop. */
    OK(uc_mem_write(uc, Shared, fives, 8));
    run_from(uc, Shared, 8, 0, 200, 0);
    for (int round = 0; round < 6; round++) {
        uint64_t rax;

        run_from(uc, Code, sizeof(store) - 1, 0, Turns, Stores);
        run_from(uc, Code, sizeof(store) - 1, 0, Turns, Stores);
        OK(uc_mem_write(uc, Second, fives, 8));
        rax = run_from(uc, Second, 8, 0, 200, 0);
        TEST_CHECK(rax == 1000);
        TEST_MSG("round %d: %llu, not 1000", round, (unsigned long long)rax);
        run_from(uc, Code, sizeof(store) - 1, word, Turns, Stores);
        rax = run_from(uc, Second, 8, 0, 200, 0);
        TEST_CHECK(rax == 200);
        TEST_MSG("round %d: %llu, not 200", round, (unsigned long long)rax);
    }
    OK(uc_close(uc));
}

/* An index that goes around in a ring of pages, up or down, at a random place:
 * 1: add [rdi + rsi * 4], edx; add edx, 3; add esi, STEP; and esi, MASK;
 * dec ecx; jnz 1b. Each ring is gone around some times, from other places. */
static void check_rings(bool code64)
{
    static const int steps[] = {1, 1, -1, -1, 5, -7, 0x300, -0x900};
    struct side sides[2];
    uint64_t values[7];

    seed = 40 + code64;
    for (int i = 0; i < 2; i++) {
        open_side(&sides[i], code64, i == 1);
    }
    for (unsigned n = 0; n < 60; n++) {
        const uint32_t words = 0x400u << random_below(6); /* 1 to 32 pages */
        const uint32_t mask = words - 1;
        const uint32_t step = (uint32_t)steps[random_below(LENGTH(steps))];
        const uint64_t first = Data + random_below(2) * (Data_size / 2) +
                               random_below(0x10000) * 4;
        const uint64_t begin = Code + n % 4 * Loop_space;
        uint8_t code[] = {0x01, 0x14, 0xb7, 0x83, 0xc2, 0x03, 0x81, 0xc6,
                          0,    0,    0,    0,    0x81, 0xe6, 0,    0,
                          0,    0,    0xff, 0xc9, 0x75, 0xea};

        for (int i = 0; i < 4; i++) {
            code[8 + i] = step >> 8 * i;
            code[14 + i] = mask >> 8 * i;
        }
        for (int i = 0; i < 2; i++) {
            OK(uc_mem_write(sides[i].uc, begin, code, sizeof(code)));
        }
        for (int visit = 0; visit < 3; visit++) {
            set(sides, code64, Rdi, first);
            set(sides, code64, Rsi, random_below(words));
            set(sides, code64, Rdx, n + 1);
            set(sides, code64, Rcx, 100 + random_below(3 * words));
            for (int i = 0; i < 2; i++) {
                OK(uc_emu_start(sides[i].uc, begin, begin + sizeof(code), 0,
                                0));
            }
            TEST_CHECK(agree(sides, code64, values, first, first + 4 * words));
            TEST_MSG("ring %u of %u words, step %d, visit %d: rsi %llx", n,
                     words, (int)step, visit, (unsigned long long)values[Rsi]);
        }
    }
    close_side(&sides[0]);
    close_side(&sides[1]);
}

static void test_rings(void)
{
    check_rings(true);
    check_rings(false);
}

/* The translation of a loop can go on with the code behind it. The loop runs by
 * itself then, but the rest is not less a part of the block, which runs as it
 * was written where there is a list of exits. */
static void test_code_behind_a_loop(void)
{
    static const struct {
        unsigned size, entry;
        const char *bytes;
    } loops[] = {
        /* dec ecx; jnz */
        {4, 0, "\xff\xc9\x75\xfc"},
        /* add eax, ecx; dec ecx; jnz */
        {6, 0, "\x01\xc8\xff\xc9\x75\xfa"},
        /* add eax, [edi or rdi]; add edi, esi; dec ecx; jnz */
        {8, 0, "\x03\x07\x01\xf7\xff\xc9\x75\xf8"},
        /* mov [edi or rdi], ecx; add edi, esi; sub ecx, 1; jnz */
        {9, 0, "\x89\x0f\x01\xf7\x83\xe9\x01\x75\xf7"},
        /* 1: dec ecx; jnz 2f; jmp 4f; 2: dec ecx; jnz 3f; jz 4f;
         * 3: dec ecx; jnz 1b; 4: and the turns begin at 2, whose block goes
         * on to the end. */
        {16, 6,
         "\xff\xc9\x75\x02\xeb\x0a\xff\xc9\x75\x02\x74\x04\xff\xc9\x75\xf0"},
    };
    /* mov edx, number; jnz + 5, which is not taken; mov ebx, number */
    static const uint8_t rest[] = {0xba, 0, 0, 0, 0, 0x75, 0x05,
                                   0xbb, 0, 0, 0, 0};
    /* What the library does by itself at the start of a run ends here:
     * fnop; jmp to the loop. */
    enum { First = 1, Second = 8, Start = 0x80, Jump = 7 };
    unsigned wide, i, round, run;

    for (wide = 0; wide < 2; wide++) {
        const int *names = wide ? registers : registers32;
        const int rbx = wide ? UC_X86_REG_RBX : UC_X86_REG_EBX;
        struct side side;

        open_side(&side, wide, false);
        for (i = 0; i < LENGTH(loops); i++) {
            const uint64_t begin = Code + i * Loop_space;
            const uint64_t behind = begin + loops[i].size;
            uint64_t end = behind + sizeof(rest);
            const uint32_t back = LEINT32(loops[i].entry - (Start + Jump));
            uint8_t start[Jump] = {0xd9, 0xd0, 0xe9};
            uint32_t numbers[2] = {0, 0};

            memcpy(start + 3, &back, 4);
            OK(uc_mem_write(side.uc, begin + Start, start, sizeof(start)));
            OK(uc_mem_write(side.uc, begin, loops[i].bytes, loops[i].size));
            OK(uc_mem_write(side.uc, behind, rest, sizeof(rest)));
            for (round = 0; round < 6; round++) {
                const unsigned which = round % 2;

                /* The block has been there for a while. */
                const uint32_t imm = LEINT32(1 + round);
                numbers[which] = 1 + round;
                OK(uc_mem_write(side.uc, behind + (which ? Second : First),
                                &imm, sizeof(imm)));
                for (run = 0; run < 12; run++) {
                    uint64_t count = 2 + run / 2 * 39;
                    uint64_t rdx = 0, value = 0;

                    write_word(side.uc, names[Rcx], count, wide);
                    write_word(side.uc, names[Rdi], Data, wide);
                    write_word(side.uc, names[Rsi], 4, wide);
                    if (run % 2) {
                        OK(uc_ctl_exits_enable(side.uc));
                        OK(uc_ctl_set_exits(side.uc, &end, 1));
                    }
                    OK(uc_emu_start(side.uc, begin + Start, end, 0, 0));
                    if (run % 2) {
                        OK(uc_ctl_exits_disable(side.uc));
                    }
                    count = read_word(side.uc, names[Rcx]);
                    rdx = read_word(side.uc, names[Rdx]);
                    value = read_word(side.uc, rbx);
                    if (!TEST_CHECK(count == 0 && rdx == numbers[0] &&
                                    value == numbers[1])) {
                        TEST_MSG("%u bits, loop %u, round %u: %u and %u, not "
                                 "%u and %u",
                                 wide ? 64 : 32, i, round, (unsigned)rdx,
                                 (unsigned)value, numbers[0], numbers[1]);
                        break;
                    }
                }
            }
        }
        close_side(&side);
    }
}

TEST_LIST = {{"test_whole_loops", test_whole_loops},
             {"test_code_behind_a_loop", test_code_behind_a_loop},
             {"test_counted_loops", test_counted_loops},
             {"test_stopped_loops", test_stopped_loops},
             {"test_rows", test_rows},
             {"test_code_beside_the_window", test_code_beside_the_window},
             {"test_rings", test_rings},
             {NULL, NULL}};
