/* Modified by NeverD contributors, 2026-12-30:
 * GDT byte order and guest register widths. */
/* Check the predecessor reported to UC_HOOK_EDGE_GENERATED. Most
 * programs write a block number into a register for the callback to
 * compare with the address, size and instruction count it receives. */
#include "test_word.h"

enum {
    Code = 0x100000,
    Marks = 0x200000,         /* a byte for each block that has run */
    Segments = Marks + 0x800, /* one of 64-bit code */
    Stack = 0x300000,
    Slots = 24, /* of them the first Hot run most of the time */
    Hot = 6,
    Parts = 4,             /* blocks in one */
    Inner = Slots * Parts, /* the blocks of a run in a callback */
    Far = Inner +
        2, /* each on a page of its own, which is not there at first */
    Blocks = Far + Slots,
    SlotSize = 0x80,
    FarPages = 0x400000,
    FarSize = 22
};

/* When the hook is there. */
enum { FromTheStart, BetweenRuns, InACallback, Times };

typedef struct {
    uc_engine *uc;
    uc_hook hook;
    uint32_t seed;
    uint64_t at[Blocks];
    int size[Blocks], insns[Blocks];
    bool told[Blocks];
    bool goes_on[Blocks]; /* the next block is in this one too */
    int wrong, edges, calls;
    int when;     /* the call that adds the hook, 0: none */
    bool flushes; /* callbacks drop all code now and then */
    bool in_inner;
    uint8_t far_code[Slots][FarSize];
} Program;

static uint32_t next(Program *p, uint32_t n)
{
    p->seed = p->seed * 1103515245 + 12345;
    return (p->seed >> 12) % n;
}

static void put32(uint8_t *code, uint32_t value)
{
    code[0] = value;
    code[1] = value >> 8;
    code[2] = value >> 16;
    code[3] = value >> 24;
}

/* A block begins here: mov r15d, NUMBER; mov byte [rbx + NUMBER], 1 */
static uint8_t *begin(Program *p, uint8_t *code, uint64_t at, int number)
{
    p->at[number] = at;
    p->insns[number] = 2;
    memcpy(code, "\x41\xbf\x00\x00\x00\x00\xc6\x83\x00\x00\x00\x00\x01", 13);
    put32(code + 2, number);
    put32(code + 8, number);
    return code + 13;
}

static uint32_t slot(int number)
{
    return Code + number * SlotSize;
}

static uint32_t far_page(int number)
{
    return FarPages + number * 0x2000;
}

/* jmp GOAL */
static uint8_t *jump(uint8_t *code, uint32_t at, uint32_t goal)
{
    code[0] = 0xe9;
    put32(code + 1, goal - (at + 5));
    return code + 5;
}

/* push 8; push GOAL; retfq, behind which nothing is linked */
static uint8_t *far_return(uint8_t *code, uint32_t goal)
{
    memcpy(code, "\x6a\x08\x68\x00\x00\x00\x00\x48\xcb", 9);
    put32(code + 3, goal);
    return code + 9;
}

/* Four blocks: DEC ECX, JZ to the end; CMP ECX, a turn, JE to a slot that
 * nothing else leads to; MOV EAX, a hot slot, and at another turn a rare one,
 * and one of seven ways there; and behind a system call that returns JMP. */
static void write_slot(Program *p, int i)
{
    uint8_t code[SlotSize], *c = code;
    const int rare = Hot + next(p, Slots - Hot);
    const int hot = next(p, Hot);

    memset(code, 0xf4, sizeof(code));
#define HERE (slot(i) + (uint32_t)(c - code))
#define ENDS(number, n)                                                        \
    do {                                                                       \
        p->insns[number] += (n);                                               \
        p->size[number] = (int)(HERE - p->at[number]);                         \
    } while (0)
    c = begin(p, c, HERE, i * Parts);
    memcpy(c, "\xff\xc9\x0f\x84", 4);
    c += 8;
    put32(c - 4, slot(Slots) - HERE);
    ENDS(i * Parts, 2);

    c = begin(p, c, HERE, i * Parts + 1);
    memcpy(c, "\x81\xf9", 2);
    put32(c + 2, 1 + next(p, 1500));
    memcpy(c + 6, "\x0f\x84", 2);
    c += 12;
    put32(c - 4, slot(rare) - HERE);
    ENDS(i * Parts + 1, 2);

    c = begin(p, c, HERE, i * Parts + 2);
    /* mov eax, HOT; mov edx, RARE; cmp ecx, a turn; cmove eax, edx */
    c[0] = 0xb8;
    put32(c + 1, slot(hot));
    c[5] = 0xba;
    put32(c + 6, slot(Hot + next(p, Slots - Hot)));
    memcpy(c + 10, "\x81\xf9", 2);
    put32(c + 12, 1 + next(p, 1500));
    memcpy(c + 16, "\x0f\x44\xc2", 3);
    c += 19;
    switch (next(p, 7)) {
    case 0: /* jmp rax */
        memcpy(c, "\xff\xe0", 2);
        c += 2;
        ENDS(i * Parts + 2, 5);
        break;
    case 1: /* push rax; ret */
        memcpy(c, "\x50\xc3", 2);
        c += 2;
        ENDS(i * Parts + 2, 6);
        break;
    case 2: /* int 0x80, and the callback goes to RAX or returns */
        memcpy(c, "\xcd\x80", 2);
        c += 2;
        ENDS(i * Parts + 2, 5);
        break;
    case 3: /* xor edx, edx; div edx, which does not end the block: the
             * callback goes to RAX */
        memcpy(c, "\x31\xd2\xf7\xf2", 4);
        c += 4;
        ENDS(i * Parts + 2, 6);
        p->goes_on[i * Parts + 2] = true;
        break;
    case 4: /* push 8; push rax; retfq, behind which nothing is linked */
        memcpy(c, "\x6a\x08\x50\x48\xcb", 5);
        c += 5;
        ENDS(i * Parts + 2, 7);
        break;
    case 5: { /* to a page that a callback has to map, and from there to HOT:
               * each by jmp, or by push 8; push; retfq */
        const uint32_t at = far_page(i) + next(p, 0x800);
        uint8_t *there = begin(p, p->far_code[i], at, Far + i);

        if (next(p, 2)) {
            c = jump(c, HERE, at);
            ENDS(i * Parts + 2, 5);
        } else {
            c = far_return(c, at);
            ENDS(i * Parts + 2, 7);
        }
        if (next(p, 2)) {
            there =
                jump(there, at + (uint32_t)(there - p->far_code[i]), slot(hot));
            p->insns[Far + i]++;
        } else {
            there = far_return(there, slot(hot));
            p->insns[Far + i] += 3;
        }
        p->size[Far + i] = (int)(there - p->far_code[i]);
        break;
    }
    default: /* jmp HOT */
        c[0] = 0xe9;
        c += 5;
        put32(c - 4, slot(hot) - HERE);
        ENDS(i * Parts + 2, 5);
        break;
    }
    c = begin(p, c, HERE, i * Parts + 3);
    c[0] = 0xe9;
    c += 5;
    put32(c - 4, slot(hot) - HERE);
    ENDS(i * Parts + 3, 1);
#undef HERE
#undef ENDS
    TEST_ASSERT(c - code <= SlotSize);
    OK(uc_mem_write(p->uc, slot(i), code, sizeof(code)));
}

/* What a callback runs: a jump to a block that ends the run. */
static void write_inner(Program *p)
{
    uint8_t code[0x40];
    uint8_t *c;

    memset(code, 0xf4, sizeof(code));
    c = begin(p, code, slot(Slots + 1), Inner);
    memcpy(c, "\xeb\x02", 2);
    p->insns[Inner] = 3;
    p->size[Inner] = 15;
    c = begin(p, code + 17, slot(Slots + 1) + 17, Inner + 1);
    p->size[Inner + 1] = 13;
    OK(uc_mem_write(p->uc, slot(Slots + 1), code, sizeof(code)));
}

static int block_at(const Program *p, uint64_t at)
{
    int i;

    for (i = 0; i < Blocks; i++) {
        if (p->at[i] == at) {
            return i;
        }
    }
    return -1;
}

/* Whether TB is what has run when NUMBER is the last block of the program that
 * did. */
static bool is_block(const Program *p, const uc_tb *tb, int number)
{
    int size = p->size[number], insns = p->insns[number];

    if (number && p->goes_on[number - 1] && tb->pc != p->at[number]) {
        number--;
        size = p->size[number];
        insns = p->insns[number];
    }
    if (p->goes_on[number]) {
        size += p->size[number + 1];
        insns += p->insns[number + 1];
    }
    return tb->pc == p->at[number] && tb->size == size && tb->icount == insns;
}

static void on_edge(uc_engine *uc, uc_tb *cur, uc_tb *prev, void *data)
{
    Program *p = data;
    const int now = block_at(p, cur->pc);
    uint32_t number = ~0u;

    OK(uc_reg_read(uc, UC_X86_REG_R15D, &number));
    p->edges++;
    if (now >= 0) {
        p->told[now] = true;
    }
    if (number >= Blocks) {
        /* No block has run yet. */
        return;
    }
    if (!is_block(p, prev, number)) {
        if (!p->wrong++) {
            TEST_CHECK(0);
            TEST_MSG("%#llx comes behind %#llx (%u bytes, %u instructions), "
                     "expected block %u at %#llx (%d, %d)",
                     (unsigned long long)cur->pc, (unsigned long long)prev->pc,
                     prev->size, prev->icount, number,
                     (unsigned long long)p->at[number], p->size[number],
                     p->insns[number]);
        }
    }
}

static void add_hook(Program *p)
{
    OK(uc_hook_add(p->uc, &p->hook, UC_HOOK_EDGE_GENERATED, (void *)on_edge, p,
                   1, 0));
}

/* One of so MANY callbacks runs code of its own. */
static void run_inner(Program *p, int many)
{
    uint32_t block = 0;

    if (!p->in_inner && next(p, many) == 0) {
        p->in_inner = true;
        OK(uc_reg_read(p->uc, UC_X86_REG_R15D, &block));
        OK(uc_emu_start(p->uc, p->at[Inner], p->at[Inner + 1] + 13, 0, 0));
        OK(uc_reg_write(p->uc, UC_X86_REG_R15D, &block));
        p->in_inner = false;
    }
}

static bool on_fill(uc_engine *uc, uint64_t address, uc_mem_type type,
                    uc_tlb_entry *result, void *data)
{
    run_inner(data, 2);
    result->paddr = address & ~UINT64_C(0xfff);
    result->perms = UC_PROT_ALL;
    return true;
}

static bool on_missing_page(uc_engine *uc, uc_mem_type type, uint64_t address,
                            int size, int64_t value, void *data)
{
    Program *p = data;
    const int i = (address - FarPages) / 0x2000;

    TEST_CHECK(address >= FarPages && i < Slots && address == p->at[Far + i]);
    OK(uc_mem_map(uc, far_page(i), 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, address, p->far_code[i], FarSize));
    run_inner(p, 2);
    return true;
}

/* Goes on at RAX, but some of the system calls return. */
static void on_interrupt(uc_engine *uc, uint32_t number, void *data)
{
    Program *p = data;
    uint64_t rax = 0;

    p->calls++;
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
    if (p->flushes && next(p, 40) == 0) {
        OK(uc_ctl_flush_tb(uc));
    }
    run_inner(p, 3);
    if (p->calls == p->when) {
        add_hook(p);
        p->when = -1;
    }
    if (number != 0x80 || next(p, 2)) {
        OK(uc_reg_write(uc, UC_X86_REG_RIP, &rax));
    }
}

static void run_program(Program *p, uint32_t turns)
{
    const uint64_t rbx = Marks, rsp = Stack + 0x800;

    OK(uc_reg_write(p->uc, UC_X86_REG_RBX, &rbx));
    OK(uc_reg_write(p->uc, UC_X86_REG_RSP, &rsp));
    OK(uc_reg_write(p->uc, UC_X86_REG_ECX, &turns));
    OK(uc_emu_start(p->uc, slot(0), slot(Slots), 0, 0));
}

static void test_x86_edges_of_random_programs(void)
{
    enum { Programs = 600 };
    static Program program;
    int i, k;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (i = 0; i < Programs; i++) {
        Program *p = &program;
        const int time = i % Times;
        const uint32_t nothing = ~0u;
        uint8_t before[Blocks] = {0}, marks[Blocks];
        const uint64_t segments[2] = {0, LEINT64(0x00209b0000000000)};
        const uc_x86_mmr gdtr = {0, Segments, sizeof(segments) - 1, 0};
        uc_hook interrupts, pages, fills;
        int missing = 0;

        memset(p, 0, sizeof(*p));
        p->seed = 1000 + i;
        p->flushes = i / Times % 2;
        TEST_CASE_("program %d", i);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &p->uc));
        OK(uc_mem_map(p->uc, Code, 0x4000, UC_PROT_ALL));
        OK(uc_mem_map(p->uc, Marks, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_map(p->uc, Stack, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(p->uc, Segments, segments, sizeof(segments)));
        OK(uc_reg_write(p->uc, UC_X86_REG_GDTR, &gdtr));
        for (k = 0; k < Slots; k++) {
            write_slot(p, k);
        }
        write_inner(p);
        OK(uc_hook_add(p->uc, &interrupts, UC_HOOK_INTR, (void *)on_interrupt,
                       p, 1, 0));
        OK(uc_hook_add(p->uc, &pages, UC_HOOK_MEM_FETCH_UNMAPPED,
                       (void *)on_missing_page, p, 1, 0));
        if (i / (2 * Times) % 2) {
            OK(uc_ctl_tlb_mode(p->uc, UC_TLB_VIRTUAL));
            OK(uc_hook_add(p->uc, &fills, UC_HOOK_TLB_FILL, (void *)on_fill, p,
                           1, 0));
        }
        OK(uc_reg_write(p->uc, UC_X86_REG_R15D, &nothing));
        if (time == FromTheStart) {
            add_hook(p);
        } else if (time == BetweenRuns) {
            run_program(p, 200);
            add_hook(p);
        } else {
            p->when = 1 + next(p, 20);
        }
        OK(uc_mem_read(p->uc, Marks, before, sizeof(before)));
        run_program(p, 1500);
        run_program(p, 1400);

        /* Each block that runs for the first time is one that is told, but
         * for the first one of the program or of a callback in front of it. */
        OK(uc_mem_read(p->uc, Marks, marks, sizeof(marks)));
        for (k = 0; k < Blocks; k++) {
            if (time == FromTheStart && (k == 0 || k == Inner)) {
                continue;
            }
            missing +=
                time != InACallback && marks[k] && !before[k] && !p->told[k];
        }
        TEST_CHECK(missing == 0 && p->wrong == 0);
        TEST_MSG("time %d%s: %d of %d edges wrong, %d missing", time,
                 p->flushes ? ", flushes" : "", p->wrong, p->edges, missing);
        OK(uc_close(p->uc));
    }
}

/* The same small program for every target. Its blocks have the numbers 0 to 8,
 * and the last offset is the end:
 *   0: count one down, and go to 6 at the end; 1: go to 2;
 *   2: run three times; 3: jump to the target; 4: a system call;
 *   5: go to 0; 6: nothing; 7: go to 4; 8: go to 0
 * Block 7 stands between 1 and 2: SPARC and s390x go on with the same block
 * behind a jump to the next instruction. */
enum { Number, Count, Goal, Pc };

static const struct program {
    const char *name;
    uc_arch arch;
    int mode;
    int regs[4]; /* the number of the block, the turns, the target, the PC */
    uint8_t at[10];
    const char *code;
} programs[] = {
    {"arm64",
     UC_ARCH_ARM64,
     UC_MODE_ARM,
     {UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X3, UC_ARM64_REG_PC},
     {0, 12, 32, 44, 52, 60, 76, 24, 68, 84},
     "\x00\x00\x80\x52\x21\x04\x00\x71\x20\x02\x00\x54\x20\x00\x80\x52"
     "\x62\x00\x80\x52\x03\x00\x00\x14\xe0\x00\x80\x52\x06\x00\x00\x14"
     "\x40\x00\x80\x52\x42\x04\x00\x71\xc1\xff\xff\x54\x60\x00\x80\x52"
     "\x60\x00\x1f\xd6\x80\x00\x80\x52\x01\x00\x00\xd4\xa0\x00\x80\x52"
     "\xf0\xff\xff\x17\x00\x01\x80\x52\xee\xff\xff\x17\xc0\x00\x80\x52"
     "\x1f\x20\x03\xd5"},
    {"arm",
     UC_ARCH_ARM,
     UC_MODE_ARM,
     {UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R3, UC_ARM_REG_PC},
     {0, 12, 32, 44, 52, 60, 76, 24, 68, 84},
     "\x00\x00\xa0\xe3\x01\x10\x51\xe2\x0f\x00\x00\x0a\x01\x00\xa0\xe3"
     "\x03\x20\xa0\xe3\x01\x00\x00\xea\x07\x00\xa0\xe3\x04\x00\x00\xea"
     "\x02\x00\xa0\xe3\x01\x20\x52\xe2\xfc\xff\xff\x1a\x03\x00\xa0\xe3"
     "\x13\xff\x2f\xe1\x04\x00\xa0\xe3\x00\x00\x00\xef\x05\x00\xa0\xe3"
     "\xee\xff\xff\xea\x08\x00\xa0\xe3\xec\xff\xff\xea\x06\x00\xa0\xe3"
     "\x00\xf0\x20\xe3"},
    {"mips32",
     UC_ARCH_MIPS,
     UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
     {UC_MIPS_REG_4, UC_MIPS_REG_5, UC_MIPS_REG_7, UC_MIPS_REG_PC},
     {0, 16, 44, 60, 72, 80, 104, 32, 92, 112},
     "\x24\x04\x00\x00\x24\xa5\xff\xff\x10\xa0\x00\x17\x00\x00\x00\x00"
     "\x24\x04\x00\x01\x24\x06\x00\x03\x10\x00\x00\x04\x00\x00\x00\x00"
     "\x24\x04\x00\x07\x10\x00\x00\x08\x00\x00\x00\x00\x24\x04\x00\x02"
     "\x24\xc6\xff\xff\x14\xc0\xff\xfd\x00\x00\x00\x00\x24\x04\x00\x03"
     "\x00\xe0\x00\x08\x00\x00\x00\x00\x24\x04\x00\x04\x00\x00\x00\x0c"
     "\x24\x04\x00\x05\x10\x00\xff\xea\x00\x00\x00\x00\x24\x04\x00\x08"
     "\x10\x00\xff\xe7\x00\x00\x00\x00\x24\x04\x00\x06\x00\x00\x00\x00"},
    {"mips64",
     UC_ARCH_MIPS,
     UC_MODE_MIPS64,
     {UC_MIPS_REG_4, UC_MIPS_REG_5, UC_MIPS_REG_7, UC_MIPS_REG_PC},
     {0, 16, 44, 60, 72, 80, 104, 32, 92, 112},
     "\x00\x00\x04\x24\xff\xff\xa5\x24\x17\x00\xa0\x10\x00\x00\x00\x00"
     "\x01\x00\x04\x24\x03\x00\x06\x24\x04\x00\x00\x10\x00\x00\x00\x00"
     "\x07\x00\x04\x24\x08\x00\x00\x10\x00\x00\x00\x00\x02\x00\x04\x24"
     "\xff\xff\xc6\x24\xfd\xff\xc0\x14\x00\x00\x00\x00\x03\x00\x04\x24"
     "\x08\x00\xe0\x00\x00\x00\x00\x00\x04\x00\x04\x24\x0c\x00\x00\x00"
     "\x05\x00\x04\x24\xea\xff\x00\x10\x00\x00\x00\x00\x08\x00\x04\x24"
     "\xe7\xff\x00\x10\x00\x00\x00\x00\x06\x00\x04\x24\x00\x00\x00\x00"},
    {"riscv32",
     UC_ARCH_RISCV,
     UC_MODE_RISCV32,
     {UC_RISCV_REG_A0, UC_RISCV_REG_A1, UC_RISCV_REG_A3, UC_RISCV_REG_PC},
     {0, 12, 32, 44, 52, 60, 76, 24, 68, 84},
     "\x13\x05\x00\x00\x93\x85\xf5\xff\x63\x82\x05\x04\x13\x05\x10\x00"
     "\x13\x06\x30\x00\x6f\x00\xc0\x00\x13\x05\x70\x00\x6f\x00\x80\x01"
     "\x13\x05\x20\x00\x13\x06\xf6\xff\xe3\x1c\x06\xfe\x13\x05\x30\x00"
     "\x67\x80\x06\x00\x13\x05\x40\x00\x73\x00\x00\x00\x13\x05\x50\x00"
     "\x6f\xf0\x1f\xfc\x13\x05\x80\x00\x6f\xf0\x9f\xfb\x13\x05\x60\x00"
     "\x13\x00\x00\x00"},
    {"riscv64",
     UC_ARCH_RISCV,
     UC_MODE_RISCV64,
     {UC_RISCV_REG_A0, UC_RISCV_REG_A1, UC_RISCV_REG_A3, UC_RISCV_REG_PC},
     {0, 12, 32, 44, 52, 60, 76, 24, 68, 84},
     "\x13\x05\x00\x00\x93\x85\xf5\xff\x63\x82\x05\x04\x13\x05\x10\x00"
     "\x13\x06\x30\x00\x6f\x00\xc0\x00\x13\x05\x70\x00\x6f\x00\x80\x01"
     "\x13\x05\x20\x00\x13\x06\xf6\xff\xe3\x1c\x06\xfe\x13\x05\x30\x00"
     "\x67\x80\x06\x00\x13\x05\x40\x00\x73\x00\x00\x00\x13\x05\x50\x00"
     "\x6f\xf0\x1f\xfc\x13\x05\x80\x00\x6f\xf0\x9f\xfb\x13\x05\x60\x00"
     "\x13\x00\x00\x00"},
    {"ppc32",
     UC_ARCH_PPC,
     UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN,
     {UC_PPC_REG_3, UC_PPC_REG_4, UC_PPC_REG_6, UC_PPC_REG_PC},
     {0, 12, 32, 44, 56, 64, 80, 24, 72, 88},
     "\x38\x60\x00\x00\x34\x84\xff\xff\x41\x82\x00\x48\x38\x60\x00\x01"
     "\x38\xa0\x00\x03\x48\x00\x00\x0c\x38\x60\x00\x07\x48\x00\x00\x1c"
     "\x38\x60\x00\x02\x34\xa5\xff\xff\x40\x82\xff\xf8\x38\x60\x00\x03"
     "\x7c\xc9\x03\xa6\x4e\x80\x04\x20\x38\x60\x00\x04\x44\x00\x00\x02"
     "\x38\x60\x00\x05\x4b\xff\xff\xbc\x38\x60\x00\x08\x4b\xff\xff\xb4"
     "\x38\x60\x00\x06\x60\x00\x00\x00"},
    {"ppc64",
     UC_ARCH_PPC,
     UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN,
     {UC_PPC_REG_3, UC_PPC_REG_4, UC_PPC_REG_6, UC_PPC_REG_PC},
     {0, 12, 32, 44, 56, 64, 80, 24, 72, 88},
     "\x38\x60\x00\x00\x34\x84\xff\xff\x41\x82\x00\x48\x38\x60\x00\x01"
     "\x38\xa0\x00\x03\x48\x00\x00\x0c\x38\x60\x00\x07\x48\x00\x00\x1c"
     "\x38\x60\x00\x02\x34\xa5\xff\xff\x40\x82\xff\xf8\x38\x60\x00\x03"
     "\x7c\xc9\x03\xa6\x4e\x80\x04\x20\x38\x60\x00\x04\x44\x00\x00\x02"
     "\x38\x60\x00\x05\x4b\xff\xff\xbc\x38\x60\x00\x08\x4b\xff\xff\xb4"
     "\x38\x60\x00\x06\x60\x00\x00\x00"},
    {"sparc32",
     UC_ARCH_SPARC,
     UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN,
     {UC_SPARC_REG_O0, UC_SPARC_REG_O1, UC_SPARC_REG_O3, UC_SPARC_REG_PC},
     {0, 16, 44, 60, 72, 80, 104, 32, 92, 112},
     "\x90\x10\x20\x00\x92\xa2\x60\x01\x02\x80\x00\x18\x01\x00\x00\x00"
     "\x90\x10\x20\x01\x94\x10\x20\x03\x10\x80\x00\x05\x01\x00\x00\x00"
     "\x90\x10\x20\x07\x10\x80\x00\x09\x01\x00\x00\x00\x90\x10\x20\x02"
     "\x94\xa2\xa0\x01\x12\xbf\xff\xfe\x01\x00\x00\x00\x90\x10\x20\x03"
     "\x81\xc2\xc0\x00\x01\x00\x00\x00\x90\x10\x20\x04\x91\xd0\x20\x10"
     "\x90\x10\x20\x05\x10\xbf\xff\xeb\x01\x00\x00\x00\x90\x10\x20\x08"
     "\x10\xbf\xff\xe8\x01\x00\x00\x00\x90\x10\x20\x06\x01\x00\x00\x00"},
    {"sparc64",
     UC_ARCH_SPARC,
     UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN,
     {UC_SPARC_REG_O0, UC_SPARC_REG_O1, UC_SPARC_REG_O3, UC_SPARC_REG_PC},
     {0, 16, 44, 60, 72, 80, 104, 32, 92, 112},
     "\x90\x10\x20\x00\x92\xa2\x60\x01\x02\x80\x00\x18\x01\x00\x00\x00"
     "\x90\x10\x20\x01\x94\x10\x20\x03\x10\x80\x00\x05\x01\x00\x00\x00"
     "\x90\x10\x20\x07\x10\x80\x00\x09\x01\x00\x00\x00\x90\x10\x20\x02"
     "\x94\xa2\xa0\x01\x12\xbf\xff\xfe\x01\x00\x00\x00\x90\x10\x20\x03"
     "\x81\xc2\xc0\x00\x01\x00\x00\x00\x90\x10\x20\x04\x91\xd0\x20\x6d"
     "\x90\x10\x20\x05\x10\xbf\xff\xeb\x01\x00\x00\x00\x90\x10\x20\x08"
     "\x10\xbf\xff\xe8\x01\x00\x00\x00\x90\x10\x20\x06\x01\x00\x00\x00"},
    {"s390x",
     UC_ARCH_S390X,
     UC_MODE_BIG_ENDIAN,
     {UC_S390X_REG_R2, UC_S390X_REG_R3, UC_S390X_REG_R5, UC_S390X_REG_PC},
     {0, 12, 32, 44, 50, 56, 72, 24, 64, 78},
     "\xa7\x28\x00\x00\xa7\x3a\xff\xff\xa7\x84\x00\x20\xa7\x28\x00\x01"
     "\xa7\x48\x00\x03\xa7\xf4\x00\x06\xa7\x28\x00\x07\xa7\xf4\x00\x0b"
     "\xa7\x28\x00\x02\xa7\x4a\xff\xff\xa7\x74\xff\xfc\xa7\x28\x00\x03"
     "\x07\xf5\xa7\x28\x00\x04\x0a\x00\xa7\x28\x00\x05\xa7\xf4\xff\xe2"
     "\xa7\x28\x00\x08\xa7\xf4\xff\xde\xa7\x28\x00\x06\x18\x00"},
    {"m68k",
     UC_ARCH_M68K,
     UC_MODE_BIG_ENDIAN,
     {UC_M68K_REG_D0, UC_M68K_REG_D1, UC_M68K_REG_A0, UC_M68K_REG_PC},
     {0, 10, 20, 30, 34, 38, 46, 16, 42, 50},
     "\x70\x00\x92\xbc\x00\x00\x00\x01\x67\x24\x70\x01\x74\x03\x60\x04"
     "\x70\x07\x60\x0e\x70\x02\x94\xbc\x00\x00\x00\x01\x66\xf6\x70\x03"
     "\x4e\xd0\x70\x04\x4e\x40\x70\x05\x60\xd6\x70\x08\x60\xd2\x70\x06"
     "\x4e\x71"},
    {"x86",
     UC_ARCH_X86,
     UC_MODE_32,
     {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EIP},
     {0, 8, 27, 35, 42, 49, 63, 20, 56, 69},
     "\xb8\x00\x00\x00\x00\x49\x74\x37\xb8\x01\x00\x00\x00\xbb\x03\x00"
     "\x00\x00\xeb\x07\xb8\x07\x00\x00\x00\xeb\x0f\xb8\x02\x00\x00\x00"
     "\x4b\x75\xf8\xb8\x03\x00\x00\x00\xff\xe2\xb8\x04\x00\x00\x00\xcd"
     "\x80\xb8\x05\x00\x00\x00\xeb\xc8\xb8\x08\x00\x00\x00\xeb\xc1\xb8"
     "\x06\x00\x00\x00\x90"},
};

static struct {
    const struct program *program;
    uint32_t from[10]; /* the block in front of the first of each, or None */
    int calls;
} run;

enum { Base = 0x10000, Turns = 300, Rare = 100, Away = 200, None = 99 };

static uint64_t get(uc_engine *uc, int which)
{
    const uc_arch arch = run.program->arch;
    const uint64_t value = read_word(uc, run.program->regs[which]);

    return arch == UC_ARCH_ARM64 && which != Goal ? (uint32_t)value : value;
}

static void put(uc_engine *uc, int which, uint64_t value)
{
    const struct program *p = run.program;

    write_word(uc, p->regs[which], value, wide_words(p->arch, p->mode));
}

static int number_at(uint64_t address)
{
    int i;

    for (i = 0; i < 10; i++) {
        if (address == Base + run.program->at[i]) {
            return i;
        }
    }
    return -1;
}

static void on_small_edge(uc_engine *uc, uc_tb *cur, uc_tb *prev, void *data)
{
    const int now = number_at(cur->pc), before = number_at(prev->pc);
    const int number = (int)get(uc, Number);

    if (now >= 0) {
        TEST_CHECK(before == number);
        TEST_MSG("block %d comes behind %d, not %d", now, before, number);
        if (run.from[now] == None) {
            run.from[now] = before;
        }
    }
}

/* Has block 7 run once in between, and once goes on elsewhere. */
static void on_small_call(uc_engine *uc, uint32_t number, void *data)
{
    run.calls++;
    put(uc, Goal, Base + run.program->at[run.calls == Rare ? 7 : 4]);
    if (run.calls == Away) {
        put(uc, Pc, Base + run.program->at[8]);
    }
}

static void test_edges_of_every_target(void)
{
    static const uint32_t expected[10] = {None, 0, 1, 2, 3, 4, 0, 3, 4, 6};
    uc_hook calls, edges;
    unsigned i, late;
    uc_engine *uc;
    int k;

    for (i = 0; i < 2 * sizeof(programs) / sizeof(programs[0]); i++) {
        const struct program *p = &programs[i / 2];

        if (!uc_arch_supported(p->arch)) {
            continue;
        }
        late = i % 2;
        memset(&run, 0, sizeof(run));
        run.program = p;
        for (k = 0; k < 10; k++) {
            run.from[k] = None;
        }
        TEST_CASE_("%s%s", p->name, late ? ", late" : "");
        OK(uc_open(p->arch, p->mode, &uc));
        OK(uc_mem_map(uc, Base, 0x4000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Base, p->code, p->at[9]));
        OK(uc_hook_add(uc, &calls, UC_HOOK_INTR, (void *)on_small_call, NULL, 1,
                       0));
        put(uc, Goal, Base + p->at[4]);
        if (late) {
            put(uc, Count, 20);
            OK(uc_emu_start(uc, Base, Base + p->at[9], 0, 0));
        }
        OK(uc_hook_add(uc, &edges, UC_HOOK_EDGE_GENERATED,
                       (void *)on_small_edge, NULL, 1, 0));
        put(uc, Count, Turns);
        /* Block 6 ended the warm-up. Start at a new block so that the
         * hook has to identify its predecessor across the two runs. */
        OK(uc_emu_start(uc, late ? Base + p->at[8] : Base, Base + p->at[9], 0,
                        0));
        if (late) {
            TEST_CHECK(run.from[8] == 6);
            TEST_MSG("first edge from block %u", run.from[8]);
        }
        TEST_CHECK(run.calls == (late ? 19 : 0) + Turns - 1);
        TEST_MSG("%d calls", run.calls);
        for (k = 0; k < 9; k++) {
            /* Late, only the way to block 7 is new for sure. */
            if (late ? k == 7 : k != 0) {
                TEST_CHECK(run.from[k] == expected[k]);
                TEST_MSG("block %d: behind %u, expected %u", k, run.from[k],
                         expected[k]);
            }
        }
        OK(uc_close(uc));
    }
}

/* The first run has no observers. Its only two blocks are 0 and 6.
 * A new block 8 in the second run must be reported after block 6. */
static void test_first_edge_after_run(void)
{
    unsigned i;
    for (i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        const struct program *p = &programs[i];
        uc_engine *uc;
        uc_hook edge;

        if (!uc_arch_supported(p->arch)) {
            continue;
        }
        TEST_CASE_("%s", p->name);
        memset(&run, 0, sizeof(run));
        run.program = p;
        run.from[8] = None;
        OK(uc_open(p->arch, p->mode, &uc));
        OK(uc_mem_map(uc, Base, 0x4000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Base, p->code, p->at[9]));
        if (p->arch == UC_ARCH_X86) {
            /* The first pass through plain x86 code can be interpreted.
             * An exit list makes the entire block run in translated code. */
            uint64_t exit_pc = Base + p->at[9];
            OK(uc_ctl_exits_enable(uc));
            OK(uc_ctl_set_exits(uc, &exit_pc, 1));
        }
        put(uc, Count, 1);
        OK(uc_emu_start(uc, Base, Base + p->at[9], 0, 0));
        TEST_CHECK(get(uc, Number) == 6);
        OK(uc_hook_add(uc, &edge, UC_HOOK_EDGE_GENERATED, (void *)on_small_edge,
                       NULL, 1, 0));
        put(uc, Count, 1);
        OK(uc_emu_start(uc, Base + p->at[8], Base + p->at[9], 0, 0));
        TEST_CHECK(run.from[8] == 6);
        TEST_MSG("first edge from block %u", run.from[8]);
        OK(uc_close(uc));
    }
}

static void capture_edge(uc_engine *uc, uc_tb *cur, uc_tb *prev, void *data)
{
    if (cur->pc == Code + 40) {
        *(uc_tb *)data = *prev;
    }
}

static void stop_read(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *data)
{
    OK(uc_emu_stop(uc));
}

/* The read can interrupt the first, middle or last part of a TB. Start
 * the next run at fresh code, with the edge hook installed only then. */
static void test_x86_first_edge_after_read(void)
{
    static const uint8_t jump[] = {0xeb, 0x0e};         /* jmp +16 */
    static const uint8_t finish[] = {0x90, 0xeb, 0x0d}; /* nop ; jmp +48 */
    static const uint8_t resume[] = {0x90, 0xeb, 0x05}; /* nop ; jmp +48 */
    const uint64_t end = Code + 48;
    unsigned part, warm, stop;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (part = 0; part < 3; part++) {
        for (warm = 0; warm < 2; warm++) {
            for (stop = 0; stop < 2; stop++) {
                uint8_t body[] = {
                    0x85, 0xc0, 0x75, 0x0c, /* test eax,eax ; jne +32 */
                    0x85, 0xc0, 0x75, 0x08, /* test eax,eax ; jne +32 */
                    0x85, 0xc0, 0xeb, 0x04, /* test eax,eax ; jmp +32 */
                };
                uint64_t address = Marks;
                uc_engine *uc;
                uc_hook hook, edge;
                uc_tb prev = {0};
                uc_err err;

                TEST_CASE_("part %u, warm %u, stop %u", part, warm, stop);
                body[4 * part] = 0x8b; /* mov eax,[rbx] */
                body[4 * part + 1] = 0x03;
                OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
                OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
                OK(uc_mem_write(uc, Code, jump, sizeof(jump)));
                OK(uc_mem_write(uc, Code + 16, body, sizeof(body)));
                OK(uc_mem_write(uc, Code + 32, finish, sizeof(finish)));
                OK(uc_mem_write(uc, Code + 40, resume, sizeof(resume)));
                OK(uc_ctl_exits_enable(uc));
                OK(uc_ctl_set_exits(uc, &end, 1));
                OK(uc_reg_write(uc, UC_X86_REG_RBX, &address));
                if (warm || stop) {
                    OK(uc_mem_map(uc, Marks, 0x1000, UC_PROT_READ));
                }
                if (warm) {
                    OK(uc_emu_start(uc, Code, 0, 0, 0));
                    if (!stop) {
                        address += 0x1000;
                        OK(uc_reg_write(uc, UC_X86_REG_RBX, &address));
                    }
                }
                if (stop) {
                    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ,
                                   (void *)stop_read, NULL, 1, 0));
                }
                err = uc_emu_start(uc, Code, 0, 0, 0);
                TEST_CHECK(err == (stop ? UC_ERR_OK : UC_ERR_READ_UNMAPPED));
                OK(uc_hook_add(uc, &edge, UC_HOOK_EDGE_GENERATED,
                               (void *)capture_edge, &prev, 1, 0));
                OK(uc_emu_start(uc, Code + 40, 0, 0, 0));
                TEST_CHECK(prev.pc == Code + 16 + 4 * part);
                TEST_CHECK(prev.size == 4 && prev.icount == 2);
                TEST_MSG("previous at %#llx, %u bytes, %u instructions",
                         (unsigned long long)prev.pc, prev.size, prev.icount);
                OK(uc_close(uc));
            }
        }
    }
}

TEST_LIST = {
    {"test_x86_first_edge_after_read", test_x86_first_edge_after_read},
    {"test_first_edge_after_run", test_first_edge_after_run},
    {"test_edges_of_every_target", test_edges_of_every_target},
    {"test_x86_edges_of_random_programs", test_x86_edges_of_random_programs},
    {NULL, NULL},
};
