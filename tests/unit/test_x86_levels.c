/* Far calls, jumps and returns of x86 processors between privilege levels, and
 * the stacks they use. NeverD contributors, 2026-12-28. Licensed under the
 * same terms as the Unicorn unit tests.
 *
 * What the tables of cases expect, an Intel Core i9-13900H has answered in a
 * virtual machine. Each case runs twice: as the first run of its engine,
 * which can interpret instructions, and with an exit address that the code
 * does not reach, which has every instruction translated. */
#include "unicorn_test.h"
#include <string.h>

#define GDT 0x500
#define TSS 0x600
#define TARGET 0x3000 /* where gates and returns lead */
#define CODE 0x5000   /* where the engine starts, at level 0 */
#define USER 0x6000   /* the code of level 3 */
#define USER_STACK 0x7000
#define LEVEL1_STACK 0x7900
#define STACK 0x8000
#define SIZE 0x30000

/* the selectors, in the order of the descriptors that setup() writes */
#define CODE0 0x08
#define DATA0 0x10
#define CODE3 0x1b
#define DATA3 0x23
#define CODE1 0x29
#define DATA1 0x31
#define GATE 0x3b /* 16 bytes in long mode */
#define TASK 0x48
#define CODE0_32 0x50 /* 32-bit code, for a 64-bit engine */
#define TABLE_SIZE 0x58

typedef struct {
    uint32_t base, limit;
    uint8_t access, flags;
} Segment;

static void put_descriptor(uc_engine *uc, int selector, const Segment *s)
{
    uint8_t d[8];

    d[0] = (uint8_t)s->limit;
    d[1] = (uint8_t)(s->limit >> 8);
    d[2] = (uint8_t)s->base;
    d[3] = (uint8_t)(s->base >> 8);
    d[4] = (uint8_t)(s->base >> 16);
    d[5] = s->access;
    d[6] = (uint8_t)(s->flags << 4 | (s->limit >> 16 & 15));
    d[7] = (uint8_t)(s->base >> 24);
    OK(uc_mem_write(uc, GDT + (selector & ~7), d, sizeof(d)));
}

static void put_gate(uc_engine *uc, uint16_t selector, uint32_t offset,
                     uint8_t type, uint8_t parameters)
{
    uint8_t d[8];

    d[0] = (uint8_t)offset;
    d[1] = (uint8_t)(offset >> 8);
    d[2] = (uint8_t)selector;
    d[3] = (uint8_t)(selector >> 8);
    d[4] = parameters;
    d[5] = (uint8_t)(0xe0 | type); /* for level 3 */
    d[6] = (uint8_t)(offset >> 16);
    d[7] = (uint8_t)(offset >> 24);
    OK(uc_mem_write(uc, GDT + (GATE & ~7), d, sizeof(d)));
}

static void put_word(uc_engine *uc, uint64_t address, uint32_t value)
{
    OK(uc_mem_write(uc, address, &value, sizeof(value)));
}

/* An engine at level 0 with 192 KiB at 0 that hold HLT, a descriptor table and
 * a task state segment, whose stack of level 1 is LEVEL1_STACK. The registers
 * of a 16-bit engine do not know the tables yet. */
static uc_engine *setup(uc_mode mode)
{
    static const Segment segments[] = {
        {0, 0xfffff, 0x9b, 0xc}, {0, 0xfffff, 0x93, 0xc},
        {0, 0xfffff, 0xfb, 0xc}, {0, 0xfffff, 0xf3, 0xc},
        {0, 0xfffff, 0xbb, 0xc}, {0, 0xfffff, 0xb3, 0xc},
    };
    static const Segment task = {TSS, 0x67, 0x8b, 0};
    static const int data[] = {UC_X86_REG_SS, UC_X86_REG_DS, UC_X86_REG_ES};
    const uint8_t zeros[0x68] = {0};
    uint8_t halts[0x1000];
    uc_x86_mmr table;
    uint16_t selector;
    uc_engine *uc;
    int i;

    memset(halts, 0xf4, sizeof(halts));
    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_mem_map(uc, 0, SIZE, UC_PROT_ALL));
    for (i = 0; i < SIZE / 0x1000; i++) {
        OK(uc_mem_write(uc, i * 0x1000, halts, sizeof(halts)));
    }
    OK(uc_mem_write(uc, GDT, zeros, TABLE_SIZE));
    OK(uc_mem_write(uc, TSS, zeros, sizeof(zeros)));
    for (i = 0; i < (int)(sizeof(segments) / sizeof(*segments)); i++) {
        put_descriptor(uc, 8 * (i + 1), &segments[i]);
    }
    put_descriptor(uc, CODE0_32, &segments[0]);
    if (mode == UC_MODE_64) {
        static const int code[] = {CODE0, CODE3, CODE1};

        for (i = 0; i < 3; i++) {
            Segment s = segments[(code[i] >> 3) - 1];

            s.flags = 0xa;
            put_descriptor(uc, code[i], &s);
        }
        put_word(uc, TSS + 4, 0x7a00);
        put_word(uc, TSS + 0xc, LEVEL1_STACK);
    } else {
        put_descriptor(uc, TASK, &task);
        put_word(uc, TSS + 4, 0x7a00);
        put_word(uc, TSS + 8, DATA0);
        put_word(uc, TSS + 0xc, LEVEL1_STACK);
        put_word(uc, TSS + 0x10, DATA1);
    }
    if (mode == UC_MODE_16) {
        return uc;
    }
    memset(&table, 0, sizeof(table));
    table.base = GDT;
    table.limit = TABLE_SIZE - 1;
    OK(uc_reg_write(uc, UC_X86_REG_GDTR, &table));
    table.selector = TASK;
    table.base = TSS;
    table.limit = 0x67;
    table.flags = 0x8b00;
    OK(uc_reg_write(uc, UC_X86_REG_TR, &table));
    selector = CODE0;
    OK(uc_reg_write(uc, UC_X86_REG_CS, &selector));
    selector = DATA0;
    for (i = 0; i < 3; i++) {
        OK(uc_reg_write(uc, data[i], &selector));
    }
    return uc;
}

typedef struct {
    uc_err err;
    int vector; /* of an interrupt or exception, -1 without one */
    uint32_t pc, eax, ebx, esp, flags;
    uint16_t cs, ss;
} Outcome;

static void on_interrupt(uc_engine *uc, uint32_t vector, void *outcome)
{
    ((Outcome *)outcome)->vector = (int)vector;
    OK(uc_emu_stop(uc));
}

static Outcome run(uc_engine *uc, bool translate)
{
    const uint64_t unreachable = 0x7000000;
    const uint32_t zero = 0, stack = STACK, flags = 2;
    Outcome out;
    uc_hook hook;

    memset(&out, 0, sizeof(out));
    out.vector = -1;
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &out, 1, 0));
    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
    OK(uc_reg_write(uc, UC_X86_REG_EBX, &zero));
    OK(uc_reg_write(uc, UC_X86_REG_ESP, &stack));
    if (translate) {
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, &unreachable, 1));
    }
    out.err = uc_emu_start(uc, CODE, unreachable, 0, 0);
    OK(uc_reg_read(uc, UC_X86_REG_EIP, &out.pc));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &out.eax));
    OK(uc_reg_read(uc, UC_X86_REG_EBX, &out.ebx));
    OK(uc_reg_read(uc, UC_X86_REG_ESP, &out.esp));
    OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &out.flags));
    OK(uc_reg_read(uc, UC_X86_REG_CS, &out.cs));
    OK(uc_reg_read(uc, UC_X86_REG_SS, &out.ss));
    OK(uc_hook_del(uc, hook));
    return out;
}

/* mov al, 9; hlt. Outside level 0 HLT is #GP(0): code of the levels 1 to 3 that
 * arrives at TARGET ends with vector 13 at TARGET + 2 and al = 9. */
static const uint8_t arrive[] = {0xb0, 9, 0xf4};

/* From level 0 to USER in level 3, by a far return of 32 or 64 bits */
static void enter_level3(uc_engine *uc, uint32_t stack, bool wide)
{
    /* push 23; push stack; push 1b; push 6000; retf */
    uint8_t code[] = {0x6a,  DATA3, 0x68, 0,    0, 0, 0,    0x6a,
                      CODE3, 0x68,  0,    0x60, 0, 0, 0xcb, 0xf4};

    memcpy(code + 3, &stack, 4);
    if (wide) {
        code[14] = 0x48;
        code[15] = 0xcb;
    }
    OK(uc_mem_write(uc, CODE, code, sizeof(code)));
}

typedef struct {
    const char *name;
    uint8_t opcode;      /* 9a: CALL, ea: JMP */
    uint8_t type;        /* of the gate: 12, or 4 for one of 16 bits */
    uint8_t parameters;  /* that the gate copies */
    uint32_t offset;     /* to which the gate leads */
    uint8_t code_access; /* of the segment to which it leads */
    Segment stack;       /* of level 1 */
    uint32_t esp1;
    uint16_t task_limit;
    uint32_t user_limit; /* of the caller's stack segment */
    int vector;          /* 0: the code at TARGET runs */
    int slots;           /* that are written on the stack of level 1 */
} GateCase;

#define LIMITED(limit, access, flags) {0, limit, access, flags}
#define FLAT LIMITED(0xfffff, 0xb3, 0xc)

static const GateCase gate_cases[] = {
    {"CALL", 0x9a, 12, 0, TARGET, 0xbb, FLAT, 0x7900, 0x67, 0xffff, 0, 4},
    {"CALL with parameters", 0x9a, 12, 8, TARGET, 0xbb, FLAT, 0x7900, 0x67,
     0xffff, 0, 12},
    {"16-bit gate", 0x9a, 4, 3, TARGET, 0xbb, FLAT, 0x7900, 0x67, 0xffff, 0, 7},
    {"16-bit gate, garbage above the offset", 0x9a, 4, 0, 0x10000 + TARGET,
     0xbb, FLAT, 0x7900, 0x67, 0xffff, 0, 4},
    {"JMP to a segment that is not present", 0xea, 12, 0, TARGET, 0x3f, FLAT,
     0x7900, 0x67, 0xffff, 11, 0},
    {"stack not present", 0x9a, 12, 0, TARGET, 0xbb,
     LIMITED(0xfffff, 0x33, 0xc), 0x7900, 0x67, 0xffff, 12, 0},
    {"no room on the stack", 0x9a, 12, 0, TARGET, 0xbb,
     LIMITED(0x78fe, 0xb3, 4), 0x7900, 0x67, 0xffff, 12, 0},
    {"room to the last byte", 0x9a, 12, 0, TARGET, 0xbb,
     LIMITED(0x78ff, 0xb3, 4), 0x7900, 0x67, 0xffff, 0, 4},
    {"room for three", 0x9a, 12, 4, TARGET, 0xbb, LIMITED(0x78f3, 0xb7, 4),
     0x7900, 0x67, 0xffff, 12, 3},
    {"room for all but EIP", 0x9a, 12, 4, TARGET, 0xbb,
     LIMITED(0x78e3, 0xb7, 4), 0x7900, 0x67, 0xffff, 12, 7},
    {"a stack that wraps", 0x9a, 12, 0, TARGET, 0xbb, LIMITED(0x78ff, 0xb3, 4),
     8, 0x67, 0xffff, 12, 2},
    {"a 16-bit stack that wraps", 0x9a, 12, 0, TARGET, 0xbb,
     LIMITED(0xffff, 0xb3, 0), 0x10008, 0x67, 0xffff, 0, 4},
    {"parameters beyond the caller's limit", 0x9a, 12, 8, TARGET, 0xbb, FLAT,
     0x7900, 0x67, 0x700f, 12, 2},
    {"a TSS that ends behind SS1", 0x9a, 12, 0, TARGET, 0xbb, FLAT, 0x7900,
     0x11, 0xffff, 0, 4},
    {"a TSS that ends in SS1", 0x9a, 12, 0, TARGET, 0xbb, FLAT, 0x7900, 0x10,
     0xffff, 10, 0},
    {"a 16-bit stack with bit 21", 0x9a, 12, 2, TARGET, 0xbb,
     LIMITED(0xfffff, 0xb3, 0xa), 0x17900, 0x67, 0xffff, 0, 6},
    {"a 32-bit stack with bit 21", 0x9a, 12, 2, TARGET, 0xbb,
     LIMITED(0xfffff, 0xb3, 0xe), 0x17900, 0x67, 0xffff, 0, 6},
};

/* What the slots of the new stack hold, the first pushed first */
static void expected_slots(const GateCase *c, uint32_t slots[16])
{
    int n = 0, i;

    slots[n++] = DATA3;
    slots[n++] = USER_STACK;
    if (c->type == 12) {
        for (i = c->parameters - 1; i >= 0; i--) {
            slots[n++] = 0x01010101 * (i + 1);
        }
    } else {
        for (i = c->parameters - 1; i >= 0; i--) {
            slots[n++] = 0x0101 * (i / 2 + 1);
        }
    }
    slots[n++] = CODE3;
    slots[n++] = USER + 7;
    TEST_ASSERT(n <= 16);
}

/* A call of level 3 through a gate to level 1: whose stack is checked slot by
 * slot, while the parameters come from that of the caller. */
static void test_x86_call_gate(void)
{
    size_t i;
    int translate, k;

    for (i = 0; i < sizeof(gate_cases) / sizeof(*gate_cases); i++) {
        for (translate = 0; translate < 2; translate++) {
            const GateCase *c = &gate_cases[i];
            const uint8_t transfer[] = {c->opcode, 0, 0, 0, 0, GATE, 0};
            const Segment code = {0, 0xfffff, c->code_access, 0xc};
            const Segment user = {0, c->user_limit, 0xf3, 4};
            const uint32_t mask = c->stack.flags & 4 ? 0xffffffff : 0xffff;
            const int size = c->type == 12 ? 4 : 2;
            uc_engine *uc = setup(UC_MODE_32);
            uint32_t slots[16], esp;
            uc_x86_mmr task;
            Outcome out;

            put_descriptor(uc, CODE1, &code);
            put_descriptor(uc, DATA1, &c->stack);
            put_descriptor(uc, DATA3, &user);
            put_gate(uc, CODE1, c->offset, c->type, c->parameters);
            put_word(uc, TSS + 0xc, c->esp1);
            memset(&task, 0, sizeof(task));
            task.selector = TASK;
            task.base = TSS;
            task.limit = c->task_limit;
            task.flags = 0x8b00;
            OK(uc_reg_write(uc, UC_X86_REG_TR, &task));
            for (k = 0; k < 8; k++) {
                put_word(uc, USER_STACK + 4 * k, 0x01010101 * (k + 1));
            }
            enter_level3(uc, USER_STACK, false);
            OK(uc_mem_write(uc, USER, transfer, sizeof(transfer)));
            OK(uc_mem_write(uc, TARGET, arrive, sizeof(arrive)));
            out = run(uc, translate);
            if (c->vector) {
                TEST_CHECK(out.err == UC_ERR_OK && out.vector == c->vector &&
                           out.pc == USER && out.cs == CODE3 &&
                           out.ss == DATA3 && out.esp == USER_STACK);
            } else {
                esp = (c->esp1 - size * c->slots) & mask;
                TEST_CHECK(out.err == UC_ERR_OK && out.vector == 13 &&
                           out.pc == TARGET + 2 && out.eax == 9 &&
                           out.cs == CODE1 && out.ss == DATA1 &&
                           out.esp == esp);
            }
            TEST_MSG("%s, %s: %s, vector %d, eip %x esp %x cs %x ss %x al %x",
                     c->name, translate ? "translated" : "first run",
                     uc_strerror(out.err), out.vector, out.pc, out.esp, out.cs,
                     out.ss, out.eax);
            expected_slots(c, slots);
            for (k = 0; k < c->slots + 2; k++) {
                const uint32_t at = (c->esp1 - size * (k + 1)) & mask;
                uint32_t got = 0, want = 0xf4f4f4f4;

                if (at >= SIZE) {
                    break;
                }
                if (size == 2) {
                    want = 0xf4f4;
                }
                OK(uc_mem_read(uc, at, &got, size));
                if (k < c->slots) {
                    want = slots[k];
                }
                TEST_CHECK(got == want);
                TEST_MSG("%s, %s: slot %d is %x, not %x", c->name,
                         translate ? "translated" : "first run", k, got, want);
            }
            OK(uc_close(uc));
        }
    }
}

/* The parameters of a gate are read with the rights of the caller: not from a
 * page of the supervisor, and from a user page although SMAP is on. */
static void test_x86_gate_parameters_of_the_caller(void)
{
    static const uint8_t call[] = {0x9a, 0, 0, 0, 0, GATE, 0};
    const uint32_t directory = 0x10000, table = 0x11000, stack = 0xa000;
    int smap, translate, i;

    for (smap = 0; smap < 2; smap++) {
        for (translate = 0; translate < 2; translate++) {
            uc_engine *uc = setup(UC_MODE_32);
            const uint32_t cr4 = smap ? 1u << 21 : 0;
            uint32_t cr0, cr2 = 0, parameter = 0;
            Outcome out;

            put_gate(uc, CODE1, TARGET, 12, 4);
            enter_level3(uc, stack, false);
            OK(uc_mem_write(uc, USER, call, sizeof(call)));
            OK(uc_mem_write(uc, TARGET, arrive, sizeof(arrive)));
            for (i = 0; i < 4; i++) {
                put_word(uc, stack + 4 * i, i + 1);
            }
            /* The code of level 3 is in a user page. The page of its stack is
             * the supervisor's at first, and the only other one of the user
             * when SMAP is on. */
            put_word(uc, directory, table | 7);
            for (i = 0; i < SIZE / 0x1000; i++) {
                const bool user =
                    i == USER >> 12 || (smap && i == (int)(stack >> 12));

                put_word(uc, table + 4 * i, i << 12 | (user ? 7 : 3));
            }
            OK(uc_reg_write(uc, UC_X86_REG_CR4, &cr4));
            OK(uc_reg_write(uc, UC_X86_REG_CR3, &directory));
            OK(uc_reg_read(uc, UC_X86_REG_CR0, &cr0));
            cr0 |= 1u << 31;
            OK(uc_reg_write(uc, UC_X86_REG_CR0, &cr0));
            out = run(uc, translate);
            OK(uc_reg_read(uc, UC_X86_REG_CR2, &cr2));
            if (smap) {
                OK(uc_mem_read(uc, LEVEL1_STACK - 12, &parameter, 4));
                TEST_CHECK(out.err == UC_ERR_OK && out.vector == 13 &&
                           out.pc == TARGET + 2 && out.eax == 9 &&
                           parameter == 4);
            } else {
                TEST_CHECK(out.err == UC_ERR_OK && out.vector == 14 &&
                           out.pc == USER && out.esp == stack &&
                           cr2 == stack + 12);
            }
            TEST_MSG("%s, %s: %s, vector %d, eip %x esp %x cr2 %x, parameter "
                     "%x",
                     smap ? "SMAP" : "page of the supervisor",
                     translate ? "translated" : "first run",
                     uc_strerror(out.err), out.vector, out.pc, out.esp, cr2,
                     parameter);
            OK(uc_close(uc));
        }
    }
}

/* In 64-bit code SS may be null below level 3, and a gate makes it so. The
 * processor runs at the level all the same: reading CR0 is #GP(0). */
static void test_x86_64_level_with_null_ss(void)
{
    /* call far [6040] */
    static const uint8_t call[] = {0xff, 0x1c, 0x25, 0x40, 0x60, 0, 0};
    /* push 31; push 7900; push 29; push 3000; retfq: to level 1 without a
     * gate */
    static const uint8_t enter[] = {0x6a, DATA1, 0x68,  0,    0x79, 0,
                                    0,    0x6a,  CODE1, 0x68, 0,    0x30,
                                    0,    0,     0x48,  0xcb};
    static const struct {
        const char *name;
        uint8_t code[12];
        uint8_t size;
        uint32_t pc;
        uint32_t esp;
    } cases[] = {
        /* mov al, 9; mov ebx, ss; mov rcx, cr0 */
        {"behind a gate",
         {0xb0, 9, 0x8c, 0xd3, 0x0f, 0x20, 0xc1},
         7,
         TARGET + 4,
         LEVEL1_STACK - 32},
        /* mov bl, 1; mov ss, ebx; mov al, 9; mov rcx, cr0 */
        {"behind MOV SS",
         {0xb3, 1, 0x8e, 0xd3, 0xb0, 9, 0x0f, 0x20, 0xc1},
         9,
         TARGET + 6,
         LEVEL1_STACK},
    };
    size_t i;
    int translate;

    for (i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        for (translate = 0; translate < 2; translate++) {
            uc_engine *uc = setup(UC_MODE_64);
            Outcome out;

            if (i == 0) {
                put_gate(uc, CODE1, TARGET, 12, 0);
                enter_level3(uc, USER_STACK, true);
                OK(uc_mem_write(uc, USER, call, sizeof(call)));
                put_word(uc, 0x6040, 0);
                put_word(uc, 0x6044, GATE);
            } else {
                OK(uc_mem_write(uc, CODE, enter, sizeof(enter)));
            }
            OK(uc_mem_write(uc, TARGET, cases[i].code, cases[i].size));
            out = run(uc, translate);
            TEST_CHECK(out.err == UC_ERR_OK && out.vector == 13 &&
                       out.pc == cases[i].pc && out.eax == 9 && out.ebx == 1 &&
                       out.cs == CODE1 && out.ss == 1 &&
                       out.esp == cases[i].esp);
            TEST_MSG("%s, %s: %s, vector %d, rip %x rsp %x cs %x ss %x bl %x",
                     cases[i].name, translate ? "translated" : "first run",
                     uc_strerror(out.err), out.vector, out.pc, out.esp, out.cs,
                     out.ss, out.ebx);
            OK(uc_close(uc));
        }
    }
}

/* A null SS is no segment: 32-bit code that finds it has no stack. */
static void test_x86_null_ss_in_32bit_code(void)
{
    /* push 0; push 7f00; push 2; push 8; push 6000; iretq */
    static const uint8_t iret[] = {0x6a, 0, 0x68, 0, 0x7f, 0, 0, 0x6a, 2,
                                   0x6a, 8, 0x68, 0, 0x60, 0, 0, 0x48, 0xcf};
    /* push 50; push 3000; retfq */
    static const uint8_t leave[] = {0x6a, CODE0_32, 0x68, 0,   0x30,
                                    0,    0,        0x48, 0xcb};
    static const uint8_t push[] = {0x50};
    int translate;

    for (translate = 0; translate < 2; translate++) {
        uc_engine *uc = setup(UC_MODE_64);
        Outcome out;

        OK(uc_mem_write(uc, CODE, iret, sizeof(iret)));
        OK(uc_mem_write(uc, 0x6000, leave, sizeof(leave)));
        OK(uc_mem_write(uc, TARGET, push, sizeof(push)));
        out = run(uc, translate);
        TEST_CHECK(out.err == UC_ERR_OK && out.vector == 12 &&
                   out.pc == TARGET && out.ss == 0 && out.esp == 0x7f00);
        TEST_MSG("%s: %s, vector %d, eip %x esp %x ss %x",
                 translate ? "translated" : "first run", uc_strerror(out.err),
                 out.vector, out.pc, out.esp, out.ss);
        OK(uc_close(uc));
    }
}

/* Only level 0 returns to virtual-8086 mode. An IRETD of level 3 whose image
 * of the flags has VM set stays where it is. */
static void test_x86_iretd_with_vm_at_level3(void)
{
    static const uint8_t iretd[] = {0xcf};
    static const uint32_t frame[] = {TARGET, CODE3, 0x23202, 0x7100, DATA3,
                                     0,      0,     0,       0};
    int translate;

    for (translate = 0; translate < 2; translate++) {
        uc_engine *uc = setup(UC_MODE_32);
        Outcome out;

        enter_level3(uc, USER_STACK, false);
        OK(uc_mem_write(uc, USER, iretd, sizeof(iretd)));
        OK(uc_mem_write(uc, USER_STACK, frame, sizeof(frame)));
        OK(uc_mem_write(uc, TARGET, arrive, sizeof(arrive)));
        out = run(uc, translate);
        TEST_CHECK(out.err == UC_ERR_OK && out.vector == 13 &&
                   out.pc == TARGET + 2 && out.eax == 9 && out.cs == CODE3 &&
                   out.esp == USER_STACK + 12 && !(out.flags & 0x20000));
        TEST_MSG("%s: %s, vector %d, eip %x esp %x cs %x al %x, flags %x",
                 translate ? "translated" : "first run", uc_strerror(out.err),
                 out.vector, out.pc, out.esp, out.cs, out.eax, out.flags);
        OK(uc_close(uc));
    }
}

/* A stack segment that protected mode has left keeps its size in real-address
 * mode: IRET pops at ESP then, not at SP. */
static void test_x86_real_iret_on_a_32bit_stack(void)
{
    static const uint8_t code[] = {
        0x0f, 0x01,  0x16, 0xf0, 0x04,    /* lgdt [4f0] */
        0x0f, 0x20,  0xc0,                /* mov eax, cr0 */
        0x0c, 0x01,                       /* or al, 1 */
        0x0f, 0x22,  0xc0,                /* mov cr0, eax */
        0xbb, DATA0, 0,                   /* mov bx, 10 */
        0x8e, 0xd3,                       /* mov ss, bx */
        0x24, 0xfe,                       /* and al, fe */
        0x0f, 0x22,  0xc0,                /* mov cr0, eax */
        0x66, 0xbc,  0,    0x20, 1,    0, /* mov esp, 12000 */
        0xcf,                             /* iret */
    };
    static const uint8_t table[] = {TABLE_SIZE - 1, 0, GDT & 0xff,
                                    GDT >> 8,       0, 0};
    static const uint16_t frame[] = {TARGET, 0, 2},
                          other[] = {TARGET + 1, 0, 2};
    int translate;

    for (translate = 0; translate < 2; translate++) {
        uc_engine *uc = setup(UC_MODE_16);
        Outcome out;

        OK(uc_mem_write(uc, 0x4f0, table, sizeof(table)));
        OK(uc_mem_write(uc, CODE, code, sizeof(code)));
        OK(uc_mem_write(uc, 0x12000, frame, sizeof(frame)));
        OK(uc_mem_write(uc, 0x2000, other, sizeof(other)));
        OK(uc_mem_write(uc, TARGET, arrive, sizeof(arrive)));
        out = run(uc, translate);
        TEST_CHECK(out.err == UC_ERR_OK && out.vector == -1 &&
                   out.pc == TARGET + 3 && (out.eax & 0xff) == 9 &&
                   out.esp == 0x12006);
        TEST_MSG("%s: %s, vector %d, eip %x esp %x al %x",
                 translate ? "translated" : "first run", uc_strerror(out.err),
                 out.vector, out.pc, out.esp, out.eax);
        OK(uc_close(uc));
    }
}

/* Bit 21 of a descriptor makes a code segment one of 64-bit code. In that of
 * a stack segment, where the tables of some systems have it set, it means
 * nothing: far transfers push and pop where PUSH and POP do. */
static void test_x86_stack_segment_with_bit_21(void)
{
    /* mov esp, 17900; push 10; pop ss */
    static const uint8_t begin[] = {0xbc, 0, 0x79, 1, 0, 0x6a, DATA0, 0x17};
    static const struct {
        const char *name;
        uint8_t code[12];
        uint8_t size;
        uint32_t esp;
    } cases[] = {
        {"CALL", {0x9a, 0, 0x30, 0, 0, CODE0, 0}, 7, 0x178f8},
        {"RETF", {0x6a, CODE0, 0x68, 0, 0x30, 0, 0, 0xcb}, 8, 0x17900},
        {"IRET",
         {0x6a, 2, 0x6a, CODE0, 0x68, 0, 0x30, 0, 0, 0xcf},
         10,
         0x17900},
    };
    size_t i;
    int wide, translate;

    for (i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        for (wide = 0; wide < 2; wide++) {
            for (translate = 0; translate < 2; translate++) {
                const Segment stack = {0, 0xfffff, 0x93, wide ? 0xe : 0xa};
                const uint32_t top = wide ? 0x17900 : 0x7900;
                uc_engine *uc = setup(UC_MODE_32);
                uint32_t pushed[2] = {0, 0};
                Outcome out;

                put_descriptor(uc, DATA0, &stack);
                OK(uc_mem_write(uc, CODE, begin, sizeof(begin)));
                OK(uc_mem_write(uc, CODE + sizeof(begin), cases[i].code,
                                cases[i].size));
                OK(uc_mem_write(uc, TARGET, arrive, sizeof(arrive)));
                out = run(uc, translate);
                OK(uc_mem_read(uc, top - 8, pushed, sizeof(pushed)));
                /* the return address of the CALL */
                TEST_CHECK(
                    out.err == UC_ERR_OK && out.vector == -1 &&
                    out.pc == TARGET + 3 && out.eax == 9 &&
                    out.esp == cases[i].esp &&
                    (i || (pushed[0] == CODE + 15 && pushed[1] == CODE0)));
                TEST_MSG("%s, %d bits, %s: %s, vector %d, eip %x esp %x, on "
                         "the stack %x %x",
                         cases[i].name, wide ? 32 : 16,
                         translate ? "translated" : "first run",
                         uc_strerror(out.err), out.vector, out.pc, out.esp,
                         pushed[0], pushed[1]);
                OK(uc_close(uc));
            }
        }
    }
}

TEST_LIST = {
    {"test_x86_call_gate", test_x86_call_gate},
    {"test_x86_gate_parameters_of_the_caller",
     test_x86_gate_parameters_of_the_caller},
    {"test_x86_64_level_with_null_ss", test_x86_64_level_with_null_ss},
    {"test_x86_null_ss_in_32bit_code", test_x86_null_ss_in_32bit_code},
    {"test_x86_iretd_with_vm_at_level3", test_x86_iretd_with_vm_at_level3},
    {"test_x86_real_iret_on_a_32bit_stack",
     test_x86_real_iret_on_a_32bit_stack},
    {"test_x86_stack_segment_with_bit_21", test_x86_stack_segment_with_bit_21},
    {NULL, NULL}};
