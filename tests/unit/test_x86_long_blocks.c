/* Modified by NeverD contributors, 2026-12-30:
 * match register and memory widths. */
/* Original tests of x86 code that is translated beyond conditional jumps, and
 * of loops, NeverD contributors, 2026-12-28. Licensed under the same terms as
 * the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-29: check the first ADD after
 * its immediate changes in the read callback. */
/* Modified by NeverD contributors, 2026-12-29: faults in nested loops. */
/* Modified by NeverD contributors, 2026-12-30: partial register writes. */
/* Modified by NeverD contributors, 2026-12-30: indexed addresses. */
/* Modified by NeverD contributors, 2026-12-30: shared loop exits. */
#include "test_word.h"

/* While a hook is told of blocks, every jump ends one. Without such a hook the
 * translation goes on behind conditional jumps, and a loop can stay in it for
 * all of its turns. Nobody may see a difference in what the code does. */
enum {
    Code = 0x10000,
    Data = 0x20000,
    Size = 0x2000,
    End = 0x40000, /* the exit of all runs, on a page of its own */
    Device = 0x50000,
    Registers = 18
};

static const int regs64[Registers] = {
    UC_X86_REG_RAX, UC_X86_REG_RCX,   UC_X86_REG_RDX, UC_X86_REG_RBX,
    UC_X86_REG_RSP, UC_X86_REG_RBP,   UC_X86_REG_RSI, UC_X86_REG_RDI,
    UC_X86_REG_R8,  UC_X86_REG_R9,    UC_X86_REG_R10, UC_X86_REG_R11,
    UC_X86_REG_R12, UC_X86_REG_R13,   UC_X86_REG_R14, UC_X86_REG_R15,
    UC_X86_REG_RIP, UC_X86_REG_EFLAGS};
static const int regs32[Registers] = {
    UC_X86_REG_EAX, UC_X86_REG_ECX,   UC_X86_REG_EDX, UC_X86_REG_EBX,
    UC_X86_REG_ESP, UC_X86_REG_EBP,   UC_X86_REG_ESI, UC_X86_REG_EDI,
    UC_X86_REG_EIP, UC_X86_REG_EFLAGS};

static uint32_t random_state;

static unsigned pick(unsigned n)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state % n;
}

/* An engine and what its hooks were told */
typedef struct Engine {
    uc_engine *uc;
    bool wide;
    bool meddles; /* the callback of an access changes a register */
    bool stops;   /* or ends the run */
    unsigned accesses, blocks;
    uint64_t sum;
} Engine;

static void add_to_sum(Engine *e, uint64_t value)
{
    e->sum = (e->sum ^ value) * 0x100000001b3 + (e->sum >> 40);
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    Engine *e = user_data;
    const int *regs = e->wide ? regs64 : regs32;
    uint64_t reg;
    int i;

    e->accesses++;
    add_to_sum(e, address << 8 | size << 4 | type);
    add_to_sum(e, type == UC_MEM_WRITE ? value : 0);
    for (i = 0; i < 4; i++) {
        reg = read_word(uc, regs[i]);
        add_to_sum(e, reg);
    }
    add_to_sum(e, read_word(uc, UC_X86_REG_EFLAGS));
    if (e->meddles && e->accesses % 5 == 0) {
        reg = e->sum & 0xffff;
        write_word(uc, regs[e->accesses % 4], reg, e->wide);
    }
    if (e->stops && e->accesses % 7 == 0) {
        OK(uc_emu_stop(uc));
    }
}

static void on_block(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    ((Engine *)user_data)->blocks++;
}

/* A run that has a list of exits asks at the start of each block, and of each
 * turn of a loop, whether it ends there. Without one a loop can go on by
 * itself. */
static void use_list(Engine *e, bool list)
{
    const uint64_t exits[1] = {End};

    if (list) {
        OK(uc_ctl_exits_enable(e->uc));
        OK(uc_ctl_set_exits(e->uc, exits, 1));
    } else {
        OK(uc_ctl_exits_disable(e->uc));
    }
}

static void open_engine(Engine *e, bool wide, bool blocks, bool list)
{
    uc_hook hook;

    memset(e, 0, sizeof(*e));
    e->wide = wide;
    OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &e->uc));
    OK(uc_mem_map(e->uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(e->uc, Data, Size, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(e->uc, End, 0x1000, UC_PROT_ALL));
    /* A device that nobody uses: with one, all code is translated, also that of
     * short runs. */
    OK(uc_mmio_map(e->uc, Device, 0x1000, NULL, NULL, NULL, NULL));
    use_list(e, list);
    if (blocks) {
        OK(uc_hook_add(e->uc, &hook, UC_HOOK_BLOCK, on_block, e, 1, 0));
    }
}

/* A program: random instructions, some of them in loops and some of them
 * jumped over. EDI is the address of data, EBP and ESI count turns. */
typedef struct Program {
    uint8_t code[0x1000];
    unsigned size;
    bool wide;
} Program;

static void put(Program *p, unsigned value, int bytes)
{
    for (; bytes; bytes--, value >>= 8) {
        p->code[p->size++] = value;
    }
}

static int any_register(const Program *p)
{
    const unsigned n = pick(p->wide ? 12 : 4);

    return n < 4 ? n : n + 4;
}

/* The prefixes and the opcode of an instruction with a REG and a RM field,
 * both of which are registers here, and its ModRM byte */
static void put_op(Program *p, unsigned op, int reg, int rm, int mod)
{
    const int wide = p->wide && pick(2) ? 8 : 0;
    const int rex = wide | (reg > 7 ? 4 : 0) | (rm > 7 ? 1 : 0);

    if (rex) {
        put(p, 0x40 | rex, 1);
    }
    if (op > 0xff) {
        put(p, 0x0f, 1);
    }
    put(p, op & 0xff, 1);
    put(p, mod << 6 | (reg & 7) << 3 | (rm & 7), 1);
}

static void put_instruction(Program *p)
{
    static const uint8_t shifts[] = {0, 1, 4, 5, 7};
    const int reg = any_register(p), rm = any_register(p);
    const int what = pick(8), cc = pick(16);
    int base;

    switch (pick(22)) {
    case 0:
    case 1:
        put_op(p, what << 3 | 1, reg, rm, 3); /* add ... cmp rm, reg */
        break;
    case 2:
    case 3:
        put_op(p, 0x83, what, rm, 3); /* the same with a number */
        put(p, pick(256), 1);
        break;
    case 4:
        put_op(p, 0x85, reg, rm, 3); /* test */
        break;
    case 5:
        put_op(p, 0xff, pick(2), rm, 3); /* inc, dec */
        break;
    case 6:
        put_op(p, 0xc1, shifts[pick(5)], rm, 3);
        put(p, pick(36), 1);
        break;
    case 7:
        put_op(p, 0xd3, shifts[pick(5)], rm, 3); /* by CL */
        break;
    case 8:
        put_op(p, 0x1af, reg, rm, 3); /* imul */
        break;
    case 9:
        /* lea reg, [base + index * scale + number] */
        base = pick(4);
        put_op(p, 0x8d, reg, 4, 1);
        put(p, pick(4) << 6 | pick(4) << 3 | base, 1);
        put(p, pick(256), 1);
        break;
    case 10:
    case 11:
        put_op(p, 0x8b, reg, 7, 1); /* mov reg, [edi + number] */
        put(p, pick(0x70), 1);
        break;
    case 12:
        put_op(p, 0x89, reg, 7, 1);
        put(p, pick(0x70), 1);
        break;
    case 13:
        put_op(p, what << 3 | 3, reg, 7, 1); /* add ... cmp reg, [edi + ] */
        put(p, pick(0x70), 1);
        break;
    case 14:
        put_op(p, what << 3 | 1, reg, 7, 1); /* add ... cmp [edi + ], reg */
        put(p, pick(0x70), 1);
        break;
    case 15:
        put_op(p, 0x190 | cc, 0, pick(4), 3); /* setcc */
        break;
    case 16:
        put_op(p, 0x140 | cc, reg, rm, 3); /* cmovcc */
        break;
    case 17:
        put_op(p, 0xf7, 2 + pick(2), rm, 3); /* not, neg */
        break;
    case 18:
        put_op(p, 0x1b6 | pick(2) << 3 | pick(2), reg, pick(4), 3); /* movzx */
        break;
    case 19:
        put_op(p, what << 3, pick(4), pick(4), 3); /* of bytes */
        break;
    case 20:
        put_op(p, 0x89, reg, pick(2) ? reg : rm, 3); /* mov */
        break;
    case 21:
        put_op(p, 0x87, reg, rm, 3); /* xchg */
        break;
    }
}

static void put_jump(Program *p, unsigned op, unsigned target)
{
    const int distance = target - (p->size + 2);

    if (distance >= -128 && target <= p->size) {
        put(p, op, 1);
        put(p, distance, 1);
    } else if (op == 0xeb) {
        put(p, 0xe9, 1);
        put(p, target - (p->size + 4), 4);
    } else {
        put(p, 0x0f, 1);
        put(p, op + 0x10, 1);
        put(p, target - (p->size + 4), 4);
    }
}

static void put_code(Program *p, int depth, int loops)
{
    int items = 2 + pick(7);

    while (items-- && p->size < 0xd00) {
        const unsigned kind = pick(12);

        if (kind < 3 && depth < 3) {
            /* over some of it */
            const unsigned op = pick(10) ? 0x70 | pick(16) : 0xeb;
            const unsigned at = p->size;
            unsigned end;

            put_jump(p, op, 0x10000);
            put_code(p, depth + 1, loops);
            end = p->size;
            p->size = at;
            put_jump(p, op, 0x10000);
            p->size -= 4;
            put(p, end - (p->size + 4), 4);
            p->size = end;
        } else if (kind == 3 && loops < 2) {
            const int counter = loops ? 6 : 5;
            unsigned start;

            put(p, 0xb8 | counter, 1);
            put(p, 1 + pick(loops ? 6 : 90), 4);
            start = p->size;
            if (pick(3) == 0) {
                /* clears the upper half of a register in each turn */
                const int reg = any_register(p);

                if (p->wide) {
                    put(p, reg > 7 ? 0x45 : 0x40, 1);
                }
                put(p, 0x89, 1); /* mov reg, reg */
                put(p, 0xc0 | (reg & 7) * 9, 1);
            }
            put_code(p, depth + 1, loops + 1);
            if (pick(3) == 0) {
                put_op(p, 0x83, 0, 7, 3); /* add edi, number */
                put(p, pick(0x50), 1);
            }
            put(p, 0xff, 1);
            put(p, 0xc8 | counter, 1);
            if (pick(2)) {
                put_jump(p, 0x75, start);
            } else {
                /* out of it at the end, and perhaps earlier */
                const unsigned at = p->size;

                put(p, 0x74, 1);
                put(p, 0, 1);
                put_instruction(p);
                put_jump(p, 0x70 | pick(16), start);
                p->code[at + 1] = p->size - (at + 2);
            }
        } else {
            put_instruction(p);
        }
    }
}

static void check_program(Engine *e, const Program *p, uint64_t start,
                          unsigned number)
{
    static uint8_t data[Size], got[2][Size];
    const int count = p->wide ? Registers : 10;
    const int *regs = p->wide ? regs64 : regs32;
    uint64_t value[Registers], reg[2][Registers];
    uc_err err[2];
    int run, i, k;

    for (run = 0; run < 3; run++) {
        for (i = 0; i < Size; i++) {
            data[i] = pick(256);
        }
        for (i = 0; i < count - 2; i++) {
            value[i] = (uint64_t)pick(~0u) << 32 | pick(~0u);
            value[i] >>= pick(4) * 16;
        }
        value[7] = Data + pick(Size - 0x80);
        for (k = 0; k < 2; k++) {
            use_list(&e[k], run == 1);
            e[k].accesses = 0;
            e[k].sum = number;
            OK(uc_mem_write(e[k].uc, Data, data, Size));
            for (i = 0; i < count - 2; i++) {
                write_word(e[k].uc, regs[i], value[i], p->wide);
            }
            write_word(e[k].uc, UC_X86_REG_EFLAGS, 0x202, false);
            err[k] = uc_emu_start(e[k].uc, start, End, 0, 0);
            while (e[k].stops && err[k] == UC_ERR_OK) {
                /* where it was stopped, on it goes */
                uint64_t at = read_word(e[k].uc, regs[count - 2]);

                if (at == End) {
                    break;
                }
                add_to_sum(&e[k], at);
                err[k] = uc_emu_start(e[k].uc, at, End, 0, 0);
            }
            memset(reg[k], 0, sizeof(reg[k]));
            for (i = 0; i < count; i++) {
                reg[k][i] = read_word(e[k].uc, regs[i]);
            }
            OK(uc_mem_read(e[k].uc, Data, got[k], Size));
        }
        TEST_CHECK(err[0] == err[1]);
        TEST_MSG("program %u, run %d: %s, not %s", number, run,
                 uc_strerror(err[1]), uc_strerror(err[0]));
        for (i = 0; i < count; i++) {
            TEST_CHECK(reg[0][i] == reg[1][i]);
            TEST_MSG("program %u, run %d, register %d: %" PRIx64
                     ", not %" PRIx64,
                     number, run, i, reg[1][i], reg[0][i]);
        }
        TEST_CHECK(memcmp(got[0], got[1], Size) == 0);
        TEST_MSG("program %u, run %d: memory", number, run);
        TEST_CHECK(e[0].accesses == e[1].accesses && e[0].sum == e[1].sum);
        TEST_MSG("program %u, run %d: %u accesses told, not %u", number, run,
                 e[1].accesses, e[0].accesses);
    }
}

static void test_random_programs(void)
{
    static const char *const forms[] = {"no hook", "a hook of accesses",
                                        "a hook that writes registers",
                                        "a hook that stops the run"};
    static Program p;
    int form, k;
    unsigned number;

    for (form = 0; form < 8; form++) {
        const bool wide = form % 2;
        Engine e[2];
        uc_hook hook;

        TEST_CASE_("%s, %s", wide ? "64 bits" : "32 bits", forms[form / 2]);
        for (k = 0; k < 2; k++) {
            open_engine(&e[k], wide, k == 0, false);
            e[k].meddles = form / 2 == 2;
            e[k].stops = form / 2 == 3;
            if (form >= 2) {
                OK(uc_hook_add(e[k].uc, &hook,
                               UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, on_access,
                               &e[k], 1, 0));
            }
        }
        random_state = 0x1234567 + form;
        for (number = 0; number < 250; number++) {
            /* also across the end of the first page */
            const uint64_t start = Code + pick(2) * pick(0xf00);

            p.size = 0;
            p.wide = wide;
            put_code(&p, 0, 0);
            put(&p, 0xe9, 1); /* jmp End */
            put(&p, End - (start + p.size + 4), 4);
            for (k = 0; k < 2; k++) {
                OK(uc_mem_write(e[k].uc, start, p.code, p.size));
            }
            check_program(e, &p, start, number);
        }
        TEST_CHECK(e[0].blocks > 1000 && e[1].blocks == 0);
        for (k = 0; k < 2; k++) {
            OK(uc_close(e[k].uc));
        }
    }
}

static uint64_t run(Engine *e, uint64_t start, uint64_t rcx)
{
    uint64_t rax = 0;

    OK(uc_reg_write(e->uc, UC_X86_REG_RAX, &rax));
    OK(uc_reg_write(e->uc, UC_X86_REG_RCX, &rcx));
    OK(uc_emu_start(e->uc, start, End, 0, 0));
    OK(uc_reg_read(e->uc, UC_X86_REG_RAX, &rax));
    return rax;
}

/* x * factor >> shift, of an instruction for each: 11 bytes */
static void put_product(Program *p, int reg, uint32_t factor, int shift)
{
    put(p, reg > 7 ? 0x4d : 0x48, 1);
    put(p, 0x69, 1);
    put(p, 0xc0 | (reg & 7) * 9, 1);
    put(p, factor, 4);
    put(p, reg > 7 ? 0x49 : 0x48, 1);
    put(p, 0xc1, 1);
    put(p, 0xe8 | (reg & 7), 1);
    put(p, shift, 1);
}

/* Loops of one register, or of two, that begin with an instruction which
 * clears the upper halves. The other instructions fill them again. */
static void test_loops_that_clear_upper_halves(void)
{
    enum { Factor = 0x41c64e6d, Other = 0x6c078965 };
    static Program p;
    Engine e;
    int reg, turn;

    open_engine(&e, true, false, false);
    for (reg = 0; reg < 32; reg++) {
        const int a = reg % 16, b = a ^ 9;
        const bool two = reg > 15;
        const uint64_t at = Code + 0x40 * reg;

        if (a == 4 || (two && b == 4)) {
            continue; /* ESP */
        }
        p.size = 0;
        put(&p, 0x40 | (a > 7) | (two ? b > 7 : a > 7) << 2, 1);
        put(&p, two ? 0x87 : 0x89, 1); /* xchg a, b or mov a, a */
        put(&p, 0xc0 | (two ? b & 7 : a & 7) << 3 | (a & 7), 1);
        put_product(&p, a, Factor, 7);
        if (two) {
            put_product(&p, b, Other, 9);
        }
        put(&p, a > 7 ? 0x41 : 0x40, 1);
        put(&p, 0xf7, 1); /* test a, 0xff */
        put(&p, 0xc0 | (a & 7), 1);
        put(&p, 0xff, 4);
        put_jump(&p, 0x75, 0);
        put(&p, 0xe9, 1);
        put(&p, End - (at + p.size + 4), 4);
        OK(uc_mem_write(e.uc, at, p.code, p.size));
        for (turn = 0; turn < 20; turn++) {
            uint64_t x[2] = {0x9e3779b97f4a7c15 * (turn + 1),
                             0xc2b2ae3d27d4eb4f * (turn + 7)};
            uint64_t got[2] = {0};
            unsigned turns = 0;

            OK(uc_reg_write(e.uc, regs64[a], &x[0]));
            if (two) {
                OK(uc_reg_write(e.uc, regs64[b], &x[1]));
            }
            do {
                const uint32_t low[2] = {(uint32_t)x[0], (uint32_t)x[1]};

                x[0] = (uint64_t)low[two] * Factor >> 7;
                x[1] = (uint64_t)low[0] * Other >> 9;
                turns++;
            } while (x[0] & 0xff);
            OK(uc_emu_start(e.uc, at, End, 0, 0));
            OK(uc_reg_read(e.uc, regs64[a], &got[0]));
            OK(uc_reg_read(e.uc, regs64[b], &got[1]));
            TEST_CHECK(got[0] == x[0] && (!two || got[1] == x[1]));
            TEST_MSG("register %d, %d of them, %u turns: %" PRIx64
                     " and not %" PRIx64,
                     a, 1 + two, turns, got[0], x[0]);
        }
    }
    OK(uc_close(e.uc));
}

/* Only AL replaces the whole register with the result of SETB. BL has
 * bits above it to preserve, DH has bits below it, and the write to SI
 * must discard the high bits of the source. */
static void test_partial_register_writes(void)
{
    static const uint8_t code[] = {
        0x31, 0xc0,             /* xor eax, eax */
        0xbb, 0,    1,    0, 0, /* mov ebx, 256 */
        0xba, 0xff, 0,    0, 0, /* mov edx, 255 */
        0x31, 0xf6,             /* xor esi, esi */
        0x83, 0xf9, 0x10,       /* cmp ecx, 16 */
        0x0f, 0x92, 0xc0,       /* setb al */
        0x0f, 0x92, 0xc3,       /* setb bl */
        0x0f, 0x92, 0xc6,       /* setb dh */
        0x66, 0x89, 0xce,       /* mov si, cx */
    };
    Engine e;
    int i;

    open_engine(&e, true, false, false);
    OK(uc_mem_write(e.uc, Code, code, sizeof(code)));
    for (i = 15; i <= 16; i++) {
        const uint64_t rcx = UINT64_C(0x123400000000) + i;
        const uint64_t below = i < 16;
        uint64_t rax, rbx, rdx, rsi;

        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &rcx));
        OK(uc_emu_start(e.uc, Code, Code + sizeof(code), 0, 0));
        OK(uc_reg_read(e.uc, UC_X86_REG_RAX, &rax));
        OK(uc_reg_read(e.uc, UC_X86_REG_RBX, &rbx));
        OK(uc_reg_read(e.uc, UC_X86_REG_RDX, &rdx));
        OK(uc_reg_read(e.uc, UC_X86_REG_RSI, &rsi));
        TEST_CHECK(rax == below);
        TEST_CHECK(rbx == 256 + below);
        TEST_CHECK(rdx == 255 + 256 * below);
        TEST_CHECK(rsi == (uint16_t)rcx);
    }
    OK(uc_close(e.uc));
}

/* LEA keeps the full 64-bit address. Only the two memory operands
 * wrap at 32 bits. The first LEA also reuses its index as the result. */
static void test_indexed_addresses(void)
{
    static const uint8_t code[] = {
        0x4f, 0x8d, 0xa4, 0xe5, 0,    0xff,
        0xff, 0xff,                         /* lea r12,[r13+r12*8-256] */
        0x31, 0xc0,                         /* xor eax, eax */
        0x49, 0x8d, 0x54, 0x8c, 0x80,       /* lea rdx,[r12+rcx*4-128] */
        0x67, 0x41, 0x03, 0x44, 0x8c, 0x80, /* add eax,[r12d+ecx*4-128] */
        0x67, 0x41, 0x89, 0x84, 0x8c, 0x80,
        1,    0,    0, /* [r12d+ecx*4+384] = eax */
        0xff, 0xc9,    /* dec ecx */
        0x75, 0xe8,    /* jnz to second LEA */
    };
    static const uint8_t input[][4] = {{9}, {7}, {5}, {3}};
    static const uint8_t expected[][4] = {{24}, {15}, {8}, {3}};
    const uint64_t base = UINT64_C(0x100000000) + Data;
    const uint64_t r13 = base + 128 + 256 + 8;
    const uint64_t index = UINT64_MAX;
    const uint64_t count = sizeof(input) / sizeof(*input);
    uint64_t r12, rdx, rax;
    uint8_t sums[sizeof(expected)];
    Engine e;

    open_engine(&e, true, false, false);
    OK(uc_mem_write(e.uc, Code, code, sizeof(code)));
    OK(uc_mem_write(e.uc, Data + 4, input, sizeof(input)));
    OK(uc_reg_write(e.uc, UC_X86_REG_R13, &r13));
    OK(uc_reg_write(e.uc, UC_X86_REG_R12, &index));
    OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &count));
    OK(uc_emu_start(e.uc, Code, Code + sizeof(code), 0, 0));
    OK(uc_reg_read(e.uc, UC_X86_REG_R12, &r12));
    OK(uc_reg_read(e.uc, UC_X86_REG_RDX, &rdx));
    OK(uc_reg_read(e.uc, UC_X86_REG_RAX, &rax));
    OK(uc_mem_read(e.uc, Data + 512 + 4, sums, sizeof(sums)));
    TEST_CHECK(r12 == base + 128);
    TEST_CHECK(rdx == base + 4);
    TEST_CHECK(rax == 24);
    TEST_CHECK(memcmp(sums, expected, sizeof(sums)) == 0);
    OK(uc_close(e.uc));
}

/* More ways out than a translation can have, each of them taken */
static void test_many_ways_out(void)
{
    enum { Ways = 60, Out = Code + 0x800, Way = 0x10 };
    uint32_t flags = 0;
    int turn, way;
    Engine e;

    open_engine(&e, true, false, true);
    for (way = 0; way < Ways; way++) {
        const uint64_t at = Code + 9 * way, out = Out + Way * way;
        uint8_t code[10] = {0x83, 0xf9, way, 0x0f, 0x84};
        const uint32_t distance = LEINT32(out - (at + 9));
        uint32_t back = LEINT32(End - (out + 10));

        /* cmp ecx, way; je out */
        memcpy(code + 5, &distance, 4);
        OK(uc_mem_write(e.uc, at, code, 9));
        /* out: mov eax, 0x100 + way; jmp End */
        code[0] = 0xb8;
        code[1] = way;
        code[2] = 1;
        code[3] = code[4] = 0;
        code[5] = 0xe9;
        memcpy(code + 6, &back, 4);
        OK(uc_mem_write(e.uc, out, code, 10));
    }
    for (turn = 0; turn < 3; turn++) {
        for (way = 0; way < Ways; way++) {
            const int taken = turn == 1 ? Ways - 1 - way : way;

            TEST_CHECK(run(&e, Code, taken) == 0x100 + taken);
            TEST_MSG("way %d", taken);
            OK(uc_reg_read(e.uc, UC_X86_REG_EFLAGS, &flags));
            TEST_CHECK((flags & 0x8d5) == 0x44); /* equal: ZF and PF */
        }
    }
    OK(uc_close(e.uc));
}

/* cmp ecx, 5; jb Leave; Second: inc eax; cmp ecx, 9; jae Leave;
 * Third: mov edx, 0x55; add eax, 2; Leave: jmp End */
enum { Second = Code + 5, Third = Code + 12, Number = Third + 1 };
enum { Leave = Code + 20 };

static void put_branches(uc_engine *uc)
{
    static const uint8_t code[] = "\x83\xf9\x05\x72\x0f\xff\xc0\x83\xf9\x09"
                                  "\x73\x08\xba\x55\x00\x00\x00\x83\xc0\x02"
                                  "\xe9";
    const uint32_t distance = LEINT32(End - (Leave + 5));

    OK(uc_mem_write(uc, Code, code, sizeof(code) - 1));
    OK(uc_mem_write(uc, Leave + 1, &distance, 4));
}

static void warm_branches(Engine *e)
{
    int i;

    for (i = 0; i < 3; i++) {
        TEST_CHECK(run(e, Code, 7) == 3);
        TEST_CHECK(run(e, Code, 1) == 0);
        TEST_CHECK(run(e, Code, 9) == 1);
    }
}

static struct {
    unsigned count;
    uint64_t at;
} told;

static void on_one_block(uc_engine *uc, uint64_t address, uint32_t size,
                         void *user_data)
{
    told.count++;
    told.at = address;
}

static void on_edge(uc_engine *uc, uc_tb *now, uc_tb *before, void *user_data)
{
    if (now->pc == Second || now->pc == Third) {
        told.count++;
        told.at = now->pc;
    }
}

/* The parts of a block that was made before that hook. Other hosts than x86-64
 * end every block at its first branch, and none of them is new. */
#if defined(__x86_64__) || defined(_M_X64)
enum { Parts = 2 };
#else
enum { Parts = 0 };
#endif

/* A hook of blocks that is added when the code has run */
static void test_hooks_added_later(void)
{
    static const uint64_t blocks[] = {Code, Second, Third, Leave};
    Engine e;
    int i, n;

    open_engine(&e, true, false, true);
    put_branches(e.uc);
    for (n = 0; n < 2; n++) {
        for (i = 0; i < 4; i++) {
            uc_hook hook;

            warm_branches(&e);
            OK(uc_hook_add(e.uc, &hook, n ? UC_HOOK_CODE : UC_HOOK_BLOCK,
                           on_one_block, NULL, blocks[i], blocks[i]));
            memset(&told, 0, sizeof(told));
            TEST_CHECK(run(&e, Code, 7) == 3);
            /* Leave is no block of its own on this way. */
            TEST_CHECK(told.count == (n || i < 3));
            TEST_CHECK(told.count == 0 || told.at == blocks[i]);
            TEST_MSG("block %d: told %u times, of %" PRIx64, i, told.count,
                     told.at);
            memset(&told, 0, sizeof(told));
            TEST_CHECK(run(&e, Code, 2) == 0);
            TEST_CHECK(told.count == (i == 0 || i == 3));
            OK(uc_hook_del(e.uc, hook));
        }
    }
    /* A hook of new blocks hears of those that had been part of another one. */
    for (n = 0; n < 2; n++) {
        uc_hook hook;

        OK(uc_ctl_remove_cache(e.uc, Code, Leave + 5));
        warm_branches(&e);
        OK(uc_hook_add(e.uc, &hook, UC_HOOK_EDGE_GENERATED, on_edge, NULL, 1,
                       0));
        memset(&told, 0, sizeof(told));
        TEST_CHECK(run(&e, Code, 7) == 3);
        TEST_CHECK(told.count == Parts);
        TEST_CHECK(told.count == 0 || told.at == Third);
        TEST_CHECK(run(&e, Code, 7) == 3);
        TEST_CHECK(told.count == Parts);
        TEST_MSG("%u new blocks", told.count);
        OK(uc_hook_del(e.uc, hook));
    }
    OK(uc_close(e.uc));
}

/* A branch back to the inner ADC can be a side exit, with the rest of
 * the outer loop still in the block. In both loops DEC preserves CF.
 * Fault after one or three words, then consume that carry exactly once. */
static void check_inner_loop(bool wide, uint32_t inner, uint32_t done)
{
    static const uint8_t code[] = {
        0x89, 0xd1,             /* outer: mov ecx, edx */
        0x13, 0x07,             /* inner: adc eax, [edi] */
        0x8d, 0x7f, 0x04,       /* lea edi, [edi + 4] */
        0xff, 0xc9, 0x75, 0xf7, /* dec ecx; jnz inner */
        0xff, 0xce, 0x75, 0xf1, /* dec esi; jnz outer */
        0xf4                    /* hlt */
    };
    const uint32_t words[] = {UINT32_MAX, LEINT32(1), LEINT32(0xfffffffeu),
                              0, UINT32_MAX, LEINT32(1)};
    const uint64_t end = Code + sizeof(code) - 1;
    uint32_t outer = sizeof(words) / sizeof(words[0]) / inner;
    uint32_t addr = Data + Size - done * sizeof(words[0]);
    uint32_t sum = 1, flags = 2, pc = 0, count = 0;
    Engine e;

    TEST_CASE_("x86-%u, inner count %u, after %u words",
               wide ? 64 : 32, inner, done);
    open_engine(&e, wide, false, false);
    OK(uc_mem_write(e.uc, Code, code, sizeof(code)));
    OK(uc_mem_write(e.uc, addr, words, done * sizeof(words[0])));
    OK(uc_reg_write(e.uc, UC_X86_REG_EAX, &sum));
    OK(uc_reg_write(e.uc, UC_X86_REG_EFLAGS, &flags));
    OK(uc_reg_write(e.uc, UC_X86_REG_EDX, &inner));
    OK(uc_reg_write(e.uc, UC_X86_REG_ESI, &outer));
    OK(uc_reg_write(e.uc, UC_X86_REG_EDI, &addr));

    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(e.uc, Code, end, 0, 0));
    OK(uc_reg_read(e.uc, UC_X86_REG_EIP, &pc));
    OK(uc_reg_read(e.uc, UC_X86_REG_EAX, &sum));
    OK(uc_reg_read(e.uc, UC_X86_REG_EFLAGS, &flags));
    TEST_CHECK(pc == Code + 2);
    TEST_CHECK(sum == 0);
    TEST_CHECK(flags & 1);
    OK(uc_reg_read(e.uc, UC_X86_REG_ECX, &count));
    TEST_CHECK(count == inner - done % inner);
    OK(uc_reg_read(e.uc, UC_X86_REG_ESI, &count));
    TEST_CHECK(count == outer - done / inner);
    OK(uc_reg_read(e.uc, UC_X86_REG_EDI, &addr));
    TEST_CHECK(addr == Data + Size);

    OK(uc_mem_map(e.uc, Data + Size, Size, UC_PROT_READ));
    OK(uc_mem_write(e.uc, Data + Size, words + done,
                    sizeof(words) - done * sizeof(words[0])));
    OK(uc_emu_start(e.uc, pc, end, 0, 0));
    OK(uc_reg_read(e.uc, UC_X86_REG_EAX, &sum));
    OK(uc_reg_read(e.uc, UC_X86_REG_EFLAGS, &flags));
    TEST_CHECK(sum == 2);
    TEST_CHECK(!(flags & 1));
    OK(uc_close(e.uc));
}

static void test_inner_loop_carry(void)
{
    for (unsigned wide = 0; wide <= 1; wide++) {
        check_inner_loop(wide, 1, 1);
        check_inner_loop(wide, 1, 3);
        check_inner_loop(wide, 3, 1);
        check_inner_loop(wide, 3, 3);
    }
}

/* The branch around the loop and the last turn reach the same ADC.
 * The loop adds -3 plus carry. DEC preserves carry, which clears on
 * the fifth iteration. TEST clears it on the path around the loop. */
static void test_loop_join(void)
{
    static const uint8_t code[] = {
        0x85, 0xc9,             /* test ecx, ecx */
        0x74, 0x07,             /* jz done */
        0xf9,                   /* stc */
        0x13, 0x07,             /* loop: adc eax, [edi] */
        0xff, 0xc9, 0x75, 0xfa, /* dec ecx; jnz loop */
        0x83, 0xd0, 0x07,       /* done: adc eax, 7 */
        0xf4                    /* hlt */
    };
    static const struct {
        uint32_t count;
        uint32_t sum_with_carry;
    } runs[] = {
        {1, 8}, {0, 9}, {3, 4}, {0, 9}, {5, UINT32_MAX}, {0, 9}, {1, 8},
    };
    const uint64_t end = Code + sizeof(code) - 1;
    const uint32_t word = LEINT32(0xfffffffdu);

    for (unsigned wide = 0; wide <= 1; wide++) {
        Engine e;
        uint8_t addend = 7;

        open_engine(&e, wide, false, false);
        OK(uc_mem_write(e.uc, Code, code, sizeof(code)));
        OK(uc_mem_write(e.uc, Data, &word, sizeof(word)));
        for (unsigned i = 0; i < sizeof(runs) / sizeof(runs[0]); i++) {
            uint32_t sum = 9, left = runs[i].count, flags = 0, pc = 0;
            uint32_t address = left ? Data : Data + Size;

            TEST_CASE_("x86-%u, run %u", wide ? 64 : 32, i);
            if (i == 2) {
                addend = 11;
                OK(uc_mem_write(e.uc, end - 1, &addend, 1));
            }
            OK(uc_reg_write(e.uc, UC_X86_REG_EAX, &sum));
            OK(uc_reg_write(e.uc, UC_X86_REG_ECX, &left));
            OK(uc_reg_write(e.uc, UC_X86_REG_EDI, &address));
            OK(uc_emu_start(e.uc, Code, end, 0, 0));
            OK(uc_reg_read(e.uc, UC_X86_REG_EAX, &sum));
            OK(uc_reg_read(e.uc, UC_X86_REG_ECX, &left));
            OK(uc_reg_read(e.uc, UC_X86_REG_EFLAGS, &flags));
            OK(uc_reg_read(e.uc, UC_X86_REG_EIP, &pc));
            TEST_CHECK(pc == end);
            TEST_CHECK(sum == addend + runs[i].sum_with_carry);
            TEST_CHECK((flags & 1) == (sum < addend));
            TEST_CHECK(left == 0);
        }
        OK(uc_close(e.uc));
    }
}

/* Ends of a run that lie in the middle of what has been translated */
static void test_ends_in_the_middle(void)
{
    static const struct {
        uint64_t at;
        uint64_t rax;
    } ends[] = {{Second, 0},    {Third, 1}, {Leave, 3}, {Code + 7, 1},
                {Third + 5, 1}, {End, 3},   {Third, 1}, {Second, 0}};
    static const int sizes[] = {3, 2, 2, 3, 2, 5, 3, 5};
    uint64_t rip = 0, at;
    Engine e;
    int i, k;

    open_engine(&e, true, false, true);
    put_branches(e.uc);
    warm_branches(&e);
    for (i = 0; i < 8; i++) {
        OK(uc_ctl_set_exits(e.uc, &ends[i].at, 1));
        for (k = 0; k < 2; k++) {
            TEST_CHECK(run(&e, Code, 7) == ends[i].rax);
            OK(uc_reg_read(e.uc, UC_X86_REG_RIP, &rip));
            TEST_CHECK(rip == ends[i].at);
            TEST_MSG("an exit at %" PRIx64 ": it ended at %" PRIx64, ends[i].at,
                     rip);
        }
    }
    OK(uc_ctl_exits_disable(e.uc));
    /* Many runs, or they are not translated. */
    for (i = 0; i < 8 * 100; i++) {
        uint64_t rcx = 7;

        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &rcx));
        OK(uc_emu_start(e.uc, Code, ends[i / 100].at, 0, 0));
        OK(uc_reg_read(e.uc, UC_X86_REG_RIP, &rip));
        TEST_CHECK(rip == ends[i / 100].at);
        TEST_MSG("a run to %" PRIx64 ": it ended at %" PRIx64, ends[i / 100].at,
                 rip);
    }
    /* and those of a count */
    for (k = 0; k < 2; k++) {
        at = Code;
        for (i = 0; i < 8; i++) {
            OK(uc_emu_start(e.uc, Code, End, 0, i + 1));
            OK(uc_reg_read(e.uc, UC_X86_REG_RIP, &rip));
            at += sizes[i];
            TEST_CHECK(rip == (i < 7 ? at : End));
            TEST_MSG("%d instructions: it ended at %" PRIx64, i + 1, rip);
        }
    }
    OK(uc_close(e.uc));
}

/* The code behind the jumps changes. */
static void test_code_behind_a_jump_changes(void)
{
    static uint8_t memory[0x2000];
    uint8_t *page = memory + 0x1000 - (uintptr_t)memory % 0x1000;
    /* mov [rdi], cl; cmp ecx, 100; ja Leave; mov eax, 0; Leave: jmp End */
    static const uint8_t code[] = "\x88\x0f\x83\xf9\x64\x77\x05\xb8\x00\x00"
                                  "\x00\x00\xe9";
    static const uint8_t jumps[] = "\x83\xf9\x05\x72\x0a\xba\x33\x00\x00\x00"
                                   "\xe9\x00\x00\x00\x00\xba\x44\x00\x00\x00"
                                   "\xe9";
    const uint32_t distance = LEINT32(End - (Code + 0x100 + 17));
    uint64_t rdi, rdx = 0;
    Engine e;
    int i, k;

    open_engine(&e, true, false, true);
    OK(uc_mem_unmap(e.uc, Code, 0x1000));
    OK(uc_mem_map_ptr(e.uc, Code, 0x1000, UC_PROT_ALL, page));
    put_branches(e.uc);
    for (i = 0; i < 6; i++) {
        const uint8_t number = 0x10 + i;

        warm_branches(&e);
        if (i % 2) {
            OK(uc_mem_write(e.uc, Number, &number, 1));
        } else {
            page[Number - Code] = number;
            OK(uc_ctl_remove_cache(e.uc, Number, Number + 1));
        }
        TEST_CHECK(run(&e, Code, 7) == 3);
        OK(uc_reg_read(e.uc, UC_X86_REG_RDX, &rdx));
        TEST_CHECK(rdx == number);
        TEST_MSG("change %d: %" PRIx64, i, rdx);
    }
    /* cmp ecx, 5; jb 1f; mov edx, 0x33; jmp End; 1: mov edx, 0x44; jmp End:
     * where a jump goes to */
    OK(uc_mem_write(e.uc, Code + 0x200, jumps, sizeof(jumps) - 1));
    for (i = 0; i < 2; i++) {
        const uint32_t to_end = LEINT32(End - (Code + 0x200 + 15 + 10 * i));

        OK(uc_mem_write(e.uc, Code + 0x200 + 11 + 10 * i, &to_end, 4));
    }
    for (i = 0; i < 9; i++) {
        const uint8_t number = 0x60 + i;

        for (k = 0; k < 4; k++) {
            run(&e, Code + 0x200, k % 2 ? 1 : 7);
        }
        switch (i % 3) {
        case 0:
            OK(uc_mem_write(e.uc, Code + 0x200 + 16, &number, 1));
            break;
        case 1:
            page[0x200 + 16] = number;
            OK(uc_ctl_flush_tb(e.uc));
            break;
        case 2:
            page[0x200 + 16] = number;
            OK(uc_ctl_remove_cache(e.uc, Code + 0x200 + 15, Code + 0x200 + 16));
            break;
        }
        run(&e, Code + 0x200, 1);
        OK(uc_reg_read(e.uc, UC_X86_REG_RDX, &rdx));
        TEST_CHECK(rdx == number);
        TEST_MSG("target, change %d: %" PRIx64, i, rdx);
        run(&e, Code + 0x200, 7);
        OK(uc_reg_read(e.uc, UC_X86_REG_RDX, &rdx));
        TEST_CHECK(rdx == 0x33);
    }
    /* by a store in front of the jump, in the same block */
    OK(uc_mem_write(e.uc, Code + 0x100, code, sizeof(code) - 1));
    OK(uc_mem_write(e.uc, Code + 0x100 + 13, &distance, 4));
    rdi = Code + 0x100 + 8;
    OK(uc_reg_write(e.uc, UC_X86_REG_RDI, &rdi));
    for (i = 0; i < 100; i++) {
        TEST_CHECK(run(&e, Code + 0x100, i) == i);
        TEST_MSG("store %d", i);
    }
    TEST_CHECK(run(&e, Code + 0x100, 101) == 0);
    OK(uc_close(e.uc));
}

static void on_store_into_code(uc_engine *uc, uc_mem_type type,
                               uint64_t address, int size, int64_t value,
                               void *user_data)
{
    ++*(unsigned *)user_data;
}

/* A loop with a branch in it writes over what it has in front of the branch:
 * the next turn has it, and a hook is told of each store once, as when the
 * branch ends a block. The second loop then writes over the instruction behind
 * the store as well, which is the next one to run. The third one has another
 * branch behind its stores, and writes over what is behind that, too. */
static void test_stores_into_parts(void)
{
    /* 0: mov edx, 0; add eax, edx; test ecx, ecx; js 1f; mov [esi], cl;
     * dec ecx; jnz 0b; 1: jmp End */
    static const uint8_t before[] = "\xba\x00\x00\x00\x00\x01\xd0\x85\xc9"
                                    "\x78\x06\x88\x0e\xff\xc9\x75\xef\xe9";
    /* the same with mov [edi], cl; mov bl, 0; movzx ebx, bl; add eax, ebx
     * behind the store */
    static const uint8_t both[] =
        "\xba\x00\x00\x00\x00\x01\xd0\x85\xc9\x78\x0f\x88\x0e\x88\x0f"
        "\xb3\x00\x0f\xb6\xdb\x01\xd8\xff\xc9\x75\xe6\xe9";
    /* mov [edi], cl; test ecx, ecx; js 1f; mov edx, 0; add eax, edx */
    static const uint8_t around[] =
        "\xba\x00\x00\x00\x00\x01\xd0\x85\xc9\x78\x13\x88\x0e\x88\x0f\x85"
        "\xc9\x78\x0b\xba\x00\x00\x00\x00\x01\xd0\xff\xc9\x75\xe2\xe9";
    static const struct {
        const uint8_t *code;
        unsigned size, stores;
        uint32_t second; /* where the second store of a turn goes */
        bool own;        /* and that is told twice of */
    } loops[] = {{before, sizeof(before) - 1, 1, 0, false},
                 {both, sizeof(both) - 1, 2, 16, true},
                 {around, sizeof(around) - 1, 2, 20, false}};
    enum { ManyTurns = 700 };

    for (unsigned i = 0; i < 24; i++) {
        const bool wide = i & 1, list = i & 2, hooked = i & 4;
        const unsigned loop = i >> 3, size = loops[loop].size;
        const unsigned stores = loops[loop].stores;
        const uint32_t distance = LEINT32(End - (Code + size + 4));
        const uint32_t esi = Code + 1, edi = Code + loops[loop].second;
        unsigned told = 0;
        uc_hook hook;
        Engine e;

        open_engine(&e, wide, false, list);
        if (hooked) {
            OK(uc_hook_add(e.uc, &hook, UC_HOOK_MEM_WRITE, on_store_into_code,
                           &told, Code, Code + 0xfff));
        }
        for (unsigned turns = 1; turns <= ManyTurns; turns += 233) {
            uint32_t eax = 0, ecx = turns, sum = 0;

            for (unsigned k = 1; k <= turns; k++) {
                sum += (k > 1 ? k & 0xff : 0) + (stores > 1 ? k & 0xff : 0);
            }
            OK(uc_mem_write(e.uc, Code, loops[loop].code, size));
            OK(uc_mem_write(e.uc, Code + size, &distance, 4));
            OK(uc_reg_write(e.uc, UC_X86_REG_EAX, &eax));
            OK(uc_reg_write(e.uc, UC_X86_REG_ECX, &ecx));
            OK(uc_reg_write(e.uc, UC_X86_REG_ESI, &esi));
            OK(uc_reg_write(e.uc, UC_X86_REG_EDI, &edi));
            told = 0;
            OK(uc_emu_start(e.uc, Code, End, 0, 0));
            OK(uc_reg_read(e.uc, UC_X86_REG_EAX, &eax));
            TEST_CHECK(eax == sum && (loops[loop].own ||
                                      told == (hooked ? turns * stores : 0)));
            TEST_MSG("%d bits%s, loop %u, %u turns: %u, not %u, told %u times",
                     wide ? 64 : 32, list ? ", a list" : "", loop, turns, eax,
                     sum, told);
        }
        OK(uc_close(e.uc));
    }
}

enum { Loop = Code + 0x1000 };

static void on_turn_of_loop(uc_engine *uc, uc_mem_type type, uint64_t address,
                            int size, int64_t value, void *user_data)
{
    if (++*(unsigned *)user_data == 3) {
        OK(uc_ctl_remove_cache(uc, Loop, Loop + 1));
    }
}

/* A loop that has a faster form in front of it begins each turn at its entry,
 * and the jump back to its start is left out. The block that was translated
 * before had an exit with the same number. A callback that drops the loop in
 * the middle of a turn has it left at its own exits. */
static void test_a_loop_dropped_in_its_turn(void)
{
    /* test ecx, ecx; js 1f; add eax, edx, up to 300 times; test ecx, ecx;
     * js 1f; add eax, edx; 1: jmp End */
    static const uint8_t test_js[] = "\x85\xc9\x0f\x88";
    /* 1: xor ebx, edx; add [edi], eax; xor ebx, [edi+4]; sub ecx, 1; jne 1b;
     * jmp End */
    static const uint8_t loop[] = "\x31\xd3\x01\x07\x33\x5f\x04\x83\xe9\x01"
                                  "\x75\xf4\xe9";
    enum { Turns = 101, Most = 300, Runs = 70 };

    for (unsigned i = 0; i < 2; i++) {
        const uint32_t edx = 0x55, other = 0x1234567;
        const uint32_t data = LEINT32(other);
        uint32_t distance = LEINT32(End - (Loop + sizeof(loop) - 1 + 4));
        unsigned told = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_X86, i ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_map(uc, End, 0x1000, UC_PROT_ALL));
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, on_turn_of_loop, &told,
                       Data, Data + 3));
        OK(uc_mem_write(uc, Data + 4, &data, 4));
        OK(uc_mem_write(uc, Data + 0x804, &data, 4));
        OK(uc_mem_write(uc, Loop, loop, sizeof(loop) - 1));
        OK(uc_mem_write(uc, Loop + sizeof(loop) - 1, &distance, 4));
        OK(uc_reg_write(uc, UC_X86_REG_EDX, &edx));
        for (unsigned n = 0; n < Most; n++) {
            uint8_t code[2 * Most + 64];
            const uint32_t eax = n, turns = Turns;
            unsigned size, second;

            memcpy(code, test_js, 4);
            for (size = 8; size < 8 + 2 * n; size += 2) {
                memcpy(code + size, "\x01\xd0", 2);
            }
            memcpy(code + size, test_js, 4);
            second = size + 4;
            memcpy(code + size + 8, "\x01\xd0\xe9", 3);
            size += 10;
            distance = LEINT32(size - 8);
            memcpy(code + 4, &distance, 4);
            distance = LEINT32(size - (second + 4));
            memcpy(code + second, &distance, 4);
            distance = LEINT32(End - (Code + size + 5));
            memcpy(code + size + 1, &distance, 4);
            OK(uc_mem_write(uc, Code, code, size + 5));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &turns));
            for (unsigned run = 0; run < Runs; run++) {
                OK(uc_emu_start(uc, Code, End, 0, 0));
            }
            /* The faster form is for memory that is not watched. */
            OK(uc_ctl_remove_cache(uc, Loop, Loop + 1));
            for (unsigned watched = 0; watched < 2; watched++) {
                const uint32_t edi = Data + (watched ? 0 : 0x800);
                uint32_t ebx = 1, ecx = Turns, sum = 0;

                told = 0;
                OK(uc_mem_write(uc, edi, &sum, 4));
                OK(uc_reg_write(uc, UC_X86_REG_EDI, &edi));
                OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
                OK(uc_reg_write(uc, UC_X86_REG_EBX, &ebx));
                OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
                OK(uc_emu_start(uc, Loop, End, 0, 0));
                OK(uc_reg_read(uc, UC_X86_REG_EBX, &ebx));
                OK(uc_reg_read(uc, UC_X86_REG_ECX, &ecx));
                OK(uc_mem_read(uc, edi, &sum, 4));
                sum = LEINT32(sum);
                TEST_CHECK(told == watched * Turns && ecx == 0 &&
                           sum == Turns * n && ebx == (1 ^ edx ^ other));
                TEST_MSG("%d bits, %u, %u: %u turns told, %u left, sum %u, %x",
                         i ? 64 : 32, n, watched, told, ecx, sum, ebx);
            }
        }
        OK(uc_close(uc));
    }
}

enum { PF = 4, ZF = 0x40, SF = 0x80 };

/* These flags of an instruction whose result is VALUE */
static void check_flags(uc_engine *uc, uint32_t value)
{
    uint32_t flags = 0;
    unsigned right = PF, i;

    for (i = 0; i < 8; i++) {
        right ^= value >> i & 1 ? PF : 0;
    }
    right |= (value == 0 ? ZF : 0) | (value >> 31 ? SF : 0);
    OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
    TEST_CHECK((flags & (PF | ZF | SF)) == right);
    TEST_MSG("flags of %x: %x, not %x", value, (unsigned)flags, right);
}

typedef struct Change {
    Engine e;
    int way;
    bool list;
} Change;

enum { WriteCode, AddBlockHook, RemoveCache, WriteRegisters, Ways };

static void on_new_turn(uc_engine *uc, uint64_t address, uint32_t size,
                        void *user_data)
{
    uint64_t rcx = 0;

    ((Engine *)user_data)->blocks++;
    OK(uc_reg_read(uc, UC_X86_REG_RCX, &rcx));
    check_flags(uc, rcx);
}

static void on_turn(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                    int64_t value, void *user_data)
{
    static const uint8_t two = 2;
    Change *c = user_data;
    uint64_t rbx = 0, rcx = 0;
    uc_hook hook;

    c->e.accesses++;
    OK(uc_reg_read(uc, UC_X86_REG_RBX, &rbx));
    OK(uc_reg_read(uc, UC_X86_REG_RCX, &rcx));
    TEST_CHECK(rcx == 1001 - c->e.accesses);
    if (c->e.accesses <= 100) {
        TEST_CHECK(rbx == c->e.accesses - 1);
    } else if (c->way == WriteCode && c->e.accesses == 101) {
        TEST_CHECK(rbx == 101);
    }
    TEST_MSG("access %u: %" PRIu64 " and %" PRIu64, c->e.accesses, rbx, rcx);
    if (c->e.accesses != 100) {
        return;
    }
    rbx = 5000;
    switch (c->way) {
    case WriteCode:
        OK(uc_mem_write(uc, Code + 4, &two, 1));
        break;
    case AddBlockHook:
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_new_turn, &c->e, 1, 0));
        break;
    case RemoveCache:
        OK(uc_ctl_remove_cache(uc, Code, Code + 9));
        break;
    case WriteRegisters:
        OK(uc_reg_write(uc, UC_X86_REG_RBX, &rbx));
        break;
    }
}

/* The read on turn 100 changes the ADD that follows it. There are
 * 99 additions of one and 901 additions of two. */
static void test_a_loop_and_its_callback(void)
{
    /* 1: mov eax, [rdi]; add ebx, 1; dec ecx; jne 1b; jmp End */
    static const uint8_t code[] = "\x8b\x07\x83\xc3\x01\xff\xc9\x75\xf7\xe9";
    const uint32_t distance = LEINT32(End - (Code + 14));
    const uint64_t zero = 0, rdi = Data;
    Change c;
    int i;

    for (i = 0; i < 2 * Ways; i++) {
        uint64_t rbx = 0;
        uc_hook hook;

        c.way = i / 2;
        c.list = i % 2;
        TEST_CASE_("way %d, %s", c.way, c.list ? "a list of exits" : "no list");
        open_engine(&c.e, true, false, c.list);
        OK(uc_mem_write(c.e.uc, Code, code, sizeof(code) - 1));
        OK(uc_mem_write(c.e.uc, Code + 10, &distance, 4));
        OK(uc_reg_write(c.e.uc, UC_X86_REG_RBX, &zero));
        OK(uc_reg_write(c.e.uc, UC_X86_REG_RDI, &rdi));
        OK(uc_hook_add(c.e.uc, &hook, UC_HOOK_MEM_READ, on_turn, &c, 1, 0));
        run(&c.e, Code, 1000);
        OK(uc_reg_read(c.e.uc, UC_X86_REG_RBX, &rbx));
        TEST_CHECK(c.e.accesses == 1000);
        TEST_CHECK(c.way == WriteCode        ? rbx == 1901
                   : c.way == WriteRegisters ? rbx == 5000 + 901
                                             : rbx == 1000);
        /* and the block that jumps to the exit */
        TEST_CHECK(c.e.blocks == (c.way == AddBlockHook ? 901 : 0));
        TEST_MSG("%u accesses, %" PRIu64 ", %u blocks", c.e.accesses, rbx,
                 c.e.blocks);
        OK(uc_close(c.e.uc));
    }
}

/* The same in a loop with a branch behind the access. That is where the next
 * block begins, for somebody who is told of blocks: what the callback changes
 * behind it holds already for the turn that is under way. */
typedef struct Behind {
    Engine e;
    int way;
    bool list;
    uint64_t at; /* the first instruction behind the branch */
    uint8_t *page;
    unsigned told;
} Behind;

enum {
    WriteBehind,
    WriteUnseen, /* by the pointer to the memory, and what has been
                  * translated is given up */
    WriteToCopy, /* a context holds the page, which is copied first */
    HookBlocks,
    HookInstruction,
    EndThere,
    EndFurther, /* behind the first instruction */
    WaysBehind
};

static void on_told(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    ((Behind *)user_data)->told++;
}

static void on_turn_in_front(uc_engine *uc, uc_mem_type type, uint64_t address,
                             int size, int64_t value, void *user_data)
{
    static const uint8_t two = 2;
    Behind *b = user_data;
    uint64_t end;
    uc_hook hook;

    if (++b->e.accesses != 100) {
        return;
    }
    switch (b->way) {
    case WriteBehind:
    case WriteToCopy:
        OK(uc_mem_write(uc, b->at + 2, &two, 1));
        break;
    case WriteUnseen:
        b->page[b->at + 2 - Code] = two;
        OK(uc_ctl_remove_cache(uc, b->at + 2, b->at + 3));
        break;
    case HookBlocks:
    case HookInstruction:
        OK(uc_hook_add(uc, &hook,
                       b->way == HookBlocks ? UC_HOOK_BLOCK : UC_HOOK_CODE,
                       on_told, b, b->at, b->at));
        break;
    case EndThere:
    case EndFurther:
        end = b->at + (b->way == EndFurther ? 3 : 0);
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, &end, 1));
        break;
    }
}

static void test_what_a_callback_changes_behind_a_branch(void)
{
    /* 1: mov eax, [rdi]; cmp ecx, 0x10000; ja 2f; add ebx, 1; dec ecx;
     * jne 1b; 2: jmp End
     * and one that jumps: jbe 3f; ud2; 3: add ebx, 1; dec ecx; jne 1b */
    static const struct {
        const char *code;
        unsigned size, behind;
    } loops[] = {
        {"\x8b\x07\x81\xf9\x00\x00\x01\x00\x77\x07\x83\xc3\x01\xff\xc9"
         "\x75\xef\xe9",
         18, 10},
        {"\x8b\x07\x81\xf9\x00\x00\x01\x00\x76\x02\x0f\x0b\x83\xc3\x01"
         "\xff\xc9\x75\xed\xe9",
         20, 12},
    };
    static uint8_t memory[0x2000];
    const uint64_t zero = 0, rdi = Data;
    Behind b;
    int i, again;

    b.page = memory + 0x1000 - (uintptr_t)memory % 0x1000;
    for (i = 0; i < 4 * WaysBehind; i++) {
        const uint32_t distance = LEINT32(End - (Code + loops[i % 2].size + 4));
        uint64_t rbx = 0, rcx = 0, rip = 0;
        uc_context *context;
        uc_hook hook;

        b.way = i / 4;
        b.list = i & 2;
        b.at = Code + loops[i % 2].behind;
        b.told = 0;
        TEST_CASE_("way %d, %s, %s", b.way, i % 2 ? "jumped to" : "gone on to",
                   b.list ? "a list of exits" : "no list");
        open_engine(&b.e, true, false, b.list);
        if (b.way == WriteUnseen) {
            OK(uc_mem_unmap(b.e.uc, Code, 0x1000));
            OK(uc_mem_map_ptr(b.e.uc, Code, 0x1000, UC_PROT_ALL, b.page));
        }
        OK(uc_ctl_context_mode(b.e.uc,
                               UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_mem_write(b.e.uc, Code, loops[i % 2].code, loops[i % 2].size));
        OK(uc_mem_write(b.e.uc, Code + loops[i % 2].size, &distance, 4));
        OK(uc_reg_write(b.e.uc, UC_X86_REG_RBX, &zero));
        OK(uc_reg_write(b.e.uc, UC_X86_REG_RDI, &rdi));
        OK(uc_context_alloc(b.e.uc, &context));
        for (again = 0; again < (b.way == WriteToCopy ? 3 : 1); again++) {
            if (b.way == WriteToCopy) {
                OK(uc_context_save(b.e.uc, context));
            }
            OK(uc_hook_add(b.e.uc, &hook, UC_HOOK_MEM_READ, on_turn_in_front,
                           &b, 1, 0));
            b.e.accesses = 0;
            run(&b.e, Code, 1000);
            OK(uc_hook_del(b.e.uc, hook));
            OK(uc_reg_read(b.e.uc, UC_X86_REG_RBX, &rbx));
            OK(uc_reg_read(b.e.uc, UC_X86_REG_RCX, &rcx));
            OK(uc_reg_read(b.e.uc, UC_X86_REG_RIP, &rip));
            if (b.way <= WriteToCopy) {
                TEST_CHECK(rbx == 99 + 2 * 901 && rcx == 0 && rip == End);
            } else if (b.way <= HookInstruction) {
                TEST_CHECK(rbx == 1000 && rcx == 0 && rip == End);
                TEST_CHECK(b.told == 901);
            } else {
                TEST_CHECK(rcx == 901 && rbx == 99 + (b.way == EndFurther));
                TEST_CHECK(rip == b.at + (b.way == EndFurther ? 3 : 0));
            }
            TEST_MSG("run %d: %" PRIu64 ", %" PRIu64 " turns left, %u told, "
                     "at %" PRIx64,
                     again, rbx, rcx, b.told, rip);
            if (b.way == WriteToCopy) {
                /* and back to what it was */
                OK(uc_context_restore(b.e.uc, context));
                run(&b.e, Code, 1000);
                OK(uc_reg_read(b.e.uc, UC_X86_REG_RBX, &rbx));
                TEST_CHECK(rbx == 1000);
                TEST_MSG("restored, run %d: %" PRIu64, again, rbx);
                OK(uc_reg_write(b.e.uc, UC_X86_REG_RBX, &zero));
            }
        }
        OK(uc_context_free(context));
        OK(uc_close(b.e.uc));
    }
}

/* A block that is asked for ends at the first jump. */
static void test_requested_blocks(void)
{
    static const struct {
        uint64_t at;
        int size, icount;
    } blocks[] = {{Code, 5, 2}, {Second, 7, 3}, {Third, 13, 3}, {Leave, 5, 1}};
    uc_tb tb;
    Engine e;
    int i, k;

    open_engine(&e, true, false, true);
    put_branches(e.uc);
    for (k = 0; k < 3; k++) {
        /* What a run has made is another one. */
        if (k) {
            OK(uc_ctl_remove_cache(e.uc, Code, Leave + 5));
            warm_branches(&e);
        }
        for (i = 0; i < 4; i++) {
            memset(&tb, 0, sizeof(tb));
            OK(uc_ctl_request_cache(e.uc, blocks[i].at, &tb));
            TEST_CHECK(tb.pc == blocks[i].at);
            TEST_CHECK(tb.size == blocks[i].size);
            TEST_CHECK(tb.icount == blocks[i].icount);
            TEST_MSG("block %d: %u bytes, %u instructions", i, tb.size,
                     tb.icount);
        }
        warm_branches(&e);
    }
    OK(uc_close(e.uc));
}

/* What a loop holds in registers is there when a timer ends the run. */
static void test_loop_and_a_timer(void)
{
    /* 1: inc eax; add edx, eax; inc ebx; jmp 1b */
    static const uint8_t code[] = "\xff\xc0\x01\xc2\xff\xc3\xeb\xf8";
    /* 1: inc eax; test eax, eax; je 2f; add edx, eax; inc ebx; jne 1b; 2: */
    static const uint8_t other[] = "\xff\xc0\x85\xc0\x74\x06\x01\xc2\xff\xc3"
                                   "\x75\xf4";
    int i;

    for (i = 0; i < 8; i++) {
        const bool plain = i / 2 % 2 == 0;
        uint64_t time = 20000;
        uint32_t eax = 0, ebx = 0, edx = 0, eip = 0, turns;
        Engine e;

        open_engine(&e, i % 2, false, i > 3);
        OK(uc_mem_write(e.uc, Code, plain ? code : other,
                        plain ? sizeof(code) - 1 : sizeof(other) - 1));
        OK(uc_reg_write(e.uc, UC_X86_REG_EAX, &eax));
        OK(uc_reg_write(e.uc, UC_X86_REG_EBX, &ebx));
        OK(uc_reg_write(e.uc, UC_X86_REG_EDX, &edx));
        /* A slow host may need more than that for the first turn. */
        for (; eax == 0 && time < 10000000; time *= 4) {
            OK(uc_emu_start(e.uc, Code, End, time, 0));
            OK(uc_reg_read(e.uc, UC_X86_REG_EAX, &eax));
        }
        OK(uc_reg_read(e.uc, UC_X86_REG_EBX, &ebx));
        OK(uc_reg_read(e.uc, UC_X86_REG_EDX, &edx));
        OK(uc_reg_read(e.uc, UC_X86_REG_EIP, &eip));
        /* at the start of a turn, or behind the jump in the middle */
        turns = eax - (!plain && eip == Code + 6);
        TEST_CHECK(turns > 0 && ebx == turns);
        TEST_CHECK(edx ==
                   (uint32_t)((uint64_t)turns * (turns + 1ull) / 2));
        TEST_CHECK(eip == Code || (!plain && eip == Code + 6));
        TEST_MSG("%u turns, %u, %x, at %x", turns, (unsigned)ebx, (unsigned)edx,
                 (unsigned)eip);
        check_flags(e.uc, eip == Code ? ebx : eax);
        OK(uc_close(e.uc));
    }
}

TEST_LIST = {
    {"test_random_programs", test_random_programs},
    {"test_loops_that_clear_upper_halves", test_loops_that_clear_upper_halves},
    {"test_partial_register_writes", test_partial_register_writes},
    {"test_indexed_addresses", test_indexed_addresses},
    {"test_many_ways_out", test_many_ways_out},
    {"test_hooks_added_later", test_hooks_added_later},
    {"test_inner_loop_carry", test_inner_loop_carry},
    {"test_loop_join", test_loop_join},
    {"test_ends_in_the_middle", test_ends_in_the_middle},
    {"test_code_behind_a_jump_changes", test_code_behind_a_jump_changes},
    {"test_stores_into_parts", test_stores_into_parts},
    {"test_a_loop_dropped_in_its_turn", test_a_loop_dropped_in_its_turn},
    {"test_a_loop_and_its_callback", test_a_loop_and_its_callback},
    {"test_what_a_callback_changes_behind_a_branch",
     test_what_a_callback_changes_behind_a_branch},
    {"test_requested_blocks", test_requested_blocks},
    {"test_loop_and_a_timer", test_loop_and_a_timer},
    {NULL, NULL},
};
