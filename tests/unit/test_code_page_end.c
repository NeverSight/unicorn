/* Original tests of code at the end of a page, NeverD contributors,
 * 2026-12-27. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The targets whose instructions differ in length, but x86, which has a test
 * of its own. A program is in the middle of a page once, and once across the
 * end of one. Nothing but its address may tell the two apart. The pages that
 * are mapped are large enough for every target. */
enum {
    Middle = 0x102000,
    PageEnd = 0x208000,
    PageSize = 0x4000,
    Data = 0x300000,
};

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

struct insn {
    unsigned char size;
    const char *bytes;
};

struct target {
    const char *name;
    uc_arch arch;
    uc_mode mode;
    int model;
    int thumb; /* what the start address has in bit 0 */
    int pc;
    int counter;      /* the register that STEP adds one to */
    int pointer;      /* the one that has the address of the data */
    struct insn step; /* the shortest one, which changes only the counter */
    int registers[8];
    struct insn insns[16];
};

static const struct target targets[] = {
    {"m68k",
     UC_ARCH_M68K,
     UC_MODE_BIG_ENDIAN,
     UC_CPU_M68K_M68020,
     0,
     UC_M68K_REG_PC,
     UC_M68K_REG_D7,
     UC_M68K_REG_A0,
     {2, "\x52\x87"}, /* addq.l #1,d7 */
     {UC_M68K_REG_D1, UC_M68K_REG_D2, UC_M68K_REG_D3, UC_M68K_REG_D4,
      UC_M68K_REG_D6, UC_M68K_REG_D7, UC_M68K_REG_A1, UC_M68K_REG_SR},
     {
         {2, "\xd4\x81"},                         /* add.l d1,d2 */
         {2, "\x26\x10"},                         /* move.l (a0),d3 */
         {4, "\x21\x41\x00\x10"},                 /* move.l d1,16(a0) */
         {6, "\x06\x84\x12\x34\x56\x78"},         /* addi.l #x,d4 */
         {8, "\x2c\x30\x59\x22\x00\x04\x00\x08"}, /* move.l ([4,a0,d5],8),d6 */
         /* move.l ([4,a0],8),([4,a0],12) with long displacements */
         {22, "\x21\xb0\x01\x73\x00\x00\x00\x04\x00\x00\x00\x08"
              "\x01\x73\x00\x00\x00\x04\x00\x00\x00\x0c"},
         {4, "\x66\x00\x00\x02"},         /* bne.w to the next one */
         {2, "\xd5\x81"},                 /* addx.l d1,d2 */
         {2, "\x57\xc7"},                 /* seq d7 */
         {2, "\x42\xc4"},                 /* move.w ccr,d4 */
         {6, "\x48\xe8\x00\x0e\x00\x20"}, /* movem.l d1-d3,32(a0) */
         {4, "\x43\xe9\x00\x04"},         /* lea 4(a1),a1 */
     }},
    {"thumb",
     UC_ARCH_ARM,
     UC_MODE_THUMB,
     UC_CPU_ARM_CORTEX_A15,
     1,
     UC_ARM_REG_PC,
     UC_ARM_REG_R7,
     UC_ARM_REG_R5,
     {2, "\x01\x37"}, /* adds r7,#1 */
     {UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4,
      UC_ARM_REG_R7, UC_ARM_REG_SP, UC_ARM_REG_CPSR},
     {
         {4, "\x01\xeb\x02\x00"}, /* add.w r0,r1,r2 */
         {4, "\x41\xf2\x34\x23"}, /* movw r3,#0x1234 */
         {4, "\xd5\xf8\x04\x40"}, /* ldr.w r4,[r5,#4] */
         {2, "\x00\xbf"},         /* nop */
         {2, "\xc9\x18"},         /* adds r1,r1,r3 */
         {2, "\xaa\x68"},         /* ldr r2,[r5,#8] */
     }},
    {"riscv64",
     UC_ARCH_RISCV,
     UC_MODE_RISCV64,
     UC_CPU_RISCV64_BASE64,
     0,
     UC_RISCV_REG_PC,
     UC_RISCV_REG_A5,
     UC_RISCV_REG_A2,
     {2, "\x85\x07"}, /* c.addi a5,1 */
     {UC_RISCV_REG_A0, UC_RISCV_REG_A1, UC_RISCV_REG_A3, UC_RISCV_REG_A4,
      UC_RISCV_REG_A5, UC_RISCV_REG_A2, UC_RISCV_REG_SP, UC_RISCV_REG_RA},
     {
         {4, "\x13\x05\x15\x00"}, /* addi a0,a0,1 */
         {4, "\x83\x35\x86\x00"}, /* ld a1,8(a2) */
         {2, "\x01\x00"},         /* c.nop */
         {2, "\xbe\x96"},         /* c.add a3,a5 */
         {4, "\x37\x57\x34\x12"}, /* lui a4,0x12345 */
         {2, "\x18\x6a"},         /* c.ld a4,16(a2) */
     }},
    {"s390x",
     UC_ARCH_S390X,
     UC_MODE_BIG_ENDIAN,
     UC_CPU_S390X_MAX,
     0,
     UC_S390X_REG_PC,
     UC_S390X_REG_R7,
     UC_S390X_REG_R4,
     {4, "\xa7\x7b\x00\x01"}, /* aghi %r7,1 */
     {UC_S390X_REG_R1, UC_S390X_REG_R2, UC_S390X_REG_R3, UC_S390X_REG_R5,
      UC_S390X_REG_R7, UC_S390X_REG_R6, UC_S390X_REG_R8, UC_S390X_REG_R9},
     {
         {2, "\x1a\x12"},                 /* ar %r1,%r2 */
         {4, "\xb9\x08\x00\x21"},         /* agr %r2,%r1 */
         {6, "\xe3\x30\x40\x08\x00\x04"}, /* lg %r3,8(%r4) */
         {6, "\xc0\x5f\x12\x34\x56\x78"}, /* llilf %r5,0x12345678 */
         {6, "\xeb\x01\x40\x10\x00\x7a"}, /* agsi 16(%r4),1 */
         {2, "\x1e\x15"},                 /* alr %r1,%r5 */
     }},
    {"micromips",
     UC_ARCH_MIPS,
     UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
     UC_CPU_MIPS32_M14K,
     1,
     UC_MIPS_REG_PC,
     UC_MIPS_REG_2,
     UC_MIPS_REG_4,
     {2, "\x4c\x42"}, /* addiu $2,$2,1 */
     {UC_MIPS_REG_2, UC_MIPS_REG_3, UC_MIPS_REG_5, UC_MIPS_REG_6, UC_MIPS_REG_7,
      UC_MIPS_REG_8, UC_MIPS_REG_9, UC_MIPS_REG_29},
     {
         {4, "\xfc\x64\x00\x04"}, /* lw $3,4($4) */
         {4, "\x41\xa5\x12\x34"}, /* lui $5,0x1234 */
         {2, "\x0c\xc2"},         /* move $6,$2 */
         {4, "\x00\x45\x2b\x10"}, /* xor $5,$5,$2 */
         {2, "\x0c\x00"},         /* nop */
         {4, "\x33\xbd\xff\xf8"}, /* addiu $29,$29,-8 */
     }},
    {"tricore",
     UC_ARCH_TRICORE,
     UC_MODE_LITTLE_ENDIAN,
     UC_CPU_TRICORE_TC27X,
     0,
     UC_TRICORE_REG_PC,
     UC_TRICORE_REG_D1,
     UC_TRICORE_REG_A2,
     {2, "\xc2\x11"}, /* add d1,#1 */
     {UC_TRICORE_REG_D0, UC_TRICORE_REG_D1, UC_TRICORE_REG_D2,
      UC_TRICORE_REG_D3, UC_TRICORE_REG_D4, UC_TRICORE_REG_D5,
      UC_TRICORE_REG_D6, UC_TRICORE_REG_D7},
     {
         {4, "\x1b\x10\x00\x00"}, /* addi d0,d0,#1 */
         {2, "\x42\x10"},         /* add d0,d1 */
         {2, "\x00\x00"},         /* nop */
         {4, "\x1b\x01\x01\x20"}, /* addi d2,d1,#16 */
     }},
};

struct state {
    uint64_t regs[8];
    uint8_t data[0x60];
};

/* What a hook was told of, with addresses from the program's start. */
struct trace {
    uint64_t begin;
    unsigned length;
    uint64_t entries[200];
};

static void note(uc_engine *uc, uint64_t address, uint32_t size,
                 void *user_data)
{
    struct trace *trace = user_data;

    TEST_ASSERT(trace->length < LENGTH(trace->entries));
    trace->entries[trace->length++] = (address - trace->begin) << 8 | size;
}

static uint32_t next_random(uint32_t *seed)
{
    *seed = *seed * 1664525 + 1013904223;
    return *seed >> 8;
}

/* An engine with the data in place, and the page or pages of code at BEGIN. */
static uc_engine *open_engine(const struct target *t, uint64_t begin,
                              unsigned size)
{
    /* The address at 4 is one of the data, in either byte order. */
    static const uint8_t pointer[] = {0, 0x30, 0, 0x40};
    const uint64_t page = begin & ~(uint64_t)(PageSize - 1);
    uint64_t address = Data;
    uc_engine *uc;

    OK(uc_open(t->arch, t->mode, &uc));
    OK(uc_ctl_set_cpu_model(uc, t->model));
    OK(uc_mem_map(uc, page, size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, PageSize, UC_PROT_READ | UC_PROT_WRITE));
    for (unsigned i = 0; i < 0x60; i++) {
        const uint8_t byte = 3 + 7 * i;

        OK(uc_mem_write(uc, Data + i, &byte, 1));
    }
    OK(uc_mem_write(uc, Data + 4, pointer, sizeof(pointer)));
    OK(uc_reg_write(uc, t->pointer, &address));
    return uc;
}

static unsigned insn_count(const struct target *t)
{
    unsigned count = 0;

    while (count < LENGTH(t->insns) && t->insns[count].size) {
        count++;
    }
    return count;
}

static void read_state(uc_engine *uc, const struct target *t,
                       struct state *state)
{
    memset(state, 0, sizeof(*state));
    for (unsigned i = 0; i < LENGTH(t->registers); i++) {
        OK(uc_reg_read(uc, t->registers[i], &state->regs[i]));
    }
    OK(uc_mem_read(uc, Data, state->data, sizeof(state->data)));
}

/* Random programs, plain, under a code hook, with a limit and step by step. */
static void test_code_page_end_programs(void)
{
    enum { Plain, CodeHook, Counted, Stepped, Kinds };

    for (unsigned n = 0; n < LENGTH(targets); n++) {
        const struct target *t = &targets[n];
        uint32_t seed = 20261227 + n;

        if (!uc_arch_supported(t->arch)) {
            continue;
        }
        for (int program = 0; program < 100; program++) {
            const int kind = program % Kinds;
            static struct trace traces[2];
            struct state states[2];
            uint8_t code[80];
            unsigned size = 0, count = 0, before;

            while (size < 40) {
                const unsigned i = next_random(&seed) % (insn_count(t) + 1);
                const struct insn *insn = i ? &t->insns[i - 1] : &t->step;

                memcpy(code + size, insn->bytes, insn->size);
                size += insn->size;
                count++;
            }
            before = 2 + 2 * (next_random(&seed) % (size / 2));
            for (int place = 0; place < 2; place++) {
                const uint64_t begin = place ? PageEnd - before : Middle;
                uc_engine *uc = open_engine(t, begin, 2 * PageSize);
                uint64_t pc = begin;
                uc_hook hook;

                traces[place].begin = begin;
                traces[place].length = 0;
                OK(uc_mem_write(uc, begin, code, size));
                if (kind == CodeHook) {
                    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, note,
                                   &traces[place], 1, 0));
                }
                if (kind == Counted) {
                    OK(uc_emu_start(uc, begin | t->thumb, 0x3ffff0, 0, count));
                } else if (kind == Stepped) {
                    for (unsigned i = 0; i < count; i++) {
                        OK(uc_emu_start(uc, pc | t->thumb, 0x3ffff0, 0, 1));
                        OK(uc_reg_read(uc, t->pc, &pc));
                    }
                } else {
                    /* Once more with the blocks of the first run. */
                    OK(uc_emu_start(uc, begin | t->thumb, begin + size, 0, 0));
                    OK(uc_emu_start(uc, begin | t->thumb, begin + size, 0, 0));
                }
                OK(uc_reg_read(uc, t->pc, &pc));
                TEST_CHECK((pc & ~(uint64_t)1) == begin + size);
                TEST_MSG("%s, program %d of kind %d: it ends at 0x%" PRIx64
                         ", not at 0x%" PRIx64,
                         t->name, program, kind, pc, begin + size);
                read_state(uc, t, &states[place]);
                OK(uc_close(uc));
            }
            TEST_CHECK(!memcmp(&states[0], &states[1], sizeof(states[0])));
            TEST_MSG("%s, program %d of kind %d with %u of %u bytes in the "
                     "first page",
                     t->name, program, kind, before, size);
            TEST_CHECK(traces[0].length == traces[1].length &&
                       !memcmp(traces[0].entries, traces[1].entries,
                               traces[0].length * sizeof(uint64_t)));
            TEST_MSG("hooks of %s, program %d with %u of %u bytes in the "
                     "first page",
                     t->name, program, before, size);
        }
    }
}

/* Every instruction with each number of its half words in a page that the
 * next one is missing behind: what is in front of it has run, and nothing of
 * it. With all of them there it runs. */
static void test_code_page_end_faults(void)
{
    for (unsigned n = 0; n < LENGTH(targets); n++) {
        const struct target *t = &targets[n];

        if (!uc_arch_supported(t->arch)) {
            continue;
        }
        for (unsigned i = 0; i < insn_count(t); i++) {
            const struct insn *insn = &t->insns[i];

            for (unsigned head = 0; head <= insn->size; head += 2) {
                const uint64_t at = PageEnd - head;
                const uint64_t begin = at - 3 * t->step.size;
                uc_engine *uc = open_engine(t, begin, PageSize);
                uint64_t counter = 0, pc = 0;

                for (int k = 0; k < 3; k++) {
                    OK(uc_mem_write(uc, begin + k * t->step.size, t->step.bytes,
                                    t->step.size));
                }
                OK(uc_mem_write(uc, at, insn->bytes, head));
                uc_assert_err(
                    head == insn->size ? UC_ERR_OK : UC_ERR_FETCH_UNMAPPED,
                    uc_emu_start(uc, begin | t->thumb, at + insn->size, 0, 0));
                OK(uc_reg_read(uc, t->pc, &pc));
                OK(uc_reg_read(uc, t->counter, &counter));
                pc &= ~(uint64_t)1;
                TEST_CHECK(head == insn->size ? pc == PageEnd
                                              : pc == at && counter == 3);
                TEST_MSG("%s, instruction %u with %u bytes: pc 0x%" PRIx64
                         ", counter %" PRIu64,
                         t->name, i, head, pc, counter);
                OK(uc_close(uc));
            }
        }
    }
}

/* The blocks that a hook is told of: they end where the page does, or in front
 * of the instruction that goes on in the next one, which is a block alone. */
static void test_code_page_end_blocks(void)
{
    for (unsigned n = 0; n < LENGTH(targets); n++) {
        const struct target *t = &targets[n];

        if (!uc_arch_supported(t->arch)) {
            continue;
        }
        for (unsigned i = 0; i < insn_count(t); i++) {
            const struct insn *insn = &t->insns[i];
            const unsigned step = t->step.size;

            if (t->arch == UC_ARCH_M68K && insn->bytes[0] == '\x66') {
                continue; /* a branch ends its block */
            }
            for (unsigned head = 0; head <= insn->size; head += 2) {
                const uint64_t begin = PageEnd - head - 3 * step;
                const unsigned size = 4 * step + insn->size;
                const unsigned front = 3 * step, behind = front + insn->size;
                const bool crosses = head && head < insn->size;
                const uint64_t cut = head == insn->size ? behind : front;
                static struct trace trace;
                uc_engine *uc = open_engine(t, begin, 2 * PageSize);
                uc_hook hook;

                trace.begin = begin;
                trace.length = 0;
                for (unsigned at = 0; at < size;) {
                    const bool own = at == front;
                    const struct insn *next = own ? insn : &t->step;

                    OK(uc_mem_write(uc, begin + at, next->bytes, next->size));
                    at += next->size;
                }
                OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, note, &trace, 1, 0));
                OK(uc_emu_start(uc, begin | t->thumb, begin + size, 0, 0));
                TEST_CHECK(
                    trace.entries[0] == cut &&
                    (crosses
                         ? trace.length == 3 &&
                               trace.entries[1] == (front << 8 | insn->size) &&
                               trace.entries[2] == (behind << 8 | step)
                         : trace.length == 2 &&
                               trace.entries[1] == (cut << 8 | (size - cut))));
                TEST_MSG("%s, instruction %u with %u bytes in the first page: "
                         "%u blocks, the first of %u bytes",
                         t->name, i, head, trace.length,
                         (unsigned)trace.entries[0]);
                OK(uc_close(uc));
            }
        }
    }
}

TEST_LIST = {{"test_code_page_end_programs", test_code_page_end_programs},
             {"test_code_page_end_faults", test_code_page_end_faults},
             {"test_code_page_end_blocks", test_code_page_end_blocks},
             {NULL, NULL}};
