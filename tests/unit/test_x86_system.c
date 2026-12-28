/* System-level behaviour of x86 processors that code meets in segments that
 * are not flat, and in mode switches. NeverD contributors, 2026-12-28.
 * Licensed under the same terms as the Unicorn unit tests.
 *
 * What the tables of cases expect, an Intel Core i9-13900H has answered in a
 * virtual machine. Each case runs twice: as the first run of its engine,
 * which can interpret instructions, and with an exit address that the code
 * does not reach, which has every instruction translated. */
#include "unicorn_test.h"
#include <string.h>

#define GDT 0x500
#define CODE 0x5000
#define STACK 0x8000
#define DATA 0x3000

/* the selectors, in the order of the descriptors that setup() writes */
#define FLAT_CODE 0x08
#define FLAT_DATA 0x10
#define CODE_6000 0x18    /* 32-bit code, offsets to 5fff */
#define CODE16_6000 0x20  /* 16-bit code, offsets to 5fff */
#define CODE_1000 0x28    /* 32-bit code at 1000, offsets to 4fff */
#define CODE_HIGH 0x30    /* 32-bit code at 40000000, offsets to ffffffff */
#define CODE64 0x38       /* 64-bit code */
#define CODE64_BASED 0x40 /* the same with a base of 1000, which is ignored */
#define DATA_SMALL 0x48   /* 32-bit data, offsets to 2fff */

static void descriptor(uint8_t *table, int selector, uint32_t base,
                       uint32_t limit, uint8_t access, uint8_t flags)
{
    uint8_t *d = table + selector;

    d[0] = (uint8_t)limit;
    d[1] = (uint8_t)(limit >> 8);
    d[2] = (uint8_t)base;
    d[3] = (uint8_t)(base >> 8);
    d[4] = (uint8_t)(base >> 16);
    d[5] = access;
    d[6] = (uint8_t)(flags << 4 | (limit >> 16 & 15));
    d[7] = (uint8_t)(base >> 24);
}

typedef struct {
    uc_err err;
    int vector; /* of an interrupt or exception, -1 without one */
    uint32_t pc, eax, ecx, esp;
} Outcome;

typedef struct {
    uint32_t eax, ecx, esp;
    uint64_t start;
} Start;

static void on_interrupt(uc_engine *uc, uint32_t vector, void *outcome)
{
    ((Outcome *)outcome)->vector = (int)vector;
    OK(uc_emu_stop(uc));
}

/* An engine with 128 KiB at 0 that hold HLT, the last page of the 32-bit
 * address space, and a descriptor table. */
static uc_engine *setup(uc_mode mode)
{
    uc_engine *uc;
    uc_x86_mmr gdtr;
    uint8_t table[0x50], halts[0x1000];
    int i;

    memset(table, 0, sizeof(table));
    descriptor(table, FLAT_CODE, 0, 0xfffff, 0x9b, 0xc);
    descriptor(table, FLAT_DATA, 0, 0xfffff, 0x93, 0xc);
    descriptor(table, CODE_6000, 0, 0x5fff, 0x9b, 4);
    descriptor(table, CODE16_6000, 0, 0x5fff, 0x9b, 0);
    descriptor(table, CODE_1000, 0x1000, 0x4fff, 0x9b, 4);
    descriptor(table, CODE_HIGH, 0x40000000, 0xfffff, 0x9b, 0xc);
    descriptor(table, CODE64, 0, 0xfffff, 0x9b, 0xa);
    descriptor(table, CODE64_BASED, 0x1000, 0xfffff, 0x9b, 0xa);
    descriptor(table, DATA_SMALL, 0, 0x2fff, 0x93, 4);
    memset(halts, 0xf4, sizeof(halts));
    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_mem_map(uc, 0, 0x20000, UC_PROT_ALL));
    for (i = 0; i < 0x20; i++) {
        OK(uc_mem_write(uc, i * 0x1000, halts, sizeof(halts)));
    }
    if (mode != UC_MODE_16) {
        OK(uc_mem_map(uc, 0xfffff000, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, 0xfffff000, halts, sizeof(halts)));
        OK(uc_mem_write(uc, GDT, table, sizeof(table)));
        memset(&gdtr, 0, sizeof(gdtr));
        gdtr.base = GDT;
        gdtr.limit = sizeof(table) - 1;
        OK(uc_reg_write(uc, UC_X86_REG_GDTR, &gdtr));
    }
    return uc;
}

static void set_segments(uc_engine *uc, uint16_t code, uint16_t data)
{
    static const int regs[] = {UC_X86_REG_SS, UC_X86_REG_DS, UC_X86_REG_ES};
    int i;

    OK(uc_reg_write(uc, UC_X86_REG_CS, &code));
    for (i = 0; i < 3; i++) {
        OK(uc_reg_write(uc, regs[i], &data));
    }
}

static Outcome run(uc_engine *uc, const Start *start, uint64_t until,
                   bool translate)
{
    const uint64_t unreachable = 0x7000000;
    const uint32_t flags = 2;
    Outcome out;
    uc_hook hook;

    memset(&out, 0, sizeof(out));
    out.vector = -1;
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &out, 1, 0));
    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &start->eax));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &start->ecx));
    OK(uc_reg_write(uc, UC_X86_REG_ESP, &start->esp));
    if (translate) {
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, until ? &until : &unreachable, 1));
    }
    out.err = uc_emu_start(uc, start->start, until ? until : unreachable, 0, 0);
    OK(uc_reg_read(uc, UC_X86_REG_EIP, &out.pc));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &out.eax));
    OK(uc_reg_read(uc, UC_X86_REG_ECX, &out.ecx));
    OK(uc_reg_read(uc, UC_X86_REG_ESP, &out.esp));
    OK(uc_hook_del(uc, hook));
    return out;
}

typedef struct {
    const char *name;
    uint16_t selector;
    uint16_t offset; /* of the code in its segment */
    uint8_t code[12];
    uint8_t size;
    int vector; /* -1: the code ends at HLT */
    uint32_t pc;
    uint32_t esp; /* less what it was */
    uint32_t ecx;
} CodeLimitCase;

/* A near branch to an offset beyond the limit of the code segment is #GP(0)
 * at the branch, which leaves the stack and the count as they were; an
 * instruction with a byte beyond it is #GP(0) at its own address. HLT is
 * everywhere, so that only the limit can tell these apart. */
static const CodeLimitCase code_limit_cases[] = {
#define NEXT(...) {__VA_ARGS__}, sizeof((uint8_t[]){__VA_ARGS__})
    {"JMP to 6000", CODE_6000, 0x5100, NEXT(0xe9, 0xfb, 0x0e, 0, 0), 13, 0x5100,
     0, 5},
    {"JMP to 5fff", CODE_6000, 0x5100, NEXT(0xe9, 0xfa, 0x0e, 0, 0), -1, 0x6000,
     0, 5},
    {"JC to 6000", CODE_6000, 0x5100, NEXT(0xf9, 0x0f, 0x82, 0xf9, 0x0e, 0, 0),
     13, 0x5101, 0, 5},
    {"JC, not taken", CODE_6000, 0x5100,
     NEXT(0xf8, 0x0f, 0x82, 0xf9, 0x0e, 0, 0), -1, 0x5108, 0, 5},
    {"CALL", CODE_6000, 0x5100, NEXT(0xe8, 0xfb, 0x0e, 0, 0), 13, 0x5100, 0, 5},
    {"JMP EAX", CODE_6000, 0x5100, NEXT(0xff, 0xe0), 13, 0x5100, 0, 5},
    {"CALL EAX", CODE_6000, 0x5100, NEXT(0xff, 0xd0), 13, 0x5100, 0, 5},
    {"JMP [mem]", CODE_6000, 0x5100, NEXT(0xff, 0x25, 0, 0x30, 0, 0), 13,
     0x5100, 0, 5},
    {"RET", CODE_6000, 0x5100, NEXT(0x68, 0, 0x60, 0, 0, 0xc3), 13, 0x5105, 4,
     5},
    {"RET 8", CODE_6000, 0x5100, NEXT(0x68, 0, 0x60, 0, 0, 0xc2, 8, 0), 13,
     0x5105, 4, 5},
    {"LOOP", CODE_6000, 0x5ff0, NEXT(0xe2, 0x1e), 13, 0x5ff0, 0, 5},
    {"JMP AX", CODE_6000, 0x5100, NEXT(0x66, 0xff, 0xe0), 13, 0x5100, 0, 5},
    {"16-bit JMP", CODE_6000, 0x5100, NEXT(0x66, 0xe9, 0xfc, 0x0e), 13, 0x5100,
     0, 5},
    {"16-bit CALL", CODE_6000, 0x5100, NEXT(0x66, 0xe8, 0xfc, 0x0e), 13, 0x5100,
     0, 5},
    {"16-bit RET", CODE_6000, 0x5100, NEXT(0x66, 0x68, 0, 0x60, 0x66, 0xc3), 13,
     0x5104, 2, 5},
    {"JMP in 16-bit code", CODE16_6000, 0x5100, NEXT(0xe9, 0xfd, 0x0e), 13,
     0x5100, 0, 5},
    {"32-bit JMP in 16-bit code", CODE16_6000, 0x5100,
     NEXT(0x66, 0xe9, 0, 0, 1, 0), 13, 0x5100, 0, 5},
    {"32-bit RET in 16-bit code", CODE16_6000, 0x5100,
     NEXT(0x66, 0x68, 0, 0, 1, 0, 0x66, 0xc3), 13, 0x5106, 4, 5},
    {"JMP to base + 5000", CODE_1000, 0x4100, NEXT(0xe9, 0xfb, 0x0e, 0, 0), 13,
     0x4100, 0, 5},
    {"JMP to base + 4fff", CODE_1000, 0x4100, NEXT(0xe9, 0xfa, 0x0e, 0, 0), -1,
     0x5000, 0, 5},
    {"code to the limit", CODE_6000, 0x5ffe, NEXT(0x90, 0x90), 13, 0x6000, 0,
     5},
    {"MOV EAX, imm across the limit", CODE_6000, 0x5ffe,
     NEXT(0xb8, 0x11, 0x22, 0x33, 0x44), 13, 0x5ffe, 0, 5},
    {"UD2 across the limit", CODE_6000, 0x5fff, NEXT(0x0f, 0x0b), 13, 0x5fff, 0,
     5},
    {"HLT at the limit", CODE_6000, 0x5fff, NEXT(0xf4), -1, 0x6000, 0, 5},
    {"JC at the limit, not taken", CODE_6000, 0x5ffd, NEXT(0xf8, 0x72, 0x80),
     13, 0x6000, 0, 5},
};

static void test_x86_code_limit(void)
{
    const uint32_t target = 0x6000;
    size_t i;
    int translate;

    for (i = 0; i < sizeof(code_limit_cases) / sizeof(*code_limit_cases); i++) {
        for (translate = 0; translate < 2; translate++) {
            const CodeLimitCase *c = &code_limit_cases[i];
            const Start start = {0x6000, 5, STACK, c->offset};
            const uint32_t base = c->selector == CODE_1000 ? 0x1000 : 0;
            uc_engine *uc = setup(UC_MODE_32);
            Outcome out;

            OK(uc_mem_write(uc, base + c->offset, c->code, c->size));
            OK(uc_mem_write(uc, DATA, &target, sizeof(target)));
            set_segments(uc, c->selector, FLAT_DATA);
            out = run(uc, &start, 0, translate);
            TEST_CHECK(out.err == UC_ERR_OK && out.vector == c->vector &&
                       out.pc == c->pc && out.esp == STACK - c->esp &&
                       out.ecx == c->ecx && out.eax == 0x6000);
            TEST_MSG("%s, %s: %s, vector %d, eip %x esp %x ecx %x eax %x",
                     c->name, translate ? "translated" : "first run",
                     uc_strerror(out.err), out.vector, out.pc, out.esp, out.ecx,
                     out.eax);
            OK(uc_close(uc));
        }
    }
}

/* Behind the limit there need not be any memory, and the run can end there:
 * an exit address comes before the fault. */
static void test_x86_code_limit_without_memory(void)
{
    static const uint8_t code[] = {0x90, 0x90};
    const Start start = {0, 0, STACK, 0x5ffe};
    int translate, ends;

    for (ends = 0; ends < 2; ends++) {
        for (translate = 0; translate < 2; translate++) {
            uc_engine *uc = setup(UC_MODE_32);
            Outcome out;

            OK(uc_mem_write(uc, 0x5ffe, code, sizeof(code)));
            OK(uc_mem_unmap(uc, 0x6000, 0x1000));
            set_segments(uc, CODE_6000, FLAT_DATA);
            out = run(uc, &start, ends ? 0x6000 : 0, translate);
            TEST_CHECK(out.err == UC_ERR_OK && out.pc == 0x6000 &&
                       out.vector == (ends ? -1 : 13));
            TEST_MSG("%s, %s: %s, vector %d, eip %x",
                     ends ? "the run ends at the limit" : "goes on",
                     translate ? "translated" : "first run",
                     uc_strerror(out.err), out.vector, out.pc);
            OK(uc_close(uc));
        }
    }
}

/* A request for a block behind the limit tells so, and leaves the engine as it
 * was. */
static void test_x86_request_behind_code_limit(void)
{
    static const uint8_t code[] = {0x40, 0xf4};
    const Start start = {1, 0, STACK, 0x5000};
    uc_engine *uc = setup(UC_MODE_32);
    Outcome out;
    uc_tb tb;

    OK(uc_mem_write(uc, 0x5000, code, sizeof(code)));
    set_segments(uc, CODE_6000, FLAT_DATA);
    uc_assert_err(UC_ERR_EXCEPTION, uc_ctl_request_cache(uc, 0x6000, &tb));
    OK(uc_ctl_request_cache(uc, 0x5000, &tb));
    TEST_CHECK(tb.pc == 0x5000 && tb.icount == 2);
    out = run(uc, &start, 0, false);
    TEST_CHECK(out.err == UC_ERR_OK && out.vector == -1 && out.eax == 2 &&
               out.pc == 0x5002);
    uc_assert_err(UC_ERR_EXCEPTION, uc_ctl_request_cache(uc, 0x6000, &tb));
    OK(uc_close(uc));
}

/* A CALL finds out whether it can push the return address before it looks
 * at the limit of the code segment. */
static void test_x86_call_faults_of_the_stack_first(void)
{
    static const uint8_t direct[] = {0xe8, 0xfb, 0x0e, 0, 0};
    static const uint8_t indirect[] = {0xff, 0xd0};
    int translate, form;

    for (form = 0; form < 4; form++) {
        for (translate = 0; translate < 2; translate++) {
            /* the slot crosses the end of the stack segment, or not */
            const uint32_t esp = form & 2 ? 0x3002 : 0x3000;
            const Start start = {0x6000, 0, esp, 0x5100};
            const uint8_t *code = form & 1 ? indirect : direct;
            uc_engine *uc = setup(UC_MODE_32);
            Outcome out;

            OK(uc_mem_write(uc, 0x5100, code,
                            form & 1 ? sizeof(indirect) : sizeof(direct)));
            set_segments(uc, CODE_6000, DATA_SMALL);
            out = run(uc, &start, 0, translate);
            TEST_CHECK(out.err == UC_ERR_OK && out.pc == 0x5100 &&
                       out.esp == esp && out.vector == (form & 2 ? 12 : 13));
            TEST_MSG("form %d, %s: %s, vector %d, eip %x, esp %x", form,
                     translate ? "translated" : "first run",
                     uc_strerror(out.err), out.vector, out.pc, out.esp);
            OK(uc_close(uc));
        }
    }
}

typedef struct {
    const char *name;
    uint8_t code[16];
    uint8_t size;
    int vector;
    uint32_t pc;
    uint32_t esp; /* less what it was */
} RealCase;

/* In real-address mode a far transfer leaves the limit of CS as it is, 64
 * KiB here, and an offset beyond it is #GP(0) with nothing changed. */
static const RealCase real_cases[] = {
    {"JMP 0:10000", NEXT(0x66, 0xea, 0, 0, 1, 0, 0, 0), 13, 0x5000, 0},
    {"JMP 0:ffff", NEXT(0x66, 0xea, 0xff, 0xff, 0, 0, 0, 0), -1, 0x10000, 0},
    {"JMP [mem]", NEXT(0x66, 0xff, 0x2e, 0, 0x30), 13, 0x5000, 0},
    {"CALL 0:10000", NEXT(0x66, 0x9a, 0, 0, 1, 0, 0, 0), 13, 0x5000, 0},
    {"CALL [mem]", NEXT(0x66, 0xff, 0x1e, 0, 0x30), 13, 0x5000, 0},
    {"RETF", NEXT(0x66, 0x6a, 0, 0x66, 0x68, 0, 0, 1, 0, 0x66, 0xcb), 13,
     0x5009, 8},
    {"IRET",
     NEXT(0x66, 0x6a, 2, 0x66, 0x6a, 0, 0x66, 0x68, 0, 0, 1, 0, 0x66, 0xcf), 13,
     0x500c, 12},
};

static void test_x86_real_far_limit(void)
{
    static const uint8_t target[] = {0, 0, 1, 0, 0, 0};
    const Start start = {0, 0, STACK, CODE};
    size_t i;
    int translate;

    for (i = 0; i < sizeof(real_cases) / sizeof(*real_cases); i++) {
        for (translate = 0; translate < 2; translate++) {
            const RealCase *c = &real_cases[i];
            uc_engine *uc = setup(UC_MODE_16);
            uint16_t cs = 0xffff;
            Outcome out;

            OK(uc_mem_write(uc, CODE, c->code, c->size));
            OK(uc_mem_write(uc, DATA, target, sizeof(target)));
            out = run(uc, &start, 0, translate);
            OK(uc_reg_read(uc, UC_X86_REG_CS, &cs));
            TEST_CHECK(out.err == UC_ERR_OK && out.vector == c->vector &&
                       out.pc == c->pc && out.esp == STACK - c->esp && !cs);
            TEST_MSG("%s, %s: %s, vector %d, eip %x esp %x cs %x", c->name,
                     translate ? "translated" : "first run",
                     uc_strerror(out.err), out.vector, out.pc, out.esp, cs);
            OK(uc_close(uc));
        }
    }
}

/* What a CALL whose target lies beyond the limit leaves below the stack
 * pointer. A far one in real-address mode has written its return address.
 * Of the near ones processors differ: this is what the manual says. */
static void test_x86_call_beyond_limit_leaves(void)
{
    static const uint8_t near_call[] = {0xe8, 0xfb, 0x0f, 0, 0}; /* to 6000 */
    static const uint8_t far_call[] = {0x66, 0x9a, 0, 0, 1, 0, 0, 0};
    static const uint8_t untouched[] = {0xf4, 0xf4, 0xf4, 0xf4,
                                        0xf4, 0xf4, 0xf4, 0xf4};
    static const uint8_t address[] = {0x08, 0x50, 0, 0, 0, 0, 0, 0};
    const Start start = {0, 0, STACK, CODE};
    int real, translate;

    for (real = 0; real < 2; real++) {
        for (translate = 0; translate < 2; translate++) {
            uc_engine *uc = setup(real ? UC_MODE_16 : UC_MODE_32);
            uint8_t left[8];
            Outcome out;

            if (real) {
                OK(uc_mem_write(uc, CODE, far_call, sizeof(far_call)));
            } else {
                OK(uc_mem_write(uc, CODE, near_call, sizeof(near_call)));
                set_segments(uc, CODE_6000, FLAT_DATA);
            }
            out = run(uc, &start, 0, translate);
            OK(uc_mem_read(uc, STACK - 8, left, sizeof(left)));
            TEST_CHECK(out.err == UC_ERR_OK && out.vector == 13 &&
                       out.pc == CODE && out.esp == STACK &&
                       !memcmp(left, real ? address : untouched, 8));
            TEST_MSG(
                "%s call, %s: %s, vector %d, eip %x esp %x, left "
                "%02x %02x %02x %02x %02x %02x %02x %02x",
                real ? "far" : "near", translate ? "translated" : "first run",
                uc_strerror(out.err), out.vector, out.pc, out.esp, left[0],
                left[1], left[2], left[3], left[4], left[5], left[6], left[7]);
            OK(uc_close(uc));
        }
    }
}

/* Code does not run on past the last offset of its segment either. */
static void test_x86_real_code_ends(void)
{
    static const uint8_t code[] = {0x90, 0x90, 0x40, 0xf4};
    const Start start = {0, 0, STACK, 0xfffe};
    int translate;

    for (translate = 0; translate < 2; translate++) {
        uc_engine *uc = setup(UC_MODE_16);
        Outcome out;

        OK(uc_mem_write(uc, 0xfffe, code, sizeof(code)));
        out = run(uc, &start, 0, translate);
        TEST_CHECK(out.err == UC_ERR_OK && out.vector == 13 &&
                   out.pc == 0x10000 && out.eax == 0);
        TEST_MSG("%s: %s, vector %d, eip %x, eax %x",
                 translate ? "translated" : "first run", uc_strerror(out.err),
                 out.vector, out.pc, out.eax);
        OK(uc_close(uc));
    }
}

typedef struct {
    const char *name;
    uint16_t selector;
    uint32_t offset;
    uint32_t linear;
    uint8_t code[8];
    uint8_t size;
    uint32_t pc;
    uint32_t eax;
} WrapCase;

/* Outside 64-bit code a linear address has 32 bits: base and offset add up
 * around the end, and so do the bytes of an instruction. */
static const WrapCase wrap_cases[] = {
    {"base + offset", CODE_HIGH, 0xc0005000, 0x5000, NEXT(0xb0, 1, 0xf4),
     0xc0005003, 1},
    {"a branch there", CODE_HIGH, 0xc0005000, 0x5000,
     NEXT(0xeb, 2, 0xf4, 0xf4, 0xb0, 2, 0xf4), 0xc0005007, 2},
    {"an instruction", CODE_HIGH, 0xbffffffe, 0xfffffffe,
     NEXT(0xb8, 0x11, 0x22, 0x33, 0x44, 0xf4), 0xc0000004, 0x44332211},
    {"two instructions", CODE_HIGH, 0xbffffffe, 0xfffffffe,
     NEXT(0xb0, 3, 0xb4, 1, 0xf4), 0xc0000003, 0x103},
    {"a flat instruction", FLAT_CODE, 0xfffffffe, 0xfffffffe,
     NEXT(0xb8, 0x11, 0x22, 0x33, 0x44, 0xf4), 4, 0x44332211},
    {"two flat instructions", FLAT_CODE, 0xfffffffe, 0xfffffffe,
     NEXT(0xb0, 3, 0xb4, 1, 0xf4), 3, 0x103},
    {"a flat branch", FLAT_CODE, 0xfffffffe, 0xfffffffe,
     NEXT(0xeb, 1, 0xf4, 0xb0, 4, 0xf4), 4, 4},
};

static void write_wrapped(uc_engine *uc, uint32_t at, const uint8_t *code,
                          size_t size)
{
    size_t i;

    for (i = 0; i < size; i++) {
        OK(uc_mem_write(uc, (uint32_t)(at + i), code + i, 1));
    }
}

static void test_x86_code_wraps(void)
{
    size_t i;
    int translate, compat;

    for (i = 0; i < sizeof(wrap_cases) / sizeof(*wrap_cases); i++) {
        for (compat = 0; compat < 2; compat++) {
            for (translate = 0; translate < 2; translate++) {
                const WrapCase *c = &wrap_cases[i];
                uc_engine *uc = setup(compat ? UC_MODE_64 : UC_MODE_32);
                Start start = {0, 0, STACK, c->offset};
                Outcome out;

                write_wrapped(uc, c->linear, c->code, c->size);
                if (compat) {
                    /* push selector; mov ecx, offset; push rcx; xor ecx,
                     * ecx; retfq */
                    uint8_t enter[] = {0x6a, 0,    0xb9, 0,    0,    0,
                                       0,    0x51, 0x31, 0xc9, 0x48, 0xcb};

                    enter[1] = (uint8_t)c->selector;
                    memcpy(enter + 3, &c->offset, 4);
                    OK(uc_mem_write(uc, 0x7000, enter, sizeof(enter)));
                    start.start = 0x7000;
                } else {
                    set_segments(uc, c->selector, FLAT_DATA);
                }
                out = run(uc, &start, 0, translate);
                TEST_CHECK(out.err == UC_ERR_OK && out.vector == -1 &&
                           out.pc == c->pc && out.eax == c->eax);
                TEST_MSG("%s, %s, %s: %s, vector %d, eip %x eax %x", c->name,
                         compat ? "compatibility mode" : "protected mode",
                         translate ? "translated" : "first run",
                         uc_strerror(out.err), out.vector, out.pc, out.eax);
                OK(uc_close(uc));
            }
        }
    }
}

/* 64-bit code has no base and no limit, whatever its descriptor says. */
static void test_x86_code_base_64(void)
{
    /* push 40; push 5000; retfq */
    static const uint8_t enter[] = {0x6a, CODE64_BASED, 0x68, 0, 0x50, 0,
                                    0,    0x48,         0xcb};
    /* mov eax, [rip + ffa]; hlt */
    static const uint8_t code[] = {0x8b, 0x05, 0xfa, 0x0f, 0, 0, 0xf4};
    static const uint32_t near_data = 0x1111, far_data = 0x2222;
    const Start start = {0, 0, STACK, 0x7000};
    int translate;

    for (translate = 0; translate < 2; translate++) {
        uc_engine *uc = setup(UC_MODE_64);
        Outcome out;

        OK(uc_mem_write(uc, 0x7000, enter, sizeof(enter)));
        OK(uc_mem_write(uc, 0x5000, code, sizeof(code)));
        OK(uc_mem_write(uc, 0x6000, &near_data, 4));
        OK(uc_mem_write(uc, 0x7100, &far_data, 4));
        out = run(uc, &start, 0, translate);
        TEST_CHECK(out.err == UC_ERR_OK && out.vector == -1 &&
                   out.pc == 0x5007 && out.eax == near_data);
        TEST_MSG("%s: %s, vector %d, eip %x eax %x",
                 translate ? "translated" : "first run", uc_strerror(out.err),
                 out.vector, out.pc, out.eax);
        OK(uc_close(uc));
    }
}

/* What 64-bit code leaves in the upper half of a register is no part of an
 * offset that 32-bit code takes from it. */
static void test_x86_compatibility_register_jump(void)
{
    /* mov rax, 100005100; push 8; push 5000; retfq */
    static const uint8_t enter[] = {0x48, 0xb8, 0, 0x51, 0,         0,    1,
                                    0,    0,    0, 0x6a, FLAT_CODE, 0x68, 0,
                                    0x50, 0,    0, 0x48, 0xcb};
    static const uint8_t jump[] = {0xff, 0xe0}, call[] = {0xff, 0xd0};
    static const uint8_t target[] = {0xb1, 7, 0xf4}; /* mov cl, 7; hlt */
    const Start start = {0, 0, STACK, 0x7000};
    int form, translate;

    for (form = 0; form < 2; form++) {
        for (translate = 0; translate < 2; translate++) {
            uc_engine *uc = setup(UC_MODE_64);
            Outcome out;

            OK(uc_mem_write(uc, 0x7000, enter, sizeof(enter)));
            OK(uc_mem_write(uc, 0x5000, form ? call : jump, sizeof(jump)));
            OK(uc_mem_write(uc, 0x5100, target, sizeof(target)));
            out = run(uc, &start, 0, translate);
            TEST_CHECK(out.err == UC_ERR_OK && out.vector == -1 &&
                       out.pc == 0x5103 && out.ecx == 7);
            TEST_MSG("%s, %s: %s, vector %d, eip %x ecx %x",
                     form ? "CALL EAX" : "JMP EAX",
                     translate ? "translated" : "first run",
                     uc_strerror(out.err), out.vector, out.pc, out.ecx);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {
    {"test_x86_code_limit", test_x86_code_limit},
    {"test_x86_code_limit_without_memory", test_x86_code_limit_without_memory},
    {"test_x86_request_behind_code_limit", test_x86_request_behind_code_limit},
    {"test_x86_call_faults_of_the_stack_first",
     test_x86_call_faults_of_the_stack_first},
    {"test_x86_real_far_limit", test_x86_real_far_limit},
    {"test_x86_call_beyond_limit_leaves", test_x86_call_beyond_limit_leaves},
    {"test_x86_real_code_ends", test_x86_real_code_ends},
    {"test_x86_code_wraps", test_x86_code_wraps},
    {"test_x86_code_base_64", test_x86_code_base_64},
    {"test_x86_compatibility_register_jump",
     test_x86_compatibility_register_jump},
    {NULL, NULL}};
