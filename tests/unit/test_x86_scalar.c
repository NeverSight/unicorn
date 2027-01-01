/* SPDX-License-Identifier: GPL-2.0-or-later
 * Exercise the same scalar programs with and without instrumentation.
 */
/* Modified by NeverD contributors, 2026-12-30: overlapping batch IDs. */
/* Modified by NeverD contributors, 2026-12-31: portable scalar inputs. */
/* Modified by NeverD contributors, 2026-12-31: MMX views and batch ordering. */
/* Modified by NeverD contributors, 2026-12-31: batch size ordering. */
/* Modified by NeverD contributors, 2026-12-31: ordered vector and dword batches. */
/* Modified by NeverD contributors, 2026-12-31: mixed GPR batches. */
/* Modified by NeverD contributors, 2026-12-31: shift dependencies in loops. */
/* Modified by NeverD contributors, 2026-12-31: live register views. */
/* Modified by NeverD contributors, 2026-12-31: countdown operands. */
/* Modified by NeverD contributors, 2026-12-31: loop re-entry and short blocks. */
/* Modified by NeverD contributors, 2026-12-31: increasing loop sums. */
/* Modified by NeverD contributors, 2027-01-01: scalar operand decoding. */
/* Modified by NeverD contributors, 2027-01-01: packed x86 register runs. */
/* Modified by NeverD contributors, 2027-01-01: x87 metadata views. */
/* Modified by NeverD contributors, 2027-01-01: signed low-part adds. */
/* Modified by NeverD contributors, 2027-01-01: shared comparison flags. */
#include "test_x86_lanes.h"

enum { Code = 0x1000, Page = 0x1000, Data = 0x4000, RegisterCount = 16 };

static uint64_t read_reg(uc_engine *uc, int reg, bool wide)
{
    if (wide) {
        uint64_t value = 0;
        OK(uc_reg_read(uc, reg, &value));
        return value;
    }
    uint32_t value = 0;
    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_reg(uc_engine *uc, int reg, uint64_t value, bool wide)
{
    const uint32_t low = (uint32_t)value;

    OK(uc_reg_write(uc, reg, wide ? (const void *)&value : &low));
}

static void unreachable_block(uc_engine *uc, uint64_t pc, uint32_t size,
                              void *opaque)
{
    TEST_CHECK(false);
}

static uint32_t next_value(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

static size_t append_instruction(uint8_t *out, uint32_t *state, bool wide,
                                 bool keep_counter, bool extended)
{
    static const uint8_t binary[] = {0x01, 0x03, 0x09, 0x0b, 0x21,
                                     0x23, 0x29, 0x2b, 0x31, 0x33,
                                     0x39, 0x3b, 0x85, 0x89, 0x8b};
    static const uint8_t groups[] = {0, 1, 4, 5, 6, 7};
    uint32_t bits = next_value(state) >> 8;
    if (keep_counter && (bits & 7) == 1) {
        bits ^= 1; /* ECX is reserved for the loop latch. */
    }
    unsigned reg = bits & 7;
    size_t n = 0;
    if (wide && (bits & 0x40))
        out[n++] = 0x40 | ((bits >> 8) & 15);
    switch ((bits >> 12) % (extended ? 11 : 6)) {
    case 0:
    case 1:
        if (keep_counter && ((bits >> 3) & 7) == 1) {
            bits ^= 8;
        }
        out[n++] = binary[(bits >> 16) % sizeof(binary)];
        out[n++] = 0xc0 | (bits & 63);
        break;
    case 2:
        out[n++] = 0x83;
        out[n++] = 0xc0 | (groups[(bits >> 16) % sizeof(groups)] << 3) | reg;
        out[n++] = bits >> 16;
        break;
    case 3:
        out[n++] = 0xc1;
        out[n++] = 0xc0 | (bits & 15);
        out[n++] = bits >> 16;
        break;
    case 4:
        out[n++] = 0xff;
        out[n++] = 0xc0 | (bits & 15);
        break;
    case 6:
    case 7:
        /* Non-destructive signed multiply. Exercise both immediate sizes. */
        out[n++] = bits & 8 ? 0x69 : 0x6b;
        out[n++] = 0xc0 | (reg << 3) | ((bits >> 4) & 7);
        for (unsigned i = 0; i < (bits & 8 ? 4 : 1); ++i)
            out[n++] = next_value(state) >> 24;
        break;
    case 8:
        out[n++] = 0x0f;
        out[n++] = 0xaf;
        out[n++] = 0xc0 | (reg << 3) | ((bits >> 4) & 7);
        break;
    case 9:
        out[n++] = 0x8d; /* lea reg,[base+index*scale+disp8] */
        out[n++] = 0x44 | (reg << 3);
        out[n++] = bits >> 5;
        out[n++] = bits >> 16;
        break;
    case 10: {
        static const uint8_t shifts[] = {4, 5, 7};
        out[n++] = bits & 8 ? 0xd1 : 0xc1;
        out[n++] = 0xc0 | (shifts[(bits >> 5) % 3] << 3) | reg;
        if (!(bits & 8))
            out[n++] = bits >> 16;
        break;
    }
    default:
        out[n++] = 0x81;
        out[n++] = 0xc0 | (groups[(bits >> 16) % sizeof(groups)] << 3) | reg;
        for (unsigned i = 0; i < 4; i++)
            out[n++] = next_value(state) >> 24;
        break;
    }
    return n;
}

struct instruction_trace {
    struct {
        uint32_t pc, size, flags;
    } steps[64];
    unsigned count;
};

static void trace_flags(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    struct instruction_trace *trace = opaque;
    unsigned index = trace->count++;
    TEST_ASSERT(index < sizeof(trace->steps) / sizeof(trace->steps[0]));
    trace->steps[index].pc = pc;
    trace->steps[index].size = size;
    trace->steps[index].flags = read_reg(uc, UC_X86_REG_EFLAGS, false);
}

static const int regs32[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX,
                             UC_X86_REG_EBX, UC_X86_REG_ESP, UC_X86_REG_EBP,
                             UC_X86_REG_ESI, UC_X86_REG_EDI};
static const int regs64[] = {
    UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX,
    UC_X86_REG_RSP, UC_X86_REG_RBP, UC_X86_REG_RSI, UC_X86_REG_RDI,
    UC_X86_REG_R8,  UC_X86_REG_R9,  UC_X86_REG_R10, UC_X86_REG_R11,
    UC_X86_REG_R12, UC_X86_REG_R13, UC_X86_REG_R14, UC_X86_REG_R15};

static void differential(bool wide, bool loop, bool traced)
{
    struct instruction_trace traces[2] = {0};
    const int *regs = wide ? regs64 : regs32;
    int pc = wide ? UC_X86_REG_RIP : UC_X86_REG_EIP;
    unsigned nr = wide ? RegisterCount : RegisterCount / 2;
    uint32_t seed = 314159;
    uc_engine *cpu[2];
    uc_hook hook;
    for (unsigned i = 0; i < 2; i++) {
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &cpu[i]));
        OK(uc_mem_map(cpu[i], Code, 2 * Page, UC_PROT_ALL));
    }
    if (traced) {
        for (unsigned i = 0; i < 2; ++i) {
            OK(uc_hook_add(cpu[i], &hook, UC_HOOK_CODE, trace_flags,
                           &traces[i], 1, 0));
        }
    }
    /* An out-of-range observer keeps the second engine on the translator. */
    OK(uc_hook_add(cpu[1], &hook, UC_HOOK_BLOCK, unreachable_block, NULL, Data,
                   Data));
    unsigned samples = loop ? 768 : 512;
    for (unsigned sample = 0; sample < samples; ++sample) {
        bool extended = sample >= 256;
        uint8_t code[512];
        bool short_run = !loop && sample % 4 == 3;
        uint64_t start = loop || short_run ? Code :
                         Code + Page - 1 - (sample % 32);
        size_t n = 0;
        unsigned length = 1 + sample % (loop || short_run ? 12 : 53);
        if (loop && (sample & 4)) {
            /* Select one register operation from varying flags. Exercise
             * near and short branches with the same fallthrough length. */
            switch ((sample >> 3) & 3) {
            case 0:
                code[n++] = 0xf6;
                code[n++] = 0xc3; /* test bl,imm8 */
                code[n++] = next_value(&seed) >> 24;
                break;
            case 1:
                code[n++] = 0x39;
                code[n++] = 0xc2; /* cmp edx,eax */
                break;
            case 2:
                code[n++] = 0x85;
                code[n++] = 0xda; /* test edx,ebx */
                break;
            default:
                code[n++] = 0x83;
                code[n++] = 0xf8;
                code[n++] = 1; /* cmp eax,1 */
                break;
            }
            bool near_branch = sample & 32;
            if (near_branch) {
                code[n++] = 0x0f;
            }
            /* Keep the original JE/JNE set, then exercise every condition
             * with all four preceding flag producers and both encodings. */
            unsigned cc = sample < 256 ? 4 + (sample & 1) :
                                          ((sample >> 4) & 12) | (sample & 3);
            code[n++] = (near_branch ? 0x80 : 0x70) + cc;
            size_t displacement = n;
            memset(code + n, 0, 4);
            n += near_branch ? 4 : 1;
            size_t skipped =
                append_instruction(code + n, &seed, wide, true, extended);
            code[displacement] = (uint8_t)skipped;
            n += skipped;
        }
        if (loop) {
            /* add eax,-1 provides a carry input even in a loop of INCs. */
            code[n++] = 0x83;
            code[n++] = 0xc0;
            code[n++] = 0xff;
        }
        for (unsigned i = 0; i < length; ++i)
            n += append_instruction(code + n, &seed, wide, loop, extended);
        if (loop) {
            if (wide && (sample & 1))
                code[n++] = 0x48;
            if (sample & 2) {
                code[n++] = 0x83; /* sub (e|r)cx,1 */
                code[n++] = 0xe9;
                code[n++] = 1;
            } else {
                code[n++] = 0xff; /* dec (e|r)cx */
                code[n++] = 0xc9;
            }
            code[n++] = 0x75;
            code[n] = (uint8_t)(0 - (n + 1));
            ++n;
        }
        for (unsigned r = 0; r < nr; ++r) {
            uint64_t high = next_value(&seed);
            uint32_t low = next_value(&seed);
            uint64_t full = (high << 32) | low;
            if (loop && r == 1) {
                low = 32 + sample;
                full = (sample & 1) ? low : (high << 32) | low;
            }
            for (unsigned i = 0; i < 2; i++) {
                if (wide) {
                    OK(uc_reg_write(cpu[i], regs[r], &full));
                } else {
                    OK(uc_reg_write(cpu[i], regs[r], &low));
                }
            }
        }
        uint32_t flags = (next_value(&seed) & 0x8d5) | 2;
        size_t limit = loop || short_run || traced ? 0
                       : sample % 3 == 0 ? 1
                       : sample % 3 == 1 ? length / 2
                                         : 0;
        if (loop && sample >= 512) {
            /* Exercise prefixes, exact back edges and partial final trips. */
            limit = 1 + (next_value(&seed) >> 8) % ((length + 3) * 640);
        }
        for (unsigned i = 0; i < 2; i++) {
            traces[i].count = 0;
            OK(uc_reg_write(cpu[i], UC_X86_REG_EFLAGS, &flags));
            OK(uc_ctl_flush_tb(cpu[i]));
            OK(uc_mem_write(cpu[i], start, code, n));
            /* A block hook alone no longer forces a one-instruction step
             * through TCG. An empty explicit exit list does. */
            if (i == 1 && limit == 1) {
                OK(uc_ctl_exits_enable(cpu[i]));
            }
            OK(uc_emu_start(cpu[i], start, start + n, 0, limit));
            if (i == 1 && limit == 1) {
                OK(uc_ctl_exits_disable(cpu[i]));
            }
            if (short_run) {
                /* Compare cold, decoded and repeatedly reused prefixes. */
                unsigned repeat = traced ? 2 : 24;
                for (unsigned j = 0; j < repeat; ++j) {
                    size_t budget = !traced && (j & 1) ? length : 0;
                    OK(uc_emu_start(cpu[i], start, start + n, 0, budget));
                }
            }
        }
        if (traced) {
            TEST_CHECK(traces[0].count == length * (short_run ? 3 : 1));
            TEST_CHECK(traces[0].count == traces[1].count);
            for (unsigned i = 0; i < traces[0].count; ++i) {
                TEST_CHECK(!memcmp(&traces[0].steps[i], &traces[1].steps[i],
                                   sizeof(traces[0].steps[i])));
                TEST_MSG("sample %u, insn %u, flags %x/%x", sample, i,
                         traces[0].steps[i].flags, traces[1].steps[i].flags);
            }
        }
        for (unsigned r = 0; r < nr + 2; ++r) {
            int reg = r < nr ? regs[r] : r == nr ? pc : UC_X86_REG_EFLAGS;
            uint64_t a = read_reg(cpu[0], reg, wide && r <= nr);
            uint64_t b = read_reg(cpu[1], reg, wide && r <= nr);
            TEST_CHECK(a == b);
            TEST_MSG("sample %u, reg %d, got %llx and %llx", sample, reg,
                     (unsigned long long)a, (unsigned long long)b);
        }
    }
    OK(uc_close(cpu[0]));
    OK(uc_close(cpu[1]));
}

/* The virtual TLB supplies instruction bytes only. Reuse each site after
 * changing its encoding, both with and without a live block observer. */
static void test_virtual_steps(void)
{
    uint32_t seed = 391;
    for (unsigned wide = 0; wide < 2; ++wide) {
        uc_engine *cpu[2];
        struct instruction_trace traces[2] = {0};
        uc_hook hook;
        for (unsigned j = 0; j < 2; ++j) {
            OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &cpu[j]));
            OK(uc_ctl_tlb_mode(cpu[j], UC_TLB_VIRTUAL));
            OK(uc_mem_map(cpu[j], Code, Page, UC_PROT_ALL));
        }
        OK(uc_ctl_exits_enable(cpu[1]));
        for (unsigned i = 0; i < 512; ++i) {
            uint8_t code[16];
            unsigned length = append_instruction(code, &seed, wide, false, true);
            uint32_t flags = (next_value(&seed) & 0x8d5) | 2;
            for (unsigned j = 0; j < 2; ++j) {
                if (i == 256) {
                    OK(uc_hook_add(cpu[j], &hook, UC_HOOK_BLOCK, trace_flags,
                                   &traces[j], 1, 0));
                }
                traces[j].count = 0;
                OK(uc_reg_write(cpu[j], UC_X86_REG_EFLAGS, &flags));
                OK(uc_mem_write(cpu[j], Code, code, length));
                for (unsigned n = 0; n < 3; ++n) {
                    OK(uc_emu_start(cpu[j], Code, 0, 0, 1));
                    TEST_CHECK(read_reg(cpu[j], UC_X86_REG_EIP, false) ==
                               Code + length);
                }
            }
            TEST_CHECK(traces[0].count == (i < 256 ? 0 : 3));
            TEST_CHECK(traces[1].count == traces[0].count);
            TEST_CHECK(!memcmp(traces[0].steps, traces[1].steps,
                               traces[0].count * sizeof(traces[0].steps[0])));
            TEST_CHECK(read_reg(cpu[0], UC_X86_REG_EFLAGS, false) ==
                       read_reg(cpu[1], UC_X86_REG_EFLAGS, false));
            unsigned nr = wide ? RegisterCount : RegisterCount / 2;
            for (unsigned r = 0; r < nr; ++r) {
                int reg = wide ? regs64[r] : regs32[r];
                TEST_CHECK(read_reg(cpu[0], reg, wide) ==
                           read_reg(cpu[1], reg, wide));
                TEST_MSG("wide=%u sample=%u reg=%d", wide, i, reg);
            }
        }
        OK(uc_close(cpu[0]));
        OK(uc_close(cpu[1]));
    }
}

static void test_traced_matrix(void)
{
    differential(false, false, true);
    differential(true, false, true);
}

/* Cover every embedded GPR number with and without REX.W. A 32-bit
 * BSWAP in long mode clears the upper half, including for R8D..R15D.
 * The second instruction makes the same code eligible for a short prefix. */
static void test_bswap(void)
{
    for (unsigned mode = 0; mode < 3; ++mode) {
        bool long_mode = mode != 0, wide = mode == 2;
        unsigned nr = long_mode ? RegisterCount : RegisterCount / 2;
        const int *regs = long_mode ? regs64 : regs32;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_X86, long_mode ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        for (unsigned r = 0; r < nr; ++r) {
            uint8_t code[8];
            unsigned n = 0;
            if (wide || r >= 8) {
                code[n++] = 0x40 | (wide ? 8 : 0) | (r >> 3);
            }
            code[n++] = 0x0f;
            code[n++] = 0xc8 + (r & 7);
            unsigned one = n;
            if (long_mode) {
                code[n++] = 0x48;
            }
            code[n++] = 0x89;
            code[n++] = 0xc0; /* mov (r/e)ax,(r/e)ax */
            OK(uc_mem_write(uc, Code, code, n));
            for (unsigned run = 0; run < 21; ++run) {
                uint64_t v = UINT64_C(0x0123456789abcdef);
                uint32_t low = v, flags = 0x8d7;
                uint64_t expected = wide ? UINT64_C(0xefcdab8967452301)
                                         : UINT64_C(0xefcdab89);
                if (long_mode) {
                    OK(uc_reg_write(uc, regs[r], &v));
                } else {
                    OK(uc_reg_write(uc, regs[r], &low));
                }
                OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
                OK(uc_emu_start(uc, Code, Code + n, 0, run == 0));
                TEST_CHECK(read_reg(uc, regs[r], long_mode) == expected);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) ==
                           Code + (run ? n : one));
                TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5)
                           == 0x8d5);
            }
        }
        OK(uc_close(uc));
    }
}

static void test_scalar32(void)
{
    differential(false, false, false);
}

static void test_scalar64(void)
{
    differential(true, false, false);
}

static void test_loops32(void)
{
    differential(false, true, false);
}

static void test_loops64(void)
{
    differential(true, true, false);
}

/* The first engine can optimize the loop. An out-of-range block observer
 * keeps the second one on TCG, including for instruction budgets. */
static void ascending_loop(bool long_mode, bool wide, bool immediate,
                           bool moving_limit, uint8_t branch)
{
    uint8_t code[32];
    unsigned n = 0;
    uc_engine *engines[2];
    uc_hook hook;
    const int regs[] = {
        long_mode ? UC_X86_REG_RAX : UC_X86_REG_EAX,
        long_mode ? UC_X86_REG_RBX : UC_X86_REG_EBX,
        long_mode ? UC_X86_REG_RCX : UC_X86_REG_ECX,
        long_mode ? UC_X86_REG_RIP : UC_X86_REG_EIP,
        UC_X86_REG_EFLAGS,
    };
    /* Read RBX before the first 32-bit increment clears its high half. */
    if (long_mode)
        code[n++] = 0x48;
    code[n++] = 0x01; /* add (r/e)ax, (r/e)bx */
    code[n++] = 0xd8;
    if (moving_limit) {
        code[n++] = 0xff; /* dec ecx: no invariant upper bound */
        code[n++] = 0xc9;
    }
    if (wide)
        code[n++] = 0x48;
    if (immediate) {
        code[n++] = 0x83; /* add (r/e)bx,1 */
        code[n++] = 0xc3;
        code[n++] = 1;
    } else {
        code[n++] = 0xff; /* inc (r/e)bx */
        code[n++] = 0xc3;
    }
    if (wide)
        code[n++] = 0x48;
    if (immediate) {
        code[n++] = 0x83; /* cmp (r/e)bx,-1 */
        code[n++] = 0xfb;
        code[n++] = 0xff;
    } else {
        /* JA/JG encode the same bound with reversed CMP operands. */
        code[n++] = 0x39;
        code[n++] = branch == 0x77 || branch == 0x7f ? 0xd9 : 0xcb;
    }
    code[n++] = branch;
    code[n] = (uint8_t)(0 - (n + 1));
    ++n;

    for (unsigned r = 0; r < 2; ++r) {
        OK(uc_open(UC_ARCH_X86, long_mode ? UC_MODE_64 : UC_MODE_32,
                   &engines[r]));
        OK(uc_mem_map(engines[r], Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(engines[r], Code, code, n));
    }
    OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block, NULL,
                   Data, Data));

    const unsigned budgets[] = {0, 1, 7, 32, 33, 34, 35, 36, 63, 128, 0};
    for (unsigned i = 0; i < sizeof(budgets) / sizeof(budgets[0]); ++i) {
        uint64_t limit = immediate ? UINT64_MAX : 40 + i * 2;
        if (!immediate && (branch == 0x72 || branch == 0x77) && i != 7) {
            limit += 200;
        }
        if (!immediate && (branch == 0x7c || branch == 0x7f) && i == 7) {
            /* A small modular distance, but a positive starting count
             * already exceeds the negative signed limit. */
            limit = (wide ? UINT64_C(1) << 63 : UINT64_C(1) << 31) + 32;
        }
        uint64_t start = moving_limit ? 0 : limit - (i == 10 ? 3 : 96);
        if (branch != 0x75 && i == 6 && !moving_limit) {
            start = limit;
        }
        if (!wide) {
            start = (uint32_t)start | UINT64_C(0x1234567800000000);
            limit = (uint32_t)limit | UINT64_C(0x7654321000000000);
        }
        const uint64_t values[] = {17, start, limit};
        for (unsigned r = 0; r < 2; ++r) {
            uc_engine *uc = engines[r];
            for (unsigned j = 0; j < 3; ++j) {
                uint32_t lo = values[j];
                if (long_mode)
                    OK(uc_reg_write(uc, regs[j], &values[j]));
                else
                    OK(uc_reg_write(uc, regs[j], &lo));
            }
            OK(uc_emu_start(uc, Code, Code + n, 0, budgets[i]));
        }
        for (unsigned j = 0; j < sizeof(regs) / sizeof(regs[0]); ++j) {
            bool full = long_mode && regs[j] != UC_X86_REG_EFLAGS;
            uint64_t a = read_reg(engines[0], regs[j], full);
            uint64_t b = read_reg(engines[1], regs[j], full);
            TEST_CHECK(a == b);
            TEST_MSG("wide=%d imm=%d moving=%d run=%u reg=%d", wide, immediate,
                     moving_limit, i, regs[j]);
        }
    }
    OK(uc_close(engines[0]));
    OK(uc_close(engines[1]));
}

static void test_ascending_loops(void)
{
    /* JNZ, JB, JL, JA, JG. Compare a warm accelerated loop with the
     * instrumented translator, including stops between INC, CMP and Jcc. */
    const uint8_t branches[] = {0x75, 0x72, 0x7c, 0x77, 0x7f};
    for (unsigned i = 0; i < sizeof(branches); ++i) {
        uint8_t jcc = branches[i];
        for (unsigned m = 0; m < 2; ++m) {
            ascending_loop(m, false, false, false, jcc);
            ascending_loop(m, false, false, true, jcc);
            if (jcc != 0x77 && jcc != 0x7f) {
                ascending_loop(m, false, true, false, jcc);
            }
        }
        ascending_loop(true, true, false, false, jcc);
        if (jcc != 0x77 && jcc != 0x7f) {
            ascending_loop(true, true, true, false, jcc);
        }
    }
}

static void test_descending_bounds(void)
{
    /* ADD EAX,1 followed by DEC ECX or SUB ECX,1 and JG or JA.
     * DEC preserves ADD's carry. With JA the first trip can be the last
     * even for a large positive count. */
    const uint8_t programs[][8] = {
        {0x83, 0xc0, 1, 0xff, 0xc9, 0x7f, 0xf9},
        {0x83, 0xc0, 1, 0x83, 0xe9, 1, 0x7f, 0xf8},
        {0x83, 0xc0, 1, 0x83, 0xe9, 1, 0x77, 0xf8},
        {0x83, 0xc0, 1, 0xff, 0xc9, 0x77, 0xf9},
    };
    const uint32_t inputs[] = {80, 0, 1, 7, 8, 9, 163, UINT32_MAX,
                               UINT32_C(0x80000000), 97};
    const int ids[] = {UC_X86_REG_EIP, UC_X86_REG_EAX, UC_X86_REG_ECX,
                       UC_X86_REG_EFLAGS};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *cpu[2];
        uc_hook hook;
        for (unsigned r = 0; r < 2; ++r) {
            OK(uc_open(UC_ARCH_X86, modes[m], &cpu[r]));
            OK(uc_mem_map(cpu[r], Code, Page, UC_PROT_ALL));
        }
        OK(uc_hook_add(cpu[1], &hook, UC_HOOK_BLOCK, unreachable_block, NULL,
                       Data, Data));
        for (unsigned j = 0; j < 4; ++j) {
            unsigned length = j == 0 || j == 3 ? 7 : 8;
            for (unsigned r = 0; r < 2; ++r) {
                OK(uc_mem_write(cpu[r], Code, programs[j], length));
            }
            for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
                uint32_t a = i ? 17 : UINT32_MAX;
                bool wraps = inputs[i] > INT32_MAX || (!inputs[i] && j == 3);
                size_t budget = wraps ? 63 : i == 6 ? 68 : 0;
                for (unsigned r = 0; r < 2; ++r) {
                    OK(uc_reg_write(cpu[r], UC_X86_REG_EAX, &a));
                    OK(uc_reg_write(cpu[r], UC_X86_REG_ECX, &inputs[i]));
                    OK(uc_emu_start(cpu[r], Code, Code + length, 0, budget));
                }
                for (unsigned k = 0; k < sizeof(ids) / sizeof(ids[0]); ++k) {
                    TEST_CHECK(read_reg(cpu[0], ids[k], false) ==
                               read_reg(cpu[1], ids[k], false));
                    TEST_MSG("mode=%u program=%u input=%u reg=%d", m, j, i,
                             ids[k]);
                }
            }
        }
        OK(uc_close(cpu[0]));
        OK(uc_close(cpu[1]));
    }
}

/* Compare pointer increments and unrolled indexes with ordinary TCG.
 * Start just before a page boundary, with the last pair split across it.
 * Only the second engine has a block observer. */
static void strided_loop(bool wide, bool indexed)
{
    const uint8_t pointer32[] = {
        0x03, 0x07,             /* add eax,[edi] */
        0x83, 0xc7, 4,          /* add edi,4 */
        0x89, 0x47, 0xfc,       /* mov [edi-4],eax */
        0x39, 0xf9, 0x75, 0xf4, /* cmp ecx,edi / jne */
    };
    const uint8_t pointer64[] = {
        0x03, 0x07, 0x48, 0x83, 0xc7, 4, 0x89, 0x47, 0xfc,
        0x48, 0x39, 0xf9, 0x75, 0xf2,
    };
    const uint8_t pair[] = {
        0x03, 0x04, 0x9f, 0x89, 0x04, 0x9f,       /* add/store [edi+ebx*4] */
        0x03, 0x44, 0x9f, 4, 0x89, 0x44, 0x9f, 4, /* next dword */
        0x83, 0xc3, 2, 0x39, 0xcb, 0x75, 0xeb,    /* add ebx,2 / cmp / jne */
    };
    const uint8_t *code = indexed ? pair : wide ? pointer64 : pointer32;
    unsigned n = indexed ? sizeof(pair) : wide ? sizeof(pointer64)
                                              : sizeof(pointer32);
    const int regs[] = {
        wide ? UC_X86_REG_RAX : UC_X86_REG_EAX,
        wide ? UC_X86_REG_RBX : UC_X86_REG_EBX,
        wide ? UC_X86_REG_RCX : UC_X86_REG_ECX,
        wide ? UC_X86_REG_RDI : UC_X86_REG_EDI,
        wide ? UC_X86_REG_RIP : UC_X86_REG_EIP,
        UC_X86_REG_EFLAGS,
    };
    uc_engine *engines[2];
    uc_hook hook;
    const uint32_t base = Data + Page - 108;
    uint32_t input[128], result[2][128];
    for (unsigned r = 0; r < 2; ++r) {
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &engines[r]));
        OK(uc_mem_map(engines[r], Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(engines[r], Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(engines[r], Code, code, n));
    }
    OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block, NULL,
                   Data, Data));
    const size_t budgets[] = {0, 1, 34, 35, 36, 64, 101, 240, SIZE_MAX, 0, 0, 0};
    uint32_t state = 17;
    for (unsigned i = 0; i < sizeof(budgets) / sizeof(budgets[0]); ++i) {
        bool protect = i == 9;
        uint32_t bound = indexed ? 128 : base + sizeof(input);
        /* An unreachable bound must still stop at the exact budget. */
        if (i == 7)
            --bound;
        uint32_t end = i == 10 ? Code + (indexed ? 3 : 2) : Code + n;
        for (unsigned k = 0; k < sizeof(input) / sizeof(input[0]); ++k)
            input[k] = next_value(&state);
        for (unsigned r = 0; r < 2; ++r) {
            uc_engine *uc = engines[r];
            uint32_t init = 1, zero = 0;
            OK(uc_mem_write(uc, base, input, sizeof(input)));
            if (protect)
                OK(uc_mem_protect(uc, Data + Page, Page, UC_PROT_READ));
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &init));
            OK(uc_reg_write(uc, UC_X86_REG_EBX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &bound));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &base));
            uc_err expected = protect ? UC_ERR_WRITE_PROT : UC_ERR_OK;
            uc_assert_err(expected, uc_emu_start(uc, Code, end, 0, budgets[i]));
            OK(uc_mem_read(uc, base, result[r], sizeof(input)));
            if (protect)
                OK(uc_mem_protect(uc, Data + Page, Page,
                                  UC_PROT_READ | UC_PROT_WRITE));
        }
        TEST_CHECK(!memcmp(result[0], result[1], sizeof(input)));
        for (unsigned k = 0; k < sizeof(regs) / sizeof(regs[0]); ++k) {
            bool full = wide && regs[k] != UC_X86_REG_EFLAGS;
            TEST_CHECK(read_reg(engines[0], regs[k], full) ==
                       read_reg(engines[1], regs[k], full));
            TEST_MSG("wide=%d indexed=%d run=%u reg=%d", wide, indexed, i,
                     regs[k]);
        }
    }
    OK(uc_close(engines[0]));
    OK(uc_close(engines[1]));
}

static void test_strided_loops(void)
{
    for (unsigned mode = 0; mode < 2; ++mode) {
        strided_loop(mode, false);
        strided_loop(mode, true);
    }
}

/* Sum successive RBX values on both sides of a qword wrap. CMP uses
 * the limit as its first operand and the counter advances by four. */
static void test_ascending_sums(void)
{
    /* add rax,rbx / sub edx,ebx / add rbx,4 / cmp rcx,rbx / jne */
    const uint8_t code[] = {0x48, 1, 0xd8, 0x29, 0xda, 0x48, 0x83,
                            0xc3, 4, 0x48, 0x39, 0xd9, 0x75, 0xf2};
    const unsigned trips[] = {1, 7, 8, 9, 102, 103, 512, 513, 65537};
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    for (unsigned i = 0; i < sizeof(trips) / sizeof(trips[0]); ++i) {
        uint64_t a = 7, b = UINT64_MAX - 10, end = b + 4 * trips[i];
        uint32_t d = 19;
        write_reg(uc, UC_X86_REG_RAX, a, true);
        write_reg(uc, UC_X86_REG_RBX, b, true);
        write_reg(uc, UC_X86_REG_RCX, end, true);
        write_reg(uc, UC_X86_REG_RDX, UINT64_C(0xff00000000) | d, true);
        for (unsigned j = 0; j < trips[i]; ++j) {
            a += b;
            d -= (uint32_t)b;
            b += 4;
        }
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RBX, true) == end);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == d);
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) == 0x44);
    }
    OK(uc_close(uc));
}

/* The counter crosses zero under a signed comparison. Each iteration
 * reads RSI both before and after its own independent increment. */
static void test_ascending_addends(void)
{
    /* add rax,rsi / add rsi,7 / sub rdx,rsi / inc ebx / cmp ecx,ebx / jg */
    const uint8_t code[] = {0x48, 1,    0xf0, 0x48, 0x83, 0xc6, 7,    0x48,
                            0x29, 0xf2, 0xff, 0xc3, 0x39, 0xd9, 0x7f, 0xf0};
    const unsigned budgets[] = {0, 13, 14, 15, 511, 0};
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    for (unsigned i = 0; i < sizeof(budgets) / sizeof(budgets[0]); ++i) {
        uint64_t a = UINT64_MAX, d = i, s = UINT64_MAX - 13;
        uint32_t b = 0u - 257;
        unsigned steps = budgets[i] ? budgets[i] : 513 * 6;
        write_reg(uc, UC_X86_REG_RAX, a, true);
        write_reg(uc, UC_X86_REG_RDX, d, true);
        write_reg(uc, UC_X86_REG_RSI, s, true);
        write_reg(uc, UC_X86_REG_EBX, b, false);
        write_reg(uc, UC_X86_REG_ECX, 256, false);
        for (unsigned j = 0; j < steps; j += 6) {
            a += s;
            if (j + 1 < steps) {
                s += 7;
            }
            if (j + 2 < steps) {
                d -= s;
            }
            if (j + 3 < steps) {
                ++b;
            }
        }
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, budgets[i]));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == d);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RSI, true) == s);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RBX, true) == b);
    }
    OK(uc_close(uc));
}

/* A qword read observes the original high half until the first dword
 * update. Check both directions of wrap and a read of the counter. */
static void test_ascending_truncation(void)
{
    const struct {
        uint8_t code[11];
        unsigned length;
        int step;
        bool counter;
    } cases[] = {
        /* add rax,rsi / inc esi / inc ebx / cmp ebx,ecx / jne */
        {{0x48, 1, 0xf0, 0xff, 0xc6, 0xff, 0xc3, 0x39, 0xcb, 0x75, 0xf5},
         11,
         1,
         false},
        /* add rax,rsi / dec esi / inc ebx / cmp ebx,ecx / jne */
        {{0x48, 1, 0xf0, 0xff, 0xce, 0xff, 0xc3, 0x39, 0xcb, 0x75, 0xf5},
         11,
         -1,
         false},
        /* add rax,rbx / inc ebx / cmp ebx,ecx / jne */
        {{0x48, 1, 0xd8, 0xff, 0xc3, 0x39, 0xcb, 0x75, 0xf7}, 9, 1, true},
    };
    const uint64_t inputs[] = {
        UINT64_C(0x200000003), UINT32_MAX - 31, UINT64_MAX, 0, 31, 512};
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    for (unsigned t = 0; t < sizeof(cases) / sizeof(cases[0]); ++t) {
        OK(uc_ctl_remove_cache(uc, Code, Code + Page - 1));
        OK(uc_mem_write(uc, Code, cases[t].code, cases[t].length));
        for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
            uint64_t a = 0, s = inputs[i], b = cases[t].counter ? s : 0;
            uint32_t end = (uint32_t)b + 257;
            write_reg(uc, UC_X86_REG_RAX, a, true);
            write_reg(uc, UC_X86_REG_RSI, s, true);
            write_reg(uc, UC_X86_REG_RBX, b, true);
            write_reg(uc, UC_X86_REG_ECX, end, false);
            for (unsigned j = 0; j < 257; ++j) {
                a += s;
                s = (uint32_t)(s + cases[t].step);
            }
            OK(uc_emu_start(uc, Code, Code + cases[t].length, 0, 0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RSI, true) ==
                       (cases[t].counter ? inputs[i] : s));
            TEST_CHECK(read_reg(uc, UC_X86_REG_RBX, true) == end);
        }
    }
    OK(uc_close(uc));
}

static void test_ascending_fault(void)
{
    /* mov eax,[edi+ebx*4] / add edx,eax / inc ebx / cmp ebx,ecx / jnz */
    const uint8_t code[] = {0x8b, 4,    0x9f, 1,    0xc2, 0xff,
                            0xc3, 0x39, 0xcb, 0x75, 0xf5};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    uint32_t base = Data, limit = Page / 4 + 1;
    uint32_t last = LEINT32(17), next = LEINT32(23);

    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_mem_write(uc, Data + Page - 4, &last, sizeof(last)));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &base));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &limit));
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == limit - 1);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == 17);
        /* CMP produced -1 including the borrow from bit 4. */
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) == 0x95);
        OK(uc_mem_map(uc, Data + Page, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Data + Page, &next, sizeof(next)));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == limit);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == 40);
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) == 0x44);
        OK(uc_close(uc));
    }
}

static void test_ascending_stops(void)
{
    /* add eax,1 / inc ebx / cmp ebx,ecx / jnz / mov rax,rsi /
     * mov rbx,rsi / jmp. A fast host can reach the limit before the
     * timer fires. Restart with nonzero high halves each time. */
    const uint8_t code[] = {0x83, 0xc0, 1,    0xff, 0xc3, 0x39,
                            0xcb, 0x75, 0xf7, 0x48, 0x89, 0xf0,
                            0x48, 0x89, 0xf3, 0xeb, 0xef};
    const uint64_t initial = UINT64_C(1) << 40;
    const uint32_t limit = 0x400000f;
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    write_reg(uc, UC_X86_REG_RSI, initial, true);
    write_reg(uc, UC_X86_REG_ECX, limit, false);
    for (unsigned counted = 0; counted < 2; ++counted) {
        size_t timed_out = 0;
        size_t budget = counted ? SIZE_MAX : 0;
        write_reg(uc, UC_X86_REG_RAX, initial, true);
        write_reg(uc, UC_X86_REG_RBX, initial, true);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 5000, budget));
        OK(uc_query(uc, UC_QUERY_TIMEOUT, &timed_out));
        uint64_t pc = read_reg(uc, UC_X86_REG_RIP, true);
        uint64_t index = read_reg(uc, UC_X86_REG_RBX, true);
        uint64_t sum = read_reg(uc, UC_X86_REG_RAX, true);
        TEST_CHECK(timed_out);
        if (pc == Code || pc == Code + 3) {
            TEST_CHECK(index == initial || (index && index < limit));
            TEST_CHECK(sum == (pc == Code ? index : (uint32_t)index + 1));
        } else if (pc == Code + 12 || pc == Code + 15) {
            TEST_CHECK(sum == initial);
            TEST_CHECK(index == (pc == Code + 12 ? limit : initial));
        } else {
            TEST_CHECK(pc == Code + 5 || pc == Code + 7 || pc == Code + 9);
            TEST_CHECK(index && index <= limit && sum == index);
            TEST_CHECK(pc != Code + 9 || index == limit);
        }
        if ((pc == Code && index != initial) || pc == Code + 7 ||
            pc == Code + 9) {
            uint32_t flags = read_reg(uc, UC_X86_REG_EFLAGS, false);
            uint32_t expected = index == limit      ? 0x40
                                : (index & 15) < 15 ? 0x91
                                                    : 0x81;
            TEST_CHECK((flags & 0x8d1) == expected);
        }
    }
    OK(uc_close(uc));
}

static void test_loop_stops(void)
{
    /* add eax,1 / dec ecx / jnz start */
    const uint8_t code[] = {0x83, 0xc0, 1, 0xff, 0xc9, 0x75, 0xf9};
    uc_engine *uc;
    size_t timed_out = 0;
    uint32_t n = 128;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == n);
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
    OK(uc_emu_start(uc, Code, Code + 3, 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 3);
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == n);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == n + 1);
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 7));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 3);
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == n - 2);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == n + 4);

    /* A folded dword countdown can finish before the timer fires.
     * Also run a qword countdown long enough to require interruption. */
    const uint8_t wide[] = {0x48, 0x83, 0xc0, 1, 0x48, 0xff, 0xc9, 0x75, 0xf7};
    for (unsigned w = 0; w < 2; ++w) {
        uint64_t initial = w ? (UINT64_C(1) << 60) - 1 : INT32_MAX;
        uint64_t end = Code + (w ? sizeof(wide) : sizeof(code));
        uint64_t dec = Code + (w ? 4 : 3), branch = end - 2;
        if (w) {
            OK(uc_mem_write(uc, Code, wide, sizeof(wide)));
        }
        for (unsigned counted = 0; counted < 2; ++counted) {
            size_t budget = counted ? SIZE_MAX : 0;
            uint64_t value = 0;
            OK(uc_reg_write(uc, UC_X86_REG_RCX, &initial));
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &value));
            OK(uc_emu_start(uc, Code, end, 5000, budget));
            OK(uc_query(uc, UC_QUERY_TIMEOUT, &timed_out));
            uint64_t pc = read_reg(uc, UC_X86_REG_RIP, true);
            uint64_t left = read_reg(uc, UC_X86_REG_RCX, true);
            value = read_reg(uc, UC_X86_REG_RAX, true);
            if (!w && pc == end) {
                TEST_CHECK(left == 0 && value == initial);
                TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                           0x44);
                continue;
            }
            TEST_CHECK(timed_out != 0);
            TEST_CHECK(pc == Code || pc == dec || pc == branch);
            TEST_CHECK(left != 0 || (!w && pc == branch));
            TEST_CHECK(value == initial - left + (pc == dec));
            if (left != initial && pc == Code) {
                uint32_t flags = read_reg(uc, UC_X86_REG_EFLAGS, false);
                /* ADD cannot carry. DEC sets AF on a borrow from bit 4. */
                TEST_CHECK((flags & 0x8d1) == ((left & 15) == 15 ? 0x10 : 0));
            }
        }
    }
    OK(uc_close(uc));
}

static void test_preserve_arithmetic_flags(void)
{
    /* The ADD yields zero with AF, ZF, PF and CF set. ROL only replaces
     * CF and OF, both clear for a zero input. */
    const uint8_t code[] = {0xb8, 0xff, 0xff, 0xff, 0xff, 0x83,
                            0xc0, 1,    0xc1, 0xc0, 1};
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    for (unsigned i = 0; i < 2; ++i) {
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, i ? 3 : 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == 0);
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) == 0x54);
    }
    OK(uc_close(uc));
}

/* REX.B selects R8. REX.R must not change the ModR/M opcode extension.
 * Check the defined flags only, including those a rotate leaves alone. */
static void test_shift_operands(void)
{
    static const struct {
        uint8_t code[4];
        unsigned size;
        uint64_t result;
        unsigned flags, mask;
    } cases[] = {
        /* ror r8,1 / shl r8d,1 / shr r8d,1 */
        {{0x4d, 0xd1, 0xc8}, 3, UINT64_C(0xc0000000c0000001), 0xd5, 0x8d5},
        {{0x45, 0xd1, 0xe0}, 3, 6, 0x805, 0x8c5},
        {{0x45, 0xd1, 0xe8}, 3, 0x40000001, 0x801, 0x8c5},
        /* sar r8,129 / rol r8,129 */
        {{0x4d, 0xc1, 0xf8, 0x81},
         4,
         UINT64_C(0xc0000000c0000001),
         0x81,
         0x8c5},
        {{0x4d, 0xc1, 0xc0, 0x81}, 4, UINT64_C(0x300000007), 0x8d5, 0x8d5},
        /* A masked zero count preserves flags but clears the high dword. */
        {{0x45, 0xc1, 0xe8, 0xa0}, 4, 0x80000003, 0x8d4, 0x8d5},
        /* rcl r8d,1 consumes the clear carry flag. */
        {{0x45, 0xd1, 0xd0}, 3, 6, 0x8d5, 0x8d5},
    };
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, 2 * Page, UC_PROT_ALL));
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (unsigned split = 0; split < cases[i].size; ++split) {
            uint64_t pc = split ? Code + Page - split : Code;
            OK(uc_mem_write(uc, pc, cases[i].code, cases[i].size));
            for (unsigned step = 0; step < 2; ++step) {
                write_reg(uc, UC_X86_REG_R8, UINT64_C(0x8000000180000003),
                          true);
                write_reg(uc, UC_X86_REG_RAX, 37, true);
                write_reg(uc, UC_X86_REG_EFLAGS, 0x8d6, false);
                OK(uc_emu_start(uc, pc, pc + cases[i].size, 0, step));
                TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) ==
                           pc + cases[i].size);
                TEST_CHECK(read_reg(uc, UC_X86_REG_R8, true) ==
                           cases[i].result);
                TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == 37);
                TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) &
                            cases[i].mask) == cases[i].flags);
            }
        }
    }
    OK(uc_close(uc));
}

/* Both relative jumps skip breakpoints. Both signed multipliers have
 * different source and destination registers, with a dword write last. */
static void test_immediate_paths(void)
{
    /* imul r9,r10,-3 / jmp short +1 / int3 / jmp near +129 */
    const uint8_t first[] = {0x4d, 0x6b, 0xca, 0xfd, 0xeb, 1,
                             0xcc, 0xe9, 0x81, 0,    0,    0};
    /* imul r10d,r9d,-291 */
    const uint8_t last[] = {0x45, 0x69, 0xd1, 0xdd, 0xfe, 0xff, 0xff};
    uint8_t gap[129];
    const uint64_t target = Code + sizeof(first) + sizeof(gap);
    const uint64_t stop[] = {target + sizeof(last), Code + 4, Code + 7, target,
                             target + sizeof(last)};
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, first, sizeof(first)));
    memset(gap, 0xcc, sizeof(gap));
    OK(uc_mem_write(uc, Code + sizeof(first), gap, sizeof(gap)));
    OK(uc_mem_write(uc, target, last, sizeof(last)));
    for (unsigned i = 0; i < sizeof(stop) / sizeof(stop[0]); ++i) {
        write_reg(uc, UC_X86_REG_R9, 41, true);
        write_reg(uc, UC_X86_REG_R10, UINT64_C(0x100000001), true);
        OK(uc_emu_start(uc, Code, target + sizeof(last), 0, i));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == stop[i]);
        TEST_CHECK(read_reg(uc, UC_X86_REG_R9, true) ==
                   UINT64_C(0xfffffffcfffffffd));
        TEST_CHECK(read_reg(uc, UC_X86_REG_R10, true) ==
                   ((i == 0 || i == 4) ? 873 : UINT64_C(0x100000001)));
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x801) == 0);
    }
    OK(uc_close(uc));
}

/* SIB index 4 names R12 with REX.X and no register without it. The
 * no-base encoding must ignore REX.B even when R13 is nonzero. */
static void test_index_operands(void)
{
    /* lea r9,[r13+r12*4-257] / lea r10,[r13-1] /
     * lea r11,[r12*4+0x1235] / mov [rdi+r12*4-7],r9d */
    const uint8_t code[] = {0x4f, 0x8d, 0x8c, 0xa5, 0xff, 0xfe, 0xff,
                            0xff, 0x4d, 0x8d, 0x54, 0xa5, 0xff, 0x4f,
                            0x8d, 0x1c, 0xa5, 0x35, 0x12, 0,    0,
                            0x46, 0x89, 0x4c, 0xa7, 0xf9};
    uint8_t bytes[6];
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, 2 * Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    for (unsigned split = 0; split <= 8; ++split) {
        uint64_t pc = split ? Code + Page - split : Code;
        OK(uc_mem_write(uc, pc, code, sizeof(code)));
        memset(bytes, 0xcc, sizeof(bytes));
        OK(uc_mem_write(uc, Data + 36, bytes, sizeof(bytes)));
        write_reg(uc, UC_X86_REG_RSP, 3, true);
        write_reg(uc, UC_X86_REG_R9, 0, true);
        write_reg(uc, UC_X86_REG_R10, 0, true);
        write_reg(uc, UC_X86_REG_R11, 0, true);
        write_reg(uc, UC_X86_REG_R12, 11, true);
        write_reg(uc, UC_X86_REG_R13, UINT64_C(0x100000100), true);
        write_reg(uc, UC_X86_REG_RDI, Data, true);
        OK(uc_emu_start(uc, pc, pc + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_R9, true) == UINT64_C(0x10000002b));
        TEST_CHECK(read_reg(uc, UC_X86_REG_R10, true) == UINT64_C(0x1000000ff));
        TEST_CHECK(read_reg(uc, UC_X86_REG_R11, true) == 0x1261);
        OK(uc_mem_read(uc, Data + 36, bytes, sizeof(bytes)));
        TEST_CHECK(bytes[0] == 0xcc && bytes[1] == 0x2b && bytes[2] == 0 &&
                   bytes[3] == 0 && bytes[4] == 0 && bytes[5] == 0xcc);
    }
    OK(uc_close(uc));
}

static void test_rotate_through_carry(void)
{
    /* mov eax,-1 / add eax,1 / rcl byte [rdi],1 */
    const uint8_t code[] = {0xb8, 0xff, 0xff, 0xff, 0xff,
                            0x83, 0xc0, 1,    0xd0, 0x17};
    uc_engine *uc;
    uint64_t ptr = Data;
    uint8_t byte = 0;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    uc_assert_err(UC_ERR_WRITE_PROT,
                  uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 8);
    TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) == 0x55);
    OK(uc_mem_read(uc, Data, &byte, sizeof(byte)));
    TEST_CHECK(byte == 0);
    OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) == 0x54);
    OK(uc_mem_read(uc, Data, &byte, sizeof(byte)));
    TEST_CHECK(byte == 1);
    OK(uc_close(uc));
}

static void test_stepping_permissions(void)
{
    /* mov eax,[rdi] / inc eax / mov [rdi],eax / jmp start */
    const uint8_t code[] = {0x8b, 0x07, 0xff, 0xc0, 0x89, 0x07, 0xeb, 0xf8};
    uc_engine *uc;
    uint64_t ptr = Data;
    uint32_t word = 0;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    for (unsigned i = 0; i < 64; ++i) {
        uint64_t start = Code + 2 * (i % 4);
        OK(uc_emu_start(uc, start, 0, 0, 1));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) ==
                   Code + 2 * ((i + 1) % 4));
    }
    OK(uc_mem_read(uc, Data, &word, sizeof(word)));
    TEST_CHECK(LEINT32(word) == 16);
    OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ));
    OK(uc_emu_start(uc, Code + 2, Code + 2, 0, 1));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 16);
    OK(uc_emu_start(uc, Code + 2, 0, 0, 1));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 17);
    uc_assert_err(UC_ERR_WRITE_PROT, uc_emu_start(uc, Code + 4, 0, 0, 1));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 4);
    OK(uc_mem_read(uc, Data, &word, sizeof(word)));
    TEST_CHECK(LEINT32(word) == 16);
    OK(uc_mem_protect(uc, Code, Page, UC_PROT_READ));
    uc_assert_err(UC_ERR_FETCH_PROT, uc_emu_start(uc, Code + 2, 0, 0, 1));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 17);
    OK(uc_close(uc));
}

static void test_step_code_changes(void)
{
    uc_engine *uc;
    uint8_t mov[] = {0xb8, 0, 0, 0, 0};
    uint8_t movabs[] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0};
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    for (unsigned i = 1; i <= 8; ++i) {
        mov[1] = i;
        movabs[9] = i;
        OK(uc_mem_write(uc, Code, mov, sizeof(mov)));
        OK(uc_mem_write(uc, Code + 16, movabs, sizeof(movabs)));
        OK(uc_ctl_remove_cache(uc, Code, Code + Page));
        for (unsigned j = 0; j < 2; ++j) {
            OK(uc_emu_start(uc, Code, 0, 0, 1));
            TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == i);
            OK(uc_emu_start(uc, Code + 16, 0, 0, 1));
            TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) ==
                       ((uint64_t)i << 56));
        }
    }
    OK(uc_close(uc));
}

static void test_resident_programs(void)
{
    /* Retain flags across API calls, change the last byte and alternate the
     * end address. A rejected prefix must not execute twice on fallback. */
    uint8_t code[] = {0x83, 0xc0, 0x01, 0xc1, 0xc0, 0x03, 0xff, 0xc2,
                      0x48, 0xbb, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t fault[] = {0xff, 0xc2, 0x8b, 0x07};
    uint64_t start = Code + Page - sizeof(code);
    uc_engine *uc;
    uint32_t a = UINT32_MAX, d = 0;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
    for (unsigned i = 1; i <= 4; ++i) {
        code[sizeof(code) - 1] = i;
        OK(uc_mem_write(uc, start, code, sizeof(code)));
        for (unsigned j = 0; j < 32; ++j) {
            uint64_t end = start + (j % 7 ? sizeof(code) : 8);
            OK(uc_emu_start(uc, start, end, 0, 0));
            a++;
            bool carry = (a >> 29) & 1;
            a = (a << 3) | (a >> 29);
            ++d;
            TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == d);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == end);
            TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 1) == carry);
            if (j % 7) {
                TEST_CHECK(read_reg(uc, UC_X86_REG_RBX, true) ==
                           ((uint64_t)i << 56));
            }
        }
    }
    OK(uc_mem_protect(uc, Code, Page, UC_PROT_READ));
    uc_assert_err(UC_ERR_FETCH_PROT,
                  uc_emu_start(uc, start, start + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == d);
    OK(uc_mem_protect(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, start, fault, sizeof(fault)));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(uc, start, start + sizeof(fault), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == start + 2);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == d + 1);
    OK(uc_close(uc));
}

/* Revisit more page-aligned sites than the small decoded cache holds.
 * Keep a common instruction prefix and suffix and modify only the middle.
 * End at a page boundary so no byte comparison can use the next page. */
static void test_resident_sites(void)
{
    enum { Sites = 17 };
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Sites * Page, UC_PROT_ALL));
        for (unsigned n = 0; n < 9; ++n) {
            uint8_t code[] = {
                0xb8, 7, 0, 0, 0,           /* mov eax,7 */
                0x83, 0xc0, 1,              /* add eax,imm8 */
                0xff, 0xc0, 0xff, 0xc0,     /* inc eax */
                0xff, 0xc0, 0xff, 0xc0,
                0xff, 0xc0, 0xff, 0xc0,
                0xff, 0xc0, 0xff, 0xc0,
            };
            unsigned length = 8 + 2 * n;
            for (unsigned i = 0; i < Sites; ++i) {
                uint64_t end = Code + (i + 1) * Page;
                code[7] = i + 1;
                OK(uc_mem_write(uc, end - length, code, length));
            }
            for (unsigned pass = 0; pass < 4; ++pass) {
                for (unsigned i = 0; i < Sites; ++i) {
                    uint64_t end = Code + (i + 1) * Page;
                    uint8_t imm = i + (pass < 2 ? 1 : 41);
                    if (pass == 2) {
                        OK(uc_mem_write(uc, end - length + 7, &imm, 1));
                    }
                    OK(uc_emu_start(uc, end - length, end, 0, 0));
                    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) ==
                               7 + imm + n);
                    TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == end);
                }
            }
        }
        OK(uc_close(uc));
    }
}

static void test_resident_ram(void)
{
    /* inc edx / mov eax,[rdi] / add eax,edx / mov [rdi],eax. A failed
     * store must leave the preceding effects visible exactly once. */
    const uint8_t code[] = {0xff, 0xc2, 0x8b, 7, 1, 0xd0, 0x89, 7};
    /* mov [rdi],eax / mov ebx,imm32. The store updates the immediate. */
    const uint8_t patch[] = {0x89, 7, 0xbb, 0, 0, 0, 0};
    /* mov edi,[rdi] / mov eax,[rdi]. The second address depends on the load. */
    const uint8_t chain[] = {0x8b, 0x3f, 0x8b, 7};
    uint64_t ptr = Data + 17;
    uint32_t sum = 0, input = 0;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    for (unsigned i = 1; i <= 40; ++i) {
        if (i == 21) {
            ptr = Data + Page - 1;
            sum = 0;
            OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
        }
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        sum += i;
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == sum);
        OK(uc_mem_read(uc, ptr, &input, sizeof(input)));
        TEST_CHECK(LEINT32(input) == sum);
    }
    ptr = Data + 17;
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ));
    uc_assert_err(UC_ERR_WRITE_PROT,
                  uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 6);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == 41);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 210 + 41);
    OK(uc_mem_read(uc, ptr, &input, sizeof(input)));
    TEST_CHECK(LEINT32(input) == 210);

    OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, patch, sizeof(patch)));
    ptr = Code + 3;
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    for (unsigned i = 0; i < 8; ++i) {
        input = i + 0x11223300;
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &input));
        OK(uc_emu_start(uc, Code, Code + sizeof(patch), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == input);
    }

    OK(uc_mem_write(uc, Code, chain, sizeof(chain)));
    ptr = Data + 24;
    input = LEINT32(Data + 17);
    OK(uc_mem_write(uc, ptr, &input, sizeof(input)));
    for (unsigned i = 0; i < 8; ++i) {
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
        OK(uc_emu_start(uc, Code, Code + sizeof(chain), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 210);
    }
    OK(uc_close(uc));
}

/* The register prefix sets carry. The remaining INC preserves it and the
 * final store uses the address from the current call. */
static void test_resident_tail(void)
{
    const uint8_t code[] = {0x01, 0xf0,  /* ADD EAX,ESI */
                            0x01, 0xd8,  /* ADD EAX,EBX */
                            0xff, 0xc2,  /* INC EDX */
                            0x89, 0x17}; /* MOV [RDI],EDX */
    const uint64_t end = Code + sizeof(code);
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    write_reg(uc, UC_X86_REG_RBX, 1, true);
    for (unsigned i = 0; i < 48; ++i) {
        uint64_t addr = Data + Page - 4 * (1 + (i & 1));
        uint8_t saved[4], expected[4] = {0x78, 0x56, 0x34, 0x12};
        uint32_t d = i & 2 ? UINT32_MAX : 0x12345677;
        if (i & 2) {
            memset(expected, 0, sizeof(expected));
        }
        write_reg(uc, UC_X86_REG_RAX, UINT64_C(0x100000000), true);
        write_reg(uc, UC_X86_REG_RSI, i & 1 ? UINT32_MAX : 1, true);
        write_reg(uc, UC_X86_REG_RDX, d, true);
        write_reg(uc, UC_X86_REG_RDI, addr, true);
        OK(uc_emu_start(uc, Code, end, 0, i & 1 ? 4 : 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == end);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == (i & 1 ? 0 : 2));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == (uint32_t)(d + 1));
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                   ((i & 2 ? 0x54 : 4) | (i & 1)));
        OK(uc_mem_read(uc, addr, saved, sizeof(saved)));
        TEST_CHECK(memcmp(saved, expected, sizeof(saved)) == 0);
    }
    OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ));
    uc_assert_err(UC_ERR_WRITE_PROT, uc_emu_start(uc, Code, end, 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 6);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == 1);
    OK(uc_close(uc));
}

static void test_resident_flags(void)
{
    /* ADD defines CF, INC and a zero rotation retain it. ADC consumes it
     * in the translator. Save and restore the intermediate lazy flags. */
    static const uint8_t code[] = {0x83, 0xc0, 1, 0xff, 0xc3, 0xc1,
                                   0xc2, 0, 0x83, 0xd0, 0};
    uint32_t input = UINT32_MAX, flags = 0x402;
    uc_engine *uc;
    uc_context *saved;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_context_alloc(uc, &saved));
    for (unsigned i = 0; i < 4; ++i) {
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &input));
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
        OK(uc_emu_start(uc, Code, Code + 3, 0, i & 1));
        OK(uc_context_save(uc, saved));
        uint32_t snapshot = 0;
        OK(uc_context_reg_read(saved, UC_X86_REG_EFLAGS, &snapshot));
        TEST_CHECK(snapshot == 0x457);
        OK(uc_emu_start(uc, Code + 3, Code + 8, 0, 0));
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x401) == 0x401);
        OK(uc_emu_start(uc, Code + 8, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 1);
        OK(uc_context_restore(uc, saved));
        OK(uc_emu_start(uc, Code + 8, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 1);
        OK(uc_context_restore(uc, saved));
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
        OK(uc_emu_start(uc, Code + 8, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 0);
    }
    OK(uc_context_free(saved));
    OK(uc_close(uc));
}

/* Index these IDs by the actual MOV opcode encoding, independent of
 * the engine's register table. The first eight are also 16/32-bit GPRs. */
static void test_gpr_views(void)
{
    static const int qwords[] = {
        UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX,
        UC_X86_REG_RSP, UC_X86_REG_RBP, UC_X86_REG_RSI, UC_X86_REG_RDI,
        UC_X86_REG_R8,  UC_X86_REG_R9,  UC_X86_REG_R10, UC_X86_REG_R11,
        UC_X86_REG_R12, UC_X86_REG_R13, UC_X86_REG_R14, UC_X86_REG_R15};
    static const int dwords[] = {
        UC_X86_REG_EAX,  UC_X86_REG_ECX,  UC_X86_REG_EDX,  UC_X86_REG_EBX,
        UC_X86_REG_ESP,  UC_X86_REG_EBP,  UC_X86_REG_ESI,  UC_X86_REG_EDI,
        UC_X86_REG_R8D,  UC_X86_REG_R9D,  UC_X86_REG_R10D, UC_X86_REG_R11D,
        UC_X86_REG_R12D, UC_X86_REG_R13D, UC_X86_REG_R14D, UC_X86_REG_R15D};
    static const int words[] = {
        UC_X86_REG_AX,   UC_X86_REG_CX,   UC_X86_REG_DX,   UC_X86_REG_BX,
        UC_X86_REG_SP,   UC_X86_REG_BP,   UC_X86_REG_SI,   UC_X86_REG_DI,
        UC_X86_REG_R8W,  UC_X86_REG_R9W,  UC_X86_REG_R10W, UC_X86_REG_R11W,
        UC_X86_REG_R12W, UC_X86_REG_R13W, UC_X86_REG_R14W, UC_X86_REG_R15W};
    static const int low[] = {
        UC_X86_REG_AL,   UC_X86_REG_CL,   UC_X86_REG_DL,   UC_X86_REG_BL,
        UC_X86_REG_SPL,  UC_X86_REG_BPL,  UC_X86_REG_SIL,  UC_X86_REG_DIL,
        UC_X86_REG_R8B,  UC_X86_REG_R9B,  UC_X86_REG_R10B, UC_X86_REG_R11B,
        UC_X86_REG_R12B, UC_X86_REG_R13B, UC_X86_REG_R14B, UC_X86_REG_R15B};
    static const int high[] = {UC_X86_REG_AH, UC_X86_REG_CH, UC_X86_REG_DH,
                               UC_X86_REG_BH};
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 3; ++m) {
        uc_engine *uc;
        uint8_t code[RegisterCount * 10];
        uint64_t expected[RegisterCount];
        bool full = modes[m] == UC_MODE_64;
        unsigned count = full ? RegisterCount : 8;
        const int *ids = full ? qwords : dwords;
        unsigned n = 0;
        for (unsigned r = 0; r < count; ++r) {
            expected[r] = UINT64_C(0x12345678ace05b10) + r * 0x01010101;
            if (!full)
                expected[r] = (uint32_t)expected[r];
            if (full)
                code[n++] = 0x48 | (r >> 3);
            if (modes[m] == UC_MODE_16)
                code[n++] = 0x66;
            code[n++] = 0xb8 + (r & 7);
            for (unsigned i = 0; i < (full ? 8 : 4); ++i) {
                code[n++] = (uint8_t)(expected[r] >> (8 * i));
            }
        }
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, n));
        OK(uc_emu_start(uc, Code, Code + n, 0, 0));
        for (unsigned r = 0; r < count; ++r) {
            uint64_t value = expected[r], canary = UINT64_MAX;
            uint8_t byte;
            uint16_t word;
            uint32_t dword;
            size_t size = (full ? 8 : 4) - 1;
            uc_assert_err(UC_ERR_OVERFLOW,
                          uc_reg_read2(uc, ids[r], &canary, &size));
            TEST_CHECK(canary == UINT64_MAX);
            uc_assert_err(UC_ERR_OVERFLOW,
                          uc_reg_write2(uc, ids[r], &canary, &size));
            TEST_CHECK(read_reg(uc, ids[r], full) == value);
            size = sizeof(canary);
            OK(uc_reg_read2(uc, dwords[r], &dword, &size));
            TEST_CHECK(size == 4 && dword == (uint32_t)value);
            OK(uc_reg_read(uc, words[r], &word));
            TEST_CHECK(word == (uint16_t)value);
            if (r < 4 || full) {
                OK(uc_reg_read(uc, low[r], &byte));
                TEST_CHECK(byte == (uint8_t)value);
            }
            if (r < 4) {
                OK(uc_reg_read(uc, high[r], &byte));
                TEST_CHECK(byte == (uint8_t)(value >> 8));
            }
            /* The register API preserves the other bits of an alias,
             * including the high half on a 32-bit write in long mode. */
            dword = 0xf036cede;
            OK(uc_reg_write(uc, dwords[r], &dword));
            value = (value & ~UINT64_C(0xffffffff)) | dword;
            TEST_CHECK(read_reg(uc, ids[r], full) == value);
            word = 0x2671;
            OK(uc_reg_write(uc, words[r], &word));
            value = (value & ~UINT64_C(0xffff)) | word;
            if (r < 4 || full) {
                byte = 0xff;
                OK(uc_reg_write(uc, low[r], &byte));
                value |= 0xff;
            }
            if (r < 4) {
                byte = 0;
                OK(uc_reg_write(uc, high[r], &byte));
                value &= ~UINT64_C(0xff00);
            }
            TEST_CHECK(read_reg(uc, ids[r], full) == value);
            TEST_MSG("mode=%d reg=%d", modes[m], ids[r]);
        }
        OK(uc_close(uc));
    }
}

/* A register buffer can be part of a packed context. Exercise every
 * overlapping vector view at an odd address, including size failures. */
static void test_vector_views(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const int base[] = {UC_X86_REG_XMM0, UC_X86_REG_YMM0, UC_X86_REG_ZMM0};
    union {
        uint64_t align;
        uint8_t bytes[66];
    } src, dst;
    uint8_t expected[32][64];

    for (unsigned m = 0; m < 3; ++m) {
        uc_engine *uc;
        unsigned count = modes[m] == UC_MODE_64 ? 32 : 8;
        unsigned views = modes[m] == UC_MODE_64 ? 3 : 2;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        for (unsigned width = views; width > 0; --width) {
            unsigned bytes = 8u << width;
            for (unsigned i = 0; i < count; ++i) {
                int reg = base[width - 1] + i;
                size_t size = sizeof(src.bytes) - 1;
                for (unsigned b = 0; b < bytes; ++b) {
                    src.bytes[1 + b] = (uint8_t)(b * 31 + i + 47 * width);
                }
                memcpy(expected[i], src.bytes + 1, bytes);
                OK(uc_reg_write2(uc, reg, src.bytes + 1, &size));
                TEST_CHECK(size == bytes);
                memset(src.bytes, 0, sizeof(src.bytes));
                size = bytes - 1;
                uc_assert_err(UC_ERR_OVERFLOW,
                              uc_reg_write2(uc, reg, src.bytes + 1, &size));
            }
            for (unsigned i = 0; i < count; ++i) {
                for (unsigned v = width; v <= views; ++v) {
                    int reg = base[v - 1] + i;
                    size_t size = (8u << v) - 1;
                    memset(dst.bytes, 0xa5, sizeof(dst.bytes));
                    uc_assert_err(UC_ERR_OVERFLOW,
                                  uc_reg_read2(uc, reg, dst.bytes + 1, &size));
                    TEST_CHECK(dst.bytes[1] == 0xa5);
                    size = sizeof(dst.bytes) - 1;
                    OK(uc_reg_read2(uc, reg, dst.bytes + 1, &size));
                    TEST_CHECK(size == (8u << v));
                    TEST_CHECK(dst.bytes[0] == 0xa5 &&
                               dst.bytes[1 + (8u << v)] == 0xa5);
                    TEST_CHECK(!memcmp(dst.bytes + 1, expected[i], 8u << v));
                }
            }
        }
        OK(uc_close(uc));
    }
}

/* State adapters may store the SIMD control word, segment bases and
 * extended-state fields next to each other without natural alignment. */
static void test_packed_controls(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const int ids[] = {UC_X86_REG_MXCSR, UC_X86_REG_FS_BASE, UC_X86_REG_GS_BASE,
                       UC_X86_REG_XCR0, UC_X86_REG_K0, UC_X86_REG_K7};
    const uint32_t mxcsr = 0x3f80;
    const uint64_t values[] = {0, UINT64_C(0x123456788765),
                               UINT64_C(0xabcdef0123), 7,
                               UINT64_C(0x1020304050607080), UINT64_MAX};
    union {
        uint64_t align;
        uint8_t bytes[sizeof(uint64_t) + 2];
    } buf;
    uint8_t *value = buf.bytes + 1;

    for (unsigned m = 0; m < 3; ++m) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
            int id = ids[i];
            bool base = id == UC_X86_REG_FS_BASE || id == UC_X86_REG_GS_BASE;
            bool narrow = id == UC_X86_REG_MXCSR;
            const void *expected = narrow ? (const void *)&mxcsr : &values[i];
            size_t width = narrow ? sizeof(mxcsr) : sizeof(values[i]);
            size_t size = width - 1;
            if (base && modes[m] != UC_MODE_64) {
                continue;
            }
            memset(buf.bytes, 0xa5, sizeof(buf.bytes));
            uc_assert_err(UC_ERR_OVERFLOW, uc_reg_read2(uc, id, value, &size));
            TEST_CHECK(value[0] == 0xa5 && value[width - 1] == 0xa5);
            memcpy(value, expected, width);
            size = sizeof(buf.bytes) - 1;
            OK(uc_reg_write2(uc, id, value, &size));
            TEST_CHECK(size == width);
            memset(buf.bytes, 0xa5, sizeof(buf.bytes));
            size = width - 1;
            uc_assert_err(UC_ERR_OVERFLOW, uc_reg_write2(uc, id, value, &size));
            size = sizeof(buf.bytes) - 1;
            OK(uc_reg_read2(uc, id, value, &size));
            TEST_CHECK(size == width && !memcmp(value, expected, width));
            TEST_CHECK(buf.bytes[0] == 0xa5 && value[width] == 0xa5);
        }
        if (modes[m] != UC_MODE_64) {
            uint32_t base;
            size_t size = sizeof(buf.bytes) - 1;
            OK(uc_reg_read(uc, UC_X86_REG_FS_BASE, &base));
            memset(buf.bytes, 0xa5, sizeof(buf.bytes));
            OK(uc_reg_read2(uc, UC_X86_REG_FS_BASE, value, &size));
            TEST_CHECK(size == sizeof(base) && !memcmp(value, &base, size));
            TEST_CHECK(buf.bytes[0] == 0xa5 && value[sizeof(base)] == 0xa5);
        }
        OK(uc_close(uc));
    }
}

/* The x87 API exposes an 80-bit value even when the host pads floatx80.
 * FPn is a physical register. STn is relative to TOP in the status word. */
static void test_fp_views(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const uint64_t mantissa[] = {UINT64_C(0x8000000000000001), 0, 1, 3,
                                 UINT64_C(0xd23456789abcdef0), 0, 5, 7};
    const uint16_t exponent[] = {0x3fff, 0, 0, 3, 0xbfff, 0x8000, 6, 7};
    const int controls[] = {UC_X86_REG_FPSW, UC_X86_REG_FPCW, UC_X86_REG_FPTAG,
                            UC_X86_REG_FIP, UC_X86_REG_FDP, UC_X86_REG_FOP,
                            UC_X86_REG_FCS, UC_X86_REG_FDS};
    const uint16_t words[] = {5 << 11, 0x037f, 0xe4e4, 0, 0, 0x345, 7, 8};
    const uint64_t pointer = UINT64_C(0xffeeddccbbaa9988);
    enum { width = sizeof(uint64_t) + sizeof(uint16_t) };
    uint8_t expected[8][width];
    union {
        uint64_t align;
        uint8_t bytes[width + 2];
    } buf;
    uint8_t *value = buf.bytes + 1;

    for (unsigned m = 0; m < 3; ++m) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        for (unsigned i = 0; i < 8; ++i) {
            int id = UC_X86_REG_FP0 + i;
            size_t size = width + 1;
            memcpy(expected[i], &mantissa[i], sizeof(uint64_t));
            memcpy(expected[i] + sizeof(uint64_t), &exponent[i], sizeof(uint16_t));
            memcpy(value, expected[i], width);
            OK(uc_reg_write2(uc, id, value, &size));
            TEST_CHECK(size == width);
            memset(buf.bytes, 0xa5, sizeof(buf.bytes));
            size = width - 1;
            uc_assert_err(UC_ERR_OVERFLOW, uc_reg_write2(uc, id, value, &size));
            uc_assert_err(UC_ERR_OVERFLOW, uc_reg_read2(uc, id, value, &size));
            TEST_CHECK(value[0] == 0xa5 && value[width - 1] == 0xa5);
        }
        for (unsigned i = 0; i < sizeof(controls) / sizeof(controls[0]); ++i) {
            int id = controls[i];
            bool wide = id == UC_X86_REG_FIP || id == UC_X86_REG_FDP;
            size_t bytes = wide ? sizeof(pointer) : sizeof(words[i]);
            const void *src = wide ? (const void *)&pointer : &words[i];
            memcpy(value, src, bytes);
            OK(uc_reg_write(uc, id, value));
            memset(buf.bytes, 0xa5, sizeof(buf.bytes));
            OK(uc_reg_read(uc, id, value));
            TEST_CHECK(!memcmp(value, src, bytes));
            TEST_CHECK(buf.bytes[0] == 0xa5 && value[bytes] == 0xa5);
        }
        for (unsigned i = 0; i < 8; ++i) {
            size_t size = width + 1;
            memset(buf.bytes, 0xa5, sizeof(buf.bytes));
            OK(uc_reg_read2(uc, UC_X86_REG_FP0 + i, value, &size));
            TEST_CHECK(size == width && !memcmp(value, expected[i], width));
            TEST_CHECK(buf.bytes[0] == 0xa5 && value[width] == 0xa5);
            OK(uc_reg_read(uc, UC_X86_REG_ST0 + i, value));
            TEST_CHECK(!memcmp(value, expected[(5 + i) % 8], width));
            TEST_CHECK(buf.bytes[0] == 0xa5 && value[width] == 0xa5);
        }
        OK(uc_close(uc));
    }
}

/* Cross-check live views against a saved context. Distinct values catch
 * a pair of swapped offsets even if both live operations use that pair. */
static void test_fp_metadata(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const int ids[] = {UC_X86_REG_FIP, UC_X86_REG_FDP, UC_X86_REG_FCS,
                       UC_X86_REG_FDS, UC_X86_REG_FOP};
    enum { count = sizeof(ids) / sizeof(ids[0]) };
    uint64_t ip = UINT64_C(0x0123456789abcdef);
    uint64_t dp = UINT64_C(0xfedcba9876543210);
    uint16_t cs = 0xc123, ds = 0xd456, opcode = 0xf789;
    void *fields[count] = {&ip, &dp, &cs, &ds, &opcode};
    const size_t sizes[count] = {sizeof(ip), sizeof(dp), sizeof(cs), sizeof(ds),
                                 sizeof(opcode)};
    uint8_t data[count][sizeof(ip) + 2];
    void *out[count];

    for (unsigned m = 0; m < 3; ++m) {
        uc_engine *uc;
        uc_context *ctx;

        TEST_CASE_("%u-bit guest", 16u << m);
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_context_alloc(uc, &ctx));
        memset(data, 0xa5, sizeof(data));
        for (unsigned i = 0; i < count; ++i) {
            out[i] = data[i] + 1;
            memcpy(out[i], fields[i], sizes[i]);
            OK(uc_reg_write(uc, ids[i], out[i]));
        }
        OK(uc_context_save(uc, ctx));
        memset(data, 0xa5, sizeof(data));
        OK(uc_context_reg_read_batch(ctx, ids, out, count));
        for (unsigned i = 0; i < count; ++i) {
            TEST_CHECK(!memcmp(out[i], fields[i], sizes[i]));
            TEST_CHECK(data[i][0] == 0xa5 && data[i][sizes[i] + 1] == 0xa5);
        }

        void *changed[count] = {&dp, &ip, &opcode, &cs, &ds};
        OK(uc_context_reg_write_batch(ctx, ids, changed, count));
        OK(uc_context_restore(uc, ctx));
        memset(data, 0xa5, sizeof(data));
        for (unsigned i = 0; i < count; ++i) {
            OK(uc_reg_read(uc, ids[i], out[i]));
            TEST_CHECK(!memcmp(out[i], changed[i], sizes[i]));
            TEST_CHECK(data[i][0] == 0xa5 && data[i][sizes[i] + 1] == 0xa5);
        }
        TEST_CASE(NULL);
        OK(uc_context_free(ctx));
        OK(uc_close(uc));
    }
}

/* MMn is a view of physical FPn, even when ST0 refers to another slot. */
static void test_mmx_views(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const unsigned top = 3;
    const uint16_t status = top << 11, empty = UINT16_MAX;
    union {
        uint64_t align;
        uint8_t bytes[sizeof(uint64_t) + 2];
    } buf;
    uint8_t *value = buf.bytes + 1;

    for (unsigned m = 0; m < 3; ++m) {
        uc_engine *uc;
        uint16_t word;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_reg_write(uc, UC_X86_REG_FPSW, &status));
        OK(uc_reg_write(uc, UC_X86_REG_FPTAG, &empty));
        for (unsigned i = 0; i < 8; ++i) {
            int id = UC_X86_REG_MM0 + i;
            uint64_t initial = UINT64_C(0x80000000ff00ff00) + i;
            uint64_t changed = UINT64_C(0x0123456789abcdef) - i;
            uint16_t exponent = 0x3fff + i;
            uint8_t fp[sizeof(initial) + sizeof(exponent)];
            size_t size = sizeof(initial) - 1;

            memcpy(fp, &initial, sizeof(initial));
            memcpy(fp + sizeof(initial), &exponent, sizeof(exponent));
            OK(uc_reg_write(uc, UC_X86_REG_FP0 + i, fp));
            memset(buf.bytes, 0xa5, sizeof(buf.bytes));
            uc_assert_err(UC_ERR_OVERFLOW, uc_reg_read2(uc, id, value, &size));
            TEST_CHECK(value[0] == 0xa5 && value[7] == 0xa5);
            size = sizeof(initial) - 1;
            uc_assert_err(UC_ERR_OVERFLOW, uc_reg_write2(uc, id, value, &size));
            size = sizeof(initial) + 1;
            OK(uc_reg_read2(uc, id, value, &size));
            TEST_CHECK(size == sizeof(initial));
            TEST_CHECK(!memcmp(value, &initial, sizeof(initial)));
            TEST_CHECK(buf.bytes[0] == 0xa5 && value[8] == 0xa5);

            memcpy(value, &changed, sizeof(changed));
            size = sizeof(changed) + 1;
            OK(uc_reg_write2(uc, id, value, &size));
            TEST_CHECK(size == sizeof(changed));
            OK(uc_reg_read(uc, UC_X86_REG_FP0 + i, fp));
            TEST_CHECK(!memcmp(fp, &changed, sizeof(changed)));
            TEST_CHECK(!memcmp(fp + sizeof(changed), &exponent, sizeof(exponent)));

            /* With TOP at three, ST5 wraps to physical FP0.
             * MMn always names the physical significand. */
            int st = UC_X86_REG_ST0 + ((i + 8 - top) & 7);
            memset(fp, 0, sizeof(fp));
            OK(uc_reg_read(uc, st, fp));
            TEST_CHECK(!memcmp(fp, &changed, sizeof(changed)));
            TEST_CHECK(!memcmp(fp + sizeof(changed), &exponent,
                               sizeof(exponent)));

            memcpy(fp, &initial, sizeof(initial));
            OK(uc_reg_write(uc, st, fp));
            OK(uc_reg_read(uc, id, value));
            TEST_CHECK(!memcmp(value, &initial, sizeof(initial)));
            TEST_CHECK(buf.bytes[0] == 0xa5 && value[8] == 0xa5);

            memcpy(value, &changed, sizeof(changed));
            OK(uc_reg_write(uc, id, value));
            memset(fp, 0, sizeof(fp));
            size = sizeof(fp);
            OK(uc_reg_read2(uc, UC_X86_REG_FP0 + i, fp, &size));
            TEST_CHECK(!memcmp(fp, &changed, sizeof(changed)));
            TEST_CHECK(!memcmp(fp + sizeof(changed), &exponent,
                               sizeof(exponent)));
        }
        OK(uc_reg_read(uc, UC_X86_REG_FPSW, &word));
        TEST_CHECK(word == status);
        OK(uc_reg_read(uc, UC_X86_REG_FPTAG, &word));
        TEST_CHECK(word == empty);
        OK(uc_close(uc));
    }
}

static void test_mmx_context(void)
{
    const uint8_t code[] = {0x0f, 0x6f, 0xf1}; /* movq mm6, mm1 */
    const uint64_t first = UINT64_C(0x7654321089abcdef);
    const uint64_t second = UINT64_C(0xfedcba9876543210);
    uint64_t value = 0;
    uc_engine *uc;
    uc_context *ctx;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_MM1, &first));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    OK(uc_context_reg_read(ctx, UC_X86_REG_MM1, &value));
    TEST_CHECK(value == first);
    OK(uc_context_reg_write(ctx, UC_X86_REG_MM1, &second));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_MM6, &value));
    TEST_CHECK(value == first);
    OK(uc_context_restore(uc, ctx));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_MM6, &value));
    TEST_CHECK(value == second);
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* An FPSW write changes the physical slot of the next ST0 transfer.
 * MM5 updates the significand in that slot without moving TOP. */
static void test_batch_fp_state(void)
{
    const int ids[] = {
        UC_X86_REG_FPSW, UC_X86_REG_ST0, UC_X86_REG_MM5, UC_X86_REG_FPTAG,
        UC_X86_REG_FPCW, UC_X86_REG_FIP, UC_X86_REG_FDP, UC_X86_REG_FOP,
        UC_X86_REG_MXCSR, UC_X86_REG_FS_BASE, UC_X86_REG_GS_BASE,
    };
    uint16_t status = 5 << 11, tag = 0xf3ff, control = 0x037f, opcode = 0x123;
    uint16_t exponent = 0x3fff;
    uint64_t mm = UINT64_C(0x80000000000000a5);
    uint64_t ip = UINT64_C(0x123400005678), dp = UINT64_C(0x567800001234);
    uint32_t mxcsr = 0x3f80;
    uint64_t fs = UINT64_C(0x112233445566), gs = UINT64_C(0x66778899aabb);
    uint8_t fp[sizeof(mm) + sizeof(exponent)] = {0};
    void *values[] = {&status, fp, &mm, &tag, &control, &ip,
                      &dp, &opcode, &mxcsr, &fs, &gs};
    const size_t widths[] = {2, sizeof(fp), 8, 2, 2, 8, 8, 2, 4, 8, 8};
    enum { count = sizeof(ids) / sizeof(ids[0]) };
    uint8_t out[count][sizeof(fp) + 2];
    void *results[count];
    uc_engine *uc;

    memcpy(fp + sizeof(mm), &exponent, sizeof(exponent));
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_reg_write_batch(uc, ids, values, count));
    memcpy(fp, &mm, sizeof(mm));
    memset(out, 0xa5, sizeof(out));
    for (unsigned i = 0; i < count; ++i) {
        results[i] = out[i] + 1;
    }
    OK(uc_reg_read_batch(uc, ids, results, count));
    for (unsigned i = 0; i < count; ++i) {
        TEST_CHECK(!memcmp(results[i], values[i], widths[i]));
        TEST_CHECK(out[i][0] == 0xa5 && out[i][widths[i] + 1] == 0xa5);
    }
    OK(uc_reg_read(uc, UC_X86_REG_FP5, out[0]));
    TEST_CHECK(!memcmp(out[0], fp, sizeof(fp)));
    OK(uc_close(uc));
}

/* The first full-width read replaces the next two IDs. The next read
 * must leave the full-width GPR path and use the narrower view. */
static void test_batch_qword_ids(void)
{
    const int next[] = {UC_X86_REG_ECX, UC_X86_REG_FS_BASE};
    int ids[] = {UC_X86_REG_RAX, UC_X86_REG_RBX, UC_X86_REG_RCX};
    uint64_t rax, rcx = UINT64_C(0xfedcba9876543210);
    uint64_t fs = UINT64_C(0x123456789abc), base = 0;
    uint32_t ecx = (uint32_t)rcx;
    uint8_t result[sizeof(rcx)], expected[sizeof(rcx)];
    void *values[] = {&ids[1], result, &base};
    uc_engine *uc;

    TEST_ASSERT(sizeof(next) == sizeof(rax));
    memcpy(&rax, next, sizeof(rax));
    memset(result, 0xa5, sizeof(result));
    memset(expected, 0xa5, sizeof(expected));
    memcpy(expected, &ecx, sizeof(ecx));
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
    OK(uc_reg_write(uc, UC_X86_REG_RCX, &rcx));
    OK(uc_reg_write(uc, UC_X86_REG_FS_BASE, &fs));
    OK(uc_reg_read_batch(uc, ids, values, 3));
    TEST_CHECK(!memcmp(ids + 1, next, sizeof(next)));
    TEST_CHECK(!memcmp(result, expected, sizeof(result)));
    TEST_CHECK(base == fs);
    OK(uc_close(uc));
}

/* An XMM read replaces the next four IDs. The first replacement is
 * an x87 read whose ten bytes change the following IDs again. */
static void test_batch_vector_ids(void)
{
    int ids[] = {UC_X86_REG_XMM0, UC_X86_REG_XMM1, UC_X86_REG_XMM2,
                 UC_X86_REG_XMM3, UC_X86_REG_XMM4, -1};
    const int first[] = {UC_X86_REG_FP0, UC_X86_REG_FP1,
                         UC_X86_REG_FP2, UC_X86_REG_FP3};
    const int second[] = {UC_X86_REG_XMM15, UC_X86_REG_FP7, UC_X86_REG_FP3};
    const uint64_t xmm[] = {UINT64_C(0x0123456789abcdef), UINT64_MAX};
    const uint8_t fp[2][10] = {{1, 3, 5, 7, 9}, {2, 4, 6, 8, 10}};
    uint8_t out[3][18];
    void *values[] = {ids + 1, ids + 2, out[0] + 1, out[1] + 1, out[2] + 1};
    uc_engine *uc;

    TEST_ASSERT(sizeof(first) == sizeof(xmm));
    memset(out, 0xa5, sizeof(out));
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_reg_write(uc, UC_X86_REG_XMM0, first));
    OK(uc_reg_write(uc, UC_X86_REG_FP0, second));
    OK(uc_reg_write(uc, UC_X86_REG_XMM15, xmm));
    OK(uc_reg_write(uc, UC_X86_REG_FP7, fp[0]));
    OK(uc_reg_write(uc, UC_X86_REG_FP3, fp[1]));
    OK(uc_reg_read_batch(uc, ids, values, 5));
    TEST_CHECK(ids[1] == UC_X86_REG_FP0);
    TEST_CHECK(ids[5] == -1);
    TEST_CHECK(!memcmp(ids + 2, second, sizeof(second)));
    TEST_CHECK(!memcmp(out[0] + 1, xmm, sizeof(xmm)));
    TEST_CHECK(out[0][0] == 0xa5 && out[0][17] == 0xa5);
    for (unsigned i = 1; i < 3; ++i) {
        TEST_CHECK(!memcmp(out[i] + 1, fp[i - 1], sizeof(fp[0])));
        TEST_CHECK(out[i][0] == 0xa5 && out[i][11] == 0xa5);
    }
    OK(uc_close(uc));
}

/* Mix unaligned vector and x87 buffers. Classify the last values even
 * when a physical slot appears twice in the same batch. */
static void test_batch_packed_runs(void)
{
    const int ids[] = {
        UC_X86_REG_XMM15, UC_X86_REG_XMM0, UC_X86_REG_XMM15,
        UC_X86_REG_FP7,   UC_X86_REG_FP0,  UC_X86_REG_FP7,
        UC_X86_REG_XMM1,  UC_X86_REG_XMM0, UC_X86_REG_FPTAG,
    };
    const unsigned last[] = {2, 7, 2, 5, 4, 5, 6, 7};
    const uint16_t live = 0x3ffc, tags = 0x3ffd;
    const uint64_t mantissa = UINT64_C(0x8000000000000000);
    const uint16_t exponent = 0x3fff;
    const uint64_t seed[] = {7, 11, UINT64_MAX, UINT64_C(0x0102030405060708)};
    enum { count = sizeof(ids) / sizeof(ids[0]) };
    uint8_t input[count][18], expected[count][18], output[count][18];
    uint64_t ymm[4];
    void *src[count], *dst[count];
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_reg_write(uc, UC_X86_REG_YMM15, seed));
    memset(output, 0xa5, sizeof(output));
    memset(expected, 0xa5, sizeof(expected));
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned j = 0; j < sizeof(input[i]); ++j) {
            input[i][j] = 23 * i + j;
        }
        src[i] = input[i] + 1;
        dst[i] = output[i] + 1;
    }
    /* FP0 is zero, FP7 is one and the other six slots are empty. */
    memset(src[4], 0, 10);
    memcpy(src[5], &mantissa, sizeof(mantissa));
    memcpy((uint8_t *)src[5] + sizeof(mantissa), &exponent, sizeof(exponent));
    memcpy(src[count - 1], &live, sizeof(live));
    for (unsigned i = 0; i < count - 1; ++i) {
        memcpy(expected[i] + 1, src[last[i]], i >= 3 && i <= 5 ? 10 : 16);
    }
    memcpy(expected[count - 1] + 1, &tags, sizeof(tags));
    OK(uc_reg_write_batch(uc, ids, src, count));
    OK(uc_reg_read_batch(uc, ids, dst, count));
    TEST_CHECK(!memcmp(output, expected, sizeof(output)));
    OK(uc_reg_read(uc, UC_X86_REG_YMM15, ymm));
    TEST_CHECK(!memcmp(ymm, src[2], 16));
    TEST_CHECK(ymm[2] == seed[2] && ymm[3] == seed[3]);
    OK(uc_close(uc));
}

/* Dword register API writes preserve the high halves both before and
 * after a full-width transfer. Include an extended register as well. */
static void test_batch_long_dwords(void)
{
    const int ids[] = {UC_X86_REG_EAX, UC_X86_REG_R15D,
                       UC_X86_REG_RBX, UC_X86_REG_EBX};
    uint64_t a = UINT64_C(0xabcd0123456789ef);
    uint64_t b = UINT64_C(0xcdef0123456789ab);
    uint64_t r15 = UINT64_C(0x123456789abcdef0);
    uint32_t da = 0x98765432, db = 0x0123abcd, d15 = 0x89abcdef;
    void *values[] = {&da, &d15, &b, &db};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &a));
    OK(uc_reg_write(uc, UC_X86_REG_R15, &r15));
    OK(uc_reg_write_batch(uc, ids, values, 4));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &a));
    OK(uc_reg_read(uc, UC_X86_REG_RBX, &b));
    OK(uc_reg_read(uc, UC_X86_REG_R15, &r15));
    TEST_CHECK(a == UINT64_C(0xabcd012398765432));
    TEST_CHECK(b == UINT64_C(0xcdef01230123abcd));
    TEST_CHECK(r15 == UINT64_C(0x1234567889abcdef));
    OK(uc_close(uc));
}

/* Change widths twice by replacing upcoming IDs. The dword after R15
 * replaces the second ID that the full-width read just produced. */
static void test_batch_mixed_ids(void)
{
    const int next[] = {UC_X86_REG_ECX, UC_X86_REG_RDX};
    uint32_t eax = UC_X86_REG_R15, ecx = UC_X86_REG_R14;
    uint64_t r15, r14 = UINT64_C(0xfedcba9876543210);
    uc_engine *uc;

    memcpy(&r15, next, sizeof(r15));
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
    OK(uc_reg_write(uc, UC_X86_REG_R15, &r15));
    OK(uc_reg_write(uc, UC_X86_REG_R14, &r14));
    for (unsigned checked = 0; checked < 2; ++checked) {
        int ids[] = {UC_X86_REG_EAX, UC_X86_REG_R8D, UC_X86_REG_R9D,
                     UC_X86_REG_R10D, UC_X86_REG_R14D};
        uint64_t wide = 0;
        uint32_t low = 0;
        void *dst[] = {&ids[1], &ids[2], &ids[3], &wide, &low};
        size_t sizes[] = {8, 8, 8, 8, 8};
        const size_t expected[] = {4, 8, 4, 8, 4};

        if (checked) {
            OK(uc_reg_read_batch2(uc, ids, dst, sizes, 5));
            TEST_CHECK(!memcmp(sizes, expected, sizeof(sizes)));
        } else {
            OK(uc_reg_read_batch(uc, ids, dst, 5));
        }
        TEST_CHECK(ids[1] == UC_X86_REG_R15 && ids[2] == UC_X86_REG_ECX);
        TEST_CHECK(ids[3] == UC_X86_REG_R14);
        TEST_CHECK(wide == r14 && low == (uint32_t)r14);
    }
    OK(uc_close(uc));
}

/* Read a dword from its own capacity after it has been updated. A short
 * qword must leave both that register and the remaining sizes alone. */
static void test_batch_mixed_limits(void)
{
    const int ids[] = {UC_X86_REG_R15, UC_X86_REG_R15D, UC_X86_REG_RBX,
                       UC_X86_REG_EBX};
    uint64_t first = UINT64_C(0xfedcba9876543210);
    uint64_t keep = UINT64_C(0xabcd0123456789ef), got = 0;
    size_t sizes[] = {16, SIZE_MAX, 7, 16};
    const size_t expected[] = {8, 4, 7, 16};
    const void *src[] = {&first, &sizes[1], &first, &first};
    uint32_t low;
    uc_engine *uc;

    memcpy(&low, &expected[1], sizeof(low));
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_reg_write(uc, UC_X86_REG_RBX, &keep));
    uc_assert_err(UC_ERR_OVERFLOW,
                  uc_reg_write_batch2(uc, ids, src, sizes, 4));
    TEST_CHECK(!memcmp(sizes, expected, sizeof(sizes)));
    OK(uc_reg_read(uc, UC_X86_REG_R15, &got));
    TEST_CHECK(got == (UINT64_C(0xfedcba9800000000) | low));
    OK(uc_reg_read(uc, UC_X86_REG_RBX, &got));
    TEST_CHECK(got == keep);
    OK(uc_close(uc));
}

/* Repeated IDs and overlapping views must behave like sequential calls,
 * including at odd addresses and across the low/high XMM boundary. */
static void test_batch_order(void)
{
    const int ids[] = {
        UC_X86_REG_EAX, UC_X86_REG_AX, UC_X86_REG_AH, UC_X86_REG_XMM7,
        UC_X86_REG_FP3, UC_X86_REG_YMM0, UC_X86_REG_XMM0, UC_X86_REG_FP7,
        UC_X86_REG_XMM1, UC_X86_REG_FP3, UC_X86_REG_XMM2, UC_X86_REG_FP0,
        UC_X86_REG_RAX, UC_X86_REG_R15, UC_X86_REG_R15D, UC_X86_REG_XMM15,
        UC_X86_REG_ZMM16, UC_X86_REG_XMM16, UC_X86_REG_YMM31, UC_X86_REG_XMM31,
        UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_R10, UC_X86_REG_R11,
    };
    enum { count = sizeof(ids) / sizeof(ids[0]), bytes = 66 };
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    uint8_t data[count][bytes], expected[count][bytes], actual[count][bytes];
    void *src[count], *dst[count];

    for (unsigned m = 0; m < 3; ++m) {
        uc_engine *one, *batch;
        unsigned n = 0;
        while (n < count &&
               (modes[m] == UC_MODE_64 || ids[n] != UC_X86_REG_RAX)) {
            ++n;
        }
        OK(uc_open(UC_ARCH_X86, modes[m], &one));
        OK(uc_open(UC_ARCH_X86, modes[m], &batch));
        for (unsigned i = 0; i < n; ++i) {
            for (unsigned j = 0; j < bytes; ++j) {
                data[i][j] = (uint8_t)(19 * i + 37 * j);
            }
            src[i] = data[i] + 1;
            dst[i] = actual[i] + 1;
            OK(uc_reg_write(one, ids[i], src[i]));
        }
        OK(uc_reg_write_batch(batch, ids, src, n));
        memset(expected, 0xa5, sizeof(expected));
        memset(actual, 0xa5, sizeof(actual));
        for (unsigned i = 0; i < n; ++i) {
            OK(uc_reg_read(one, ids[i], expected[i] + 1));
            OK(uc_reg_read(batch, ids[i], dst[i]));
        }
        TEST_CHECK(!memcmp(expected, actual, sizeof(actual)));
        memset(actual, 0xa5, sizeof(actual));
        OK(uc_reg_read_batch(one, ids, dst, n));
        TEST_CHECK(!memcmp(expected, actual, sizeof(actual)));
        OK(uc_close(batch));
        OK(uc_close(one));
    }
}

/* Dword reads can change later IDs, including the width of the next
 * transfer. Consume each ID only once the previous output is stored. */
static void test_batch_dword_ids(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX,
                        UC_X86_REG_EBX, UC_X86_REG_ESI};
    const int dl = UC_X86_REG_DL;
    uint32_t a = UC_X86_REG_ECX, c = UC_X86_REG_DL, d = 0x8bcd1234;
    uint32_t b = UC_X86_REG_EDX, si = 0xfedcba98;
    void *src[] = {&a, &c, &d, &b, &si};
    enum { Count = sizeof(regs) / sizeof(regs[0]) };

    for (unsigned i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        uc_engine *uc;
        int ids[] = {UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_EDX,
                     UC_X86_REG_EBX, UC_X86_REG_ESI};
        uint8_t out[6], expected[6];
        uint32_t full = 0, last = 0;
        uint8_t low = 0xa5;
        void *part = &low;
        void *dst[] = {&ids[1], &ids[3], &full, out + 1, &last};

        memset(out, 0x55, sizeof(out));
        memcpy(expected, out, sizeof(expected));
        expected[1] = (uint8_t)d;
        OK(uc_open(UC_ARCH_X86, modes[i], &uc));
        OK(uc_reg_write_batch(uc, regs, src, Count));
        OK(uc_reg_read_batch(uc, ids, dst, Count));
        TEST_CHECK(ids[1] == UC_X86_REG_ECX && ids[3] == UC_X86_REG_DL);
        TEST_CHECK(full == d && last == si);
        TEST_CHECK(!memcmp(out, expected, sizeof(out)));

        /* A one-register batch still respects the selected view. */
        OK(uc_reg_write_batch(uc, &dl, &part, 1));
        OK(uc_reg_read_batch(uc, &regs[2], &dst[2], 1));
        TEST_CHECK(full == ((d & ~0xffu) | low));
        OK(uc_close(uc));
    }
}

/* Each checked transfer consumes its size at the point of use. A read
 * can replace a later capacity, and a write can read an earlier size. */
static void test_batch_capacity_order(void)
{
    const int acc = sizeof(size_t) == 8 ? UC_X86_REG_RAX : UC_X86_REG_EAX;
    const int read_ids[] = {acc, UC_X86_REG_BX, UC_X86_REG_CL};
    const int write_ids[] = {UC_X86_REG_BX, acc, UC_X86_REG_CL};
    size_t sizes[] = {16, 16, 16};
    size_t one = 1, out = 0;
    uint16_t b = 0x1234, read_b = 0xcafe;
    uint8_t c = 42, read_c = 0xcc;
    void *dst[] = {&sizes[1], &read_b, &read_c};
    const void *src[] = {&b, &sizes[0], &c};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_reg_write(uc, acc, &one));
    uc_assert_err(UC_ERR_OVERFLOW,
                  uc_reg_read_batch2(uc, read_ids, dst, sizes, 3));
    TEST_CHECK(sizes[0] == sizeof(one) && sizes[1] == 1 && sizes[2] == 16);
    TEST_CHECK(read_b == 0xcafe && read_c == 0xcc);

    sizes[0] = sizes[1] = 16;
    OK(uc_reg_write_batch2(uc, write_ids, src, sizes, 3));
    TEST_CHECK(sizes[0] == sizeof(b) && sizes[1] == sizeof(out) &&
               sizes[2] == sizeof(c));
    OK(uc_reg_read(uc, acc, &out));
    OK(uc_reg_read(uc, UC_X86_REG_BX, &read_b));
    OK(uc_reg_read(uc, UC_X86_REG_CL, &read_c));
    TEST_CHECK(out == sizeof(b) && read_b == b && read_c == c);
    OK(uc_close(uc));
}

/* Checked batches stop at the first small buffer. Unchecked transfers
 * must use the same register layout, including in saved contexts. */
static void test_register_batches(void)
{
    const int ids[] = {UC_X86_REG_EAX, UC_X86_REG_XMM0, UC_X86_REG_ECX};
    uint64_t lanes[] = {UINT64_C(0x8123456789abcdef), 47};
    uint64_t vector[2] = {0};
    uint32_t a = 1, c = 2, read_a = 0, read_c = 0;
    void *src[] = {&a, lanes, &c};
    const void *checked[] = {&a, lanes, &c};
    void *dst[] = {&read_a, vector, &read_c};
    uc_engine *uc;
    uc_context *ctx;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    for (unsigned saved = 0; saved < 2; ++saved) {
        size_t sizes[] = {8, 15, 8};
        /* An absent size in a checked API must not select an unchecked
         * register transfer, including through a saved context. */
        uint32_t guard = 0xcccccccc;
        uc_assert_err(UC_ERR_ARG,
                      saved ? uc_context_reg_read2(ctx, ids[0], &guard, NULL) :
                              uc_reg_read2(uc, ids[0], &guard, NULL));
        TEST_CHECK(guard == 0xcccccccc);
        uc_assert_err(UC_ERR_ARG,
                      saved ? uc_context_reg_write2(ctx, ids[2], &guard, NULL) :
                              uc_reg_write2(uc, ids[2], &guard, NULL));
        uc_assert_err(UC_ERR_OVERFLOW,
                      saved ? uc_context_reg_write_batch2(ctx, ids, checked,
                                                          sizes, 3) :
                              uc_reg_write_batch2(uc, ids, checked, sizes, 3));
        TEST_CHECK(sizes[0] == sizeof(a) && sizes[1] == 15 && sizes[2] == 8);
        read_a = read_c = 0;
        memset(vector, 0, sizeof(vector));
        OK(saved ? uc_context_reg_read_batch(ctx, ids, dst, 3) :
                   uc_reg_read_batch(uc, ids, dst, 3));
        TEST_CHECK(read_a == a && read_c == 0 && !vector[0] && !vector[1]);
        OK(saved ? uc_context_reg_write_batch(ctx, ids, src, 3) :
                   uc_reg_write_batch(uc, ids, src, 3));
        read_a = 0;
        uc_assert_err(UC_ERR_OVERFLOW,
                      saved ? uc_context_reg_read_batch2(ctx, ids, dst, sizes, 3) :
                              uc_reg_read_batch2(uc, ids, dst, sizes, 3));
        TEST_CHECK(read_a == a && read_c == 0 && !vector[0] && !vector[1]);
        sizes[1] = sizeof(vector);
        OK(saved ? uc_context_reg_read_batch2(ctx, ids, dst, sizes, 3) :
                   uc_reg_read_batch2(uc, ids, dst, sizes, 3));
        TEST_CHECK(read_a == a && read_c == c &&
                   !memcmp(lanes, vector, sizeof(lanes)));
        TEST_CHECK(sizes[1] == sizeof(vector) && sizes[2] == sizeof(c));
    }
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* A 32-bit general register keeps the upper half in long mode. EIP
 * clears it. IP preserves the rest of RIP only in long mode. */
static void test_live_subregisters(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const uint64_t seed = UINT64_C(0x1122334455667788);
    const uint32_t low = 0x89abcdef;
    const uint16_t ip = 0x7654;
    const uint8_t ah = 0x2d;
    uint64_t packed[2];
    uint8_t *bytes = (uint8_t *)packed + 1;

    for (unsigned i = 0; i < 3; i++) {
        bool wide = modes[i] == UC_MODE_64;
        int reg = wide ? UC_X86_REG_RAX : UC_X86_REG_EAX;
        int pc = wide ? UC_X86_REG_RIP : UC_X86_REG_EIP;
        uint64_t upper = wide ? seed & ~UINT64_C(0xffffffff) : 0;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_X86, modes[i], &uc));
        write_reg(uc, reg, seed, wide);
        memcpy(bytes, &low, sizeof(low));
        OK(uc_reg_write(uc, UC_X86_REG_EAX, bytes));
        OK(uc_reg_write(uc, UC_X86_REG_AH, &ah));
        TEST_CHECK(read_reg(uc, reg, wide) == (upper | 0x89ab2def));

        memset(packed, 0x5c, sizeof(packed));
        OK(uc_reg_read(uc, UC_X86_REG_AH, bytes));
        TEST_CHECK(bytes[-1] == 0x5c && bytes[0] == ah && bytes[1] == 0x5c);

        write_reg(uc, pc, seed, wide);
        OK(uc_reg_write(uc, UC_X86_REG_IP, &ip));
        TEST_CHECK(read_reg(uc, pc, wide) ==
                   (wide ? UINT64_C(0x1122334455667654) : ip));
        OK(uc_reg_write(uc, UC_X86_REG_EIP, &low));
        TEST_CHECK(read_reg(uc, pc, wide) == low);
        OK(uc_close(uc));
    }
}

static void test_live_vector_views(void)
{
    uint64_t lanes[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint64_t ymm[] = {11, 12, 13, 14};
    const uint64_t xmm[] = {21, 22};
    uint64_t packed[9];
    uint8_t *bytes = (uint8_t *)packed + 1;
    size_t size = sizeof(lanes);
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_reg_write2(uc, UC_X86_REG_ZMM15, lanes, &size));
    memcpy(bytes, ymm, sizeof(ymm));
    OK(uc_reg_write(uc, UC_X86_REG_YMM15, bytes));
    memcpy(bytes, xmm, sizeof(xmm));
    OK(uc_reg_write(uc, UC_X86_REG_XMM15, bytes));
    memcpy(lanes, ymm, sizeof(ymm));
    memcpy(lanes, xmm, sizeof(xmm));

    memset(packed, 0x5c, sizeof(packed));
    OK(uc_reg_read(uc, UC_X86_REG_YMM15, bytes));
    TEST_CHECK(!memcmp(lanes, bytes, sizeof(ymm)));
    TEST_CHECK(bytes[-1] == 0x5c && bytes[sizeof(ymm)] == 0x5c);
    OK(uc_reg_read2(uc, UC_X86_REG_ZMM15, bytes, &size));
    TEST_CHECK(!memcmp(lanes, bytes, sizeof(lanes)));
    OK(uc_close(uc));
}

static void redirect_by_ip(uc_engine *uc, uint64_t pc, uint32_t size,
                           void *opaque)
{
    const uint16_t next = Code + 2;

    ++*(unsigned *)opaque;
    OK(uc_reg_write(uc, UC_X86_REG_IP, &next));
}

static void test_live_ip_redirect(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const uint8_t code[] = {0xb0, 0x7f, 0xfe, 0xc0}; /* mov al,127; inc al */

    for (unsigned i = 0; i < 3; i++) {
        unsigned hits = 0;
        uint8_t al = 0x23;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_X86, modes[i], &uc));
        OK(uc_reg_write(uc, UC_X86_REG_AL, &al));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, redirect_by_ip, &hits, Code,
                       Code));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_AL, &al));
        TEST_CHECK(hits == 1 && al == 0x24);
        OK(uc_close(uc));
    }
}

static void test_pc_widths(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const int regs[] = {UC_X86_REG_IP, UC_X86_REG_EIP, UC_X86_REG_RIP};
    for (unsigned i = 0; i < 3; ++i) {
        uc_engine *uc;
        uint64_t initial = UINT64_C(0x1122334455667788);
        OK(uc_open(UC_ARCH_X86, modes[i], &uc));
        if (i == 2) {
            OK(uc_reg_write(uc, UC_X86_REG_RIP, &initial));
        } else {
            uint32_t low = (uint32_t)initial;
            OK(uc_reg_write(uc, UC_X86_REG_EIP, &low));
        }
        for (unsigned j = 0; j < (i == 2 ? 3 : 2); ++j) {
            uint64_t value = UINT64_MAX;
            size_t bytes = (2u << j) - 1;
            uc_assert_err(UC_ERR_OVERFLOW,
                          uc_reg_read2(uc, regs[j], &value, &bytes));
            TEST_CHECK(value == UINT64_MAX);
            bytes = sizeof(value);
            OK(uc_reg_read2(uc, regs[j], &value, &bytes));
            TEST_CHECK(bytes == (2u << j));
            if (j == 0) {
                uint16_t ip;
                memcpy(&ip, &value, sizeof(ip));
                TEST_CHECK(ip == (uint16_t)initial);
            } else if (j == 1) {
                uint32_t eip;
                memcpy(&eip, &value, sizeof(eip));
                TEST_CHECK(eip == (uint32_t)initial);
            } else {
                TEST_CHECK(value == initial);
            }
            /* Both PC directions must also work on packed buffers. */
            uint64_t packed[2] = {0};
            uint8_t *data = (uint8_t *)packed + 1;
            memset(data, 0x69, bytes);
            OK(uc_reg_write2(uc, regs[j], data, &bytes));
            memset(data, 0, bytes);
            OK(uc_reg_read2(uc, regs[j], data, &bytes));
            TEST_CHECK(data[0] == 0x69 && data[bytes - 1] == 0x69);
            if (i == 2) {
                OK(uc_reg_write(uc, UC_X86_REG_RIP, &initial));
            } else {
                uint32_t eip = (uint32_t)initial;
                OK(uc_reg_write(uc, UC_X86_REG_EIP, &eip));
            }
        }
        OK(uc_close(uc));
    }
}

static void count_access(uc_engine *uc, uc_mem_type type, uint64_t addr,
                         int size, int64_t value, void *opaque)
{
    TEST_CHECK(size == 4);
    ++*(unsigned *)opaque;
}

static uint32_t read_word(uc_engine *uc, uint64_t addr)
{
    uint32_t value;
    OK(uc_mem_read(uc, addr, &value, sizeof(value)));
    return LEINT32(value);
}

/* A forward Jcc skips a comparison and its dependent ADC or SBB. Use a
 * different page halfway through the stream. Compare both complete and
 * partial executions with a block observer forcing ordinary translation. */
static void test_conditional_carry(void)
{
    const int check[] = {UC_X86_REG_EAX, UC_X86_REG_EDX, UC_X86_REG_EDI,
                         UC_X86_REG_EIP, UC_X86_REG_EFLAGS};
    uint8_t data[2 * Page];
    uint32_t state = 0x12435768;
    for (unsigned i = 0; i < sizeof(data); ++i) {
        data[i] = next_value(&state) >> 24;
    }
    for (unsigned mode = 0; mode < 2; ++mode) {
        uc_engine *cpu[2];
        uc_hook hook;
        for (unsigned j = 0; j < 2; ++j) {
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32, &cpu[j]));
            OK(uc_mem_map(cpu[j], Code, Page, UC_PROT_ALL));
            OK(uc_mem_map(cpu[j], Data, sizeof(data), UC_PROT_READ));
            OK(uc_mem_write(cpu[j], Data, data, sizeof(data)));
        }
        OK(uc_hook_add(cpu[1], &hook, UC_HOOK_BLOCK, unreachable_block,
                       NULL, Data, Data));
        for (unsigned cond = 0; cond < 16; ++cond) {
            for (unsigned sub = 0; sub < 2; ++sub) {
                uint8_t code[] = {
                    0x8b, 0x57, 4,                 /* mov edx,[edi+4] */
                    0x39, 0x17, 0x70 + cond, 6,    /* cmp [edi],edx / jcc */
                    0x39, 0x57, 8,                 /* cmp [edi+8],edx */
                    0x83, sub ? 0xd8 : 0xd0,       /* sbb/adc eax,imm8 */
                    cond & 1 ? 0xff : 0,
                    0x83, 0xc7, 4, 0x39, 0xf7,     /* add edi,4 / cmp edi,esi */
                    0x75, 0xec,                    /* jne start */
                };
                for (unsigned partial = 0; partial < 2; ++partial) {
                    uint32_t ptr = Data + Page - 68, end = ptr + 4 * 173;
                    uint32_t seed = next_value(&state);
                    unsigned budget = partial ? 351 + cond : 0;
                    for (unsigned j = 0; j < 2; ++j) {
                        OK(uc_mem_write(cpu[j], Code, code, sizeof(code)));
                        OK(uc_reg_write(cpu[j], UC_X86_REG_EDI, &ptr));
                        OK(uc_reg_write(cpu[j], UC_X86_REG_ESI, &end));
                        OK(uc_reg_write(cpu[j], UC_X86_REG_EAX, &seed));
                        OK(uc_emu_start(cpu[j], Code, Code + sizeof(code),
                                        0, budget));
                    }
                    for (unsigned r = 0; r < sizeof(check) / sizeof(check[0]);
                         ++r) {
                        TEST_CHECK(read_reg(cpu[0], check[r], false) ==
                                   read_reg(cpu[1], check[r], false));
                        TEST_MSG("mode=%u cond=%u sub=%u partial=%u reg=%d",
                                 mode, cond, sub, partial, check[r]);
                    }
                }
            }
        }
        OK(uc_close(cpu[0]));
        OK(uc_close(cpu[1]));
    }
}

/* Compare a conditional output stream with observed execution. Exercise
 * in-place filtering, independent page boundaries and the exact write
 * fault, including the two different architectural index update orders. */
static void check_filter(const uint8_t *code, unsigned size, bool wide,
                         bool copy)
{
    enum { Output = Data + 2 * Page, Words = 197 };
    const int regs32[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX,
                          UC_X86_REG_EDI, UC_X86_REG_EIP};
    const int regs64[] = {UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX,
                          UC_X86_REG_RDI, UC_X86_REG_RIP};
    const int *regs = wide ? regs64 : regs32;
    uint8_t data[3 * Page], result[2][sizeof(data)];
    uint32_t state = 0x85969240;
    uc_engine *cpu[2];
    uc_hook observer;

    for (unsigned i = 0; i < sizeof(data); ++i) {
        data[i] = next_value(&state) >> 24;
    }
    for (unsigned j = 0; j < 2; ++j) {
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &cpu[j]));
        OK(uc_mem_map(cpu[j], Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(cpu[j], Code, code, size));
        OK(uc_mem_map(cpu[j], Data, sizeof(data), UC_PROT_ALL));
    }
    OK(uc_hook_add(cpu[1], &observer, UC_HOOK_BLOCK, unreachable_block, NULL,
                   Data, Data));
    for (unsigned pass = 0; pass < (wide && copy ? 7 : 6); ++pass) {
        uint32_t ptr = Data + Page - 124, end = ptr + 4 * Words;
        uint32_t threshold = pass == 4 ? 0 : 0x80000000;
        uint32_t base = pass == 1 ? ptr : pass == 4 ? Output + Page :
                        pass == 6 ? Output + 40 : Output - 88;
        uint64_t count = pass == 6 ? UINT32_MAX - 9 : 0;
        uint64_t seed = UINT64_C(0xabcdef9876543210);
        unsigned writes[2] = {0};
        uc_err expected = pass == 2 ? UC_ERR_WRITE_PROT : UC_ERR_OK;
        for (unsigned j = 0; j < 2; ++j) {
            uc_engine *uc = cpu[j];
            uc_hook hook;
            if (pass == 6) {
                /* A copied dword index wraps back to the low allocation. */
                OK(uc_mem_map(uc, Output + (UINT64_C(1) << 34), Page,
                              UC_PROT_ALL));
            }
            OK(uc_mem_protect(uc, Output, Page,
                              pass == 2 ? UC_PROT_READ : UC_PROT_ALL));
            OK(uc_mem_write(uc, Data, data, sizeof(data)));
            if (pass == 3) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, count_access,
                               &writes[j], Output, Output + Page - 1));
            }
            write_reg(uc, regs[0], seed, wide);
            write_reg(uc, regs[1], count, wide);
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &ptr));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &end));
            OK(uc_reg_write(uc, UC_X86_REG_EBX, &base));
            OK(uc_reg_write(uc, UC_X86_REG_EBP, &threshold));
            uc_assert_err(expected, uc_emu_start(uc, Code, Code + size, 0,
                                                 pass == 5 ? 659 : 0));
            OK(uc_mem_read(uc, Data, result[j], sizeof(data)));
            if (pass == 3) {
                OK(uc_hook_del(uc, hook));
            }
        }
        TEST_CHECK(memcmp(result[0], result[1], sizeof(data)) == 0);
        TEST_CHECK(writes[0] == writes[1] && (pass != 3 || writes[0]));
        TEST_CHECK(read_reg(cpu[0], UC_X86_REG_EFLAGS, false) ==
                   read_reg(cpu[1], UC_X86_REG_EFLAGS, false));
        for (unsigned i = 0; i < sizeof(regs32) / sizeof(regs32[0]); ++i) {
            TEST_CHECK(read_reg(cpu[0], regs[i], wide) ==
                       read_reg(cpu[1], regs[i], wide));
            TEST_MSG("wide=%d copy=%d pass=%u reg=%d", wide, copy, pass,
                     regs[i]);
        }
        if (pass == 6) {
            for (unsigned i = 0; i < 10; ++i) {
                uint64_t addr = Output + (UINT64_C(1) << 34) + 4 * i;
                TEST_CHECK(read_word(cpu[0], addr) == read_word(cpu[1], addr));
            }
        }
    }
    OK(uc_close(cpu[0]));
    OK(uc_close(cpu[1]));
}

static void test_conditional_output(void)
{
    for (unsigned wide = 0; wide < 2; ++wide) {
        uint8_t direct[] = {
            0x8b, 0x17, 0x39, 0xea, 0x73, 6, /* mov edx,[edi] / cmp edx,ebp / jae */
            0x89, 0x14, 0x8b,                /* mov [ebx+ecx*4],edx */
            wide ? 0x48 : 0x83, wide ? 0xff : 0xc1, wide ? 0xc1 : 1,
            0x83, 0xc7, 4, 0x39, 0xf7, 0x75, 0xed,
        };
        const uint8_t copy[] = {
            0x8b, 0x17, 0x39, 0xea, 0x73, 7,
            0x89, 0xc8, 0xff, 0xc1,          /* mov eax,ecx / inc ecx */
            0x89, 0x14, 0x83,                /* mov [ebx+eax*4],edx */
            0x83, 0xc7, 4, 0x39, 0xf7, 0x75, 0xec,
        };
        check_filter(direct, sizeof(direct), wide, false);
        check_filter(copy, sizeof(copy), wide, true);
    }
}

static void count_header(uc_engine *uc, uint64_t pc, uint32_t size,
                         void *opaque)
{
    ++*(unsigned *)opaque;
}

/* Both paths jump to a comparison before the loop's public entry TB.
 * Changing just that earlier header must retire the fast path. */
static void test_rotated_loop(void)
{
    uint8_t code[] = {
        0x83, 0xc7, 2, 0x39, 0xfe, 0x74, 20,  /* add edi,2 / cmp esi,edi / je */
        0x39, 0xd8, 0x73, 4,                  /* cmp eax,ebx / jae */
        0xff, 0xc1, 0xff, 0xc3,               /* inc ecx / inc ebx */
        0x83, 0xc0, 1, 0x39, 0xe8, 0x73, 0xea, /* add eax,1 / cmp eax,ebp / jae */
        0x83, 0xc2, 1, 0xeb, 0xe5,            /* add edx,1 / jmp header */
    };
    enum { Header = 7, Limit = 240 };
    for (unsigned wide = 0; wide < 2; ++wide) {
        for (unsigned split = 0; split < 2; ++split) {
            uint64_t pc = split ? Code + Page - Header : Code;
            uc_engine *uc;
            uc_hook hook;
            unsigned visits = 0;
            OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
            OK(uc_mem_map(uc, Code, 2 * Page, UC_PROT_ALL));
            code[2] = 2;
            OK(uc_mem_write(uc, pc, code, sizeof(code)));
            for (unsigned pass = 0; pass < 7; ++pass) {
                uint32_t zero = 0, one = 1, threshold = 31, limit = Limit;
                uint64_t until = pc + sizeof(code);
                if (pass == 1) {
                    code[2] = 4;
                    OK(uc_mem_write(uc, pc + 2, code + 2, 1));
                    OK(uc_ctl_remove_cache(uc, pc + 2, pc + 3));
                } else if (pass == 2) {
                    until = pc;
                } else if (pass == 4) {
                    until = pc + 3;
                } else if (pass == 5) {
                    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, count_header,
                                   &visits, pc, pc));
                } else if (pass == 6) {
                    OK(uc_hook_del(uc, hook));
                }
                OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
                OK(uc_reg_write(uc, UC_X86_REG_EBX, &one));
                OK(uc_reg_write(uc, UC_X86_REG_ECX, &zero));
                OK(uc_reg_write(uc, UC_X86_REG_EDX, &zero));
                OK(uc_reg_write(uc, UC_X86_REG_EDI, &zero));
                OK(uc_reg_write(uc, UC_X86_REG_ESI, &limit));
                OK(uc_reg_write(uc, UC_X86_REG_EBP, &threshold));
                OK(uc_emu_start(uc, pc + Header, until, 0, 0));
                unsigned n = pass == 2 || pass == 4 ? 1 : Limit / code[2];
                TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == n);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == n + 1);
                TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == n);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) ==
                           (n < threshold ? n : threshold - 1));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EDI, false) ==
                           (pass == 2 ? 0 : n * code[2]));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == until);
                TEST_CHECK(visits == (pass >= 5 ? Limit / 4 : 0));
                uc_tb tb;
                OK(uc_ctl_request_cache(uc, pc + Header, &tb));
                TEST_CHECK(tb.size == 4 && tb.icount == 2);
            }
            OK(uc_close(uc));
        }
    }
    const uint8_t filter[] = {
        0x83, 0xc7, 4, 0x39, 0xfe, 0x74, 0x1d,
        0x8b, 0x17, 0x39, 0xea, 0x73, 7,
        0x89, 0xc8, 0xff, 0xc1, 0x89, 0x14, 0x83,
        0x8b, 0x57, 1, 0x39, 0xea, 0x73, 0xe5,
        0x89, 0xc8, 0xff, 0xc1, 0x89, 0x14, 0x83, 0xeb, 0xdc,
    };
    check_filter(filter, sizeof(filter), false, true);
    check_filter(filter, sizeof(filter), true, true);
}

/* After each pair of inputs, compare (index + bias) against one. The
 * unsigned carry differs from comparing the index to (one - bias).
 * A fault on the next load exposes the exact previous comparison. */
static void test_biased_loop(void)
{
    enum { Trips = 103, Resident = 32 };
    for (unsigned wide = 0; wide < 2; ++wide) {
        uint8_t code[32];
        unsigned n = 0;
        if (wide) {
            code[n++] = 0x48;
        }
        code[n++] = 0x8d; /* lea ebx,[edi+ebp] */
        code[n++] = 0x1c;
        code[n++] = 0x2f;
        const uint8_t ops[] = {0xc3, 0xc7, 0xfb};
        for (unsigned i = 0; i < 3; ++i) {
            if (wide) {
                code[n++] = 0x48;
            }
            code[n++] = 0x83; /* add ebx,2 / add edi,2 / cmp ebx,1 */
            code[n++] = ops[i];
            code[n++] = i == 2 ? 1 : 2;
        }
        code[n++] = 0x74;
        code[n++] = 12;
        unsigned header = n;
        const uint8_t body[] = {
            0x8b, 0x14, 0xbe, 0x39, 0xc2, /* mov edx,[esi+edi*4] / cmp edx,eax */
            0x73, -(int)header - 7,        /* jae header */
            0x83, 0xc1, 1, 0xeb, -(int)header - 12,
        };
        memcpy(code + n, body, sizeof(body));
        n += sizeof(body);
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
        OK(uc_mem_write(uc, Code, code, n));
        for (unsigned fault = 0; fault < 2; ++fault) {
            uint32_t base = fault ? Data + Page - 4 - 8 * Resident : Data;
            uint32_t index = 1, count = 0;
            uint64_t bias = -(uint64_t)(2 * Trips);
            uint32_t low = (uint32_t)bias;
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &base));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &index));
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &index));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
            if (wide) {
                OK(uc_reg_write(uc, UC_X86_REG_RBP, &bias));
            } else {
                OK(uc_reg_write(uc, UC_X86_REG_EBP, &low));
            }
            uc_err err = uc_emu_start(uc, Code + header, Code + n, 0, 0);
            TEST_CHECK(err == (fault ? UC_ERR_READ_UNMAPPED : UC_ERR_OK));
            unsigned trips = fault ? Resident : Trips;
            uint64_t temp = bias + 2 * trips + 1;
            TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) ==
                       Code + (fault ? header : n));
            TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == trips);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EDI, false) == 2 * trips + 1);
            TEST_CHECK(read_reg(uc, wide ? UC_X86_REG_RBX : UC_X86_REG_EBX,
                                wide) == (wide ? temp : (uint32_t)temp));
            TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                       (fault ? 0x84 : 0x44));
        }
        OK(uc_close(uc));
    }
}

/* Walk a byte stream and update an independent table. The largest
 * legal index lands at the last word of the resident page. Moving the
 * table by one word must return to TCG before touching the next page. */
static void test_byte_table(void)
{
    const uint8_t code[] = {
        0x0f, 0xb6, 0x17,       /* movzx edx,byte [edi] */
        0x83, 0x04, 0x93, 1,    /* add dword [ebx+edx*4],1 */
        0xff, 0xc7,             /* inc edi */
        0x39, 0xf7, 0x75, 0xf3, /* cmp edi,esi / jne */
    };
    enum { Entries = 256, Table = Data + 2 * Page - Entries * 4 };
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    uint8_t input[Entries];
    uint32_t zeros[Entries] = {0};

    for (unsigned i = 0; i < Entries; ++i) {
        input[i] = 255 - i;
    }
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_hook hook;
        unsigned writes = 0;
        uint32_t base = Table, src = Data, end = Data + Entries;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_mem_write(uc, Data, input, sizeof(input)));
        OK(uc_reg_write(uc, UC_X86_REG_EBX, &base));
        OK(uc_reg_write(uc, UC_X86_REG_ESI, &end));
        for (unsigned pass = 0; pass < 4; ++pass) {
            if (pass == 2) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, count_access,
                               &writes, Table, Table + sizeof(zeros) - 1));
            } else if (pass == 3) {
                OK(uc_hook_del(uc, hook));
            }
            OK(uc_mem_write(uc, base, zeros, sizeof(zeros)));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &src));
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0,
                            pass == 1 ? 5 * 64 + 2 : 0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_EDI, false) ==
                       (pass == 1 ? Data + 64 : end));
            TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) ==
                       Code + (pass == 1 ? 7 : sizeof(code)));
            for (unsigned i = 0; i < Entries; ++i) {
                TEST_CHECK(read_word(uc, Table + i * 4) ==
                           (pass != 1 || i >= Entries - 65));
            }
            TEST_CHECK(writes == (pass >= 2 ? Entries : 0));
        }
        base += 4;
        OK(uc_reg_write(uc, UC_X86_REG_EBX, &base));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &src));
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDI, false) == Data);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == 255);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 3);
        OK(uc_close(uc));
    }
}

/* Change operands, code bytes and RAM mappings after repeated calls. A
 * cached decode must not retain an address or bypass a changed permission. */
static void test_hot_short(void)
{
    /* mov eax,[edi] / add eax,edx / xor eax,imm / mov [edi],eax /
     * add edx,edx. The last instruction reads its own destination. */
    uint8_t code[] = {0x8b, 7, 1, 0xd0, 0x83, 0xf0, 7, 0x89, 7, 1, 0xd2};
    uint64_t start = Code + Page - sizeof(code);
    for (unsigned wide = 0; wide < 2; ++wide) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, start, code, sizeof(code)));
        for (unsigned pass = 0; pass < 4; ++pass) {
            if (pass == 1) {
                OK(uc_ctl_flush_tb(uc));
                OK(uc_mem_unmap(uc, Data, Page));
                OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
            } else if (pass == 2) {
                code[6] = 53;
                OK(uc_mem_write(uc, start + 6, code + 6, 1));
            }
            for (unsigned j = 0; j < 32; ++j) {
                uint32_t ptr = Data + (j & 1) * Page + 3;
                uint32_t data = 0x80000000u + j, word = LEINT32(data);
                uint32_t d = UINT32_C(0x63275231) * (j + pass);
                uint32_t result = (data + d) ^ code[6];
                uint64_t end = j & 1 ? start + sizeof(code) : 0;
                size_t limit = j & 1 ? 0 : 5;
                OK(uc_mem_write(uc, ptr, &word, sizeof(word)));
                OK(uc_reg_write(uc, UC_X86_REG_EDI, &ptr));
                OK(uc_reg_write(uc, UC_X86_REG_EDX, &d));
                OK(uc_emu_start(uc, start, end, 0, limit));
                TEST_CHECK(read_word(uc, ptr) == result);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == result);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == d + d);
                TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 1) ==
                           d >> 31);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) ==
                           start + sizeof(code));
            }
        }
        OK(uc_mem_protect(uc, Data + Page, Page, UC_PROT_READ));
        uint32_t d = read_reg(uc, UC_X86_REG_EDX, false);
        uint32_t data = read_word(uc, Data + Page + 3);
        uc_assert_err(UC_ERR_WRITE_PROT, uc_emu_start(uc, start, 0, 0, 5));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == start + 7);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == ((data + d) ^ code[6]));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == d);
        TEST_CHECK(read_word(uc, Data + Page + 3) == data);
        OK(uc_close(uc));
    }
}

/* The same address may be stopped by a different exit or budget on
 * every run. No validation may fetch past the final mapped byte. */
static void test_short_limits(void)
{
    /* mov eax,[edi] / add eax,imm / mov [edi],eax / rol eax,1 / inc ebx */
    uint8_t code[] = {0x8b, 7, 0x83, 0xc0, 9, 0x89, 7, 0xd1, 0xc0, 0xff, 0xc3};
    const uint8_t offsets[] = {0, 2, 5, 7, 9, 11};
    const size_t budgets[] = {2, 2, 3, 4, 5, 5, 3, 2, 13, SIZE_MAX, 0, 4, 3};
    uint64_t start = Code + Page - sizeof(code);
    uint32_t ptr = Data + 7, zero = 0;
    for (unsigned wide = 0; wide < 2; ++wide) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &ptr));
        for (unsigned pass = 0; pass < 8; ++pass) {
            code[4] = 9 + pass / 2;
            OK(uc_mem_write(uc, start, code, sizeof(code)));
            for (unsigned i = 0; i < sizeof(budgets) / sizeof(budgets[0]); ++i) {
                size_t budget = budgets[i];
                unsigned count = budget && budget <= 5 ? (unsigned)budget : 5;
                uint64_t end = 0;
                if ((pass & 1) || !budget || budget > 5) {
                    unsigned exit = 2 + i % 4;
                    end = start + offsets[exit];
                    if (count > exit) {
                        count = exit;
                    }
                }
                uint32_t input = UINT32_MAX - i, sum = input + code[4];
                uint32_t result = count < 4 ? sum : (sum << 1) | (sum >> 31);
                uint32_t carry = count < 4 ? sum < input : sum >> 31;
                uint32_t word = LEINT32(input);
                OK(uc_mem_write(uc, ptr, &word, sizeof(word)));
                OK(uc_reg_write(uc, UC_X86_REG_EBX, &zero));
                OK(uc_emu_start(uc, start, end, 0, budget));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) ==
                           start + offsets[count]);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == result);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == (count == 5));
                TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 1) ==
                           carry);
                TEST_CHECK(read_word(uc, ptr) == (count >= 3 ? sum : input));
            }
        }
        OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ));
        OK(uc_emu_start(uc, start, 0, 0, 2));
        uc_assert_err(UC_ERR_WRITE_PROT, uc_emu_start(uc, start, 0, 0, 3));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == start + 5);
        OK(uc_close(uc));
    }
}

static void test_dword_load(void)
{
    /* MOV EAX,[RDI] / MOV RDX,RAX. Even when bit 31 is set, the second
     * instruction must see a zero-extended value on all execution paths. */
    const uint8_t code[] = {0x8b, 7, 0x48, 0x89, 0xc2};
    const size_t budgets[] = {0, 0, 1, 2, 0};
    uint32_t input = LEINT32(0x80001234u);
    uint64_t addr = Data + 17, initial = UINT64_MAX;
    uc_engine *uc;
    uc_hook hook;
    unsigned reads = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_mem_write(uc, addr, &input, sizeof(input)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &addr));
    for (unsigned traced = 0; traced < 2; ++traced) {
        if (traced) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, count_access, &reads,
                           addr, addr));
        }
        for (unsigned i = 0; i < sizeof(budgets) / sizeof(budgets[0]); ++i) {
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &initial));
            OK(uc_reg_write(uc, UC_X86_REG_RDX, &initial));
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, budgets[i]));
            TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == 0x80001234u);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) ==
                       (budgets[i] == 1 ? initial : 0x80001234u));
            TEST_CHECK(reads == (traced ? i + 1 : 0));
        }
    }
    OK(uc_close(uc));
}

static void memory_alu(bool long_mode, bool wide)
{
    /* Exercise both operand orders of ADD, OR, AND, SUB and XOR. Keep
     * carry live across INC and DEC and vary the untouched high bits. */
    const uint8_t binary[] = {1, 3, 9, 11, 0x21, 0x23, 0x29, 0x2b, 0x31, 0x33};
    const int regs[] = {long_mode ? UC_X86_REG_RAX : UC_X86_REG_EAX,
                        long_mode ? UC_X86_REG_RIP : UC_X86_REG_EIP,
                        UC_X86_REG_EBX, UC_X86_REG_ECX, UC_X86_REG_EFLAGS};
    uc_engine *engines[2];
    uc_hook hook;
    uint32_t seed = 91;
    uint8_t input[Page], results[2][Page];

    for (unsigned j = 0; j < 2; ++j) {
        OK(uc_open(UC_ARCH_X86, long_mode ? UC_MODE_64 : UC_MODE_32,
                   &engines[j]));
        OK(uc_mem_map(engines[j], Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(engines[j], Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    }
    OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block, NULL,
                   Data, Data));
    for (unsigned k = 0; k < sizeof(binary); ++k) {
        /* op [edi + ebx * width - 8],eax / inc ebx / dec ecx / jnz */
        uint8_t body[] = {0x48, binary[k], 0x44, wide ? 0xdf : 0x9f, 0xf8,
                          0xff, 0xc3,      0xff, 0xc9, 0x75, wide ? 0xf5 : 0xf6};
        unsigned skip = !wide, size = sizeof(body) - skip;
        for (unsigned j = 0; j < 2; ++j) {
            OK(uc_mem_write(engines[j], Code, body + skip, size));
        }
        for (unsigned run = 0; run < 5; ++run) {
            uint64_t a = ((uint64_t)next_value(&seed) << 32);
            a |= next_value(&seed);
            uint32_t low = a, di = Data + 11, count = 73, index = 0;
            for (unsigned i = 0; i < Page; ++i) {
                input[i] = next_value(&seed) >> 24;
            }
            for (unsigned j = 0; j < 2; ++j) {
                uc_engine *uc = engines[j];
                OK(uc_mem_write(uc, Data, input, Page));
                if (long_mode)
                    OK(uc_reg_write(uc, regs[0], &a));
                else
                    OK(uc_reg_write(uc, regs[0], &low));
                OK(uc_reg_write(uc, UC_X86_REG_EDI, &di));
                OK(uc_reg_write(uc, UC_X86_REG_EBX, &index));
                OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
                /* Hot loop, exact steps and a short interval ending before INC. */
                uint64_t stop = Code + size - (run == 4 ? 6 : 0);
                size_t budget = run == 2 ? 1 : run == 3 ? 35 : 0;
                OK(uc_emu_start(uc, Code, stop, 0, budget));
                OK(uc_mem_read(uc, Data, results[j], Page));
            }
            TEST_CHECK(memcmp(results[0], results[1], Page) == 0);
            for (unsigned r = 0; r < sizeof(regs) / sizeof(regs[0]); ++r) {
                bool full = long_mode && r < 2;
                TEST_CHECK(read_reg(engines[0], regs[r], full) ==
                           read_reg(engines[1], regs[r], full));
                TEST_MSG("64=%d wide=%d op=%x run=%u reg=%d", long_mode, wide,
                         binary[k], run, regs[r]);
            }
        }
    }
    OK(uc_close(engines[0]));
    OK(uc_close(engines[1]));
}

static void test_memory_alu(void)
{
    memory_alu(false, false);
    memory_alu(true, false);
    memory_alu(true, true);
}

/* Compare each possible budget tail with a translated block. The first
 * indexed run leaves the initial page before it exhausts its allowance.
 * Change permissions after warming both translations. */
static void test_counted_ram(void)
{
    static const struct {
        unsigned length;
        uint8_t bytes[16];
    } loops[] = {
        /* add eax,[edi] / mov [edi],eax / dec ecx / jnz */
        {8, {3, 7, 0x89, 7, 0xff, 0xc9, 0x75, 0xf8}},
        /* xor [edi],ecx / add eax,3 / dec ecx / jnz */
        {9, {0x31, 0x0f, 0x83, 0xc0, 3, 0xff, 0xc9, 0x75, 0xf7}},
        /* add [edi+ecx*4-4],eax / inc eax / dec ecx / jnz */
        {10, {1, 0x44, 0x8f, 0xfc, 0xff, 0xc0, 0xff, 0xc9, 0x75, 0xf6}},
        /* add [edi+ebx*4],eax / add eax,3 / inc ebx / cmp ebx,ecx / jb */
        {12, {1, 4, 0x9f, 0x83, 0xc0, 3, 0xff, 0xc3, 0x39, 0xcb, 0x72, 0xf4}},
        /* add [edi],eax / add edi,4 / dec ecx / jnz */
        {9, {1, 7, 0x83, 0xc7, 4, 0xff, 0xc9, 0x75, 0xf7}},
        /* mov [edi+ebx*4],eax / inc ebx / dec ecx / jnz. CF stays live. */
        {9, {0x89, 4, 0x9f, 0xff, 0xc3, 0xff, 0xc9, 0x75, 0xf7}},
    };
    const size_t budgets[] = {113, 1, 4, 5, 31, 32, 33, 34, 35, 100,
                              101, 102, 103, 104, 211, 212, 213, 0, SIZE_MAX};
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_ECX,
                        UC_X86_REG_EDI, UC_X86_REG_EIP, UC_X86_REG_EFLAGS};
    uint8_t initial[Page * 2], result[2][Page * 2];
    uint32_t seed = 125;
    for (unsigned i = 0; i < sizeof(initial); ++i) {
        initial[i] = next_value(&seed) >> 24;
    }
    for (unsigned mode = 0; mode < 2; ++mode) {
        uc_engine *cpu[2];
        uc_hook hook;
        for (unsigned j = 0; j < 2; ++j) {
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32, &cpu[j]));
            OK(uc_mem_map(cpu[j], Code, Page, UC_PROT_ALL));
            OK(uc_mem_map(cpu[j], Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
        }
        OK(uc_hook_add(cpu[1], &hook, UC_HOOK_BLOCK, unreachable_block, NULL,
                       Data, Data));
        for (unsigned k = 0; k < sizeof(loops) / sizeof(loops[0]); ++k) {
            for (unsigned j = 0; j < 2; ++j) {
                OK(uc_mem_write(cpu[j], Code, loops[k].bytes, loops[k].length));
                OK(uc_mem_protect(cpu[j], Data + Page, Page,
                                  UC_PROT_READ | UC_PROT_WRITE));
            }
            for (unsigned i = 0; i < sizeof(budgets) / sizeof(budgets[0]); ++i) {
                uint32_t a = next_value(&seed), zero = 0, count = 53;
                uint32_t di = Data + Page - 17 * 4;
                uint32_t flags = 2 | (i & 1);
                bool protect = budgets[i] == SIZE_MAX;
                for (unsigned j = 0; j < 2; ++j) {
                    uc_engine *uc = cpu[j];
                    OK(uc_mem_write(uc, Data, initial, sizeof(initial)));
                    if (protect) {
                        OK(uc_mem_protect(uc, Data + Page, Page, UC_PROT_READ));
                    }
                    OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
                    OK(uc_reg_write(uc, UC_X86_REG_EBX, &zero));
                    OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
                    OK(uc_reg_write(uc, UC_X86_REG_EDI, &di));
                    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
                    uc_err err = uc_emu_start(uc, Code, Code + loops[k].length,
                                              0, budgets[i]);
                    TEST_CHECK(err == (protect && k >= 2 ? UC_ERR_WRITE_PROT :
                                                          UC_ERR_OK));
                    OK(uc_mem_read(uc, Data, result[j], sizeof(initial)));
                }
                TEST_CHECK(!memcmp(result[0], result[1], sizeof(initial)));
                TEST_MSG("mode=%u loop=%u run=%u", mode, k, i);
                for (unsigned r = 0; r < sizeof(regs) / sizeof(regs[0]); ++r) {
                    TEST_CHECK(read_reg(cpu[0], regs[r], false) ==
                               read_reg(cpu[1], regs[r], false));
                    TEST_MSG("mode=%u loop=%u run=%u reg=%d", mode, k, i,
                             regs[r]);
                }
            }
        }
        OK(uc_close(cpu[0]));
        OK(uc_close(cpu[1]));
    }
}

static void test_memory_alu_permissions(void)
{
    /* ADD [RDI],EAX / DEC ECX / JNZ. Revoking either access after
     * translation must stop before the first modification. */
    const uint8_t code[] = {1, 7, 0xff, 0xc9, 0x75, 0xfa};
    const int perms[] = {UC_PROT_READ, UC_PROT_WRITE};
    const uc_err errors[] = {UC_ERR_WRITE_PROT, UC_ERR_READ_PROT};
    uint32_t di = Data, a = 1, count = 87;
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
    OK(uc_reg_write(uc, UC_X86_REG_EDI, &di));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    for (unsigned i = 0; i < 2; ++i) {
        OK(uc_mem_protect(uc, Data, Page, perms[i]));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
        uc_assert_err(errors[i],
                      uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == count);
        TEST_CHECK(read_word(uc, Data) == count);
    }

    /* Adding either observer to a warm RMW must force both the short
     * interval and the loop through the observable memory path. */
    OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
    for (unsigned i = 0; i < 2; ++i) {
        uc_hook hook;
        unsigned observed = 0;
        int kind = i ? UC_HOOK_MEM_WRITE : UC_HOOK_MEM_READ;
        OK(uc_hook_add(uc, &hook, kind, count_access, &observed, Data, Data));
        OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
        TEST_CHECK(observed == 1);
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(observed == count + 1);
        TEST_CHECK(read_word(uc, Data) == count + 1 + (i + 1) * (count + 1));
        OK(uc_hook_del(uc, hook));
    }
    OK(uc_close(uc));
}

static void test_loop_memory_guards(void)
{
    /* mov eax,[rdi+4] / add eax,1 / mov [rdi+4],eax / dec ecx / jnz */
    const uint8_t code[] = {0x8b, 0x47, 4,    0x83, 0xc0, 1,   0x89,
                            0x47, 4,    0xff, 0xc9, 0x75, 0xf3};
    uc_engine *uc;
    uc_hook local, distant;
    uc_context *ctx;
    uint64_t base = Data;
    uint32_t trips = 113;
    unsigned nearby = 0, remote = 0;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &base));
    OK(uc_hook_add(uc, &distant, UC_HOOK_MEM_READ, count_access, &remote,
                   Data + Page, Data + 2 * Page - 1));
    for (unsigned i = 0; i < 3; ++i) {
        if (i == 1) {
            OK(uc_hook_add(uc, &local,
                           UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER,
                           count_access, &nearby, Data + 4, Data + 4));
        } else if (i == 2) {
            OK(uc_hook_del(uc, local));
        }
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_word(uc, Data + 4) == trips * (i + 1));
        TEST_CHECK(nearby == (i ? 2 * trips : 0));
        TEST_CHECK(remote == 0);
    }
    base += Page;
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &base));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(remote == trips);
    TEST_CHECK(read_word(uc, base + 4) == trips);
    OK(uc_hook_del(uc, distant));
    OK(uc_mem_protect(uc, base, Page, UC_PROT_READ));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
    uc_assert_err(UC_ERR_WRITE_PROT,
                  uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 6);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == trips + 1);
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == trips);
    TEST_CHECK(read_word(uc, base + 4) == trips);
    OK(uc_mem_protect(uc, base, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY | UC_CTL_CONTEXT_CPU));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_word(uc, base + 4) == 2 * trips);
    OK(uc_context_restore(uc, ctx));
    TEST_CHECK(read_word(uc, base + 4) == trips);
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

static void indexed_loop(bool wide)
{
    /* mov eax,[ebp+esi*4-8] / add eax,1 / mov [ebp+esi*4-8],eax /
     * inc esi / dec ecx / jnz. Change pages with an unaligned base. */
    const uint8_t code[] = {0x8b, 0x44, 0xb5, 0xf8, 0x83, 0xc0,
                            1,    0x89, 0x44, 0xb5, 0xf8, 0xff,
                            0xc6, 0xff, 0xc9, 0x75, 0xef};
    uc_engine *uc;
    uc_hook hook;
    uint32_t base = Data + 8 + 4 * 37;
    uint32_t trips = 2 * Page / 4;
    unsigned observed = 0;
    OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_EBP, &base));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, count_access, &observed,
                   Data + Page, Data + Page));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code);
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 37);
    TEST_CHECK(read_reg(uc, UC_X86_REG_ESI, false) == trips - 37);
    TEST_CHECK(observed == 1);
    TEST_CHECK(read_word(uc, Data + 4 * 36) == 0);
    TEST_CHECK(read_word(uc, Data + 4 * 37) == 1);
    TEST_CHECK(read_word(uc, Data + Page - 4) == 1);
    TEST_CHECK(read_word(uc, Data + Page) == 1);
    TEST_CHECK(read_word(uc, Data + 2 * Page - 4) == 1);
    OK(uc_mem_map(uc, Data + 2 * Page, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_ESI, false) == trips);
    TEST_CHECK(read_word(uc, Data + 2 * Page + 4 * 36) == 1);
    TEST_CHECK(read_word(uc, Data + 2 * Page + 4 * 37) == 0);
    OK(uc_close(uc));
}

static void test_scaled_address_wrap(void)
{
    /* MOV EAX,[EDI+ESI*4+8] / ADD EDX,EAX / DEC ECX / JNZ.
     * The top two index bits vanish in the guest address width. */
    const uint8_t code[] = {0x8b, 0x44, 0xb7, 8, 1, 0xc2, 0xff, 0xc9, 0x75, 0xf6};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uint64_t index = (UINT64_C(1) << (m ? 62 : 30)) + (Data - 16) / 4;
        uint32_t low = index, base = 8, word = LEINT32(17), count = 201;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_mem_write(uc, Data, &word, sizeof(word)));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &base));
        if (m) {
            OK(uc_reg_write(uc, UC_X86_REG_RSI, &index));
        } else {
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &low));
        }
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == 17 * count);
        TEST_CHECK(read_reg(uc, m ? UC_X86_REG_RSI : UC_X86_REG_ESI, m) ==
                   index);
        OK(uc_close(uc));
    }
}

static void test_dependent_loads(void)
{
    /* mov ebx,[rdi+rbx*4] / add edx,ebx / dec ecx / jnz. The next
     * load alternates between pages above and below the current one. */
    const uint8_t code[] = {0x8b, 0x1c, 0x9f, 0x01, 0xda, 0xff, 0xc9, 0x75, 0xf7};
    const unsigned next[] = {2, 3, 1, 0};
    uc_engine *uc;
    uc_hook hook;
    uint32_t base = Data, trips = 400, zero = 0;
    uint8_t replacement[Page] = {0};
    unsigned observed = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 4 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_EDI, &base));
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t index = LEINT32(next[i] * (Page / 4));
        OK(uc_mem_write(uc, Data + i * Page, &index, sizeof(index)));
    }
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (pass) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, count_access,
                           &observed, Data + Page, Data + Page));
        }
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
        OK(uc_reg_write(uc, UC_X86_REG_EDX, &zero));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == 0);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) ==
                   (trips / 4) * 6 * (Page / 4));
    }
    TEST_CHECK(observed == trips / 4);
    OK(uc_hook_del(uc, hook));
    OK(uc_mem_protect(uc, Data + Page, Page, UC_PROT_WRITE));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
    OK(uc_reg_write(uc, UC_X86_REG_EDX, &zero));
    uc_assert_err(UC_ERR_READ_PROT,
                  uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == trips - 2);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == Page / 4);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == 3 * (Page / 4));
    OK(uc_mem_unmap(uc, Data + Page, Page));
    OK(uc_mem_map_ptr(uc, Data + Page, Page, UC_PROT_READ, replacement));
    trips = 301;
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == 0);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == 101 * 3 * (Page / 4));
    OK(uc_close(uc));
}

static void moving_base(bool wide)
{
    /* ADD [EDI-4],EAX / ADD EDI,4 / DEC ECX / JNZ */
    const uint8_t advance[] = {1, 0x47, 0xfc, 0x83, 0xc7, 4,
                               0xff, 0xc9, 0x75, 0xf6};
    /* A change between equal address expressions must not be hoisted.
     * MOV EAX,[EDI] / ADD EDI,4 / MOV [EDI],EAX / XOR EDX,EAX / DEC / JNZ */
    const uint8_t propagate[] = {0x8b, 7, 0x83, 0xc7, 4, 0x89, 7,
                                 0x31, 0xc2, 0xff, 0xc9, 0x75, 0xf3};
    /* The counter can itself be the address. Read bytes in reverse. */
    const uint8_t reverse[] = {0x0f, 0xb6, 0x81, 0xff, 0x3f, 0, 0,
                               1, 0xc2, 0xff, 0xc9, 0x75, 0xf3};
    uc_engine *uc;
    enum { first = 71, second = 26, length = first + second };
    uint32_t start = Data + Page - 4 * first, ptr = start + 4;
    uint32_t trips = length, value = 0x12345678, sum = 0;
    uint8_t bytes[length];

    OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_protect(uc, Data + Page, Page, UC_PROT_READ));
    OK(uc_mem_write(uc, Code, advance, sizeof(advance)));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &value));
    OK(uc_reg_write(uc, UC_X86_REG_EDI, &ptr));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
    uc_assert_err(UC_ERR_WRITE_PROT, uc_emu_start(uc, Code, Code + sizeof(advance),
                                                 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code);
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == second);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EDI, false) == Data + Page + 4);
    TEST_CHECK(read_word(uc, Data + Page - 4) == value);
    TEST_CHECK(read_word(uc, Data + Page) == 0);
    OK(uc_mem_protect(uc, Data + Page, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_emu_start(uc, Code, Code + sizeof(advance), 0, 0));
    for (unsigned i = 0; i < length; i++) {
        TEST_CHECK(read_word(uc, start + 4 * i) == value);
    }
    TEST_CHECK(read_word(uc, start + 4 * length) == 0);

    ptr = Data;
    uint32_t seed = LEINT32(value);
    OK(uc_mem_write(uc, Data, &seed, sizeof(seed)));
    OK(uc_mem_write(uc, Code, propagate, sizeof(propagate)));
    OK(uc_reg_write(uc, UC_X86_REG_EDI, &ptr));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
    OK(uc_emu_start(uc, Code, Code + sizeof(propagate), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == value);
    for (unsigned i = 0; i <= length; i++) {
        TEST_CHECK(read_word(uc, Data + 4 * i) == value);
    }

    for (unsigned i = 0; i < length; ++i) {
        bytes[i] = i + 1;
    }
    OK(uc_mem_write(uc, Data, bytes, length));
    OK(uc_mem_write(uc, Code, reverse, sizeof(reverse)));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
    OK(uc_reg_write(uc, UC_X86_REG_EDX, &sum));
    OK(uc_emu_start(uc, Code, Code + sizeof(reverse), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) ==
               length * (length + 1) / 2);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 1);
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);
    OK(uc_close(uc));
}

static void test_moving_base(void)
{
    moving_base(false);
    moving_base(true);
}

static void test_indexed_loop(void)
{
    indexed_loop(false);
    indexed_loop(true);
}

static void packed_loops(bool wide)
{
    /* Legacy SSE2 only updates the low half of each YMM register. Compare
     * packed saturation, comparisons and wrapping operations to TCG. */
    static const uint8_t ops[] = {
        0xfc, 0xfd, 0xfe, 0xd4, 0xf8, 0xf9, 0xfa, 0xfb, 0xdb,
        0xdf, 0xeb, 0xef, 0xd5, 0x74, 0x75, 0x76, 0x64, 0x65,
        0x66, 0xec, 0xed, 0xdc, 0xdd, 0xe8, 0xe9, 0xd8, 0xd9,
    };
    uc_engine *cpu[2];
    uc_hook hook;
    uint32_t seed = 12345;
    unsigned regs = wide ? 16 : 8;

    for (unsigned i = 0; i < 2; ++i) {
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &cpu[i]));
        OK(uc_mem_map(cpu[i], Code, Page, UC_PROT_ALL));
    }
    OK(uc_hook_add(cpu[1], &hook, UC_HOOK_BLOCK, unreachable_block, NULL, Data,
                   Data));
    for (unsigned sample = 0; sample < 4 * sizeof(ops); ++sample) {
        uint8_t code[64];
        unsigned n = 0;
        uint32_t count = 35 + sample;
        uint32_t flags = 2 | (sample & 1);
        uint32_t initial[16][8];

        for (unsigned r = 0; r < regs; ++r)
            for (unsigned j = 0; j < 8; ++j)
                initial[r][j] = next_value(&seed);
        for (unsigned j = 0; j < 4; ++j) {
            unsigned dst = (sample + j) % regs;
            unsigned src = (dst + 1) % regs;
            code[n++] = 0x66;
            if (wide && ((dst | src) & 8))
                code[n++] = 0x40 | ((dst & 8) >> 1) | (src >> 3);
            code[n++] = 0x0f;
            code[n++] = ops[(sample + j) % sizeof(ops)];
            code[n++] = 0xc0 | ((dst & 7) << 3) | (src & 7);
        }
        if (sample & 2) {
            code[n++] = 0x83; /* sub ecx,1 */
            code[n++] = 0xe9;
            code[n++] = 1;
        } else {
            code[n++] = 0xff; /* dec ecx */
            code[n++] = 0xc9;
        }
        code[n++] = 0x75;
        code[n] = (uint8_t)(0 - (n + 1));
        ++n;
        for (unsigned i = 0; i < 2; ++i) {
            OK(uc_ctl_flush_tb(cpu[i]));
            OK(uc_mem_write(cpu[i], Code, code, n));
            for (unsigned r = 0; r < regs; ++r)
                OK(WRITE_VECTOR(cpu[i], UC_X86_REG_YMM0 + r, initial[r]));
            OK(uc_reg_write(cpu[i], UC_X86_REG_ECX, &count));
            OK(uc_reg_write(cpu[i], UC_X86_REG_EFLAGS, &flags));
            OK(uc_emu_start(cpu[i], Code, Code + n, 0, 0));
            TEST_CHECK(read_reg(cpu[i], UC_X86_REG_ECX, false) == 0);
            TEST_CHECK(read_reg(cpu[i], UC_X86_REG_EIP, false) == Code + n);
            TEST_CHECK((read_reg(cpu[i], UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                       (0x44 | ((sample & 2) ? 0 : flags & 1)));
        }
        for (unsigned r = 0; r < regs; ++r) {
            uint32_t actual[2][8];
            for (unsigned i = 0; i < 2; ++i)
                OK(READ_VECTOR(cpu[i], UC_X86_REG_YMM0 + r, actual[i]));
            TEST_CHECK(!memcmp(actual[0], actual[1], sizeof(actual[0])));
            TEST_MSG("sample %u, ymm%u", sample, r);
            TEST_CHECK(!memcmp(&actual[0][4], &initial[r][4], 16));
        }
    }
    OK(uc_close(cpu[0]));
    OK(uc_close(cpu[1]));
}

static void test_packed_products(void)
{
    /* PMULLW, PMULHUW and PMULLD with inputs whose products exceed INT_MAX. */
    uint8_t code[] = {0x66, 0x0f, 0xd5, 0xc1, 0x66, 0x0f, 0xe4, 0xd1,
                      0x66, 0x0f, 0x38, 0x40, 0xd9};
    uint64_t a[2] = {UINT64_MAX, UINT64_MAX};
    uint64_t b[2] = {UINT64_C(0x8000800080008000), UINT64_C(0x8000800080008000)};
    uint64_t d[2] = {UINT64_C(0x7000000370000003), UINT64_C(0x7000000370000003)};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_X86_HASWELL));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_XMM0, a));
    OK(uc_reg_write(uc, UC_X86_REG_XMM1, b));
    OK(uc_reg_write(uc, UC_X86_REG_XMM2, a));
    OK(uc_reg_write(uc, UC_X86_REG_XMM3, d));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_XMM0, a));
    OK(uc_reg_read(uc, UC_X86_REG_XMM2, b));
    OK(uc_reg_read(uc, UC_X86_REG_XMM3, d));
    uint64_t low = UINT32_C(0x70000003) * UINT32_C(0x80008000);
    for (unsigned i = 0; i < 2; ++i) {
        TEST_CHECK(a[i] == UINT64_C(0x8000800080008000));
        TEST_CHECK(b[i] == UINT64_C(0x7fff7fff7fff7fff));
        TEST_CHECK(d[i] == (low | (low << 32)));
    }
    OK(uc_close(uc));
}

static void test_packed_loops(void)
{
    packed_loops(false);
    packed_loops(true);
}

static void test_multiply_flags(void)
{
    /* Only the second product feeds the final DEC's carry. */
    uint8_t code[] = {0x6b, 0xc2, 3, 0x6b, 0xd0, 3, 0xff, 0xc9, 0x75, 0xf6};
    static const uint8_t factors[] = {2, 3, 5, 9, 0xff, 0x80};
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    for (unsigned i = 0; i < sizeof(factors); ++i) {
        int32_t factor = (int8_t)factors[i];
        uint32_t trips = 37;
        uint64_t initial = UINT64_C(0x1188447770000003);
        uint32_t a = 0, d = (uint32_t)initial;
        bool carry = false;

        code[2] = code[5] = factors[i];
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_ctl_remove_cache(uc, Code, Code + sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_RDX, &initial));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        for (unsigned j = 0; j < trips; ++j) {
            a = d * (uint32_t)factor;
            int64_t product = (int64_t)(int32_t)a * factor;
            d = (uint32_t)product;
            carry = product != (int32_t)d;
        }
        TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == d);
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 1) == carry);
    }
    OK(uc_close(uc));
}

static void test_narrow_loads(void)
{
    /* movzx (r|e)ax,byte/word [edi+ebx] / add edx,eax / inc ebx /
     * dec ecx / jnz. End at the first inaccessible element. */
    for (unsigned mode = 0; mode < 4; ++mode) {
        uc_engine *uc;
        bool wide = mode & 2;
        unsigned width = 1 + (mode & 1);
        uint8_t code[] = {0x48, 0x0f, 0xb6 + (mode & 1), 0x04, 0x1f,
                          0x01, 0xc2, 0xff, 0xc3, 0xff, 0xc9, 0x75, 0};
        unsigned skip = !wide;
        uint8_t bytes[Page];
        uint32_t base = Data, count = Page + 1, sum = 0;
        uint64_t initial = UINT64_MAX;

        code[sizeof(code) - 1] = (uint8_t)(skip - sizeof(code));
        memset(bytes, 0xa5, sizeof(bytes));
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
        OK(uc_mem_write(uc, Code, code + skip, sizeof(code) - skip));
        OK(uc_mem_write(uc, Data, bytes, sizeof(bytes)));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &base));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
        if (wide)
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &initial));
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_emu_start(uc, Code, Code + sizeof(code) - skip, 0, 0));
        uint32_t done = Page + 1 - width;
        uint32_t item = width == 1 ? 0xa5 : 0xa5a5;
        sum = done * item;
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == width);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == done);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == sum);
        TEST_CHECK(read_reg(uc, wide ? UC_X86_REG_RAX : UC_X86_REG_EAX,
                            wide) == item);
        OK(uc_mem_map(uc, Data + Page, Page, UC_PROT_READ));
        OK(uc_emu_start(uc, Code, Code + sizeof(code) - skip, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) ==
                   sum + (width == 2 ? 0xa5 : 0));
        OK(uc_close(uc));
    }
}

static void test_extended_index(void)
{
    /* mov r8,[r13+r12*8-8] / add r8,1 / mov [r13+r12*8-8],r8 /
     * inc r12 / dec r9 / jnz. REX.X turns the no-index SIB into R12. */
    const uint8_t code[] = {0x4f, 0x8b, 0x44, 0xe5, 0xf8, 0x49, 0x83, 0xc0,
                            1,    0x4f, 0x89, 0x44, 0xe5, 0xf8, 0x49, 0xff,
                            0xc4, 0x49, 0xff, 0xc9, 0x75, 0xea};
    uint8_t *storage = calloc(1, 2 * Page + 7);
    uint64_t trips = Page / 8 + 13;
    uint64_t base = Data + 8;
    uc_engine *uc;
    TEST_ASSERT(storage != NULL);
    for (unsigned i = 0; i < 2 * Page; i += 8) {
        storage[7 + i + 6] = 5;
    }
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map_ptr(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE,
                      storage + 7));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_R13, &base));
    OK(uc_reg_write(uc, UC_X86_REG_R9, &trips));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_R8, true) == UINT64_C(0x5000000000001));
    TEST_CHECK(read_reg(uc, UC_X86_REG_R12, true) == trips);
    TEST_CHECK(read_reg(uc, UC_X86_REG_R9, true) == 0);
    for (unsigned i = 0; i < 2 * Page; ++i) {
        uint8_t expected = i % 8 == 6 ? 5 : (i % 8 == 0 && i / 8 < trips);
        TEST_CHECK(storage[7 + i] == expected);
    }
    OK(uc_close(uc));
    free(storage);
}

/* Produce flags with both the translator and resident scalar operations.
 * Compare taken and untaken branches against the full packed flag view.
 * The high bits of a narrow arithmetic result must not affect ZF. */
static void test_lazy_zero(void)
{
    static const struct {
        unsigned length;
        uint8_t bytes[4];
    } producer[] = {
        {2, {0x04, 1}},             /* add al,1 */
        {4, {0x66, 0x83, 0xc0, 1}}, /* add ax,1 */
        {3, {0x83, 0xc0, 1}},       /* add eax,1 */
        {4, {0x48, 0x83, 0xc0, 1}}, /* add rax,1 */
        {2, {0xff, 0xc8}},          /* dec eax */
        {3, {0x48, 0xff, 0xc8}},    /* dec rax */
        {2, {0x85, 0xc0}},          /* test eax,eax */
        {2, {0xd1, 0xe0}},          /* shl eax,1 */
        {2, {0xd1, 0xc8}},          /* ror eax,1 preserves ZF */
        {2, {0x31, 0xc0}},          /* xor eax,eax */
        {3, {0x83, 0xf8, 1}},       /* cmp eax,1 */
    };
    const uint64_t inputs[] = {0, 1, 0xff, 0xffff, UINT32_MAX, UINT64_MAX,
                               UINT64_C(0x1234567800000000),
                               UINT64_C(0x1234567800000001)};
    const uint8_t branches[] = {0x74, 4, 0x75, 4};
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code + 32, branches, sizeof(branches)));
    for (unsigned i = 0; i < sizeof(producer) / sizeof(producer[0]); ++i) {
        OK(uc_mem_write(uc, Code, producer[i].bytes, producer[i].length));
        for (unsigned n = 0; n < sizeof(inputs) / sizeof(inputs[0]); ++n) {
            uint32_t flags = (n & 1) ? 0x43 : 2;
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &inputs[n]));
            OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
            OK(uc_emu_start(uc, Code, 0, 0, 1));
            flags = read_reg(uc, UC_X86_REG_EFLAGS, false);
            for (unsigned nz = 0; nz < 2; ++nz) {
                uint64_t pc = Code + 32 + nz * 2;
                bool taken = ((flags & 0x40) != 0) != nz;
                OK(uc_emu_start(uc, pc, 0, 0, 1));
                TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) ==
                           pc + 2 + (taken ? 4 : 0));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EFLAGS, false) == flags);
                TEST_MSG("producer=%u input=%u nz=%u", i, n, nz);
            }
        }
    }
    OK(uc_close(uc));
}

static void test_condition_steps(void)
{
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        for (unsigned cc = 0; cc < 16; ++cc) {
            /* Forward short and backwards near Jcc, without executing
             * either successor. Each encoding sees all five input flags. */
            uint8_t code[] = {0x70 + cc, 6, 0x0f, 0x80 + cc, 0xf8,
                              0xff, 0xff, 0xff};
            /* Follow both edges of a second, uncounted branch. Each
             * successor sets a marker without changing arithmetic flags. */
            uint8_t linked[] = {0x0f, 0x80 + cc, 7, 0, 0, 0,
                                0xb8, 1, 0, 0, 0, 0xeb, 7,
                                0xb8, 2, 0, 0, 0, 0xeb, 0};
            uint64_t start = Code + 64, taken_pc = start + 13;
            OK(uc_mem_write(uc, start, linked, sizeof(linked)));
            OK(uc_mem_write(uc, Code, code, sizeof(code)));
            for (unsigned f = 0; f < 32; ++f) {
                bool c = f & 1, p = f & 2, z = f & 4, s = f & 8, o = f & 16;
                bool positive[] = {o, c, z, c || z, s, p, s != o, z || s != o};
                bool taken = positive[cc / 2] != (cc & 1);
                uint32_t flags = 2 | c | (p << 2) | (z << 6) | (s << 7) |
                                 (o << 11);
                OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
                OK(uc_emu_start(uc, Code, 0, 0, 1));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) ==
                           Code + (taken ? 8 : 2));
                OK(uc_emu_start(uc, Code + 2, 0, 0, 1));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) ==
                           Code + (taken ? 0 : 8));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EFLAGS, false) == flags);

                if (f == 8) {
                    OK(uc_ctl_remove_cache(uc, taken_pc, taken_pc + 7));
                } else if (f == 16) {
                    uint8_t marker = 3;
                    OK(uc_mem_write(uc, taken_pc + 1, &marker, 1));
                } else if (f == 24) {
                    OK(uc_ctl_flush_tb(uc));
                }
                OK(uc_emu_start(uc, start, start + sizeof(linked), 0, 0));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) ==
                           (taken ? (f >= 16 ? 3 : 2) : 1));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EFLAGS, false) == flags);
            }
        }
        OK(uc_close(uc));
    }
}

/* A compare may feed a conditional move across a register copy. Include
 * immediate zero copies: their host lowering can clobber the comparison. */
static void test_loop_cmov(void)
{
    uint32_t seed = 2489;
    for (unsigned mode = 0; mode < 3; ++mode) {
        bool wide = mode == 2;
        uc_engine *engines[2];
        uc_hook hook;
        const int regs[] = {
            mode ? UC_X86_REG_RAX : UC_X86_REG_EAX,
            mode ? UC_X86_REG_RBX : UC_X86_REG_EBX,
            mode ? UC_X86_REG_RCX : UC_X86_REG_ECX,
            mode ? UC_X86_REG_RDX : UC_X86_REG_EDX,
            mode ? UC_X86_REG_RIP : UC_X86_REG_EIP,
            UC_X86_REG_EFLAGS,
        };
        for (unsigned r = 0; r < 2; ++r) {
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32,
                       &engines[r]));
            OK(uc_mem_map(engines[r], Code, Page, UC_PROT_ALL));
        }
        OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block,
                       NULL, Data, Data));
        for (unsigned i = 0; i < 96; ++i) {
            unsigned n = 0;
            uint8_t code[32];
            if (wide)
                code[n++] = 0x48;
            code[n++] = 0x39; /* cmp (r/e)ax,(r/e)dx */
            code[n++] = 0xd0;
            if (i / 32 == 1) {
                if (wide)
                    code[n++] = 0x48;
                code[n++] = 0x89; /* mov (r/e)bx,(r/e)ax */
                code[n++] = 0xc3;
            } else if (i / 32 == 2) {
                code[n++] = 0xbb; /* mov ebx,0 */
                memset(code + n, 0, 4);
                n += 4;
            }
            if (wide)
                code[n++] = 0x48;
            code[n++] = 0x0f; /* cmovcc (r/e)bx,(r/e)dx */
            code[n++] = 0x40 + (i & 15);
            code[n++] = 0xda;
            if (wide)
                code[n++] = 0x48;
            code[n++] = 0x01; /* add (r/e)ax,(r/e)bx */
            code[n++] = 0xd8;
            code[n++] = 0xff; /* inc ecx / cmp ecx,65 / jne */
            code[n++] = 0xc1;
            code[n++] = 0x83;
            code[n++] = 0xf9;
            code[n++] = 65;
            code[n++] = 0x75;
            code[n] = -(n + 1);
            ++n;
            uint64_t a = ((uint64_t)next_value(&seed) << 32) | i;
            uint64_t b = UINT64_C(0xabcde00010000007);
            uint64_t d = i & 16 ? a : next_value(&seed);
            const uint64_t values[] = {a, b, 0, d};
            for (unsigned r = 0; r < 2; ++r) {
                uc_engine *uc = engines[r];
                OK(uc_mem_write(uc, Code, code, n));
                for (unsigned k = 0; k < 4; ++k) {
                    uint32_t lo = values[k];
                    if (mode)
                        OK(uc_reg_write(uc, regs[k], &values[k]));
                    else
                        OK(uc_reg_write(uc, regs[k], &lo));
                }
                OK(uc_emu_start(uc, Code, Code + n, 0, (i & 16) ? 113 : 0));
            }
            for (unsigned k = 0; k < sizeof(regs) / sizeof(regs[0]); ++k) {
                bool full = mode && regs[k] != UC_X86_REG_EFLAGS;
                TEST_CHECK(read_reg(engines[0], regs[k], full) ==
                           read_reg(engines[1], regs[k], full));
                TEST_MSG("mode=%u run=%u reg=%d", mode, i, regs[k]);
            }
        }
        OK(uc_close(engines[0]));
        OK(uc_close(engines[1]));
    }
}

/* A register copy before a shift can also write CL, narrow the source
 * or leave an old carry for a zero count. Exercise all three in a loop
 * with enough trips to enter the host prefix. */
static void test_loop_shift_copy(void)
{
    static const struct {
        uint8_t body[9];
        uint8_t len;
        uint32_t count;
        bool carry_in;
        bool carry_out;
        uint64_t result;
    } cases[] = {
        /* mov ecx, ebx / shl ecx, cl / xor esi, ecx */
        {{0x89, 0xd9, 0xd3, 0xe1, 0x31, 0xce}, 6, 0, false, false, 2},
        /* mov edx, eax / shl rdx, cl / xor rsi, rdx */
        {{0x89, 0xc2, 0x48, 0xd3, 0xe2, 0x48, 0x31, 0xd6},
         8, 1, false, false, UINT64_C(0x100000002)},
        /* mov edx, eax / shr edx, cl / mov esi, edx */
        {{0x89, 0xc2, 0xd3, 0xea, 0x89, 0xd6},
         6, 1, false, true, 0x40000000},
        {{0x89, 0xc2, 0xd3, 0xea, 0x89, 0xd6},
         6, 32, true, true, 0x80000001},
        /* mov ecx, ecx / shl ecx, cl / mov esi, ecx
         * Counts 1, 2 and 8 shift bit 21 into CF. All later counts are
         * zero and DEC has to keep that carry. */
        {{0x89, 0xc9, 0xd3, 0xe1, 0x89, 0xce},
         6, 0x200001, false, true, 0x800},
        /* mov rdx, rax / sar rdx, cl / xor rsi, rdx */
        {{0x48, 0x89, 0xc2, 0x48, 0xd3, 0xfa, 0x48, 0x31, 0xd6},
         9, 1, false, false, UINT64_C(0xf800000040000000)},
    };
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint8_t code[16] = {0x90};
        unsigned n = 1 + cases[i].len;

        memcpy(code + 1, cases[i].body, cases[i].len);
        code[n++] = 0xff; /* dec edi / jnz */
        code[n++] = 0xcf;
        code[n++] = 0x75;
        code[n] = (uint8_t)(0 - n);
        OK(uc_mem_write(uc, Code, code, n + 1));
        write_reg(uc, UC_X86_REG_RAX, UINT64_C(0xf000000080000001), true);
        write_reg(uc, UC_X86_REG_RBX, 1, true);
        write_reg(uc, UC_X86_REG_RCX, cases[i].count, true);
        write_reg(uc, UC_X86_REG_RSI, 0, true);
        write_reg(uc, UC_X86_REG_RDI, 35, true);
        write_reg(uc, UC_X86_REG_EFLAGS, 2 | cases[i].carry_in, false);
        OK(uc_emu_start(uc, Code, Code + n + 1, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RSI, true) == cases[i].result);
        TEST_MSG("case %u", i);
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 1) ==
                   cases[i].carry_out);
        TEST_MSG("case %u", i);
    }
    OK(uc_close(uc));
}

/* The copy and the shift still consume two guest instructions when
 * emitted as one host instruction. Stop just before the third JNZ. */
static void test_loop_shift_budget(void)
{
    static const uint8_t code[] = {
        0x90,       /* nop */
        0x89, 0xc2, /* mov edx, eax */
        0xd3, 0xe2, /* shl edx, cl */
        0x31, 0xd6, /* xor esi, edx */
        0xff, 0xc9, /* dec ecx */
        0x75, 0xf6, /* jnz -10 */
    };
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    write_reg(uc, UC_X86_REG_RAX, 1, true);
    write_reg(uc, UC_X86_REG_RCX, 9, true);
    write_reg(uc, UC_X86_REG_RSI, 0, true);
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 15));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 9);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 6);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == 0x80);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RSI, true) == 0x380);
    OK(uc_close(uc));
}

/* Compare a register loop with the same program kept in ordinary blocks.
 * The extended value may remain live or be replaced. A dword add clears
 * the high half, and SETZ can distinguish a zero byte from a zero sum. */
static void test_loop_signed_add(void)
{
    static const struct {
        uint8_t bytes[16];
        unsigned size;
        bool long_mode;
    } forms[] = {
        /* movsx edx,al / add eax,edx / add ebx,edx / add eax,65 */
        {{0x0f, 0xbe, 0xd0, 1, 0xd0, 1, 0xd3, 0x83, 0xc0, 65}, 10, false},
        /* movsx edx,ax / add eax,edx / movzx edx,dx / add ebx,edx */
        {{0x0f, 0xbf, 0xd0, 1, 0xd0, 0x0f, 0xb7, 0xd2, 1, 0xd3}, 10, false},
        /* movsx edx,al / add eax,edx / movzx edx,bx / xor eax,edx */
        {{0x0f, 0xbe, 0xd0, 1, 0xd0, 0x0f, 0xb7, 0xd3, 0x31, 0xd0}, 10, false},
        /* movsx edx,al / add eax,edx / setz bl / add esi,ebx */
        {{0x0f, 0xbe, 0xd0, 1, 0xd0, 0x0f, 0x94, 0xc3, 1, 0xde}, 10, false},
        /* movsx edx,al / add eax,edx / add edx,ebx / xor esi,edx */
        {{0x0f, 0xbe, 0xd0, 1, 0xd0, 1, 0xda, 0x31, 0xd6}, 9, false},
        /* movsx eax,al / add eax,eax / add eax,127 */
        {{0x0f, 0xbe, 0xc0, 1, 0xc0, 0x83, 0xc0, 127}, 8, false},
        /* movzx edx,al / add eax,edx / add eax,65 */
        {{0x0f, 0xb6, 0xd0, 1, 0xd0, 0x83, 0xc0, 65}, 8, false},
        /* movsx edx,al / add eax,ebx */
        {{0x0f, 0xbe, 0xd0, 1, 0xd8}, 5, false},
        /* movsx rdx,ax / add rax,rdx / add rbx,rdx */
        {{0x48, 0x0f, 0xbf, 0xd0, 0x48, 1, 0xd0, 0x48, 1, 0xd3}, 10, true},
        /* add rbx,rax / movsx edx,al / add eax,edx */
        {{0x48, 1, 0xc3, 0x0f, 0xbe, 0xd0, 1, 0xd0}, 8, true},
        /* movsx rdx,al / add eax,edx / add rbx,rax */
        {{0x48, 0x0f, 0xbe, 0xd0, 1, 0xd0, 0x48, 1, 0xc3}, 9, true},
        /* movsx r9d,r12b / add r12d,r9d / movzx r9d,r11w / xor r12d,r9d */
        {{0x45, 0x0f, 0xbe, 0xcc, 0x45, 1, 0xcc, 0x45, 0x0f, 0xb7, 0xcb, 0x45,
          0x31, 0xcc},
         14,
         true},
    };
    static const uint16_t low[] = {0,    1,      0x7f,   0x80,
                                   0xff, 0x7fff, 0x8000, 0xffff};
    /* inc ecx / cmp ecx,edi / jne body */
    static const uint8_t latch[] = {0xff, 0xc1, 0x39, 0xf9, 0x75, 0};

    for (unsigned mode = 0; mode < 2; ++mode) {
        const int regs[] = {
            mode ? UC_X86_REG_RAX : UC_X86_REG_EAX,
            mode ? UC_X86_REG_RBX : UC_X86_REG_EBX,
            mode ? UC_X86_REG_RCX : UC_X86_REG_ECX,
            mode ? UC_X86_REG_RDX : UC_X86_REG_EDX,
            mode ? UC_X86_REG_RSI : UC_X86_REG_ESI,
            mode ? UC_X86_REG_RDI : UC_X86_REG_EDI,
            mode ? UC_X86_REG_RIP : UC_X86_REG_EIP,
            UC_X86_REG_EFLAGS,
            UC_X86_REG_R9,
            UC_X86_REG_R11,
            UC_X86_REG_R12,
        };
        uc_engine *engines[2];
        uc_hook hook;
        for (unsigned r = 0; r < 2; ++r) {
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32,
                       &engines[r]));
            OK(uc_mem_map(engines[r], Code, Page, UC_PROT_ALL));
        }
        OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block,
                       NULL, Data, Data));
        for (unsigned i = 0; i < sizeof(forms) / sizeof(forms[0]); ++i) {
            if (!mode && forms[i].long_mode) {
                continue;
            }
            uint8_t code[sizeof(forms[i].bytes) + sizeof(latch)];
            unsigned n = forms[i].size + sizeof(latch);
            memcpy(code, forms[i].bytes, forms[i].size);
            memcpy(code + forms[i].size, latch, sizeof(latch));
            code[n - 1] = (uint8_t)(0u - n);
            for (unsigned r = 0; r < 2; ++r) {
                OK(uc_ctl_remove_cache(engines[r], Code, Code + Page - 1));
                OK(uc_mem_write(engines[r], Code, code, n));
            }
            for (unsigned j = 0; j < sizeof(low) / sizeof(low[0]); ++j) {
                uint64_t input = UINT64_C(0xfedcba9887650000) | low[j];
                for (unsigned r = 0; r < 2; ++r) {
                    uc_engine *uc = engines[r];
                    write_reg(uc, regs[0], input, mode);
                    write_reg(uc, regs[1], 0x817f, mode);
                    write_reg(uc, regs[2], 0, mode);
                    write_reg(uc, regs[3], 0x5a, mode);
                    write_reg(uc, regs[4], 0, mode);
                    write_reg(uc, regs[5], 37, mode);
                    write_reg(uc, UC_X86_REG_EFLAGS, 2, false);
                    if (mode) {
                        write_reg(uc, UC_X86_REG_R9, 0x5a, true);
                        write_reg(uc, UC_X86_REG_R11, 0xb3, true);
                        write_reg(uc, UC_X86_REG_R12, input, true);
                    }
                    OK(uc_emu_start(uc, Code, Code + n, 0, 0));
                }
                for (unsigned k = 0; k < (mode ? 11u : 8u); ++k) {
                    bool full = mode && regs[k] != UC_X86_REG_EFLAGS;
                    TEST_CHECK(read_reg(engines[0], regs[k], full) ==
                               read_reg(engines[1], regs[k], full));
                    TEST_MSG("mode=%u form=%u low=%x reg=%u", mode, i,
                             (unsigned)low[j], k);
                }
            }
        }
        OK(uc_close(engines[0]));
        OK(uc_close(engines[1]));
    }
}

/* Loop bodies with the register operations that the loop planner alone
 * decodes: the extensions, NOT, NEG, and the shifts and rotates by CL. Each
 * body runs in an engine that can lower its loop and in one that a block
 * hook keeps in translated code, around the least number of trips a
 * lowered loop takes, with every count that is zero under its mask and
 * each one's neighbours, and with a budget that stops the run in the
 * middle of the lowered loop, where the carry in front of a DEC is read
 * from what the loop has saved of it: a NEG's, a shift's, or with a count
 * of zero the one the loop was entered with. */
static void test_loop_register_forms(void)
{
    enum { Forms = 14, FirstCount = 9 };
    static const struct {
        uint8_t bytes[3];
        uint8_t size;
        uint8_t narrow[3]; /* in 32-bit code, where the form does not exist */
        uint8_t narrow_size;
        bool rex_w; /* the wide variant takes REX.W */
    } forms[Forms] = {
        {{0x0f, 0xb6, 0xd0}, 3, {0}, 0, false}, /* movzx edx, al */
        {{0x0f, 0xb7, 0xd0}, 3, {0}, 0, false}, /* movzx edx, ax */
        {{0x0f, 0xbe, 0xd0}, 3, {0}, 0, true},  /* movsx edx, al */
        {{0x0f, 0xbf, 0xd0}, 3, {0}, 0, true},  /* movsx edx, ax */
        /* movsxd rdx, eax; movzx edx, bl in 32-bit code */
        {{0x63, 0xd0}, 2, {0x0f, 0xb6, 0xd3}, 3, true},
        /* movzx edx, sil, with its REX prefix; movzx edx, cl */
        {{0x0f, 0xb6, 0xd6}, 3, {0x0f, 0xb6, 0xd1}, 3, false},
        /* movzx edx, ah, which a REX prefix would make SPL */
        {{0x0f, 0xb6, 0xd4}, 3, {0}, 0, false},
        {{0xf7, 0xd2}, 2, {0}, 0, true}, /* not edx */
        {{0xf7, 0xda}, 2, {0}, 0, true}, /* neg edx */
        {{0xd3, 0xe2}, 2, {0}, 0, true}, /* shl edx, cl */
        {{0xd3, 0xea}, 2, {0}, 0, true}, /* shr edx, cl */
        {{0xd3, 0xfa}, 2, {0}, 0, true}, /* sar edx, cl */
        {{0xd3, 0xc2}, 2, {0}, 0, true}, /* rol edx, cl */
        {{0xd3, 0xca}, 2, {0}, 0, true}, /* ror edx, cl */
    };
    static const uint8_t counts[] = {0, 1, 31, 32, 33, 63, 64};
    static const uint8_t trip_counts[] = {7, 8, 9, 70};
    uint32_t seed = 9173;

    for (unsigned mode = 0; mode < 3; ++mode) {
        const bool wide = mode == 2;
        uc_engine *engines[2];
        uc_hook hook;
        const int regs[] = {
            mode ? UC_X86_REG_RAX : UC_X86_REG_EAX,
            mode ? UC_X86_REG_RBX : UC_X86_REG_EBX,
            mode ? UC_X86_REG_RCX : UC_X86_REG_ECX,
            mode ? UC_X86_REG_RDX : UC_X86_REG_EDX,
            mode ? UC_X86_REG_RSI : UC_X86_REG_ESI,
            mode ? UC_X86_REG_RDI : UC_X86_REG_EDI,
            mode ? UC_X86_REG_RIP : UC_X86_REG_EIP,
            UC_X86_REG_EFLAGS,
        };

        for (unsigned r = 0; r < 2; ++r) {
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32,
                       &engines[r]));
            OK(uc_mem_map(engines[r], Code, Page, UC_PROT_ALL));
        }
        OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block,
                       NULL, Data, Data));
        for (unsigned form = 0; form < Forms; ++form) {
            const bool by_count = form >= FirstCount;
            /* A count in ECX, each of the seven, or the loop counter. */
            const unsigned variants = by_count ? sizeof(counts) + 1 : 1;

            for (unsigned run = 0; run < variants * 4 * 3 * 7; ++run) {
                const unsigned variant = run % variants;
                /* INC and CMP; SUB; DEC; or an ADD of 4 early in the body
                 * with its CMP at the end, where every operation behind
                 * the ADD reads the counter it has advanced. */
                const unsigned latch = run / variants % 4;
                /* The form in front of an XOR, which writes the carry
                 * behind it; behind the XOR, as the last to write it; or
                 * alone with instructions that never write it, where the
                 * carry the loop was entered with has to come through. */
                const unsigned order = run / variants / 4 % 3;
                const bool form_last = order == 1;
                const unsigned pass = run / variants / 12;
                const bool counter_count = by_count && variant == sizeof(counts);
                const unsigned most = latch == 3 ? 30 : 70;
                const unsigned trips =
                    pass < 4 && trip_counts[pass] < most ? trip_counts[pass]
                                                         : most;
                uint8_t code[40];
                unsigned n = 0, body, per_trip;

                code[n++] = 0x90; /* the loop starts a block of its own */
                body = n;
                /* The copy comes first and writes no flag: a budget that
                 * ends behind it reads the carry of the trip before. */
                if (wide) {
                    code[n++] = 0x48;
                }
                code[n++] = 0x89; /* mov (r/e)dx, (r/e)ax */
                code[n++] = 0xc2;
                if (latch == 3) {
                    code[n++] = 0x83; /* add counter, 4 */
                    code[n++] = counter_count ? 0xc1 : 0xc6;
                    code[n++] = 4;
                }
                if (order != 2) {
                    if (wide) {
                        code[n++] = 0x48;
                    }
                    code[n++] = 0x01; /* add (r/e)ax, (r/e)bx */
                    code[n++] = 0xd8;
                }
                for (unsigned part = 0; part < 2; ++part) {
                    if ((part == 0) == form_last) {
                        if (order == 2) {
                            /* lea (r/e)ax, [(r/e)ax + (r/e)bx];
                             * lea (r/e)di, [(r/e)di + (r/e)dx] */
                            static const uint8_t sums[2][3] = {
                                {0x8d, 0x04, 0x18}, {0x8d, 0x3c, 0x17}};
                            for (unsigned k = 0; k < 2; ++k) {
                                if (wide) {
                                    code[n++] = 0x48;
                                }
                                memcpy(code + n, sums[k], 3);
                                n += 3;
                            }
                            continue;
                        }
                        if (wide) {
                            code[n++] = 0x48;
                        }
                        code[n++] = 0x31; /* xor (r/e)di, (r/e)dx */
                        code[n++] = 0xd7;
                    } else if (!mode && forms[form].narrow_size) {
                        memcpy(code + n, forms[form].narrow,
                               forms[form].narrow_size);
                        n += forms[form].narrow_size;
                    } else {
                        if (wide && forms[form].rex_w) {
                            code[n++] = 0x48;
                        } else if (mode && form == 5) {
                            code[n++] = 0x40;
                        }
                        memcpy(code + n, forms[form].bytes, forms[form].size);
                        n += forms[form].size;
                    }
                }
                /* the counter is ESI, or ECX where it is the count too */
                if (latch == 0) {
                    code[n++] = 0xff; /* inc; cmp counter, trips */
                    code[n++] = counter_count ? 0xc1 : 0xc6;
                    code[n++] = 0x83;
                    code[n++] = counter_count ? 0xf9 : 0xfe;
                    code[n++] = trips;
                } else if (latch == 1) {
                    code[n++] = 0x83; /* sub counter, 1 */
                    code[n++] = counter_count ? 0xe9 : 0xee;
                    code[n++] = 1;
                } else if (latch == 2) {
                    code[n++] = 0xff; /* dec counter */
                    code[n++] = counter_count ? 0xc9 : 0xce;
                } else {
                    code[n++] = 0x83; /* cmp counter, 4 * trips */
                    code[n++] = counter_count ? 0xf9 : 0xfe;
                    code[n++] = 4 * trips;
                }
                per_trip = 4 + (latch == 0 || latch == 3 ? 2 : 1) + 1;
                code[n] = 0x75; /* jne body */
                code[n + 1] = (uint8_t)(body - (n + 2));
                n += 2;

                const uint64_t counter = latch == 1 || latch == 2 ? trips : 0;
                const uint64_t count_value =
                    counter_count ? counter
                                  : (by_count ? counts[variant] : 0) |
                                        ((uint64_t)next_value(&seed) << 8);
                const uint64_t values[] = {
                    ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                    ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                    counter_count ? count_value : (uint32_t)count_value |
                        ((uint64_t)next_value(&seed) << 32),
                    ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                    counter,
                    ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                };
                /* A budget that ends inside the lowered loop: at the end
                 * of a trip, or one or two instructions into the next. */
                const size_t budget =
                    pass < 4 ? 0 : 1 + per_trip * (pass == 4 ? 10 : 20) +
                                       (pass - 4);
                for (unsigned r = 0; r < 2; ++r) {
                    uc_engine *uc = engines[r];
                    const uint32_t carry_set = 3; /* CF and the fixed bit */
                    OK(uc_mem_write(uc, Code, code, n));
                    for (unsigned k = 0; k < 6; ++k) {
                        uint32_t lo = values[k];
                        if (mode) {
                            OK(uc_reg_write(uc, regs[k], &values[k]));
                        } else {
                            OK(uc_reg_write(uc, regs[k], &lo));
                        }
                    }
                    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &carry_set));
                    OK(uc_emu_start(uc, Code, Code + n, 0, budget));
                }
                for (unsigned k = 0; k < sizeof(regs) / sizeof(regs[0]); ++k) {
                    const bool full = mode && regs[k] != UC_X86_REG_EFLAGS;
                    const uint64_t lowered = read_reg(engines[0], regs[k], full);
                    const uint64_t translated =
                        read_reg(engines[1], regs[k], full);
                    TEST_CHECK(lowered == translated);
                    TEST_MSG("mode=%u form=%u run=%u reg=%u: %" PRIx64
                             " and %" PRIx64,
                             mode, form, run, k, lowered, translated);
                }
            }
        }
        OK(uc_close(engines[0]));
        OK(uc_close(engines[1]));
    }
}

/* Loops that end in the LOOP instruction. It writes no flag, so behind
 * each trip the flags are those the body left: of its last instruction
 * that writes any, with the carry in front of it where that instruction
 * is an INC or DEC, or the ones the loop was entered with where the body
 * writes none. A lowered loop has to leave them so wherever it is left,
 * and what it cannot leave so it must not take: an ADD or SUB of two
 * registers, a shift, a rotate, NEG, CMP or TEST as the last writer, or
 * a register that is written again behind the instruction its flags are
 * of. The flags of a trip are read when a budget ends the run on one of
 * the next trip's instructions in front of the one that writes them
 * anew, so every body runs with a budget that ends on each instruction
 * of a trip, in an engine that can lower its loop and in one that a
 * block hook keeps in translated code. The constants end in 0xf, where
 * a constant that is off by one gives another auxiliary carry, and the
 * wide forms run on values whose halves differ in sign and in being
 * zero. */
static void test_loop_instruction_latch(void)
{
    static const struct {
        uint8_t bytes[6];
        uint8_t size;
    } forms[] = {
        {{0xff, 0xc6}, 2},                         /* inc esi */
        {{0xff, 0xce}, 2},                         /* dec esi */
        {{0x83, 0xc6, 0x7f}, 3},                   /* add esi, 0x7f */
        {{0x83, 0xc6, 0xff}, 3},                   /* add esi, -1 */
        {{0x81, 0xc6, 0x0f, 0x00, 0x00, 0x40}, 6}, /* add esi, 0x4000000f */
        {{0x83, 0xee, 0x7f}, 3},                   /* sub esi, 0x7f */
        {{0x81, 0xee, 0xff, 0xff, 0xff, 0x7f}, 6}, /* sub esi, 0x7fffffff */
        {{0x83, 0xe6, 0xf7}, 3},                   /* and esi, -9 */
        {{0x83, 0xce, 0x11}, 3},                   /* or esi, 0x11 */
        {{0x81, 0xf6, 0x55, 0xaa, 0x55, 0x80}, 6}, /* xor esi, 0x8055aa55 */
        {{0x31, 0xd6}, 2},                         /* xor esi, edx */
        {{0x21, 0xd6}, 2},                         /* and esi, edx */
        {{0x09, 0xd6}, 2},                         /* or esi, edx */
        {{0x8d, 0x76, 0x01}, 3},                   /* lea esi, [esi + 1] */
        {{0x0f, 0xb7, 0xf2}, 3},                   /* movzx esi, dx */
        {{0xf7, 0xd6}, 2},                         /* not esi */
        /* the ones that keep the loop with the translator */
        {{0x01, 0xd6}, 2},       /* add esi, edx */
        {{0x29, 0xd6}, 2},       /* sub esi, edx */
        {{0xc1, 0xe6, 0x03}, 3}, /* shl esi, 3 */
        {{0xc1, 0xee, 0x05}, 3}, /* shr esi, 5 */
        {{0xc1, 0xc6, 0x03}, 3}, /* rol esi, 3 */
        {{0xd3, 0xe6}, 2},       /* shl esi, cl */
        {{0xd3, 0xce}, 2},       /* ror esi, cl */
        {{0xf7, 0xde}, 2},       /* neg esi */
        {{0x39, 0xd6}, 2},       /* cmp esi, edx */
        {{0x85, 0xd6}, 2},       /* test esi, edx */
    };
    enum { Forms = sizeof(forms) / sizeof(forms[0]), PerTrip = 5 };
    static const uint8_t trip_counts[] = {7, 8, 9, 70};
    /* every arithmetic flag, none of them, and the carry alone */
    static const uint32_t flags_in[] = {0x8d7, 0x002, 0x003};
    uint32_t seed = 40961;

    for (unsigned mode = 0; mode < 3; ++mode) {
        const bool wide = mode == 2;
        uc_engine *engines[2];
        uc_hook hook;
        const int regs[] = {
            mode ? UC_X86_REG_RAX : UC_X86_REG_EAX,
            mode ? UC_X86_REG_RBX : UC_X86_REG_EBX,
            mode ? UC_X86_REG_RDX : UC_X86_REG_EDX,
            mode ? UC_X86_REG_RSI : UC_X86_REG_ESI,
            mode ? UC_X86_REG_RDI : UC_X86_REG_EDI,
            mode ? UC_X86_REG_RCX : UC_X86_REG_ECX,
            mode ? UC_X86_REG_RIP : UC_X86_REG_EIP,
            UC_X86_REG_EFLAGS,
        };

        for (unsigned r = 0; r < 2; ++r) {
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32,
                       &engines[r]));
            OK(uc_mem_map(engines[r], Code, Page, UC_PROT_ALL));
        }
        OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block,
                       NULL, Data, Data));
        for (unsigned run = 0; run < Forms * 7 * 9 * 3; ++run) {
            const unsigned form = run % Forms;
            /* An ADD of two registers in front of the form, which writes
             * the carry an INC or DEC keeps; nothing that writes a flag
             * around it, where the carry of the entry comes through; the
             * ADD in front and a LEA behind that writes the form's
             * register again; a LEA behind that reads the count; an
             * XOR in front, whose flags a lowered loop could leave as
             * well and must not leave in place of the form's; a rotate
             * by CL in front, which writes the carry unless its count,
             * the loop's own, is zero under its mask; or the form as
             * the last instruction of the body. */
            const unsigned order = run / Forms % 7;
            const unsigned pass = run / Forms / 7 % 9;
            const unsigned trips = pass < 4 ? trip_counts[pass] : 70;
            /* A budget that ends behind a trip or on each of the next
             * trip's instructions but the last. */
            const size_t budget =
                pass < 4 ? 0 : 1 + PerTrip * (pass & 1 ? 20 : 33) + (pass - 4);
            uint8_t code[40];
            unsigned n = 0, body;

            code[n++] = 0x90; /* the loop starts a block of its own */
            body = n;
            if (wide) {
                code[n++] = 0x48;
            }
            code[n++] = 0x89; /* mov (r/e)dx, (r/e)ax */
            code[n++] = 0xc2;
            if (wide) {
                code[n++] = 0x48;
            }
            if (order == 1) {
                code[n++] = 0x8d; /* lea (r/e)ax, [(r/e)ax + (r/e)bx] */
                code[n++] = 0x04;
                code[n++] = 0x18;
            } else if (order == 5) {
                code[n++] = 0xd3; /* rol (r/e)ax, cl */
                code[n++] = 0xc0;
            } else {
                /* add (r/e)ax, (r/e)bx, or xor */
                code[n++] = order == 4 ? 0x31 : 0x01;
                code[n++] = 0xd8;
            }
            for (unsigned part = 0; part < 2; ++part) {
                if (wide) {
                    code[n++] = 0x48;
                }
                if ((part == 0) != (order == 6)) {
                    memcpy(code + n, forms[form].bytes, forms[form].size);
                    n += forms[form].size;
                    continue;
                }
                code[n++] = 0x8d;
                if (order == 2) {
                    code[n++] = 0x34; /* lea (r/e)si, [(r/e)si + (r/e)dx] */
                    code[n++] = 0x16;
                } else if (order == 3) {
                    code[n++] = 0x3c; /* lea (r/e)di, [(r/e)di + (r/e)cx] */
                    code[n++] = 0x0f;
                } else {
                    code[n++] = 0x3c; /* lea (r/e)di, [(r/e)di + (r/e)dx] */
                    code[n++] = 0x17;
                }
            }
            code[n] = 0xe2; /* loop body */
            code[n + 1] = (uint8_t)(body - (n + 2));
            n += 2;

            /* The form's register: random, or with halves that differ in
             * sign and in being zero. */
            static const uint64_t corners[] = {
                UINT64_C(0x0000000100000000), UINT64_C(0x8000000000000001),
                UINT64_C(0x00000000ffffffff), UINT64_C(0xffffffff00000000),
                UINT64_C(0x7fffffff80000000), UINT64_C(0x0000000080000000),
            };
            const uint64_t values[] = {
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                run % 4 == 3 ? corners[run / 4 % 6]
                             : ((uint64_t)next_value(&seed) << 32) |
                                   next_value(&seed),
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                trips,
            };
            for (unsigned r = 0; r < 2; ++r) {
                uc_engine *uc = engines[r];
                OK(uc_mem_write(uc, Code, code, n));
                for (unsigned k = 0; k < 6; ++k) {
                    uint32_t lo = values[k];
                    if (mode) {
                        OK(uc_reg_write(uc, regs[k], &values[k]));
                    } else {
                        OK(uc_reg_write(uc, regs[k], &lo));
                    }
                }
                OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags_in[run % 3]));
                OK(uc_emu_start(uc, Code, Code + n, 0, budget));
            }
            for (unsigned k = 0; k < sizeof(regs) / sizeof(regs[0]); ++k) {
                const bool full = mode && regs[k] != UC_X86_REG_EFLAGS;
                const uint64_t lowered = read_reg(engines[0], regs[k], full);
                const uint64_t translated = read_reg(engines[1], regs[k], full);
                TEST_CHECK(lowered == translated);
                TEST_MSG("mode=%u form=%u order=%u pass=%u reg=%u: %" PRIx64
                         " and %" PRIx64,
                         mode, form, order, pass, k, lowered, translated);
            }
        }
        OK(uc_close(engines[0]));
        OK(uc_close(engines[1]));
    }
}

/* Two readers share a comparison, then a second comparison supplies
 * fresh flags. Accumulate both results so that the last iteration in
 * an ordinary block cannot hide a wrong condition in an earlier one. */
static void test_loop_shared_compare(void)
{
    static const uint64_t inputs[][2] = {
        {0, 0},
        {0, 37},
        {17, 101},
        {UINT32_MAX - 36, 0},
        {INT32_MAX - 36, UINT32_C(0x80000000)},
        {UINT64_MAX - 36, 0},
        {INT64_MAX - 36, UINT64_C(0x8000000000000000)},
    };
    for (unsigned mode = 0; mode < 3; ++mode) {
        bool wide = mode == 2;
        const int regs[] = {
            mode ? UC_X86_REG_RAX : UC_X86_REG_EAX,
            mode ? UC_X86_REG_RBX : UC_X86_REG_EBX,
            mode ? UC_X86_REG_RCX : UC_X86_REG_ECX,
            mode ? UC_X86_REG_RDX : UC_X86_REG_EDX,
            mode ? UC_X86_REG_RSI : UC_X86_REG_ESI,
            mode ? UC_X86_REG_RDI : UC_X86_REG_EDI,
            mode ? UC_X86_REG_RIP : UC_X86_REG_EIP,
            UC_X86_REG_EFLAGS,
        };
        uc_engine *engines[2];
        uc_hook hook;
        for (unsigned r = 0; r < 2; ++r) {
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32,
                       &engines[r]));
            OK(uc_mem_map(engines[r], Code, Page, UC_PROT_ALL));
        }
        OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block,
                       NULL, Data, Data));

        for (unsigned pair = 0; pair < 32; ++pair) {
            uint8_t code[40];
            unsigned n = 0;
            if (wide) {
                code[n++] = 0x48;
            }
            code[n++] = 0x39; /* cmp (r/e)ax, (r/e)dx */
            code[n++] = 0xd0;
            if (wide) {
                code[n++] = 0x48;
            }
            code[n++] = 0x0f; /* cmova or cmovbe (r/e)si, (r/e)ax */
            code[n++] = pair < 16 ? 0x47 : 0x46;
            code[n++] = 0xf0;
            code[n++] = 0x0f; /* setcc bl */
            code[n++] = 0x90 + pair % 16;
            code[n++] = 0xc3;
            static const uint8_t combine[] = {
                1,    0xf7, 1,    0xdf,       /* add edi, esi / add edi, ebx */
                0x39, 0xc2, 0x0f, 0x96, 0xc3, /* cmp edx, eax / setbe bl */
                1,    0xdf,                   /* add edi, ebx */
            };
            static const uint8_t latch[] = {
                0x83, 0xc0, 37, /* add (r/e)ax, 37 */
                0xff, 0xc1,     /* inc ecx */
                0x83, 0xf9, 23, /* cmp ecx, 23 */
                0x75, 0,        /* jne body */
            };
            memcpy(code + n, combine, sizeof(combine));
            n += sizeof(combine);
            if (wide) {
                code[n++] = 0x48;
            }
            memcpy(code + n, latch, sizeof(latch));
            n += sizeof(latch);
            code[n - 1] = (uint8_t)(0u - n);
            for (unsigned r = 0; r < 2; ++r) {
                OK(uc_ctl_remove_cache(engines[r], Code, Code + Page - 1));
                OK(uc_mem_write(engines[r], Code, code, n));
            }
            for (unsigned j = 0; j < sizeof(inputs) / sizeof(inputs[0]); ++j) {
                const uint64_t initial[] = {inputs[j][0],
                                            UINT64_MAX,
                                            0,
                                            inputs[j][1],
                                            UINT64_C(0xabcdef0100000007),
                                            31};
                for (unsigned r = 0; r < 2; ++r) {
                    for (unsigned i = 0;
                         i < sizeof(initial) / sizeof(initial[0]); ++i) {
                        write_reg(engines[r], regs[i], initial[i], mode != 0);
                    }
                    OK(uc_emu_start(engines[r], Code, Code + n, 0, 0));
                }
                for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); ++i) {
                    bool full = mode && regs[i] != UC_X86_REG_EFLAGS;
                    uint64_t plain = read_reg(engines[1], regs[i], full);
                    uint64_t direct = read_reg(engines[0], regs[i], full);
                    TEST_CHECK(direct == plain);
                    TEST_MSG("mode=%u pair=%u input=%u register=%u", mode, pair,
                             j, i);
                }
            }
        }
        OK(uc_close(engines[0]));
        OK(uc_close(engines[1]));
    }
}

/* CMOVcc and SETcc in a loop body read the host's flags where the loop is
 * lowered. The instruction that sets them can be a CMP, a TEST, a NEG, or
 * an ADD or SUB of two registers, and between the two can lie instructions
 * that leave the flags alone. A SUB of a constant can be lowered to an
 * instruction that keeps the carry, and a constant copy to one that writes
 * the flags, so neither may stand there: such a loop stays in translated
 * code, and gives the same answer. Every condition is read through each
 * combination and in front of each kind of latch, in an engine that can
 * lower the loop and in one that a block hook keeps in translated code. */
static void test_loop_flag_readers(void)
{
    enum { Sources = 9, Between = 9, Readers = 3 };
    static const struct {
        uint8_t bytes[5];
        uint8_t size;
        bool rex_w;
    } sources[Sources] = {
        {{0x39, 0xd0}, 2, true},                   /* cmp eax, edx */
        {{0x83, 0xf8, 0x40}, 3, true},             /* cmp eax, 0x40 */
        {{0x85, 0xd0}, 2, true},                   /* test eax, edx */
        {{0xa9, 0x00, 0x00, 0x01, 0x80}, 5, true}, /* test eax, 0x80010000 */
        {{0xf7, 0xda}, 2, true},                   /* neg edx */
        {{0x29, 0xc2}, 2, true},                   /* sub edx, eax */
        {{0x01, 0xc2}, 2, true},                   /* add edx, eax */
        {{0x83, 0xea, 0x01}, 3, true},             /* sub edx, 1 */
        {{0x21, 0xc2}, 2, true},                   /* and edx, eax */
    }, between[Between] = {
        {{0}, 0, false},
        {{0x89, 0xc6}, 2, true},                    /* mov esi, eax */
        {{0x0f, 0xb6, 0xf0}, 3, false},             /* movzx esi, al */
        {{0xf7, 0xd6}, 2, true},                    /* not esi */
        {{0x8d, 0x70, 0x05}, 3, true},              /* lea esi, [eax + 5] */
        {{0x0f, 0x42, 0xf0}, 3, true},              /* cmovb esi, eax */
        {{0xbe, 0x00, 0x00, 0x00, 0x00}, 5, false}, /* mov esi, 0 */
        {{0x31, 0xc6}, 2, true}, /* xor esi, eax, whose flags are the ones read */
        /* rol esi, 5, which changes CF and OF and whose host form can be
         * one that changes neither */
        {{0xc1, 0xc6, 0x05}, 3, true},
    };
    uint32_t seed = 40961;

    for (unsigned mode = 0; mode < 3; ++mode) {
        const bool wide = mode == 2;
        uc_engine *engines[2];
        uc_hook hook;
        const int regs[] = {
            mode ? UC_X86_REG_RAX : UC_X86_REG_EAX,
            mode ? UC_X86_REG_RBX : UC_X86_REG_EBX,
            mode ? UC_X86_REG_RCX : UC_X86_REG_ECX,
            mode ? UC_X86_REG_RDX : UC_X86_REG_EDX,
            mode ? UC_X86_REG_RSI : UC_X86_REG_ESI,
            mode ? UC_X86_REG_RDI : UC_X86_REG_EDI,
            mode ? UC_X86_REG_RIP : UC_X86_REG_EIP,
            UC_X86_REG_EFLAGS,
        };

        for (unsigned r = 0; r < 2; ++r) {
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32,
                       &engines[r]));
            OK(uc_mem_map(engines[r], Code, Page, UC_PROT_ALL));
        }
        OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block,
                       NULL, Data, Data));
        for (unsigned run = 0; run < Sources * Between * Readers * 16 * 3;
             ++run) {
            const unsigned condition = run % 16;
            const unsigned reader = run / 16 % Readers;
            const unsigned gap = run / 16 / Readers % Between;
            const unsigned source = run / 16 / Readers / Between % Sources;
            /* INC and CMP, which a lowered loop needs here; SUB; DEC */
            const unsigned latch = run / 16 / Readers / Between / Sources;
            uint8_t code[48];
            unsigned n = 0, body;

            code[n++] = 0x90; /* the loop starts a block of its own */
            body = n;
            if (wide) {
                code[n++] = 0x48;
            }
            code[n++] = 0x01; /* add (r/e)ax, (r/e)bx */
            code[n++] = 0xd8;
            code[n++] = 0xc1; /* rol edx, 3 */
            code[n++] = 0xc2;
            code[n++] = 3;
            if (wide && sources[source].rex_w) {
                code[n++] = 0x48;
            }
            memcpy(code + n, sources[source].bytes, sources[source].size);
            n += sources[source].size;
            if (wide && between[gap].rex_w) {
                code[n++] = 0x48;
            }
            memcpy(code + n, between[gap].bytes, between[gap].size);
            n += between[gap].size;
            if (reader == 0) {
                if (wide) {
                    code[n++] = 0x48;
                }
                code[n++] = 0x0f; /* cmovcc (r/e)di, (r/e)ax */
                code[n++] = 0x40 + condition;
                code[n++] = 0xf8;
            } else {
                /* setcc bl; or setcc ah, which is not SPL */
                code[n++] = 0x0f;
                code[n++] = 0x90 + condition;
                code[n++] = reader == 1 ? 0xc3 : 0xc4;
            }
            if (wide) {
                code[n++] = 0x48;
            }
            code[n++] = 0x01; /* add (r/e)di, (r/e)si */
            code[n++] = 0xf7;
            if (latch == 0) {
                code[n++] = 0xff; /* inc ecx; cmp ecx, 23 */
                code[n++] = 0xc1;
                code[n++] = 0x83;
                code[n++] = 0xf9;
                code[n++] = 23;
            } else if (latch == 1) {
                code[n++] = 0x83; /* sub ecx, 1 */
                code[n++] = 0xe9;
                code[n++] = 1;
            } else {
                code[n++] = 0xff; /* dec ecx */
                code[n++] = 0xc9;
            }
            code[n] = 0x75; /* jne body */
            code[n + 1] = (uint8_t)(body - (n + 2));
            n += 2;

            const uint64_t values[] = {
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                latch ? 23 : 0,
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
            };
            for (unsigned r = 0; r < 2; ++r) {
                uc_engine *uc = engines[r];
                OK(uc_mem_write(uc, Code, code, n));
                for (unsigned k = 0; k < 6; ++k) {
                    uint32_t lo = values[k];
                    if (mode) {
                        OK(uc_reg_write(uc, regs[k], &values[k]));
                    } else {
                        OK(uc_reg_write(uc, regs[k], &lo));
                    }
                }
                /* every third run stops inside the lowered loop */
                OK(uc_emu_start(uc, Code, Code + n, 0, run % 3 ? 0 : 101));
            }
            for (unsigned k = 0; k < sizeof(regs) / sizeof(regs[0]); ++k) {
                const bool full = mode && regs[k] != UC_X86_REG_EFLAGS;
                const uint64_t lowered = read_reg(engines[0], regs[k], full);
                const uint64_t translated = read_reg(engines[1], regs[k], full);
                TEST_CHECK(lowered == translated);
                TEST_MSG("mode=%u source=%u between=%u reader=%u condition=%u "
                         "reg=%u: %" PRIx64 " and %" PRIx64,
                         mode, source, gap, reader, condition, k, lowered,
                         translated);
            }
        }
        OK(uc_close(engines[0]));
        OK(uc_close(engines[1]));
    }
}

/* Loops over bytes of memory in place, as a decryption stub writes them:
 * a byte of the buffer is changed where it lies, by a constant or by a byte
 * register, by NOT, NEG, INC or DEC or by a shift or rotate, or loaded into
 * a byte register, changed there and stored. The
 * buffer is walked by an index up to a bound or by a base that a countdown
 * moves. Each loop runs in an engine that can lower it and in one that a
 * block hook keeps in translated code, and the registers, the flags and
 * the buffer have to agree, also where a budget stops the run inside the
 * lowered loop, and where the buffer ends at memory that is not mapped
 * and the run ends there with the flags of the trip before. AH has no
 * part in a lowered loop and has to give the same answer from translated
 * code. */
static void test_loop_byte_forms(void)
{
    enum { Buffer = Data + 64, Bytes = 96, Shapes = 35, Left = 30,
           Latches = 7 };
    /* places in the table of registers below */
    enum { Counter = 2, Base = 4, Written = 8, Pc = 8 };
    /* group 1 by its opcode extension: ADD, OR, AND, SUB, XOR */
    static const uint8_t arithmetic[] = {0, 1, 4, 5, 6};
    /* NOT, NEG, INC and DEC by opcode and extension, and the shifts and
     * rotates by theirs: ROL, ROR, SHL, SHR, SAR */
    static const uint8_t unary[4][2] = {
        {0xf6, 2}, {0xf6, 3}, {0xfe, 0}, {0xfe, 1},
    };
    static const uint8_t shifts[] = {0, 1, 4, 5, 7};
    /* counts that stay with translated code */
    static const uint8_t other_counts[] = {0, 8, 9, 16, 31, 32, 0x23};
    static const uint8_t trip_counts[] = {7, 8, 9, 60};
    uint32_t seed = 60013;

    for (unsigned mode = 0; mode < 2; ++mode) {
        uc_engine *engines[2];
        uc_hook hook;
        const int regs[] = {
            mode ? UC_X86_REG_RAX : UC_X86_REG_EAX,
            mode ? UC_X86_REG_RBX : UC_X86_REG_EBX,
            mode ? UC_X86_REG_RCX : UC_X86_REG_ECX,
            mode ? UC_X86_REG_RDX : UC_X86_REG_EDX,
            mode ? UC_X86_REG_RSI : UC_X86_REG_ESI,
            mode ? UC_X86_REG_R8 : UC_X86_REG_EDI,
            /* no loop here uses the stack, and none may write these */
            mode ? UC_X86_REG_RSP : UC_X86_REG_ESP,
            mode ? UC_X86_REG_RBP : UC_X86_REG_EBP,
            mode ? UC_X86_REG_RIP : UC_X86_REG_EIP,
            UC_X86_REG_EFLAGS,
        };

        for (unsigned r = 0; r < 2; ++r) {
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32,
                       &engines[r]));
            OK(uc_mem_map(engines[r], Code, Page, UC_PROT_ALL));
            OK(uc_mem_map(engines[r], Data, Page,
                          UC_PROT_READ | UC_PROT_WRITE));
        }
        OK(uc_hook_add(engines[1], &hook, UC_HOOK_BLOCK, unreachable_block,
                       NULL, Data, Data));
        for (unsigned run = 0; run < Shapes * 20 * Latches * 7; ++run) {
            const unsigned shape = run % Shapes;
            const unsigned group = arithmetic[run / Shapes % 5];
            const uint8_t *const one = unary[run / Shapes % 4];
            const unsigned shift = shifts[run / Shapes % 5];
            /* An index and its bound; a moving base with SUB; with DEC.
             * Then the LOOP instruction, which writes no flag, so that the
             * flags behind a trip are the body's: behind a base moved by
             * INC, behind nothing but the shape with ECX as the index,
             * behind a base moved by ADD, and behind an XOR of a register
             * with the base moved by LEA. */
            const unsigned latch = run / Shapes / 20 % Latches;
            const unsigned pass = run / Shapes / 20 / Latches;
            const unsigned trips = pass < 4 ? trip_counts[pass] : 60;
            /* [esi + ecx] where ECX is the index, [esi] where ESI moves */
            const bool indexed = latch == 0 || latch == 4;
            /* In the last pass the buffer has Left bytes before memory
             * that is not mapped, and the loop wants more: behind it, or
             * in front of it where the index counts down. */
            const bool off_end = pass == 6;
            const uint64_t buffer = !off_end ? Buffer :
                                    latch == 4 ? Data - Left : Data + Page - Left;
            const uint64_t region = !off_end ? Buffer - 16 :
                                    latch == 4 ? Data : Data + Page - Bytes;
            const uint8_t constant = next_value(&seed) >> 16;
            const uint8_t count = 1 + constant % 7;
            uint8_t code[48], data[2][Bytes];
            unsigned n = 0, body, per_trip;

            code[n++] = 0x90; /* the loop starts a block of its own */
            body = n;
/* an opcode, then the operand [esi + ecx] or [esi] with a register field */
#define MEMORY(opcode, field)                                                  \
    do {                                                                       \
        code[n++] = (opcode);                                                  \
        code[n++] = (uint8_t)(((field) << 3) | (indexed ? 4 : 6));             \
        if (indexed) {                                                         \
            code[n++] = 0x0e;                                                  \
        }                                                                      \
    } while (0)
            switch (shape) {
            case 0: /* op byte [mem], constant */
                MEMORY(0x80, group);
                code[n++] = constant;
                per_trip = 1;
                break;
            case 1: /* op [mem], bl */
                MEMORY(group << 3, 3);
                per_trip = 1;
                break;
            case 2: /* op bl, [mem]; mov [mem], bl */
                MEMORY((group << 3) | 2, 3);
                MEMORY(0x88, 3);
                per_trip = 2;
                break;
            case 3: /* mov al, [mem]; op al, constant; mov [mem], al */
                MEMORY(0x8a, 0);
                code[n++] = (group << 3) | 4;
                code[n++] = constant;
                MEMORY(0x88, 0);
                per_trip = 3;
                break;
            case 4: /* mov dl, [mem]; op dl, bl; mov [mem], dl */
                MEMORY(0x8a, 2);
                code[n++] = group << 3;
                code[n++] = 0xda;
                MEMORY(0x88, 2);
                per_trip = 3;
                break;
            case 5: /* mov dl, [mem]; op bl, dl; op dl, constant; mov [mem], dl */
                MEMORY(0x8a, 2);
                code[n++] = (group << 3) | 2;
                code[n++] = 0xda;
                code[n++] = 0x80;
                code[n++] = 0xc2 | (group << 3);
                code[n++] = constant;
                MEMORY(0x88, 2);
                per_trip = 4;
                break;
            case 6: /* through R8B in 64-bit code, DL otherwise:
                     * mov r8b, [mem]; op r8b, constant; mov [mem], r8b */
                if (mode) {
                    code[n++] = 0x44;
                }
                MEMORY(0x8a, mode ? 0 : 2);
                if (mode) {
                    code[n++] = 0x41;
                }
                code[n++] = 0x80;
                code[n++] = (mode ? 0xc0 : 0xc2) | (group << 3);
                code[n++] = constant;
                if (mode) {
                    code[n++] = 0x44;
                }
                MEMORY(0x88, mode ? 0 : 2);
                per_trip = 3;
                break;
            case 7: /* through AH: mov ah, [mem]; op ah, constant;
                     * mov [mem], ah */
                MEMORY(0x8a, 4);
                code[n++] = 0x80;
                code[n++] = 0xc4 | (group << 3);
                code[n++] = constant;
                MEMORY(0x88, 4);
                per_trip = 3;
                break;
            case 8: /* movzx eax, byte [mem]; xor eax, ebx; mov [mem], al */
                code[n++] = 0x0f;
                MEMORY(0xb6, 0);
                code[n++] = 0x31;
                code[n++] = 0xd8;
                MEMORY(0x88, 0);
                per_trip = 3;
                break;
            case 9: /* With EAX in use as well, DL is a host register whose
                     * low byte takes a prefix to name:
                     * lea eax, [eax + edx]; op [mem], dl */
                code[n++] = 0x8d;
                code[n++] = 0x04;
                code[n++] = 0x10;
                MEMORY(group << 3, 2);
                per_trip = 2;
                break;
            case 10: /* lea eax, [eax + edx]; op dl, [mem]; mov [mem], dl */
                code[n++] = 0x8d;
                code[n++] = 0x04;
                code[n++] = 0x10;
                MEMORY((group << 3) | 2, 2);
                MEMORY(0x88, 2);
                per_trip = 3;
                break;
            /* AH in one instruction alone, in each place a byte register
             * can stand */
            case 11: /* mov ah, [mem]; xor al, constant; mov [mem], al */
                MEMORY(0x8a, 4);
                code[n++] = 0x34;
                code[n++] = constant;
                MEMORY(0x88, 0);
                per_trip = 3;
                break;
            case 12: /* mov al, [mem]; op ah, constant; mov [mem], al */
                MEMORY(0x8a, 0);
                code[n++] = 0x80;
                code[n++] = 0xc4 | (group << 3);
                code[n++] = constant;
                MEMORY(0x88, 0);
                per_trip = 3;
                break;
            case 13: /* mov al, [mem]; op al, constant; mov [mem], ah */
                MEMORY(0x8a, 0);
                code[n++] = (group << 3) | 4;
                code[n++] = constant;
                MEMORY(0x88, 4);
                per_trip = 3;
                break;
            case 14: /* mov dl, [mem]; op dl, ah; mov [mem], dl */
                MEMORY(0x8a, 2);
                code[n++] = group << 3;
                code[n++] = 0xe2;
                MEMORY(0x88, 2);
                per_trip = 3;
                break;
            case 15: /* mov dl, [mem]; op ah, dl; mov [mem], dl */
                MEMORY(0x8a, 2);
                code[n++] = group << 3;
                code[n++] = 0xd4;
                MEMORY(0x88, 2);
                per_trip = 3;
                break;
            case 16: /* not, neg, inc or dec byte [mem] */
                MEMORY(one[0], one[1]);
                per_trip = 1;
                break;
            case 17: /* mov al, [mem]; not, neg, inc or dec al; mov [mem], al */
                MEMORY(0x8a, 0);
                code[n++] = one[0];
                code[n++] = 0xc0 | (one[1] << 3);
                MEMORY(0x88, 0);
                per_trip = 3;
                break;
            case 18: /* a shift or rotate of byte [mem] by a constant */
                MEMORY(0xc0, shift);
                code[n++] = count;
                per_trip = 1;
                break;
            case 19: /* by one, in the encoding that has no count */
                MEMORY(0xd0, shift);
                per_trip = 1;
                break;
            case 20: /* mov dl, [mem]; a shift of dl; mov [mem], dl */
                MEMORY(0x8a, 2);
                code[n++] = (run / Shapes) & 1 ? 0xc0 : 0xd0;
                code[n++] = 0xc2 | (shift << 3);
                if ((run / Shapes) & 1) {
                    code[n++] = count;
                }
                MEMORY(0x88, 2);
                per_trip = 3;
                break;
            case 21: /* With EAX in use as well, as in shape 9:
                      * lea eax, [eax + edx]; mov dl, [mem]; not, neg, inc
                      * or dec dl; a shift of dl; mov [mem], dl */
                code[n++] = 0x8d;
                code[n++] = 0x04;
                code[n++] = 0x10;
                MEMORY(0x8a, 2);
                code[n++] = one[0];
                code[n++] = 0xc2 | (one[1] << 3);
                code[n++] = 0xc0;
                code[n++] = 0xc2 | (shift << 3);
                code[n++] = count;
                MEMORY(0x88, 2);
                per_trip = 5;
                break;
            case 22: /* AH again: mov al, [mem]; a shift of ah; not, neg,
                      * inc or dec ah; mov [mem], al */
                MEMORY(0x8a, 0);
                code[n++] = 0xc0;
                code[n++] = 0xc4 | (shift << 3);
                code[n++] = count;
                code[n++] = one[0];
                code[n++] = 0xc4 | (one[1] << 3);
                MEMORY(0x88, 0);
                per_trip = 4;
                break;
            case 23: /* A count of zero, which writes no flag, and counts
                      * past seven: a shift of byte [mem]; mov dl, [mem];
                      * the shift of dl; mov [mem], dl */
                MEMORY(0xc0, shift);
                code[n++] = other_counts[constant % sizeof(other_counts)];
                MEMORY(0x8a, 2);
                code[n++] = 0xc0;
                code[n++] = 0xc2 | (shift << 3);
                code[n++] = other_counts[constant % sizeof(other_counts)];
                MEMORY(0x88, 2);
                per_trip = 4;
                break;
            /* A key that changes from byte to byte, and that nothing but
             * the one instruction writes */
            case 24: /* op [mem], bl; not, neg, inc or dec bl */
                MEMORY(group << 3, 3);
                code[n++] = one[0];
                code[n++] = 0xc3 | (one[1] << 3);
                per_trip = 2;
                break;
            case 25: /* op [mem], bl; a rotate or shift of bl */
                MEMORY(group << 3, 3);
                code[n++] = 0xc0;
                code[n++] = 0xc3 | (shift << 3);
                code[n++] = count;
                per_trip = 2;
                break;
            case 26: /* xor [mem], bl; op bl, constant */
                MEMORY(0x30, 3);
                code[n++] = 0x80;
                code[n++] = 0xc3 | (group << 3);
                code[n++] = constant;
                per_trip = 2;
                break;
            case 27: /* xor [mem], bl; op bl, dl */
                MEMORY(0x30, 3);
                code[n++] = group << 3;
                code[n++] = 0xd3;
                per_trip = 2;
                break;
            case 28: /* A register that nothing but the load writes:
                      * mov dl, [mem]; op [mem], dl */
                MEMORY(0x8a, 2);
                MEMORY(group << 3, 2);
                per_trip = 2;
                break;
            /* Copies, which write no flag, with nothing else in the body
             * that does: of a constant to memory, and to a byte register
             * of a constant or of another, in each of their encodings */
            case 29: /* mov byte [mem], constant */
                MEMORY(0xc6, 0);
                code[n++] = constant;
                per_trip = 1;
                break;
            case 30: /* With EAX in use, as in shape 9:
                      * lea eax, [eax + edx]; mov dl, constant; mov [mem], dl */
                code[n++] = 0x8d;
                code[n++] = 0x04;
                code[n++] = 0x10;
                if ((run / Shapes) & 1) {
                    code[n++] = 0xb2;
                } else {
                    code[n++] = 0xc6;
                    code[n++] = 0xc2;
                }
                code[n++] = constant;
                MEMORY(0x88, 2);
                per_trip = 3;
                break;
            case 31: /* mov al, bl; mov [mem], al */
                code[n++] = (run / Shapes) & 1 ? 0x88 : 0x8a;
                code[n++] = (run / Shapes) & 1 ? 0xd8 : 0xc3;
                MEMORY(0x88, 0);
                per_trip = 2;
                break;
            case 32: /* between arithmetic, and a byte further on:
                      * op [mem], bl; mov byte [mem + 1], constant */
                MEMORY(group << 3, 3);
                code[n++] = 0xc6;
                code[n++] = indexed ? 0x44 : 0x46;
                if (indexed) {
                    code[n++] = 0x0e;
                }
                code[n++] = 1;
                code[n++] = constant;
                per_trip = 2;
                break;
            case 33: /* AH takes a constant in translated code alone, in
                      * either encoding: mov ah, constant; op [mem], al */
                if ((run / Shapes) & 1) {
                    code[n++] = 0xb4;
                } else {
                    code[n++] = 0xc6;
                    code[n++] = 0xc4;
                }
                code[n++] = constant;
                MEMORY(group << 3, 0);
                per_trip = 2;
                break;
            default: /* AH in a copy stays with translated code:
                      * mov dl, [mem]; mov ah, dl; mov al, ah; mov [mem], al */
                MEMORY(0x8a, 2);
                code[n++] = 0x88;
                code[n++] = 0xd4;
                code[n++] = 0x8a;
                code[n++] = 0xc4;
                MEMORY(0x88, 0);
                per_trip = 4;
                break;
            }
#undef MEMORY
            if (latch == 0) {
                code[n++] = 0xff; /* inc ecx; cmp ecx, trips */
                code[n++] = 0xc1;
                code[n++] = 0x83;
                code[n++] = 0xf9;
                code[n++] = trips;
                per_trip += 3;
            } else if (latch < 3) {
                code[n++] = 0xff; /* inc esi */
                code[n++] = 0xc6;
                if (latch == 1) {
                    code[n++] = 0x83; /* sub ecx, 1 */
                    code[n++] = 0xe9;
                    code[n++] = 1;
                } else {
                    code[n++] = 0xff; /* dec ecx */
                    code[n++] = 0xc9;
                }
                per_trip += 3;
            } else if (latch == 3) {
                code[n++] = 0xff; /* inc esi */
                code[n++] = 0xc6;
                per_trip += 2;
            } else if (latch == 4) {
                per_trip += 1;
            } else if (latch == 5) {
                code[n++] = 0x83; /* add esi, 1 */
                code[n++] = 0xc6;
                code[n++] = 1;
                per_trip += 2;
            } else {
                code[n++] = 0x8d; /* lea esi, [esi + 1]; xor ebx, 0x55 */
                code[n++] = 0x76;
                code[n++] = 1;
                code[n++] = 0x83;
                code[n++] = 0xf3;
                code[n++] = 0x55;
                per_trip += 3;
            }
            code[n] = latch < 3 ? 0x75 : 0xe2; /* jne body, or loop body */
            code[n + 1] = (uint8_t)(body - (n + 2));
            n += 2;

            const uint64_t values[] = {
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                latch ? trips : 0,
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                buffer,
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
                ((uint64_t)next_value(&seed) << 32) | next_value(&seed),
            };
            /* A budget that ends inside the lowered loop: at the end of a
             * trip, or one instruction into the next. */
            const size_t budget =
                pass == 4 || pass == 5
                    ? 1 + per_trip * (pass == 4 ? 12 : 23) + (pass - 4)
                    : 0;
            /* One byte in three is zero, which NEG tells apart. */
            uint8_t fill[Bytes];
            for (unsigned k = 0; k < Bytes; ++k) {
                const uint32_t value = next_value(&seed) >> 16;
                fill[k] = value % 3 ? value >> 2 : 0;
            }
            /* The six arithmetic flags as they come, and the fixed bit.
             * The generator's low bits repeat too soon to use. */
            const uint32_t flags = 2 | ((next_value(&seed) >> 16) & 0x8d5);
            uc_err ended[2];
            for (unsigned r = 0; r < 2; ++r) {
                uc_engine *uc = engines[r];
                OK(uc_mem_write(uc, Code, code, n));
                OK(uc_mem_write(uc, region, fill, Bytes));
                for (unsigned k = 0; k < Written; ++k) {
                    uint32_t lo = values[k];
                    if (mode) {
                        OK(uc_reg_write(uc, regs[k], &values[k]));
                    } else {
                        OK(uc_reg_write(uc, regs[k], &lo));
                    }
                }
                OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
                ended[r] = uc_emu_start(uc, Code, Code + n, 0, budget);
                OK(uc_mem_read(uc, region, data[r], Bytes));
            }
            TEST_CHECK(ended[0] == ended[1] &&
                       (ended[0] != UC_ERR_OK) == off_end);
            TEST_MSG("mode=%u shape=%u group=%u latch=%u pass=%u: ended with "
                     "%u and %u",
                     mode, shape, group, latch, pass, ended[0], ended[1]);
            for (unsigned k = 0; k < sizeof(regs) / sizeof(regs[0]); ++k) {
                const bool full = mode && regs[k] != UC_X86_REG_EFLAGS;
                const uint64_t lowered = read_reg(engines[0], regs[k], full);
                const uint64_t translated = read_reg(engines[1], regs[k], full);
                TEST_CHECK(lowered == translated);
                TEST_MSG("mode=%u shape=%u group=%u latch=%u pass=%u reg=%u: %"
                         PRIx64 " and %" PRIx64,
                         mode, shape, group, latch, pass, k, lowered,
                         translated);
            }
            TEST_CHECK(memcmp(data[0], data[1], Bytes) == 0);
            TEST_MSG("mode=%u shape=%u group=%u latch=%u pass=%u: the buffers "
                     "differ",
                     mode, shape, group, latch, pass);
        }
        /* Permissions. An earlier loop has read the page, or has written
         * it, and so the engine knows where its bytes lie. A loop that
         * stores has to find the page writable all the same, and a loop
         * that loads has to find it readable: the run ends at the first
         * instruction with nothing done. Each loop is entered where a
         * lowered loop starts. */
        for (unsigned r = 0; r < 2; ++r) {
            enum { Loops = 7, Trips = 40 };
            static const struct {
                uint8_t bytes[4];
                uint8_t size;
            } loops[Loops] = {
                {{0x88, 0x04, 0x0e}, 3},       /* mov [esi + ecx], al */
                {{0x30, 0x1c, 0x0e}, 3},       /* xor [esi + ecx], bl */
                {{0x80, 0x34, 0x0e, 0x5a}, 4}, /* xor byte [esi + ecx], 0x5a */
                {{0xf6, 0x14, 0x0e}, 3},       /* not byte [esi + ecx] */
                {{0x8a, 0x14, 0x0e}, 3},       /* mov dl, [esi + ecx] */
                {{0x32, 0x1c, 0x0e}, 3},       /* xor bl, [esi + ecx] */
                {{0xc6, 0x04, 0x0e, 0x5a}, 4}, /* mov byte [esi + ecx], 0x5a */
            };
            const uint64_t buffer = Data + Page + 64, zero = 0;
            uc_engine *uc = engines[r];
            uint64_t heads[Loops];
            unsigned sizes[Loops];

            OK(uc_mem_map(uc, Data + Page, Page,
                          UC_PROT_READ | UC_PROT_WRITE));
            for (unsigned k = 0; k < Loops; ++k) {
                uint8_t code[12];
                unsigned n = loops[k].size;

                memcpy(code, loops[k].bytes, n);
                code[n++] = 0xff; /* inc ecx; cmp ecx, Trips */
                code[n++] = 0xc1;
                code[n++] = 0x83;
                code[n++] = 0xf9;
                code[n++] = Trips;
                code[n] = 0x75; /* jne to the first instruction */
                code[n + 1] = (uint8_t)(0 - (n + 2));
                n += 2;
                heads[k] = Code + 0x100 + 16 * k;
                sizes[k] = n;
                OK(uc_mem_write(uc, heads[k], code, n));
            }
            write_reg(uc, regs[Base], buffer, mode);
            for (unsigned pass = 0; pass < 2; ++pass) {
                /* a page that can only be read, then one that can only be
                 * written, and a loop that either allows */
                const unsigned allowed = pass ? 0 : 4;

                OK(uc_mem_protect(uc, Data + Page, Page,
                                  pass ? UC_PROT_WRITE : UC_PROT_READ));
                write_reg(uc, regs[Counter], zero, mode);
                OK(uc_emu_start(uc, heads[allowed],
                                heads[allowed] + sizes[allowed], 0, 0));
                TEST_CHECK(read_reg(uc, regs[Counter], mode) == Trips);
                for (unsigned k = 0; k < Loops; ++k) {
                    /* a store alone needs no more than to write */
                    const bool refused = pass ? k > 0 && k < 6 : k < 4 || k == 6;
                    uint8_t before[Trips], after[Trips];

                    if (!refused) {
                        continue;
                    }
                    OK(uc_mem_read(uc, buffer, before, Trips));
                    write_reg(uc, regs[Counter], zero, mode);
                    uc_assert_err(pass ? UC_ERR_READ_PROT : UC_ERR_WRITE_PROT,
                                  uc_emu_start(uc, heads[k],
                                               heads[k] + sizes[k], 0, 0));
                    OK(uc_mem_read(uc, buffer, after, Trips));
                    TEST_CHECK(memcmp(before, after, Trips) == 0 &&
                               read_reg(uc, regs[Counter], mode) == 0 &&
                               read_reg(uc, regs[Pc], mode) == heads[k]);
                    TEST_MSG("mode=%u engine=%u pass=%u loop=%u: counter %"
                             PRIx64 ", pc %" PRIx64,
                             mode, r, pass, k, read_reg(uc, regs[Counter], mode),
                             read_reg(uc, regs[Pc], mode));
                }
            }
        }
        OK(uc_close(engines[0]));
        OK(uc_close(engines[1]));
    }
}

/* A loop that changes bytes on a page with translated code on it, its own
 * or another's, as a decoder does that lies next to what it decodes. The
 * bytes that hold no code can be written by the lowered loop. A store
 * into translated code has to drop that translation, in the lowered loop
 * as anywhere: a function that ran before the loop and whose bytes the
 * loop changes runs as its new bytes say afterwards. Each case runs in an
 * engine that can lower the loop and in one that a block hook keeps in
 * translated code, and the two must agree on registers, flags and both
 * pages, which must also hold exactly the bytes the loop was to leave.
 *
 * The last trip of a lowered loop runs in translated code, and its store
 * drops what it lies in, as does the store of the trip behind a window's
 * end. So where a walk has to be seen to have dropped a translation at
 * exactly the right byte, nothing may follow that byte: the guarded cases
 * have a function across the two pages and one page that takes no writes,
 * and the walk ends in that page's refusal. */
static void test_loop_code_page(void)
{
    enum { Up, Down, Wide, Fixed, None = 0 };
    /* xor [esi], bl; inc esi; dec ecx; jnz */
    static const uint8_t up[] = {0x30, 0x1e, 0xff, 0xc6, 0xff, 0xc9, 0x75, 0xf8};
    /* xor [esi + ecx - 1], bl; dec ecx; jnz */
    static const uint8_t down[] = {0x30, 0x5c, 0x0e, 0xff,
                                   0xff, 0xc9, 0x75, 0xf8};
    /* xor [esi], ebx; add esi, 4; dec ecx; jnz */
    static const uint8_t wide[] = {0x31, 0x1e, 0x83, 0xc6, 0x04,
                                   0xff, 0xc9, 0x75, 0xf7};
    /* One dword that does not move: add [esi], ebx; dec ecx; jnz */
    static const uint8_t fixed[] = {0x01, 0x1e, 0xff, 0xc9, 0x75, 0xfa};
    /* stc; mov eax, 0x44332211; nop. The STC is there for the block: the
     * first pass runs a MOV without translating it. With its bytes
     * changed by one bit each the function is clc; mov ecx, 0x45322310;
     * xchg eax, ecx. */
    static const uint8_t function[] = {0xf9, 0xb8, 0x11, 0x22,
                                       0x33, 0x44, 0x90};
    static const struct {
        uint8_t loop;      /* which of the three */
        uint16_t at;       /* where the loop lies */
        uint16_t first;    /* the bytes it changes */
        uint16_t end;
        uint16_t function; /* a function that has run before, or None */
        uint8_t key;
        uint8_t guarded;   /* this page, 1 or 2, takes no writes */
    } cases[] = {
        /* behind the loop, in front of it, downwards, by dwords */
        {Up, 0x010, 0x100, 0x1c8, None, 1},
        {Up, 0x800, 0x100, 0x1c8, None, 1},
        {Down, 0x010, 0x100, 0x1c8, None, 1},
        {Wide, 0x010, 0x100, 0x1c8, None, 1},
        /* over a function that has run, from below and from above */
        {Up, 0x010, 0x180, 0x280, 0x200, 1},
        {Down, 0x010, 0x180, 0x280, 0x200, 1},
        {Wide, 0x010, 0x1fe, 0x27e, 0x200, 1},
        /* up to its first byte, and from the byte behind its last */
        {Up, 0x010, 0x180, 0x200, 0x200, 1},
        {Up, 0x010, 0x207, 0x280, 0x200, 1},
        {Down, 0x010, 0x207, 0x280, 0x200, 1},
        /* its first byte alone, with nothing behind it to store */
        {Up, 0x010, 0x180, 0x201, 0x200, 1},
        /* a dword that lies across its first bytes, added to 16 times:
         * only the constant it loads changes, by 16 */
        {Fixed, 0x010, 0x1ff, 0x203, 0x200, 1},
        /* its last byte alone, reached last and reached first */
        {Down, 0x010, 0x206, 0x280, 0x200, 1},
        {Up, 0x010, 0x206, 0x280, 0x200, 1},
        /* a function that lies across the two pages: over the part on the
         * second, behind that part, and down to it */
        {Up, 0x010, 0x1000, 0x1100, 0xffe, 1},
        {Up, 0x010, 0x1005, 0x1100, 0xffe, 1},
        {Down, 0x010, 0x1000, 0x1040, 0xffe, 1},
        {Down, 0x010, 0x1005, 0x1040, 0xffe, 1},
        /* walked into from above until the first page refuses the store:
         * a function with its constant on the second page, and one with
         * its last byte alone there */
        {Down, 0x010, 0xff0, 0x1040, 0xffe, 1, 1},
        {Down, 0x010, 0xff0, 0x1040, 0xffa, 1, 1},
        /* and from below until the second page refuses: a function with
         * its first byte alone on the first page */
        {Up, 0x010, 0xf80, 0x1040, 0xfff, 1, 2},
        /* the loop's own bytes, left as they are */
        {Up, 0x010, 0x000, 0x040, None, 0},
        /* a page without code that has not been written, and from one
         * page into the other */
        {Up, 0x010, 0x1100, 0x11c8, None, 1},
        {Up, 0x010, 0xf80, 0x1080, None, 1},
        {Down, 0x010, 0xf80, 0x1080, None, 1},
        {Wide, 0x010, 0xf80, 0x1080, None, 1},
    };
    static const int regs[][2] = {
        {UC_X86_REG_EAX, UC_X86_REG_RAX}, {UC_X86_REG_EBX, UC_X86_REG_RBX},
        {UC_X86_REG_ECX, UC_X86_REG_RCX}, {UC_X86_REG_EDX, UC_X86_REG_RDX},
        {UC_X86_REG_ESI, UC_X86_REG_RSI}, {UC_X86_REG_EDI, UC_X86_REG_RDI},
        {UC_X86_REG_EIP, UC_X86_REG_RIP}, {UC_X86_REG_EFLAGS,
                                          UC_X86_REG_EFLAGS},
    };
    enum { Regs = sizeof(regs) / sizeof(regs[0]) };

    for (unsigned c = 0; c < 2 * sizeof(cases) / sizeof(cases[0]); ++c) {
        const unsigned mode = c & 1, which = c / 2;
        const unsigned kind = cases[which].loop;
        const uint8_t *const body = kind == Up ? up : kind == Down ? down :
                                    kind == Wide ? wide : fixed;
        const unsigned size = kind == Wide ? sizeof(wide) :
                              kind == Fixed ? sizeof(fixed) : sizeof(up);
        const unsigned first = cases[which].first, end = cases[which].end;
        const uint64_t loop = Code + cases[which].at;
        const uint64_t called = Code + cases[which].function;
        const bool calls = cases[which].function != None;
        const unsigned guarded = cases[which].guarded;
        uint8_t expected[2 * Page], image[2][2 * Page];
        uint64_t state[2][Regs];
        uint32_t seed = 0x5eed + which;

        for (unsigned i = 0; i < 2 * Page; ++i) {
            expected[i] = next_value(&seed) >> 16;
        }
        memcpy(expected + cases[which].at, body, size);
        if (calls) {
            memcpy(expected + cases[which].function, function,
                   sizeof(function));
        }
        for (unsigned r = 0; r < 2; ++r) {
            const uint64_t buffer = Code + first, zero = 0;
            const uint64_t key = kind == Fixed ? 0x01000000u
                                               : cases[which].key * 0x01010101u;
            const uint64_t trips = kind == Wide ? (end - first) / 4 :
                                   kind == Fixed ? 16 : end - first;
            const uint32_t flags = 2;
            uc_engine *uc;
            uc_hook hook;

            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32, &uc));
            OK(uc_mem_map(uc, Code, 2 * Page, UC_PROT_ALL));
            if (r) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, unreachable_block,
                               NULL, Data, Data));
            }
            OK(uc_mem_write(uc, Code, expected, 2 * Page));
            if (calls) {
                OK(uc_emu_start(uc, called, called + sizeof(function), 0, 0));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 0x44332211);
            }
            if (guarded) {
                OK(uc_mem_protect(uc, Code + (guarded - 1) * Page, Page,
                                  UC_PROT_READ | UC_PROT_EXEC));
            }
            write_reg(uc, regs[4][mode], buffer, mode);
            write_reg(uc, regs[1][mode], key, mode);
            write_reg(uc, regs[2][mode], trips, mode);
            write_reg(uc, regs[0][mode], zero, mode);
            OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
            const uc_err ending = guarded ? UC_ERR_WRITE_PROT : UC_ERR_OK;
            uc_assert_err(ending, uc_emu_start(uc, loop, loop + size, 0, 0));
            if (calls) {
                OK(uc_emu_start(uc, called, called + sizeof(function), 0, 0));
            }
            for (unsigned k = 0; k < Regs; ++k) {
                state[r][k] = read_reg(uc, regs[k][mode],
                                       mode && k + 1 < Regs);
            }
            OK(uc_mem_read(uc, Code, image[r], 2 * Page));
            OK(uc_close(uc));
        }
        if (kind == Fixed) {
            expected[first + 3] += 16;
        } else {
            for (unsigned i = guarded == 1 ? Page : first;
                 i < (guarded == 2 ? Page : end); ++i) {
                expected[i] ^= cases[which].key;
            }
        }
        for (unsigned k = 0; k < Regs; ++k) {
            TEST_CHECK(state[0][k] == state[1][k]);
            TEST_MSG("case %u mode %u register %u: %" PRIx64 " and %" PRIx64,
                     which, mode, k, state[0][k], state[1][k]);
        }
        for (unsigned r = 0; r < 2; ++r) {
            TEST_CHECK(memcmp(image[r], expected, 2 * Page) == 0);
            TEST_MSG("case %u mode %u engine %u: the pages differ from what "
                     "the loop was to leave",
                     which, mode, r);
        }
        if (calls && !guarded &&
            (kind == Fixed || end <= cases[which].function ||
             first >= cases[which].function + sizeof(function))) {
            /* the function as it was, or with its constant 16 higher */
            const uint64_t result = 0x44332211 + (kind == Fixed ? 16 : 0);
            TEST_CHECK(state[0][0] == result);
            TEST_MSG("case %u mode %u: the function returned %" PRIx64,
                     which, mode, state[0][0]);
        }
    }
    /* The same storage mapped twice, once to run from and once as data.
     * The data mapping holds no code of its own, and a store through it
     * changes the code of the other all the same. */
    for (unsigned c = 0; c < 4; ++c) {
        const unsigned mode = c & 1, r = c / 2;
        const uint64_t alias = Data + 4 * Page, called = Code + Page + 0x200;
        const uint64_t buffer = alias + 0x180, trips = 0x100, key = 1;
        const uint64_t zero = 0;
        uint8_t *storage = calloc(1, Page);
        uc_engine *uc;
        uc_hook hook;

        TEST_ASSERT(storage != NULL);
        memcpy(storage + 0x200, function, sizeof(function));
        OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map_ptr(uc, Code + Page, Page, UC_PROT_ALL, storage));
        OK(uc_mem_map_ptr(uc, alias, Page, UC_PROT_READ | UC_PROT_WRITE,
                          storage));
        if (r) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, unreachable_block, NULL,
                           Data, Data));
        }
        OK(uc_mem_write(uc, Code, up, sizeof(up)));
        OK(uc_emu_start(uc, called, called + sizeof(function), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 0x44332211);
        write_reg(uc, regs[4][mode], buffer, mode);
        write_reg(uc, regs[1][mode], key, mode);
        write_reg(uc, regs[2][mode], trips, mode);
        write_reg(uc, regs[0][mode], zero, mode);
        OK(uc_emu_start(uc, Code, Code + sizeof(up), 0, 0));
        OK(uc_emu_start(uc, called, called + sizeof(function), 0, 0));
        /* clc; mov ecx, 0x45322310; xchg eax, ecx */
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 0x45322310 &&
                   read_reg(uc, UC_X86_REG_ECX, false) == 0 &&
                   !(read_reg(uc, UC_X86_REG_EFLAGS, false) & 1));
        TEST_MSG("mode %u engine %u: eax %" PRIx64 " ecx %" PRIx64, mode, r,
                 read_reg(uc, UC_X86_REG_EAX, false),
                 read_reg(uc, UC_X86_REG_ECX, false));
        OK(uc_close(uc));
        free(storage);
    }
}

static void test_conditional_loop(void)
{
    /* test al,0x80 / jz skip / add ebx,edx / add eax,13 / dec ecx / jnz.
     * Keep the high half of RBX when every 32-bit write is skipped. */
    uint8_t code[] = {0xa8, 0x80, 0x74, 2,    0x01, 0xd3, 0x83,
                      0xc0, 13,   0xff, 0xc9, 0x75, 0xf3};
    uint64_t initial = UINT64_C(0xffffffffff000010);
    uint32_t d = 7;
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_EDX, &d));
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t a = 0, n = i == 0 ? 10 : 191;
        uint64_t b = initial;
        if (i == 2) {
            /* Change only the second basic block. */
            code[4] = 0x29; /* sub ebx,edx */
            OK(uc_mem_write(uc, Code + 4, code + 4, 1));
            OK(uc_ctl_remove_cache(uc, Code + 4, Code + 5));
        }
        if (i == 3) {
            code[2] = 0x75; /* jnz skip */
            OK(uc_mem_write(uc, Code + 2, code + 2, 1));
            OK(uc_ctl_remove_cache(uc, Code + 2, Code + 3));
        }
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
        OK(uc_reg_write(uc, UC_X86_REG_RBX, &initial));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        for (unsigned j = 0; j < n; ++j) {
            if (((a & 0x80) != 0) == (i != 3)) {
                b = (uint32_t)(i >= 2 ? b - d : b + d);
            }
            a += 13;
        }
        TEST_CHECK(read_reg(uc, UC_X86_REG_RBX, true) == b);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 0);
    }
    /* The public cache query must still expose just the first block. */
    uc_tb tb;
    OK(uc_ctl_request_cache(uc, Code, &tb));
    TEST_CHECK(tb.size == 4 && tb.icount == 2);
    uint32_t a = 128, n = 30;
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
    OK(uc_emu_start(uc, Code, Code + 6, 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == n);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 6);
    TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8c5) == 0x80);
    OK(uc_close(uc));
}

static void count_stack_access(uc_engine *uc, uc_mem_type type, uint64_t addr,
                               int size, int64_t value, void *opaque)
{
    unsigned *events = opaque;
    TEST_CHECK(size == 4 || size == 8);
    TEST_CHECK(addr >= Data && addr + size <= Data + Page);
    ++events[type == UC_MEM_WRITE];
}

static void test_leaf_call_loops(void)
{
    /* add eax,ebx / call leaf / add edx,3 / dec ecx / jnz start / jmp end
     * leaf: push edx / push ebx / add eax,edx / xor edx,edx /
     *       pop ebx / pop edx / ret */
    const uint8_t code[] = {
        1, 0xd8, 0xe8, 9, 0, 0, 0, 0x83, 0xc2, 3, 0xff, 0xc9, 0x75,
        0xf2, 0xeb, 9, 0x52, 0x53, 1, 0xd0, 0x31, 0xd2, 0x5b, 0x5a, 0xc3
    };
    const uint32_t top = Data + Page, rounds = 43, b = 5, d = 9, zero = 0;
    const uint32_t sum = d * rounds + 3 * rounds * (rounds - 1) / 2;
    const uint8_t sub = 0x29;

    for (unsigned wide = 0; wide < 2; ++wide) {
        uc_engine *uc;
        uc_hook hook;
        uc_tb tb;
        unsigned events[2] = {0};
        uint64_t pc = wide ? UINT64_C(0x12345678000) : Code;
        uint64_t end = pc + sizeof(code);
        unsigned slot = wide ? 8 : 4;
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, pc, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, pc, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_ESP, &top));
        OK(uc_reg_write(uc, UC_X86_REG_EBX, &b));
        for (unsigned run = 0; run < 4; ++run) {
            if (run == 2) {
                /* An edit outside the original CALL block must also
                 * invalidate any translation that includes the callee. */
                OK(uc_mem_write(uc, pc + 18, &sub, 1));
            } else if (run == 3) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                               count_stack_access, events, Data, top - 1));
            }
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &rounds));
            OK(uc_reg_write(uc, UC_X86_REG_EDX, &d));
            OK(uc_emu_start(uc, pc, end, 0, 0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) ==
                       rounds * b + (run < 2 ? sum : -sum));
            TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == b);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == d + rounds * 3);
            TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);
            TEST_CHECK(read_reg(uc, UC_X86_REG_ESP, false) == top);
            TEST_CHECK(read_word(uc, top - 3 * slot) == b);
            TEST_CHECK(read_word(uc, top - 2 * slot) == d + (rounds - 1) * 3);
            TEST_CHECK(read_word(uc, top - slot) == (uint32_t)(pc + 7));
            if (wide) {
                TEST_CHECK(read_word(uc, top - slot + 4) == (pc >> 32));
            }
            OK(uc_ctl_request_cache(uc, pc, &tb));
            TEST_CHECK(tb.size == 7 && tb.icount == 2);
        }
        TEST_CHECK(events[0] == 3 * rounds && events[1] == 3 * rounds);
        OK(uc_hook_del(uc, hook));
        OK(uc_close(uc));
    }
}

static void test_leaf_call_guards(void)
{
    /* call leaf / add edx,2 / dec ecx / jnz start / jmp end
     * leaf: push edx / add eax,edx / pop edx / ret */
    const uint8_t code[] = {0xe8, 9, 0, 0, 0, 0x83, 0xc2, 2, 0xff, 0xc9,
                            0x75, 0xf4, 0xeb, 5, 0x52, 1, 0xd0, 0x5a, 0xc3};
    const uint8_t read_sp[] = {0x89, 0xe0}; /* mov eax,esp */
    /* push edx / pop ebx / add eax,ebx / ret */
    const uint8_t forward[] = {0x52, 0x5b, 1, 0xd8, 0xc3};
    const uint32_t n = 40, top = Data + Page;
    const uint64_t end = Code + sizeof(code);
    for (unsigned wide = 0; wide < 2; ++wide) {
        uc_engine *uc;
        unsigned slot = wide ? 8 : 4;
        uint32_t edge = Data + slot;
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_ESP, &top));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
        OK(uc_emu_start(uc, Code, end, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == n * (n - 1));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
        OK(uc_emu_start(uc, Code, Code + 15, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_ESP, false) == top - 2 * slot);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == n);
        OK(uc_reg_write(uc, UC_X86_REG_ESP, &top));
        OK(uc_emu_start(uc, Code, end, 0, 1));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 14);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ESP, false) == top - slot);
        OK(uc_reg_write(uc, UC_X86_REG_ESP, &edge));
        uc_assert_err(UC_ERR_WRITE_UNMAPPED, uc_emu_start(uc, Code, end, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 14);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ESP, false) == Data);
        TEST_CHECK(read_word(uc, Data) == Code + 5);
        OK(uc_reg_write(uc, UC_X86_REG_ESP, &top));
        OK(uc_mem_protect(uc, Data, Page, UC_PROT_WRITE));
        uc_assert_err(UC_ERR_READ_PROT, uc_emu_start(uc, Code, end, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 17);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ESP, false) == top - 2 * slot);
        OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_reg_write(uc, UC_X86_REG_ESP, &top));
        OK(uc_mem_write(uc, Code + 15, read_sp, sizeof(read_sp)));
        OK(uc_emu_start(uc, Code, end, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == top - 2 * slot);
        OK(uc_mem_write(uc, Code + 14, forward, sizeof(forward)));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
        OK(uc_reg_write(uc, UC_X86_REG_EDX, &n));
        OK(uc_emu_start(uc, Code, end, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == n + 2 * (n - 1));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) ==
                   top - 2 * slot + n * (2 * n - 1));
        OK(uc_close(uc));
    }
}

static void set_indirect_target(uc_engine *uc, bool wide, uint64_t target)
{
    if (wide) {
        OK(uc_reg_write(uc, UC_X86_REG_RBX, &target));
    } else {
        uint32_t low = target;
        OK(uc_reg_write(uc, UC_X86_REG_EBX, &low));
    }
}

/* The source keeps its mapping while the target switches between a
 * direct mapping and a different page reached through the guest MMU. */
static void check_indirect_mapping(uc_engine *uc, uint32_t expected)
{
    uint32_t zero = 0;
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
    OK(uc_emu_start(uc, Code, Data + 5, 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Data + 5);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == expected);
    TEST_MSG("expected %u", expected);
}

static void test_indirect_paging(void)
{
    enum {
        Other = Data + Page,
        Directory = Other + Page,
        Table = Directory + Page,
        Identity = Table + Page,
        DirectTable = Identity + Page
    };
    const uint8_t source[] = {0xff, 0xc0, 0xff, 0xe3}; /* inc eax; jmp ebx */
    uint8_t target[] = {0x83, 0xc0, 7, 0xeb, 0}; /* add eax,7; jmp +0 */
    uint32_t cr0, paging, cr3 = Directory;
    uint32_t pde = LEINT32(Table | 7);
    uint32_t pte = LEINT32(Code | 7);
    uc_engine *uc;
    uc_context *saved;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, DirectTable + Page - Data, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, source, sizeof(source)));
    OK(uc_mem_write(uc, Data, target, sizeof(target)));
    target[2] = 13;
    OK(uc_mem_write(uc, Other, target, sizeof(target)));
    OK(uc_mem_write(uc, Directory, &pde, sizeof(pde)));
    OK(uc_mem_write(uc, Table + (Code / Page) * 4, &pte, sizeof(pte)));
    pte = LEINT32(Other | 7);
    OK(uc_mem_write(uc, Table + (Data / Page) * 4, &pte, sizeof(pte)));
    pde = LEINT32(DirectTable | 7);
    pte = LEINT32(Code | 7);
    OK(uc_mem_write(uc, Identity, &pde, sizeof(pde)));
    OK(uc_mem_write(uc, DirectTable + (Code / Page) * 4, &pte, sizeof(pte)));
    pte = LEINT32(Data | 7);
    OK(uc_mem_write(uc, DirectTable + (Data / Page) * 4, &pte, sizeof(pte)));
    OK(uc_reg_write(uc, UC_X86_REG_CR3, &cr3));
    OK(uc_reg_read(uc, UC_X86_REG_CR0, &cr0));
    paging = cr0 | (1u << 31);
    set_indirect_target(uc, false, Data);
    OK(uc_context_alloc(uc, &saved));
    for (unsigned i = 0; i < 4; ++i) {
        check_indirect_mapping(uc, 8);
        check_indirect_mapping(uc, 8);
        if (i & 1) {
            OK(uc_context_restore(uc, saved));
        } else {
            OK(uc_reg_write(uc, UC_X86_REG_CR0, &paging));
            OK(uc_context_save(uc, saved));
        }
        check_indirect_mapping(uc, 14);
        check_indirect_mapping(uc, 14);
        /* Leave paging enabled and change only the page directory. */
        cr3 = Identity;
        OK(uc_reg_write(uc, UC_X86_REG_CR3, &cr3));
        check_indirect_mapping(uc, 8);
        OK(uc_context_restore(uc, saved));
        check_indirect_mapping(uc, 14);
        OK(uc_reg_write(uc, UC_X86_REG_CR0, &cr0));
    }
    OK(uc_context_free(saved));
    OK(uc_close(uc));
}

static bool map_indirect_target(uc_engine *uc, uint64_t addr, uc_mem_type type,
                                uc_tlb_entry *entry, void *opaque)
{
    entry->paddr = addr == Data ? *(uint64_t *)opaque : addr;
    entry->perms = UC_PROT_ALL;
    return true;
}

/* Warm both sources, then retire only the destination. Keep the same
 * until address so that exit changes cannot cover a stale page link. */
static void test_indirect_cross_page(void)
{
    const uint8_t source[] = {0xff, 0xc0, 0xff, 0xe3};
    uint8_t target[] = {0x83, 0xc0, 1, 0xeb, 0};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_hook hook;
        uint64_t alt = Data + Page;
        int ip = m ? UC_X86_REG_RIP : UC_X86_REG_EIP;

        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, alt, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, source, sizeof(source)));
        OK(uc_mem_write(uc, Code + 32, source, sizeof(source)));
        target[2] = 17;
        OK(uc_mem_write(uc, alt, target, sizeof(target)));
        set_indirect_target(uc, m, Data);

        for (unsigned pass = 0; pass < 8; ++pass) {
            target[2] = pass + 1;
            OK(uc_mem_write(uc, Data, target, sizeof(target)));
            for (unsigned i = 0; i < 6; ++i) {
                uint32_t zero = 0;
                OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
                OK(uc_emu_start(uc, Code + 32 * (i & 1), Data + 5, 0, 0));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == pass + 2);
                TEST_CHECK(read_reg(uc, ip, m) == Data + 5);
            }
            switch (pass) {
            case 0:
                OK(uc_ctl_remove_cache(uc, Data, Data + Page - 1));
                break;
            case 1:
                OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ));
                uc_assert_err(UC_ERR_FETCH_PROT,
                              uc_emu_start(uc, Code, Data + 5, 0, 0));
                TEST_CHECK(read_reg(uc, ip, m) == Data);
                OK(uc_mem_protect(uc, Data, Page, UC_PROT_ALL));
                break;
            case 2:
                OK(uc_mem_unmap(uc, Data, Page));
                uc_assert_err(UC_ERR_FETCH_UNMAPPED,
                              uc_emu_start(uc, Code + 32, Data + 5, 0, 0));
                TEST_CHECK(read_reg(uc, ip, m) == Data);
                OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
                break;
            case 3:
                OK(uc_ctl_flush_tlb(uc));
                break;
            case 4:
                OK(uc_ctl_flush_tb(uc));
                break;
            case 5:
                OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, map_indirect_target,
                               &alt, 1, 0));
                OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
                check_indirect_mapping(uc, 18);
                OK(uc_ctl_tlb_mode(uc, UC_TLB_CPU));
                OK(uc_hook_del(uc, hook));
                break;
            case 6:
                OK(uc_emu_start(uc, Code, Data, 0, 0));
                TEST_CHECK(read_reg(uc, ip, m) == Data);
                break;
            }
        }
        OK(uc_close(uc));
    }
}

/* A register jump in a different block is a live instruction. Replacing
 * it, changing its operand or stopping at it must break a learned path. */
static void test_indirect_dispatch(void)
{
    enum { Header = Data, First = Header + Page, End = First + 64 };
    const uint8_t first[] = {0x83, 0xc0, 7, 0xeb, 59};
    const uint8_t second[] = {0x83, 0xc0, 13, 0xeb, 27};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned distant = 0; distant <= 1; ++distant) {
            uc_engine *uc;
            const uint32_t head = distant ? Header : Code + 32;
            const uint32_t jump = LEINT32(head - (Code + 8));
            uint8_t entry[] = {0x83, 0xc0, 3, 0xe9, 0, 0, 0, 0};
            uint8_t header[] = {0xff, 0xe3}; /* jmp ebx/rbx */
            uint32_t other = First + 32;
            uint32_t zero = 0;
            int ip = m ? UC_X86_REG_RIP : UC_X86_REG_EIP;

            memcpy(entry + 4, &jump, sizeof(jump));
            OK(uc_open(UC_ARCH_X86, modes[m], &uc));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            OK(uc_mem_map(uc, Header, Page * 2, UC_PROT_ALL));
            OK(uc_mem_write(uc, Code, entry, sizeof(entry)));
            OK(uc_mem_write(uc, First, first, sizeof(first)));
            OK(uc_mem_write(uc, other, second, sizeof(second)));
            OK(uc_mem_write(uc, head, header, sizeof(header)));
            set_indirect_target(uc, m, First);
            OK(uc_reg_write(uc, UC_X86_REG_EDX, &other));
            OK(uc_emu_start(uc, head, End, 0, 0));
            for (unsigned i = 0; i < 24; ++i) {
                if (i == 5 || i == 11) {
                    header[1] = i == 5 ? 0xe2 : 0xe3;
                    OK(uc_mem_write(uc, head, header, sizeof(header)));
                }
                if (i == 16) {
                    OK(uc_ctl_remove_cache(uc, head, head + 1));
                }
                bool alternate = i == 4 || i == 13 || i == 21;
                set_indirect_target(uc, m, alternate ? other : First);
                OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
                OK(uc_emu_start(uc, Code, End, 0, 0));
                TEST_CHECK(read_reg(uc, ip, m) == End);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) ==
                           (alternate || header[1] == 0xe2 ? 16 : 10));
            }
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            OK(uc_emu_start(uc, Code, head, 0, 0));
            TEST_CHECK(read_reg(uc, ip, m) == head);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 3);
            OK(uc_emu_start(uc, Code, End, 0, 2));
            TEST_CHECK(read_reg(uc, ip, m) == head);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 6);
            if (distant) {
                OK(uc_mem_protect(uc, Header, Page, UC_PROT_READ));
                uc_assert_err(UC_ERR_FETCH_PROT,
                              uc_emu_start(uc, Code, End, 0, 0));
                TEST_CHECK(read_reg(uc, ip, m) == head);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 9);
            }
            OK(uc_close(uc));
        }
    }
}

struct dispatch_probe {
    unsigned hits;
    unsigned redirect_at; /* Redirect on this hit when nonzero. */
    bool wide;
    bool once;            /* Delete the hook on its first hit. */
    uint64_t redirect;
    uc_hook handle;
};

static void dispatch_probe_hit(uc_engine *uc, uint64_t pc, uint32_t size,
                               void *opaque)
{
    struct dispatch_probe *probe = opaque;
    if (++probe->hits == probe->redirect_at) {
        set_indirect_target(uc, probe->wide, probe->redirect);
    }
    if (probe->once) {
        probe->once = false;
        OK(uc_hook_del(uc, probe->handle));
    }
}

static void put_le32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) {
        p[i] = value >> (8 * i);
    }
}

/* Four sites in a ring. Each adds its index plus one, selects the next
 * site, decrements ECX and jumps to one shared JMP r32/r64. The last
 * decrement selects EDX instead. ESI is reserved for a replaced
 * dispatcher. The run starts at the dispatcher, which the first-pass
 * interpreter does not execute, so every site is a translated block. */
enum {
    RingSites = 4, RingStride = 32, RingFirst = Data,
    RingHeader = Data + Page, RingLauncher = RingHeader + 16,
    RingTail = RingHeader + 0x100, RingEnd = RingHeader + 0x200,
    RingLaps = 37, RingTimeout = 2000000
};

static uint32_t ring_site(unsigned i)
{
    return RingFirst + i % RingSites * RingStride;
}

static uint32_t ring_sum(unsigned hops)
{
    unsigned rest = hops % RingSites;
    return hops / RingSites * 10 + rest * (rest + 1) / 2;
}

static void ring_start(uc_engine *uc, uint64_t begin, uint32_t last,
                       uint64_t until, size_t count)
{
    uint32_t zero = 0, first = RingFirst, laps = RingLaps, flags = 2;
    uint32_t tail = RingTail;
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
    OK(uc_reg_write(uc, UC_X86_REG_EBX, &first));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &laps));
    OK(uc_reg_write(uc, UC_X86_REG_EDX, &last));
    OK(uc_reg_write(uc, UC_X86_REG_ESI, &tail));
    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
    OK(uc_emu_start(uc, begin, until, RingTimeout, count));
}

static void check_ring(uc_engine *uc, bool wide, uint64_t pc, uint32_t eax)
{
    int ip = wide ? UC_X86_REG_RIP : UC_X86_REG_EIP;
    TEST_CHECK(read_reg(uc, ip, wide) == pc);
    TEST_MSG("pc %#llx, expected %#llx",
             (unsigned long long)read_reg(uc, ip, wide),
             (unsigned long long)pc);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == eax);
    TEST_MSG("eax %llu, expected %u",
             (unsigned long long)read_reg(uc, UC_X86_REG_EAX, false), eax);
}

/* A source block that jumps to a shared JMP r32/r64 can learn the
 * dispatcher's destination and skip the dispatcher block. The live
 * register, an exit at the dispatcher or at a learned destination,
 * observers installed cold or warm, a callback redirect, an exact budget
 * and every rewrite of the dispatcher must still see the guest program. */
static void test_dispatch_slot_ring(void)
{
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned cold = 0; cold <= 1; ++cold) {
            static uint8_t code[2 * Page];
            struct dispatch_probe probe = {0};
            uc_engine *uc;
            uc_hook hook;

            memset(code, 0xcc, sizeof(code));
            code[RingHeader - Data] = 0xff; /* jmp ebx/rbx */
            code[RingHeader - Data + 1] = 0xe3;
            code[RingLauncher - Data] = 0xff;
            code[RingLauncher - Data + 1] = 0xe3;
            for (unsigned i = 0; i < RingSites; ++i) {
                uint32_t site = ring_site(i);
                uint8_t *p = code + (site - Data);
                p[0] = 0x05; /* add eax, i + 1 */
                put_le32(p + 1, i + 1);
                p[5] = 0xbb; /* mov ebx, next */
                put_le32(p + 6, ring_site(i + 1));
                p[10] = 0xff; /* dec ecx */
                p[11] = 0xc9;
                p[12] = 0x0f; /* cmovz ebx, edx */
                p[13] = 0x44;
                p[14] = 0xda;
                p[15] = 0xe9; /* jmp dispatcher */
                put_le32(p + 16, RingHeader - (site + 20));
            }
            uint8_t *tail = code + (RingTail - Data);
            tail[0] = 0x05; /* add eax, 1000 */
            put_le32(tail + 1, 1000);
            tail[5] = 0xe9; /* jmp end */
            put_le32(tail + 6, RingEnd - (RingTail + 10));

            OK(uc_open(UC_ARCH_X86, modes[m], &uc));
            OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_ALL));
            OK(uc_mem_write(uc, Data, code, sizeof(code)));
            probe.wide = m != 0;

            if (cold) {
                /* Observe and redirect before anything is translated. */
                probe.redirect_at = 5;
                probe.redirect = RingTail;
                OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, dispatch_probe_hit,
                               &probe, RingHeader, RingHeader));
                ring_start(uc, RingHeader, RingEnd, RingEnd, 0);
                check_ring(uc, m, RingEnd, ring_sum(4) + 1000);
                TEST_CHECK(probe.hits == 5);
                OK(uc_hook_del(uc, hook));
                probe.redirect_at = 0;
            }
            for (unsigned i = 0; i < 3; ++i) {
                ring_start(uc, RingHeader, RingEnd, RingEnd, 0);
                check_ring(uc, m, RingEnd, ring_sum(RingLaps));
                TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);
            }
            /* The last dispatch follows the live register elsewhere. */
            ring_start(uc, RingHeader, RingTail, RingEnd, 0);
            check_ring(uc, m, RingEnd, ring_sum(RingLaps) + 1000);

            /* Stop at a learned destination, then at the skipped
             * dispatcher, which lies beyond every source block. */
            ring_start(uc, RingHeader, RingEnd, ring_site(2), 0);
            check_ring(uc, m, ring_site(2), ring_sum(2));
            ring_start(uc, RingLauncher, RingEnd, RingHeader, 0);
            check_ring(uc, m, RingHeader, ring_sum(1));
            TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == RingLaps - 1);

            /* An exact budget: the first dispatch, three sites with their
             * dispatches and two instructions of the fourth site. */
            ring_start(uc, RingHeader, RingEnd, RingEnd, 1 + 6 * 3 + 2);
            check_ring(uc, m, ring_site(3) + 10, ring_sum(4));
            ring_start(uc, RingHeader, RingEnd, RingEnd, 0);
            check_ring(uc, m, RingEnd, ring_sum(RingLaps));

            /* A list of exits leaves the previous run's single exit in
             * place. The skipped dispatcher must still stop the run. */
            uint64_t stops[] = {RingHeader};
            OK(uc_ctl_exits_enable(uc));
            OK(uc_ctl_set_exits(uc, stops, 1));
            ring_start(uc, RingLauncher, RingEnd, RingEnd, 0);
            check_ring(uc, m, RingHeader, ring_sum(1));
            OK(uc_ctl_exits_disable(uc));
            ring_start(uc, RingHeader, RingEnd, RingEnd, 0);
            check_ring(uc, m, RingEnd, ring_sum(RingLaps));

            /* Warm observers on the dispatcher see every dispatch. */
            const int kinds[] = {UC_HOOK_CODE, UC_HOOK_BLOCK};
            for (unsigned k = 0; k < 2; ++k) {
                probe.hits = 0;
                OK(uc_hook_add(uc, &hook, kinds[k], dispatch_probe_hit,
                               &probe, RingHeader, RingHeader));
                ring_start(uc, RingHeader, RingEnd, RingEnd, 0);
                check_ring(uc, m, RingEnd, ring_sum(RingLaps));
                TEST_CHECK(probe.hits == RingLaps + 1);
                TEST_MSG("hook kind %d hits %u", kinds[k], probe.hits);
                OK(uc_hook_del(uc, hook));
                ring_start(uc, RingHeader, RingEnd, RingEnd, 0);
                check_ring(uc, m, RingEnd, ring_sum(RingLaps));
            }
            /* An observer that deletes itself enables guarded exits in the
             * middle of a run. Each later run must still see its own exit
             * at a learned destination and at the skipped dispatcher. */
            probe.hits = 0;
            probe.once = true;
            OK(uc_hook_add(uc, &probe.handle, UC_HOOK_CODE,
                           dispatch_probe_hit, &probe, RingHeader,
                           RingHeader));
            ring_start(uc, RingHeader, RingEnd, RingEnd, 0);
            check_ring(uc, m, RingEnd, ring_sum(RingLaps));
            TEST_CHECK(probe.hits == 1);
            ring_start(uc, RingHeader, RingEnd, ring_site(2), 0);
            check_ring(uc, m, ring_site(2), ring_sum(2));
            ring_start(uc, RingLauncher, RingEnd, RingHeader, 0);
            check_ring(uc, m, RingHeader, ring_sum(1));

            /* Dispatch through another register: no source may keep the
             * slot it learned through EBX. */
            static const uint8_t via_esi[] = {0xff, 0xe6};
            OK(uc_mem_write(uc, RingHeader, via_esi, sizeof(via_esi)));
            ring_start(uc, RingLauncher, RingEnd, RingEnd, 0);
            check_ring(uc, m, RingEnd, ring_sum(1) + 1000);

            /* A two-instruction dispatcher at the same address. */
            static const uint8_t longer[] = {0x05, 0xf4, 0x01, 0x00, 0x00,
                                             0xff, 0xe3};
            OK(uc_mem_write(uc, RingHeader, longer, sizeof(longer)));
            ring_start(uc, RingHeader, RingEnd, RingEnd, 0);
            check_ring(uc, m, RingEnd,
                       ring_sum(RingLaps) + 500 * (RingLaps + 1));

            /* The original dispatcher is learned again. */
            static const uint8_t direct[] = {0xff, 0xe3};
            OK(uc_mem_write(uc, RingHeader, direct, sizeof(direct)));
            for (unsigned i = 0; i < 2; ++i) {
                ring_start(uc, RingHeader, RingEnd, RingEnd, 0);
                check_ring(uc, m, RingEnd, ring_sum(RingLaps));
            }
            OK(uc_close(uc));
        }
    }
}

/* Sites on hundreds of pages evict the dispatcher's own TLB entry before
 * most sources are translated. Those sources still learn the dispatcher
 * from its block, so a rewrite must disarm them like any other source. */
static void test_dispatch_slot_pages(void)
{
    enum {
        Sites = 600, Stride = Page + 32, Base = 0x100000,
        First = Base + 32, Launcher = Base + 16, End = First + Sites * Stride,
        Tail = End - Page, Bytes = (End + 2 * Page - Base) & ~(Page - 1)
    };
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    uint8_t *code = malloc(Bytes);

    TEST_ASSERT(code != NULL);
    for (unsigned m = 0; m < 2; ++m) {
        int ip = m ? UC_X86_REG_RIP : UC_X86_REG_EIP;
        uint32_t zero = 0, flags = 2, tail = Tail, last = End;
        uc_engine *uc;

        memset(code, 0xcc, Bytes);
        code[0] = 0xff; /* jmp ebx/rbx */
        code[1] = 0xe3;
        code[Launcher - Base] = 0xff;
        code[Launcher - Base + 1] = 0xe3;
        for (unsigned i = 0; i < Sites; ++i) {
            uint32_t site = First + i * Stride;
            uint8_t *p = code + (site - Base);
            p[0] = 0x05; /* add eax, i + 1 */
            put_le32(p + 1, i + 1);
            p[5] = 0xbb; /* mov ebx, next */
            put_le32(p + 6, First + (i + 1) % Sites * Stride);
            p[10] = 0xff; /* dec ecx */
            p[11] = 0xc9;
            p[12] = 0x0f; /* cmovz ebx, edx */
            p[13] = 0x44;
            p[14] = 0xda;
            p[15] = 0xe9; /* jmp dispatcher */
            put_le32(p + 16, Base - (site + 20));
        }
        code[Tail - Base] = 0x05; /* add eax, 1000; jmp end */
        put_le32(code + (Tail - Base) + 1, 1000);
        code[Tail - Base + 5] = 0xe9;
        put_le32(code + (Tail - Base) + 6, End - (Tail + 10));

        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Base, Bytes, UC_PROT_ALL));
        OK(uc_mem_write(uc, Base, code, Bytes));
        for (unsigned round = 0; round < 6; ++round) {
            /* Rounds three and four dispatch through ESI instead. */
            bool other = round == 3 || round == 4;
            uint8_t jump[] = {0xff, other ? 0xe6 : 0xe3};
            uint32_t first = First, laps = 2 * Sites + 5;
            uint32_t rest = laps % Sites;
            uint32_t sum = laps / Sites * (Sites * (Sites + 1) / 2) +
                           rest * (rest + 1) / 2;
            if (round == 3 || round == 5) {
                OK(uc_mem_write(uc, Base, jump, sizeof(jump)));
            }
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_EBX, &first));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &laps));
            OK(uc_reg_write(uc, UC_X86_REG_EDX, &last));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &tail));
            OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
            OK(uc_emu_start(uc, other ? Launcher : Base, End, RingTimeout, 0));
            TEST_CHECK(read_reg(uc, ip, m) == End);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) ==
                       (other ? 1 + 1000 : sum));
            TEST_MSG("mode %u round %u eax %llu", m, round,
                     (unsigned long long)read_reg(uc, UC_X86_REG_EAX, false));
        }
        OK(uc_close(uc));
    }
    free(code);
}

/* A warm indirect exit must still use the live register, including
 * when the low address bits match and when the first target is replaced. */
static void test_indirect_targets(void)
{
    const uint8_t jump[] = {0x2e, 0xff, 0xe3}; /* jmp ebx/rbx */
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uint64_t base = Code + (m ? UINT64_C(1) << 32 : 0);
        uint64_t targets[] = {base + 32, base + 64, base + Page + 32,
                              m ? Code + 32 : Data + 32};
        int ip = m ? UC_X86_REG_RIP : UC_X86_REG_EIP;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, base, 2 * Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, targets[3] - 32, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, base, jump, sizeof(jump)));
        for (unsigned i = 0; i < 4; ++i) {
            uint8_t code[] = {0x83, 0xc0, i + 1, 0xeb, 1, 0xcc};
            OK(uc_mem_write(uc, targets[i], code, sizeof(code)));
        }
        for (unsigned i = 0; i < 32; ++i) {
            unsigned slot = (i & 1) ? ((i >> 1) % 4) : 0;
            uint64_t target = targets[slot];
            uint32_t zero = 0;
            if (i == 8) {
                uint8_t addend = 7;
                OK(uc_mem_write(uc, targets[0] + 2, &addend, 1));
            }
            if (i == 16) {
                OK(uc_ctl_remove_cache(uc, targets[0], targets[0] + 5));
            }
            if (i == 24) {
                OK(uc_ctl_flush_tb(uc));
            }
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            set_indirect_target(uc, m, target);
            OK(uc_emu_start(uc, base, target + 6, 0, 0));
            TEST_CHECK(read_reg(uc, ip, m) == target + 6);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) ==
                       (i >= 8 && !slot ? 7 : slot + 1));
        }

        uint64_t target = targets[0];
        set_indirect_target(uc, m, target);
        OK(uc_emu_start(uc, base, target, 0, 0));
        TEST_CHECK(read_reg(uc, ip, m) == target);
        OK(uc_emu_start(uc, base, target + 6, 0, 1));
        TEST_CHECK(read_reg(uc, ip, m) == target);
        target = base + 2 * Page;
        set_indirect_target(uc, m, target);
        uc_assert_err(UC_ERR_FETCH_UNMAPPED,
                      uc_emu_start(uc, base, base + Page, 0, 0));
        TEST_CHECK(read_reg(uc, ip, m) == target);
        OK(uc_close(uc));
    }
}

static void indirect_block(uc_engine *uc, uint64_t pc, uint32_t size,
                           void *opaque)
{
    unsigned *hits = opaque;
    ++*hits;
}

static void test_forward_countdown(void)
{
    /* The two dword updates cancel in each complete pass. The original
     * block ends at the first JNE. Neither exit is padding. */
    const uint8_t code[] = {
        0xff, 0xc0, 0xff, 0xc9, 0x75, 2,    0xeb, 8,
        0xff, 0xc8, 0xff, 0xc9, 0x75, 0xf2, 0xeb, 0
    };
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_tb tb;
        uc_hook hook;
        unsigned hits = 0;
        uint64_t start = Code + (m ? UINT64_C(1) << 34 : 0);
        uint64_t end = start + sizeof(code);
        int ip = m ? UC_X86_REG_RIP : UC_X86_REG_EIP;
        uint32_t flags = 3, count = 4096, a = 13;
        uint8_t inc = 0xc0;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, start, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, start, code, sizeof(code)));
        if (m) {
            uint64_t high = UINT64_C(0xabcdef0000000000) | a;
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &high));
        } else {
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
        }
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
        OK(uc_emu_start(uc, start, end, 0, 0));
        TEST_CHECK(read_reg(uc, m ? UC_X86_REG_RAX : UC_X86_REG_EAX, m) == a);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) == 0x45);
        OK(uc_ctl_request_cache(uc, start, &tb));
        TEST_CHECK(tb.size == 6 && tb.icount == 3);

        /* Only the second block changes. Its new effect must be seen
         * through the first block, including an odd final trip. */
        OK(uc_mem_write(uc, start + 9, &inc, 1));
        count++;
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
        OK(uc_emu_start(uc, start, end, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == a + count);
        TEST_CHECK(read_reg(uc, ip, m) == end);
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
        OK(uc_emu_start(uc, start, start + 10, 0, 0));
        TEST_CHECK(read_reg(uc, ip, m) == start + 10);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == count - 1);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == a + count + 2);
        OK(uc_emu_start(uc, start, end, 0, 4));
        TEST_CHECK(read_reg(uc, ip, m) == start + 10);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == count - 2);

        count = 19;
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
        OK(uc_emu_start(uc, start, end, 0, 0));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, indirect_block, &hits,
                       start + 8, start + 8));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
        OK(uc_emu_start(uc, start, end, 0, 0));
        TEST_CHECK(hits == count / 2);
        OK(uc_close(uc));
    }
}

static void test_countdown_sums(void)
{
    /* Two different accumulator updates consume successive values of
     * RCX. INC RDX after SUB preserves its borrow, but changes the result. */
    const uint8_t code[] = {
        0x48, 0x01, 0xc8, 0x48, 0xff, 0xc9, 0x75, 2, 0xeb, 13,
        0x48, 0x29, 0xca, 0x48, 0xff, 0xc2, 0x48, 0xff, 0xc9,
        0x75, 0xeb, 0xeb, 0
    };
    const uint64_t trips[] = {1, 2, 3, 31, 512, 513, 32769, 65536};
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    for (unsigned i = 0; i < sizeof(trips) / sizeof(trips[0]); ++i) {
        uint64_t n = trips[i], a = UINT64_MAX - i, d = i == 1 ? 0 : i;
        unsigned carry = 0;
        OK(uc_reg_write(uc, UC_X86_REG_RAX, &a));
        OK(uc_reg_write(uc, UC_X86_REG_RDX, &d));
        OK(uc_reg_write(uc, UC_X86_REG_RCX, &n));
        for (uint64_t j = 0; j < n; ++j) {
            if (j & 1) {
                carry = d < n - j;
                d = d - (n - j) + 1;
            } else {
                a += n - j;
                carry = a < n - j;
            }
        }
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == d);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 0);
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                   (0x44 | carry));
    }
    OK(uc_close(uc));
}

/* EAX uses the low half of the same addend that RDX subtracts. INC
 * changes the difference but preserves the borrow consumed by DEC. */
static void test_countdown_invariant(void)
{
    const uint8_t code[] = {0x01, 0xd8, 0x48, 0x29, 0xda, 0x48,
                            0xff, 0xc2, 0xff, 0xc9, 0x75, 0xf4};
    const uint64_t trips[] = {1, 2, 127, 128, 129, 513, 32769};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    for (unsigned i = 0; i < sizeof(trips) / sizeof(trips[0]); ++i) {
        uint64_t n = trips[i], a = UINT64_MAX - i;
        uint64_t b = UINT64_C(0x8000000000000003) + i;
        uint64_t d = n * (b - 1) + (i % 3 == 2 ? 1 - b : i % 3);
        uint64_t c = n | (UINT64_C(1) << 32);
        unsigned borrow = 0;

        OK(uc_reg_write(uc, UC_X86_REG_RAX, &a));
        OK(uc_reg_write(uc, UC_X86_REG_RBX, &b));
        OK(uc_reg_write(uc, UC_X86_REG_RCX, &c));
        OK(uc_reg_write(uc, UC_X86_REG_RDX, &d));
        for (uint64_t j = 0; j < n; ++j) {
            a = (uint32_t)(a + b);
            borrow = d < b;
            d = d - b + 1;
        }
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RBX, true) == b);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 0);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == d);
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                   (0x44 | borrow));
    }
    OK(uc_close(uc));
}

/* Exercise shared, separate and changing addends. In the three-branch
 * loop the last step changes EBX by another register. The first two
 * steps can still run together without incorporating the third. */
static void test_countdown_sources(void)
{
    const uint8_t changed[] = {1, 0xd8, 0xff, 0xc3, 0xff, 0xc9, 0x75, 0xf8};
    const uint8_t before[] = {0xff, 0xc3, 1, 0xd8, 0xff, 0xc9, 0x75, 0xf8};
    const uint8_t counter[] = {1, 0xc8, 1, 0xf2, 0xff, 0xc9, 0x75, 0xf8};
    const uint8_t second[] = {1, 0xd8, 1, 0xf2, 0xff, 0xc9, 0x75, 0xf8};
    const uint8_t later[] = {1,    0xd8, 0xff, 0xc9, 0x75, 2,    0xeb, 8,
                             0xff, 0xc3, 0xff, 0xc9, 0x75, 0xf2, 0xeb, 0};
    const uint8_t same[] = {1, 0xd8, 0xff, 0xc9, 0x75, 2,    0xeb, 8,
                            1, 0xda, 0xff, 0xc9, 0x75, 0xf2, 0xeb, 0};
    const uint8_t conflict[] = {1, 0xd8, 1, 0xf0, 0xff, 0xc9, 0x75, 0xf8};
    const uint8_t dependent[] = {1, 0xdb, 1, 0xd8, 0xff, 0xc9, 0x75, 0xf8};
    const uint8_t increment[] = {1, 0xdb, 0xff, 0xc3, 0xff, 0xc9, 0x75, 0xf8};
    const uint8_t three[] = {1,    0xd8, 0xff, 0xc9, 0x75, 2,   0xeb, 14,
                             0xff, 0xc3, 0xff, 0xc9, 0x75, 2,   0xeb, 6,
                             1,    0xf3, 0xff, 0xc9, 0x75, 0xea};
    const struct {
        const uint8_t *code;
        size_t size;
        uint32_t a, b, d;
    } cases[] = {{changed, sizeof(changed), 18 * 5 + 17 * 9, 23, 0},
                 {before, sizeof(before), 18 * 5 + 19 * 9, 23, 0},
                 {counter, sizeof(counter), 19 * 9, 5, 18 * 13},
                 {second, sizeof(second), 18 * 5, 5, 18 * 13},
                 {later, sizeof(later), 9 * 5 + 8 * 9 / 2, 14, 0},
                 {same, sizeof(same), 9 * 5, 5, 9 * 5},
                 {conflict, sizeof(conflict), 18 * (5 + 13), 5, 0},
                 {dependent, sizeof(dependent), (5 << 19) - 10, 5 << 18, 0},
                 {increment, sizeof(increment), 0, (6 << 18) - 1, 0},
                 {three, sizeof(three), 6 * 5 + 15 * 14, 5 + 6 * 14, 0}};

    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uc_engine *uc;
        uint32_t b = 5, c = 18, si = 13;

        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, cases[i].code, cases[i].size));
        OK(uc_reg_write(uc, UC_X86_REG_EBX, &b));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &c));
        OK(uc_reg_write(uc, UC_X86_REG_ESI, &si));
        OK(uc_emu_start(uc, Code, Code + cases[i].size, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == cases[i].a);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == cases[i].b);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == cases[i].d);
        OK(uc_close(uc));
    }
}

/* ADD RAX,RBX sees the full source. INC or DEC EBX then clears its
 * high half without changing the carry, even at a wrap. */
static void test_countdown_range(void)
{
    uint8_t code[] = {0x48, 1, 0xd8, 0xff, 0xc3, 0x48, 0xff, 0xc9, 0x75, 0xf6};
    const uint64_t starts[] = {0,
                               1,
                               257,
                               0x80000000,
                               UINT32_MAX - 256,
                               UINT32_MAX,
                               UINT64_C(0x100000003),
                               UINT64_MAX};
    for (unsigned dec = 0; dec < 2; ++dec) {
        uc_engine *uc;

        code[4] = dec ? 0xcb : 0xc3;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        for (unsigned i = 0; i < sizeof(starts) / sizeof(starts[0]); ++i) {
            uint64_t n = 257, b = starts[i];
            /* For the in-range source, arrange the final carry test
             * to distinguish the source before and after its update. */
            uint64_t sum = (n - 1) * (n - 2) / 2;
            uint64_t a = -(n - 1) * b + (dec ? sum - 1 : -sum);
            unsigned carry = 0;

            OK(uc_reg_write(uc, UC_X86_REG_RAX, &a));
            OK(uc_reg_write(uc, UC_X86_REG_RBX, &b));
            OK(uc_reg_write(uc, UC_X86_REG_RCX, &n));
            for (uint64_t k = 0; k < n; ++k) {
                a += b;
                carry = a < b;
                b = (uint32_t)(dec ? b - 1 : b + 1);
            }
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RBX, true) == b);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 0);
            TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                       (0x44 | carry));
        }
        OK(uc_close(uc));
    }
}

/* ADD to self once or twice per pass. At exactly the register width
 * the result is zero but the last carry still contains bit zero. */
static void test_countdown_doubling(void)
{
    /* A backwards jump gives the translated loop the original input
     * before any doubling has cleared bit zero. */
    const uint8_t enter[] = {0xeb, 0xbe};
    const uint8_t once[] = {1, 0xc0, 0xff, 0xc9, 0x75, 0xfa};
    const uint8_t twice[] = {0x48, 1,    0xc0, 0x48, 0xff, 0xc9,
                             0x75, 2,    0xeb, 8,    0x48, 1,
                             0xc0, 0x48, 0xff, 0xc9, 0x75, 0xee};
    const uint32_t trips[] = {1, 2, 3, 31, 32, 33, 63, 64, 65, 512};
    for (unsigned w = 0; w < 2; ++w) {
        uc_engine *uc;
        size_t size = w ? sizeof(twice) : sizeof(once);

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, w ? twice : once, size));
        OK(uc_mem_write(uc, Code + 64, enter, sizeof(enter)));
        for (unsigned i = 0; i < sizeof(trips) / sizeof(trips[0]); ++i) {
            uint64_t a = UINT64_C(0x8000000580000005), n = trips[i];
            unsigned carry = 0;

            OK(uc_reg_write(uc, UC_X86_REG_RAX, &a));
            OK(uc_reg_write(uc, UC_X86_REG_RCX, &n));
            for (unsigned k = 0; k < n; ++k) {
                carry = (a >> (w ? 63 : 31)) & 1;
                a = w ? a + a : (uint32_t)(a + a);
            }
            OK(uc_emu_start(uc, Code + 64, Code + size, 0, 0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == a);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 0);
            TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                       (0x44 | carry));
        }
        OK(uc_close(uc));
    }
}

/* Re-enter a two-branch countdown after changing its second block.
 * Exercise a new exit, a one-instruction budget and the fetch permissions
 * while the start address stays the same. */
static void test_countdown_reentry(void)
{
    uint8_t code[] = {1, 0xd8, 0xff, 0xc9, 0x75, 2,    0xeb, 8,
                      1, 0xda, 0xff, 0xc9, 0x75, 0xf2, 0xeb, 0};
    const uint64_t end = Code + sizeof(code);
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    write_reg(uc, UC_X86_REG_EBX, 5, false);
    for (unsigned i = 0; i < 6; ++i) {
        if (i == 2) {
            code[8] = 0x29; /* SUB EDX,EBX */
            OK(uc_mem_write(uc, Code + 8, code + 8, 1));
        }
        if (i == 5) {
            OK(uc_mem_unmap(uc, Code, Page));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            code[8] = 1;
            OK(uc_mem_write(uc, Code, code, sizeof(code)));
        }
        write_reg(uc, UC_X86_REG_EAX, 0, false);
        write_reg(uc, UC_X86_REG_EDX, 100, false);
        write_reg(uc, UC_X86_REG_ECX, 18, false);
        uint64_t pc = Code;
        if (i == 3) {
            OK(uc_emu_start(uc, pc, Code + 8, 0, 0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 8);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 5);
            TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 17);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) == 100);
            pc = Code + 8;
        }
        if (i == 4) {
            OK(uc_mem_protect(uc, Code, Page, UC_PROT_READ | UC_PROT_WRITE));
            uc_assert_err(UC_ERR_FETCH_PROT, uc_emu_start(uc, pc, end, 0, 0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 0);
            OK(uc_mem_protect(uc, Code, Page, UC_PROT_ALL));
            OK(uc_emu_start(uc, pc, end, 0, 1));
            TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 2);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 5);
            TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 18);
            pc = Code + 2;
        }
        OK(uc_emu_start(uc, pc, end, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 45);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) ==
                   (code[8] == 1 ? 145 : 55));
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == end);
    }
    OK(uc_close(uc));
}

/* The last ADD EDX,EBX carries when EDX starts at -18. A following
 * register clear replaces that carry, while INC and DEC preserve it.
 * Reads or other writes of EAX must still see the intermediate values. */
static void test_countdown_clear(void)
{
    /* Enter from above so the first clear also has to zero the high word. */
    const uint8_t enter[] = {0xeb, 0xbe};
    const struct {
        uint8_t ops[4];
        uint32_t a, d, carry;
    } cases[] = {{{0x29, 0xc0, 0xff, 0xca}, 0, -36u, 0},
                 {{0x31, 0xc0, 0xff, 0xc2}, 0, 0, 0},
                 {{0x01, 0xda, 0x31, 0xc0}, 0, 0, 0},
                 {{0x31, 0xc0, 0x01, 0xda}, 0, 0, 1},
                 {{0x01, 0xc2, 0x29, 0xc0}, 0, -15u, 0},
                 {{0x29, 0xc0, 0x01, 0xc2}, 0, -18u, 0},
                 {{0x31, 0xc0, 0xff, 0xc0}, 1, -18u, 0},
                 {{0xff, 0xc0, 0x29, 0xc0}, 0, -18u, 0},
                 {{0x01, 0xc0, 0x31, 0xc0}, 0, -18u, 0},
                 {{0x48, 0x83, 0xe8, 1}, -15u, -18u, 0},
                 {{0x31, 0xd8, 0xff, 0xc2}, 3, 0, 0},
                 {{0x31, 0xc0, 0x29, 0xd2}, 0, 0, 0},
                 {{0x29, 0xc0, 0x01, 0xd2}, 0, -18u << 18, 1}};
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint8_t code[] = {0, 0, 0, 0, 0xff, 0xc9, 0x75, 0xf8};
        uc_engine *uc;

        memcpy(code, cases[i].ops, sizeof(cases[i].ops));
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_mem_write(uc, Code + 64, enter, sizeof(enter)));
        for (unsigned j = 0; j < 2; ++j) {
            write_reg(uc, UC_X86_REG_RAX, UINT64_C(0x100000003), true);
            write_reg(uc, UC_X86_REG_RBX, 1, true);
            write_reg(uc, UC_X86_REG_RCX, 18, true);
            write_reg(uc, UC_X86_REG_RDX, -18u, true);
            write_reg(uc, UC_X86_REG_EFLAGS, 3, false);
            OK(uc_emu_start(uc, j ? Code : Code + 64, Code + sizeof(code), 0,
                            0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_RAX, true) == cases[i].a);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RDX, true) == cases[i].d);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 0);
            TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) ==
                       Code + sizeof(code));
            TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                       (0x44 | cases[i].carry));
        }
        OK(uc_close(uc));
    }
}

/* In Group 1, /5 and /6 identify SUB and XOR. Matching the register
 * number in the other ModR/M field does not make these register clears. */
static void test_countdown_immediates(void)
{
    const uint8_t code[] = {0x83, 0xed, 1, /* SUB EBP,1 */
                            0x83, 0xf6, 1, /* XOR ESI,1 */
                            0xff, 0xc9, 0x75, 0xf6};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    for (unsigned i = 0; i < 2; ++i) {
        write_reg(uc, UC_X86_REG_RBP, UINT64_C(0x100000011), true);
        write_reg(uc, UC_X86_REG_RSI, UINT64_C(0x200000013), true);
        write_reg(uc, UC_X86_REG_RCX, 18 + i, true);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RBP, true) == UINT32_MAX - i);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RSI, true) == (19 ^ i));
        TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 0);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + sizeof(code));
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) == 0x44);
    }
    OK(uc_close(uc));
}

static void test_forward_countdown_fault(void)
{
    const uint8_t code[] = {
        0x83, 0xc0, 3, 0x83, 0xe9, 1, 0x75, 1, 0xcc,
        0x83, 0xe8, 2, 0x83, 0xe9, 1, 0x75, 1, 0xcc,
        0x8b, 0x06 /* mov eax,[rsi] */
    };
    uc_engine *uc;
    uint32_t n = 7, ptr = Data;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_ESI, &ptr));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 18);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 1);
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == n - 2);
    TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) == 4);
    OK(uc_close(uc));
}

static void test_indirect_register_loop(void)
{
    const uint8_t loop[] = {
        0xbb, Code & 0xff, Code >> 8, 0, 0, /* mov ebx, Code */
        0xff, 0xc0,                         /* inc eax */
        0xff, 0xc9,                         /* dec ecx */
        0x0f, 0x44, 0xda,                   /* cmovz ebx, edx */
        0xff, 0xe3                          /* jmp ebx/rbx */
    };
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_hook hook;
        unsigned hits = 0;
        int ip = m ? UC_X86_REG_RIP : UC_X86_REG_EIP;
        uint32_t end = Code + sizeof(loop), flags = 3, zero = 0, n = 33;
        uint32_t bad = Data;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, loop, sizeof(loop)));
        OK(uc_reg_write(uc, UC_X86_REG_EDX, &end));
        for (unsigned i = 0; i < 2; ++i) {
            OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            OK(uc_emu_start(uc, Code, end, 0, 0));
            TEST_CHECK(read_reg(uc, ip, m) == end);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == n);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == end);
            TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);
            TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                       0x45);
        }

        /* The exit changes on the last iteration. The body must commit
         * once even if fetching the new target fails. */
        OK(uc_reg_write(uc, UC_X86_REG_EDX, &bad));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
        uc_assert_err(UC_ERR_FETCH_UNMAPPED,
                      uc_emu_start(uc, Code, end, 0, 0));
        TEST_CHECK(read_reg(uc, ip, m) == bad);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 2 * n);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);

        OK(uc_reg_write(uc, UC_X86_REG_EDX, &end));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
        OK(uc_emu_start(uc, Code, end, 0, 7));
        TEST_CHECK(read_reg(uc, ip, m) == Code + 7);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 2 * n + 2);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == n - 1);
        OK(uc_emu_start(uc, Code, Code + 9, 0, 0));
        TEST_CHECK(read_reg(uc, ip, m) == Code + 9);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == n - 2);

        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, indirect_block, &hits, 1, 0));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
        OK(uc_emu_start(uc, Code, end, 0, 0));
        TEST_CHECK(hits == n);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 3 * n + 3);
        OK(uc_close(uc));
    }
}

/* A block of register operations that ends with a register jump has a guarded
 * form in front of it, and both leave by one jump. Take away what that one is
 * linked to, and let the next run begin with something that the guard refuses:
 * other flags than those that INC found last time, a list of exits, or an end
 * on the other side of the block. */
static void test_indirect_unlinked(void)
{
    enum {
        Low = Code + 0x40,
        Source = Code + 0x100,
        Near = Code + 0x200,
        High = Code + 0x300,
        Turns = 200,
        Rewrite = 0,
        Remove,
        Flush,
        Losses,
        Flags = 0,
        List,
        Side,
        Guards
    };
    static const uint8_t bodies[][2] = {{0xff, 0xc3}, {0x01, 0xf3}};

    for (unsigned c = 0; c < 2 * 2 * 2 * Guards * Losses; ++c) {
        const bool wide = c & 1, add = c & 2;
        const uint32_t target = c & 4 ? Data : Near;
        const unsigned guard = c / 8 % Guards, loss = c / 8 / Guards;
        const int ip = wide ? UC_X86_REG_RIP : UC_X86_REG_EIP;
        uint32_t step = add ? 3 : 1;
        uc_engine *uc;

        TEST_CASE_("%d bits, body %u, target 0x%x, guard %u, loss %u",
                   wide ? 64 : 32, add, target, guard, loss);
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Source, bodies[add], 2));
        OK(uc_mem_write(uc, Source + 2, "\xff\xe0", 2)); /* jmp eax */
        for (unsigned run = 0; run < 4; ++run) {
            const uint64_t end = guard == Side && run & 1 ? Low : High;
            uint32_t eax = target, ebx = 0, ecx = Turns, edx = end;

            if (run == 0 || loss == Rewrite) {
                /* sub ecx, 1 or dec ecx / jne Source / jmp edx */
                uint8_t code[] = {0x83, 0xe9, 1, 0x0f, 0x85, 0,
                                  0,    0,    0, 0xff, 0xe2};
                const unsigned skip = run & 1;
                const uint32_t back = Source - (target + 9 - skip);

                if (skip) {
                    code[1] = 0xff;
                    code[2] = 0xc9;
                }
                store_x86_le(code + 5, sizeof(back), back);
                OK(uc_mem_write(uc, target, code + skip, sizeof(code) - skip));
            } else if (loss == Remove) {
                OK(uc_ctl_remove_cache(uc, target, target + 1));
            } else {
                OK(uc_ctl_flush_tlb(uc));
            }
            if (guard == List && run == 1) {
                OK(uc_ctl_exits_enable(uc));
                OK(uc_ctl_set_exits(uc, (uint64_t *)&end, 1));
            }
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
            OK(uc_reg_write(uc, UC_X86_REG_EBX, &ebx));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
            OK(uc_reg_write(uc, UC_X86_REG_EDX, &edx));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &step));
            OK(uc_emu_start(uc, Source, end, 0, 0));
            TEST_CHECK(read_reg(uc, ip, wide) == end);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == Turns * step);
            TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 0);
        }
        OK(uc_close(uc));
    }
}

static void test_indirect_long_register_block(void)
{
    /* DEC R8, jump over padding, then enough MOVABS instructions to
     * require long conditional branches in a guarded translation. */
    uint8_t code[320] = {0x49, 0xff, 0xc8, 0xeb, 3};
    const uint8_t tail[] = {
        0x49, 0xff, 0xcd,                           /* dec r13 */
        0x49, 0xbd, 4, 3, 2, 1, 4, 3, 2, 1,         /* movabs r13, ... */
        0x4f, 0x8d, 0x4c, 0x7d, 5,                  /* lea r9,[r13+2*r15+5] */
        0x41, 0xff, 0xe4                            /* jmp r12 */
    };
    const uint64_t value = UINT64_C(0x0102030401020304);
    size_t n = 8;
    uint64_t target = Code + sizeof(code) - 2;
    uint32_t flags = 3;
    uc_engine *uc;
    for (unsigned i = 0; i < 21; ++i) {
        code[n++] = 0x49;
        code[n++] = 0xbf; /* movabs r15, ... */
        code[n++] = i;
        n += 6;
        code[n++] = 1;
    }
    memcpy(code + n, tail, sizeof(tail));
    code[sizeof(code) - 2] = 0xeb;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_R12, &target));
    for (unsigned i = 0; i < 8; ++i) {
        uint64_t count = 1 + (i & 1);
        OK(uc_reg_write(uc, UC_X86_REG_R13, &count));
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
        OK(uc_emu_start(uc, Code, target + 2, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_R13, true) == value);
        TEST_CHECK(read_reg(uc, UC_X86_REG_R9, true) ==
                   value + UINT64_C(0x020000000000002d));
        TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                   (count == 1 ? 0x45 : 1));
    }
    OK(uc_close(uc));
}

static void test_indirect_call_operand(void)
{
    /* call [rdi] / int3. Change the pointer, then revoke access to it.
     * A linked call still has to fetch the pointer before pushing. */
    const uint8_t call[] = {0xff, 0x17, 0xcc};
    uint8_t add[] = {0x83, 0xc0, 1, 0xc3};
    uint64_t operand = Data, top = Data + 2 * Page;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, call, sizeof(call)));
    OK(uc_mem_write(uc, Code + 32, add, sizeof(add)));
    add[2] = 2;
    OK(uc_mem_write(uc, Code + 64, add, sizeof(add)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &operand));
    OK(uc_reg_write(uc, UC_X86_REG_RSP, &top));
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t target[8] = {i & 1 ? 64 : 32, Code >> 8};
        uint8_t word[8] = {0};
        OK(uc_mem_write(uc, operand, target, sizeof(target)));
        OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) ==
                   i + 1 + (i + 1) / 2);
        TEST_CHECK(read_reg(uc, UC_X86_REG_RSP, true) == top);
        OK(uc_mem_read(uc, top - 8, word, sizeof(word)));
        TEST_CHECK(word[0] == 2 && word[1] == Code >> 8);
    }
    OK(uc_mem_protect(uc, Data, Page, UC_PROT_NONE));
    uc_assert_err(UC_ERR_READ_PROT, uc_emu_start(uc, Code, Code + 2, 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RSP, true) == top);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code);
    OK(uc_close(uc));
}

/* Pass both values of carry across two block boundaries with INC and
 * DEC. ADC must see the original carry and SBB must see ADC's carry. */
static void test_indirect_live_source(void)
{
    /* Double a register, subtract an operand or clear carry with AND.
     * DEC replaces every arithmetic flag except CF. Both results are
     * then overwritten without changing the flags. */
    const uint8_t binary[][3] = {
        {0x01, 0xc0}, {0x29, 0xf0}, {0x83, 0xe0, 0x7f},
    };
    const uint8_t tail[] = {
        0xff, 0xc9,                   /* dec ecx */
        0x0f, 0x44, 0xd6,             /* cmovz edx,esi */
        0xb8, 9, 0, 0, 0,             /* mov eax,9 */
        0x89, 0xc1,                   /* mov ecx,eax */
        0xff, 0xe3                    /* jmp ebx/rbx */
    };
    const uint8_t done[] = {0xeb, 0};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    uint32_t target = Code + 64, operand = 7;
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, target, done, sizeof(done)));
        OK(uc_reg_write(uc, UC_X86_REG_EBX, &target));
        OK(uc_reg_write(uc, UC_X86_REG_ESI, &operand));
        for (unsigned op = 0; op < 3; ++op) {
            unsigned n = op == 2 ? 3 : 2;
            OK(uc_mem_write(uc, Code, binary[op], n));
            OK(uc_mem_write(uc, Code + n, tail, sizeof(tail)));
            for (unsigned i = 0; i < 16; ++i) {
                uint32_t a = (i & 1) ? UINT32_MAX : 1;
                uint32_t c = (i & 2) ? 1 : 2, d = 0;
                bool carry = op == 0 ? (a >> 31) : op == 1 && a < operand;
                OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
                OK(uc_reg_write(uc, UC_X86_REG_ECX, &c));
                OK(uc_reg_write(uc, UC_X86_REG_EDX, &d));
                OK(uc_emu_start(uc, Code, target + sizeof(done), 0, 0));
                TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 9);
                TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 9);
                TEST_CHECK(read_reg(uc, UC_X86_REG_EDX, false) ==
                           (c == 1 ? operand : 0));
                TEST_CHECK((read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5) ==
                           ((c == 1 ? 0x44 : 0) | carry));
            }
        }
        OK(uc_close(uc));
    }
}

static void test_indirect_carry(void)
{
    const uint8_t inc[] = {0xff, 0xc7, 0xff, 0xc9, 0xff, 0xe2};
    const uint8_t use[] = {0xff, 0xce, 0x11, 0xf8, 0x19, 0xf6, 0xeb, 1, 0xcc};
    const uint32_t seeds[] = {0, 1, 0x7fffffff, 0xfffffffe, UINT32_MAX};
    uc_engine *uc;
    uint32_t bx = Code + 32, dx = Code + 64;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, bx, inc, sizeof(inc)));
    OK(uc_mem_write(uc, dx, use, sizeof(use)));
    OK(uc_reg_write(uc, UC_X86_REG_EBX, &bx));
    OK(uc_reg_write(uc, UC_X86_REG_EDX, &dx));
    for (unsigned sub = 0; sub < 2; ++sub) {
        uint8_t first[] = {0x83, sub ? 0xe8 : 0xc0, 1, 0xff, 0xe3};
        OK(uc_mem_write(uc, Code, first, sizeof(first)));
        for (unsigned i = 0; i < sizeof(seeds) / sizeof(seeds[0]); ++i) {
            uint32_t a = seeds[i], b = i + 4;
            uint64_t sum = sub ? a - 1u : a + 1u;
            sum += b + 1 + (sub ? a == 0 : a == UINT32_MAX);
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &b));
            OK(uc_emu_start(uc, Code, dx + sizeof(use), 0, 0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == (uint32_t)sum);
            TEST_CHECK(read_reg(uc, UC_X86_REG_ESI, false) ==
                       (sum >> 32 ? UINT32_MAX : 0));
        }
    }
    OK(uc_close(uc));
}

static void test_return_targets(void)
{
    /* Two callers share the same RET but resume at different instructions. */
    const uint8_t code[] = {0xe8, 11,   0,    0,    0,   0xe8, 6,
                            0,    0,    0,    0xeb, 7,   0xcc, 0xcc,
                            0xcc, 0xcc, 0xff, 0xc0, 0xc3};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uint32_t top = Data + Page;
        uint64_t end = Code + sizeof(code);
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_ESP, &top));
        for (unsigned i = 0; i < 3; ++i) {
            OK(uc_emu_start(uc, Code, end, 0, 0));
            TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 2 * (i + 1));
            TEST_CHECK(read_reg(uc, UC_X86_REG_ESP, false) == top);
            TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == end);
        }
        OK(uc_emu_start(uc, Code, Code + 5, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 7);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 5);
        OK(uc_emu_start(uc, Code, end, 0, 3));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 8);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 5);
        /* Replace the return word, then check an inaccessible stack.
         * Neither may reuse a cached caller without reading the stack. */
        uint32_t sp = top - (m ? 8 : 4);
        uint8_t target[8] = {0, 0x70};
        OK(uc_mem_write(uc, sp, target, m ? 8 : 4));
        OK(uc_reg_write(uc, UC_X86_REG_ESP, &sp));
        uc_assert_err(UC_ERR_FETCH_UNMAPPED,
                      uc_emu_start(uc, Code + 16, end, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == 0x7000);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ESP, false) == top);
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_emu_start(uc, Code + 16, end, 0, 0));
        TEST_CHECK(read_reg(uc, UC_X86_REG_EIP, false) == Code + 18);
        TEST_CHECK(read_reg(uc, UC_X86_REG_ESP, false) == top);
        OK(uc_close(uc));
    }
}

static void test_fallback(void)
{
    /* mov eax,-1 / add eax,1 / adc ebx,0 / mov [rdi],ebx /
     * mov ecx,[rdi] / ud2. ADC consumes carry on entry to the translator. */
    const uint8_t code[] = {0xb8, 0xff, 0xff, 0xff, 0xff, 0x83, 0xc0, 1,   0x83,
                            0xd3, 0,    0x89, 0x1f, 0x8b, 0x0f, 0x0f, 0x0b};
    uc_engine *uc;
    uint64_t ptr = Data;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_emu_start(uc, Code, 0, 0, 5));
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 1);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 15);
    uc_assert_err(UC_ERR_INSN_INVALID, uc_emu_start(uc, Code, 0, 0, 6));
    TEST_CHECK(read_reg(uc, UC_X86_REG_ECX, false) == 2);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == Code + 15);
    OK(uc_close(uc));
}

static void test_fetch_boundaries(void)
{
    const uint8_t code[] = {0xff, 0xc0, 0x48, 0xb9, 1, 2, 3, 4, 5, 6, 7, 8};
    uint64_t start = Code + Page - 5;
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_EXEC));
    OK(uc_mem_map(uc, Code + Page, Page, UC_PROT_READ));
    OK(uc_mem_write(uc, start, code, sizeof(code)));
    OK(uc_emu_start(uc, start, 0, 0, 1));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == start + 2);
    uc_assert_err(UC_ERR_FETCH_PROT, uc_emu_start(uc, start, 0, 0, 2));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 2);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 0);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == start + 2);
    OK(uc_mem_protect(uc, Code + Page, Page, UC_PROT_EXEC));
    OK(uc_emu_start(uc, start, start + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) ==
               UINT64_C(0x0807060504030201));
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 3);
    OK(uc_close(uc));
}

/* Compare the full callback sequence with an engine forced through TCG.
 * Include callbacks that edit registers, redirect PC or stop an access. */
enum trace_action {
    TraceRun, TraceMutate, TraceRedirect, TraceStop, TraceStopLoad,
    TraceStopStore, TraceFaultLoad, TraceFaultStore, TraceSplit,
    TraceChangeLoadReg, TraceChangeStoreReg, TraceStopRmw, TraceCount
};

struct trace_event {
    uint32_t pc, address, size, kind, value, a, d, flags;
};

struct trace_log {
    enum trace_action action;
    unsigned count;
    struct trace_event events[24];
    uint32_t word;
};

static void record_event(uc_engine *uc, struct trace_log *log, uint64_t addr,
                         unsigned size, unsigned kind, uint32_t value)
{
    TEST_ASSERT(log->count < sizeof(log->events) / sizeof(log->events[0]));
    struct trace_event *e = &log->events[log->count++];
    e->pc = read_reg(uc, UC_X86_REG_EIP, false);
    e->address = addr;
    e->size = size;
    e->kind = kind;
    e->value = value;
    e->a = read_reg(uc, UC_X86_REG_EAX, false);
    e->d = read_reg(uc, UC_X86_REG_EDX, false);
    e->flags = read_reg(uc, UC_X86_REG_EFLAGS, false);
}

static void record_insn(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    struct trace_log *log = opaque;
    record_event(uc, log, pc, size, 0, 0);
    if (pc == Code + 5) {
        if (log->action == TraceMutate) {
            uint32_t value = 0x7fffffff;
            OK(uc_reg_write(uc, UC_X86_REG_EDX, &value));
        } else if (log->action == TraceRedirect) {
            uint32_t next = Code + 9;
            OK(uc_reg_write(uc, UC_X86_REG_EIP, &next));
        } else if (log->action == TraceStop) {
            OK(uc_emu_stop(uc));
        }
    }
}

static void record_access(uc_engine *uc, uc_mem_type type, uint64_t addr,
                          int size, int64_t value, void *opaque)
{
    struct trace_log *log = opaque;
    record_event(uc, log, addr, size, type, value);
    uint32_t pc = log->events[log->count - 1].pc;
    if ((type == UC_MEM_READ && log->action == TraceStopLoad) ||
        (type == UC_MEM_WRITE && log->action == TraceStopStore) ||
        (type == UC_MEM_READ && pc == Code + 7 &&
         log->action == TraceStopRmw)) {
        OK(uc_emu_stop(uc));
    }
    if (type == UC_MEM_READ &&
        ((pc == Code + 3 && log->action == TraceChangeLoadReg) ||
         (pc == Code + 7 && log->action == TraceChangeStoreReg))) {
        uint32_t value = 0x7654abcd;
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &value));
        if (pc == Code + 7) {
            uint32_t moved = Data + 32;
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &moved));
        }
    }
}

static void run_observed(uc_mode mode, struct trace_log *log, bool force_tcg,
                         unsigned arithmetic, size_t count)
{
    bool step = count == 1;
    /* ADD EDX,1 / MOV EAX,[EDI] / ADD EAX,EDX / MOV [EDI],EAX /
     * ROL EAX,1 / ADC EDX,0. ADC forces a transition back to TCG. */
    uint8_t bytes[] = {0x83, 0xc2, 1, 0x8b, 7, 1, 0xd0, 0x89,
                       7, 0xd1, 0xc0, 0x83, 0xd2, 0};
    if (arithmetic) {
        /* Preserve the offsets, replacing MOV with the register and
         * memory destination forms of the same binary operation. */
        bytes[3] = arithmetic | 2;
        bytes[7] = arithmetic;
    }
    uint32_t ptr = log->action == TraceSplit ? Data + Page - 1 : Data;
    uint32_t d = UINT32_MAX, word = LEINT32(0x80000015);
    uc_err expected = log->action == TraceFaultLoad ? UC_ERR_READ_PROT :
                      log->action == TraceFaultStore ? UC_ERR_WRITE_PROT :
                                                       UC_ERR_OK;
    uc_engine *uc;
    uc_hook h;
    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, bytes, sizeof(bytes)));
    OK(uc_mem_write(uc, ptr, &word, sizeof(word)));
    if (expected != UC_ERR_OK) {
        OK(uc_mem_protect(uc, Data, Page, log->action == TraceFaultLoad ?
                          UC_PROT_WRITE : UC_PROT_READ));
    }
    OK(uc_reg_write(uc, UC_X86_REG_EDI, &ptr));
    OK(uc_reg_write(uc, UC_X86_REG_EDX, &d));
    OK(uc_hook_add(uc, &h, UC_HOOK_CODE, record_insn, log, 1, 0));
    OK(uc_hook_add(uc, &h, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE |
                   UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER,
                   record_access, log, 1, 0));
    if (force_tcg) {
        if (step) {
            /* An empty explicit exit list forces the normal one-instruction
             * translator path without adding observable events. */
            OK(uc_ctl_exits_enable(uc));
        } else {
            OK(uc_hook_add(uc, &h, UC_HOOK_BLOCK, unreachable_block, NULL, Data,
                           Data));
        }
    }
    if (step) {
        uint64_t pc = Code;
        uc_err err = UC_ERR_OK;
        while (pc < Code + sizeof(bytes)) {
            err = uc_emu_start(uc, pc, 0, 0, 1);
            uint64_t next = read_reg(uc, UC_X86_REG_EIP, false);
            if (err || next == pc) {
                break;
            }
            TEST_ASSERT(next > pc);
            pc = next;
        }
        uc_assert_err(expected, err);
    } else {
        uc_assert_err(expected,
                      uc_emu_start(uc, Code, Code + sizeof(bytes), 0, count));
    }
    record_event(uc, log, 0, 0, 0, 0);
    OK(uc_mem_read(uc, ptr, &log->word, sizeof(log->word)));
    OK(uc_close(uc));
}

static void test_observed_fetch(void)
{
    /* The second instruction needs bytes from both pages. */
    const uint8_t code[] = {0xff, 0xc0, 0x48, 0xb9, 1, 2, 3, 4, 5, 6, 7, 8};
    uint64_t start = Code + Page - 5;
    struct trace_log log = {0};
    uc_engine *uc;
    uc_hook hook;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_EXEC));
    OK(uc_mem_map(uc, Code + Page, Page, UC_PROT_READ));
    OK(uc_mem_write(uc, start, code, sizeof(code)));
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, record_insn, &log, 1, 0));
    uc_assert_err(UC_ERR_FETCH_PROT,
                  uc_emu_start(uc, start, start + sizeof(code), 0, 0));
    TEST_CHECK(log.count == 1 && log.events[0].pc == start);
    TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 1);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) == 0);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RIP, true) == start + 2);
    OK(uc_mem_protect(uc, Code + Page, Page, UC_PROT_EXEC));
    OK(uc_emu_start(uc, start + 2, start + sizeof(code), 0, 0));
    TEST_CHECK(log.count == 2 && log.events[1].pc == start + 2);
    TEST_CHECK(log.events[1].size == 10);
    TEST_CHECK(read_reg(uc, UC_X86_REG_RCX, true) ==
               UINT64_C(0x0807060504030201));
    OK(uc_close(uc));
}

static void test_observed_forward_branches(void)
{
    /* XOR EAX,EAX / JNZ / JZ over UD2 / INC EAX / near JZ /
     * JMP over UD2 / INC EBX. The near JZ crosses the page boundary. */
    const uint8_t code[] = {0x31, 0xc0, 0x75, 4, 0x74, 2, 0x0f, 0x0b,
                            0xff, 0xc0, 0x0f, 0x84, 2, 0, 0, 0, 0xeb, 2,
                            0x0f, 0x0b, 0xff, 0xc3};
    const uint8_t offsets[] = {0, 2, 4, 8, 10, 16, 20};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    uint64_t start = Code + Page - 12;
    for (unsigned i = 0; i < 2; ++i) {
        struct trace_log log = {0};
        uc_engine *uc;
        uc_hook hook;
        OK(uc_open(UC_ARCH_X86, modes[i], &uc));
        OK(uc_mem_map(uc, Code, 2 * Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, start, code, sizeof(code)));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, record_insn, &log, 1, 0));
        OK(uc_emu_start(uc, start, start + sizeof(code), 0, 0));
        TEST_CHECK(log.count == sizeof(offsets));
        for (unsigned j = 0; j < sizeof(offsets); ++j) {
            TEST_CHECK(log.events[j].address == start + offsets[j]);
            TEST_CHECK(log.events[j].pc == start + offsets[j]);
            TEST_CHECK(log.events[j].size == (j == 4 ? 6 : 2));
        }
        TEST_CHECK(read_reg(uc, UC_X86_REG_EAX, false) == 1);
        TEST_CHECK(read_reg(uc, UC_X86_REG_EBX, false) == 1);
        OK(uc_close(uc));
    }
}

static void compare_observed_prefix(unsigned arithmetic, size_t count)
{
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned a = 0; a < TraceCount; ++a) {
            struct trace_log log[2] = {{0}};
            log[0].action = log[1].action = a;
            run_observed(modes[m], &log[0], false, arithmetic, count);
            run_observed(modes[m], &log[1], true, arithmetic,
                         count == 1 ? 1 : 0);
            TEST_CHECK(log[0].count == log[1].count);
            TEST_MSG("mode=%d op=%x action=%u", modes[m], arithmetic, a);
            TEST_CHECK(log[0].word == log[1].word);
            for (unsigned i = 0; i < log[0].count; ++i) {
                struct trace_event *x = &log[0].events[i];
                struct trace_event *y = &log[1].events[i];
                TEST_CHECK(!memcmp(x, y, sizeof(*x)));
                TEST_MSG("mode=%d op=%x action=%u event=%u pc=%x/%x "
                         "flags=%x/%x eax=%x/%x value=%x/%x",
                         modes[m], arithmetic, a, i, x->pc, y->pc,
                         x->flags, y->flags, x->a, y->a, x->value, y->value);
            }
        }
    }
}

/* A run that a code hook observes, with its data in RAM that no memory
 * hook covers, in RAM that one covers, or in both by turns, and with
 * callbacks that change what the run was admitted with. The first pass
 * serves such a run without translating it, reads and writes the plain
 * RAM as translated code would, and asks again whether it may go on
 * behind a callback that called the API. Each case runs in an engine
 * that may use the first pass and in one that a block hook keeps in
 * translated code, and every callback, with the registers and flags it
 * sees, the result of the run and the memory are compared. */
enum observed_change {
    ChangeNothing,
    ChangeReadOnly,    /* the callback only reads registers and memory */
    ChangeHookPage,    /* a memory hook is put on the data page */
    ChangeHookAll,     /* a memory hook is put on every address */
    ChangeProtect,     /* the data page becomes read-only */
    ChangeUnmap,       /* the data page is unmapped */
    ChangeTrapFlag,    /* TF is set */
    ChangeBlockHook,   /* a block hook is added */
    ChangeRegister,    /* the base register moves to the other page */
    ChangeRemoveHook,  /* the code hook removes itself */
    ChangeNestedTrap,  /* a run of other guest code sets TF */
    ChangeCount
};

struct observed_run {
    enum observed_change change;
    unsigned at;        /* the instruction whose callback makes the change */
    unsigned seen;      /* instructions seen so far */
    unsigned count;
    struct trace_event events[192];
    uc_hook self, added;
    bool changed;
    bool nested; /* a run started by the callback is not noted */
};

static void observed_note(uc_engine *uc, struct observed_run *run,
                          uint64_t addr, unsigned size, unsigned kind,
                          uint32_t value)
{
    struct trace_event *e;

    TEST_ASSERT(run->count < sizeof(run->events) / sizeof(run->events[0]));
    e = &run->events[run->count++];
    e->pc = read_reg(uc, UC_X86_REG_EIP, false);
    e->address = addr;
    e->size = size;
    e->kind = kind;
    e->value = value;
    e->a = read_reg(uc, UC_X86_REG_EAX, false);
    e->d = read_reg(uc, UC_X86_REG_EDX, false);
    e->flags = read_reg(uc, UC_X86_REG_EFLAGS, false);
}

static void observed_access(uc_engine *uc, uc_mem_type type, uint64_t addr,
                            int size, int64_t value, void *opaque)
{
    const struct observed_run *run = opaque;

    if (!run->nested) {
        observed_note(uc, opaque, addr, size, type, value);
    }
}

static void observed_block(uc_engine *uc, uint64_t pc, uint32_t size,
                           void *opaque)
{
    observed_note(uc, opaque, pc, size, 100, 0);
}

static void observed_insn(uc_engine *uc, uint64_t pc, uint32_t size,
                          void *opaque)
{
    struct observed_run *run = opaque;
    const uint32_t other = Data + Page + 64;
    uint32_t flags;
    uint8_t byte;

    if (run->nested) {
        return;
    }
    observed_note(uc, run, pc, size, 0, 0);
    if (run->seen++ != run->at || run->changed) {
        return;
    }
    run->changed = true;
    switch (run->change) {
    case ChangeReadOnly:
        OK(uc_mem_read(uc, Data, &byte, 1));
        break;
    case ChangeHookPage:
        OK(uc_hook_add(uc, &run->added, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       observed_access, run, Data, Data + Page - 1));
        break;
    case ChangeHookAll:
        OK(uc_hook_add(uc, &run->added,
                       UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE |
                       UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER,
                       observed_access, run, 1, 0));
        break;
    case ChangeProtect:
        OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ));
        break;
    case ChangeUnmap:
        OK(uc_mem_unmap(uc, Data, Page));
        break;
    case ChangeTrapFlag:
        flags = read_reg(uc, UC_X86_REG_EFLAGS, false) | 0x100;
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
        break;
    case ChangeBlockHook:
        OK(uc_hook_add(uc, &run->added, UC_HOOK_BLOCK, observed_block, run, 1,
                       0));
        break;
    case ChangeRegister:
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &other));
        break;
    case ChangeRemoveHook:
        OK(uc_hook_del(uc, run->self));
        break;
    case ChangeNestedTrap:
        /* pushf; or dword [esp],0x100; popf: the run ends behind the POPF,
         * in front of the instruction the trap would follow */
        run->nested = true;
        OK(uc_emu_start(uc, Code + 0x800, Code + 0x809, 0, 0));
        run->nested = false;
        break;
    default:
        break;
    }
}

/* Fourteen instructions on two data pages, the second of which a memory
 * hook may cover from the start:
 *   movzx ecx,byte [edi+1] /
 *   add edx,1 / mov eax,[edi] / add eax,edx / mov [edi],eax /
 *   add [edi+4],edx / mov ebx,[esi] / add ebx,[esi+8] / mov [esi+4],ebx /
 *   movzx ecx,byte [edi+1] / movzx ebp,word [esi+2] / xor [esi],ecx /
 *   lea eax,[eax+ebx+7] / mov ecx,[edi+8]
 * and then an ADC, which the first pass leaves to the translator. The
 * first load makes the first page known before anything else reads it,
 * and the last leaves a value with its top bit set in a register nothing
 * writes again. In 64-bit code the instructions that take it may have
 * REX.W, and the first base may lie two bytes in front of the second
 * page, so that its accesses end there or cross into it. The two pages
 * have storage of the test's own with a page of other bytes between
 * them: what lies behind the first in the host is not the second. */
enum { ObservedInsns = 15 };
static const struct {
    uint8_t bytes[4];
    uint8_t size;
    bool rex_w;
} observed_code[ObservedInsns] = {
    {{0x0f, 0xb6, 0x4f, 0x01}, 4, false},
    {{0x83, 0xc2, 0x01}, 3, true},       {{0x8b, 0x07}, 2, true},
    {{0x01, 0xd0}, 2, true},             {{0x89, 0x07}, 2, true},
    {{0x01, 0x57, 0x04}, 3, true},       {{0x8b, 0x1e}, 2, true},
    {{0x03, 0x5e, 0x08}, 3, true},       {{0x89, 0x5e, 0x04}, 3, true},
    {{0x0f, 0xb6, 0x4f, 0x01}, 4, false}, {{0x0f, 0xb7, 0x6e, 0x02}, 4, false},
    {{0x31, 0x0e}, 2, true},             {{0x8d, 0x44, 0x18, 0x07}, 4, true},
    {{0x8b, 0x4f, 0x08}, 3, true},       {{0x83, 0xd2, 0x00}, 3, false},
};

static void observed_plain_run(uc_mode mode, struct observed_run *run,
                               bool force_tcg, unsigned variant,
                               uc_err *result, uint8_t memory[2 * Page],
                               uint64_t regs[6], uint8_t offsets[ObservedInsns])
{
    const bool hooked_page = variant & 1, wide = variant & 2;
    const bool split = variant & 4;
    static const int ids[6] = {UC_X86_REG_RAX, UC_X86_REG_RBX, UC_X86_REG_RCX,
                               UC_X86_REG_RDX, UC_X86_REG_RBP, UC_X86_REG_RIP};
    static const int ids32[6] = {UC_X86_REG_EAX, UC_X86_REG_EBX,
                                 UC_X86_REG_ECX, UC_X86_REG_EDX,
                                 UC_X86_REG_EBP, UC_X86_REG_EIP};
    static const uint8_t set_trap[] = {0x9c, 0x81, 0x0c, 0x24, 0x00, 0x01,
                                       0x00, 0x00, 0x9d};
    const uint64_t first = split ? Data + Page - 2 : Data + 16;
    const uint64_t second = Data + Page + 32, stack = Data + Page + 0x800;
    const uint64_t d = UINT64_C(0x7ffffffffffffff0);
    uint8_t code[64], image[2 * Page];
    uint8_t *storage = malloc(3 * Page);
    size_t n = 0;
    uc_engine *uc;
    uc_hook h;

    TEST_ASSERT(storage != NULL);
    memset(storage, 0x5a, 3 * Page);
    for (unsigned i = 0; i < ObservedInsns; i++) {
        offsets[i] = n;
        if (wide && observed_code[i].rex_w) {
            code[n++] = 0x48;
        }
        memcpy(code + n, observed_code[i].bytes, observed_code[i].size);
        n += observed_code[i].size;
    }
    for (unsigned i = 0; i < sizeof(image); i++) {
        image[i] = (uint8_t)(i * 37 + 11);
    }
    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map_ptr(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE, storage));
    OK(uc_mem_map_ptr(uc, Data + Page, Page, UC_PROT_READ | UC_PROT_WRITE,
                      storage + 2 * Page));
    OK(uc_mem_write(uc, Code, code, n));
    OK(uc_mem_write(uc, Code + 0x800, set_trap, sizeof(set_trap)));
    OK(uc_mem_write(uc, Data, image, sizeof(image)));
    write_reg(uc, mode == UC_MODE_64 ? UC_X86_REG_RSP : UC_X86_REG_ESP,
              stack, mode == UC_MODE_64);
    if (mode == UC_MODE_64) {
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &first));
        OK(uc_reg_write(uc, UC_X86_REG_RSI, &second));
        OK(uc_reg_write(uc, UC_X86_REG_RDX, &d));
    } else {
        const uint32_t first32 = first, second32 = second;
        const uint32_t d32 = (uint32_t)d;
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &first32));
        OK(uc_reg_write(uc, UC_X86_REG_ESI, &second32));
        OK(uc_reg_write(uc, UC_X86_REG_EDX, &d32));
    }
    OK(uc_hook_add(uc, &run->self, UC_HOOK_CODE, observed_insn, run, 1, 0));
    if (hooked_page) {
        OK(uc_hook_add(uc, &h,
                       UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE |
                       UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER,
                       observed_access, run, Data + Page,
                       Data + 2 * Page - 1));
    }
    if (force_tcg) {
        OK(uc_hook_add(uc, &h, UC_HOOK_BLOCK, unreachable_block, NULL, Data,
                       Data));
    }
    *result = uc_emu_start(uc, Code, Code + n, 0, 0);
    for (unsigned i = 0; i < 6; i++) {
        regs[i] = read_reg(uc, mode == UC_MODE_64 ? ids[i] : ids32[i],
                           mode == UC_MODE_64);
    }
    memset(memory, 0xee, 2 * Page);
    /* what is still mapped of the two pages */
    (void)uc_mem_read(uc, Data, memory, Page);
    OK(uc_mem_read(uc, Data + Page, memory + Page, Page));
    OK(uc_close(uc));
    free(storage);
}

static void test_observed_plain_memory(void)
{
    static const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned change = 0; change < ChangeCount; ++change) {
            /* Translated code takes these four at the end of the block
             * that is running, the first pass behind the instruction: the
             * two are not compared, and what the first pass does is
             * checked by itself. */
            const bool at_once = change == ChangeTrapFlag ||
                                 change == ChangeNestedTrap ||
                                 change == ChangeBlockHook ||
                                 change == ChangeRemoveHook;

            for (unsigned at = 0;
                 at < (change ? ObservedInsns - 1 : 1); ++at) {
                /* a hook on the second page; REX.W; the first base at the
                 * end of its page */
                for (unsigned hooked = 0; hooked < (m ? 8 : 6); ++hooked) {
                    struct observed_run runs[2];
                    static uint8_t memory[2][2 * Page];
                    uint64_t regs[2][6];
                    uint8_t observed_offsets[ObservedInsns];
                    uc_err results[2];
                    unsigned code_events = 0, block_events = 0;

                    /* REX.W is for 64-bit code. An access across the end
                     * of a page ends the first pass, so what it does
                     * behind a change is asked without one. */
                    if ((!m && (hooked & 2)) || (at_once && (hooked & 4))) {
                        continue;
                    }
                    for (unsigned r = 0; r < (at_once ? 1 : 2); ++r) {
                        memset(&runs[r], 0, sizeof(runs[r]));
                        runs[r].change = change;
                        runs[r].at = at;
                        observed_plain_run(modes[m], &runs[r], r, hooked,
                                           &results[r], memory[r], regs[r],
                                           observed_offsets);
                    }
                    for (unsigned i = 0; i < runs[0].count; ++i) {
                        code_events += runs[0].events[i].kind == 0;
                        block_events += runs[0].events[i].kind == 100;
                    }
                    if (change == ChangeTrapFlag ||
                        change == ChangeNestedTrap) {
                        /* the trap comes behind the next instruction */
                        TEST_CHECK(results[0] == UC_ERR_EXCEPTION &&
                                   code_events == at + 2);
                        TEST_MSG("mode=%u change=%u at=%u variant=%u: result "
                                 "%u with %u instructions seen",
                                 m, change, at, hooked, results[0],
                                 code_events);
                        continue;
                    }
                    if (change == ChangeBlockHook) {
                        /* the block that starts behind the instruction */
                        unsigned where = 0;

                        for (unsigned i = 0; i < runs[0].count; ++i) {
                            if (runs[0].events[i].kind == 100) {
                                where = runs[0].events[i].address;
                            }
                        }
                        TEST_CHECK(results[0] == UC_ERR_OK &&
                                   code_events == ObservedInsns &&
                                   block_events == 1 &&
                                   where == Code + observed_offsets[at + 1]);
                        TEST_MSG("mode=%u at=%u variant=%u: result %u, %u "
                                 "instructions, %u blocks, the last at %x",
                                 m, at, hooked, results[0], code_events,
                                 block_events, where);
                        continue;
                    }
                    if (change == ChangeRemoveHook) {
                        TEST_CHECK(results[0] == UC_ERR_OK &&
                                   code_events == at + 1);
                        TEST_MSG("mode=%u at=%u variant=%u: result %u with %u "
                                 "instructions seen",
                                 m, at, hooked, results[0], code_events);
                        continue;
                    }
                    TEST_CHECK(results[0] == results[1]);
                    TEST_MSG("mode=%u change=%u at=%u variant=%u: results %u "
                             "and %u",
                             m, change, at, hooked, results[0], results[1]);
                    TEST_CHECK(runs[0].count == runs[1].count);
                    TEST_MSG("mode=%u change=%u at=%u variant=%u: %u events "
                             "and %u",
                             m, change, at, hooked, runs[0].count,
                             runs[1].count);
                    for (unsigned i = 0;
                         i < runs[0].count && i < runs[1].count; ++i) {
                        const struct trace_event *x = &runs[0].events[i];
                        const struct trace_event *y = &runs[1].events[i];
                        TEST_CHECK(!memcmp(x, y, sizeof(*x)));
                        TEST_MSG("mode=%u change=%u at=%u variant=%u event=%u: "
                                 "kind %u/%u pc %x/%x address %x/%x value "
                                 "%x/%x eax %x/%x flags %x/%x",
                                 m, change, at, hooked, i, x->kind, y->kind,
                                 x->pc, y->pc, x->address, y->address,
                                 x->value, y->value, x->a, y->a, x->flags,
                                 y->flags);
                    }
                    TEST_CHECK(!memcmp(regs[0], regs[1], sizeof(regs[0])));
                    TEST_MSG("mode=%u change=%u at=%u variant=%u: registers",
                             m, change, at, hooked);
                    TEST_CHECK(!memcmp(memory[0], memory[1],
                                       sizeof(memory[0])));
                    TEST_MSG("mode=%u change=%u at=%u variant=%u: memory", m,
                             change, at, hooked);
                }
            }
        }
    }
}

/* A run under a code hook that writes over instructions it has yet to
 * reach. Its first store goes from another page into free bytes of a
 * page that may be run from and was never written, which is where such a
 * page stops being watched for code when it has none; the run then goes
 * on in that page, and its next store there replaces two INC that lie
 * ahead with four NOP. The instructions that are then run are the ones
 * that were stored, as a processor runs them, and the code hook is told
 * of each instruction as translated code tells it: of the store into its
 * own block twice, since that instruction is begun again. The same with
 * the page's storage mapped a second time, and both stores through that
 * mapping, where the addresses do not show that they reach the code. */
static void test_observed_code_page_store(void)
{
    enum { Target = Code + 2 * Page, Alias = Code + 8 * Page };
    static const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    /* mov eax,0x90909090 / mov [edi+0x40],eax / jmp Target */
    static const uint8_t first[] = {0xb8, 0x90, 0x90, 0x90, 0x90,
                                    0x89, 0x47, 0x40, 0xe9};
    /* add edx,1 / mov [edi+9],eax / lea ebx,[edx+1], then at offset 9
     * inc edx twice, then mov ecx,edx / adc edx,0 */
    static const uint8_t second[] = {0x83, 0xc2, 0x01, 0x89, 0x47, 0x09,
                                     0x8d, 0x5a, 0x01, 0xff, 0xc2, 0xff,
                                     0xc2, 0x89, 0xd1, 0x83, 0xd2, 0x00};

    for (unsigned v = 0; v < 4; ++v) {
        const unsigned m = v & 1;
        const bool aliased = v & 2;
        struct observed_run runs[2];
        uint64_t regs[2][3];
        uint8_t code[2][sizeof(second)];
        uc_err results[2];

        for (unsigned r = 0; r < 2; ++r) {
            const bool wide = modes[m] == UC_MODE_64;
            const uint64_t base = aliased ? Alias : Target, d = 5;
            uint8_t *storage = calloc(1, Page);
            uint8_t bytes[16];
            uc_engine *uc;
            uc_hook h;

            TEST_ASSERT(storage != NULL);
            memset(&runs[r], 0, sizeof(runs[r]));
            memcpy(bytes, first, sizeof(first));
            /* the JMP's displacement, from the end of its five bytes */
            bytes[9] = (uint8_t)(Target - (Code + sizeof(first) + 4));
            bytes[10] = (uint8_t)((Target - (Code + sizeof(first) + 4)) >> 8);
            bytes[11] = bytes[12] = 0;
            OK(uc_open(UC_ARCH_X86, modes[m], &uc));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            if (aliased) {
                OK(uc_mem_map_ptr(uc, Target, Page, UC_PROT_ALL, storage));
                OK(uc_mem_map_ptr(uc, Alias, Page,
                                  UC_PROT_READ | UC_PROT_WRITE, storage));
            } else {
                OK(uc_mem_map(uc, Target, Page, UC_PROT_ALL));
            }
            OK(uc_mem_write(uc, Code, bytes, sizeof(first) + 4));
            OK(uc_mem_write(uc, Target, second, sizeof(second)));
            write_reg(uc, wide ? UC_X86_REG_RDI : UC_X86_REG_EDI, base, wide);
            write_reg(uc, wide ? UC_X86_REG_RDX : UC_X86_REG_EDX, d, wide);
            OK(uc_hook_add(uc, &runs[r].self, UC_HOOK_CODE, observed_insn,
                           &runs[r], 1, 0));
            if (r) {
                OK(uc_hook_add(uc, &h, UC_HOOK_BLOCK, unreachable_block, NULL,
                               Data, Data));
            }
            results[r] = uc_emu_start(uc, Code, Target + sizeof(second), 0, 0);
            regs[r][0] = read_reg(uc, UC_X86_REG_EDX, false);
            regs[r][1] = read_reg(uc, UC_X86_REG_ECX, false);
            regs[r][2] = read_reg(uc, UC_X86_REG_EBX, false);
            OK(uc_mem_read(uc, Target, code[r], sizeof(second)));
            OK(uc_close(uc));
            free(storage);
        }
        /* edx was 5, one ADD made it 6 and no INC ran */
        TEST_CHECK(results[0] == UC_ERR_OK && regs[0][0] == 6 &&
                   regs[0][1] == 6 && regs[0][2] == 7);
        TEST_MSG("mode=%u aliased=%u: result %u, edx %" PRIx64
                 ", ecx %" PRIx64 ", ebx %" PRIx64,
                 m, aliased, results[0], regs[0][0], regs[0][1], regs[0][2]);
        TEST_CHECK(results[0] == results[1] &&
                   !memcmp(regs[0], regs[1], sizeof(regs[0])) &&
                   !memcmp(code[0], code[1], sizeof(code[0])) &&
                   runs[0].count == runs[1].count &&
                   !memcmp(runs[0].events, runs[1].events,
                           runs[0].count * sizeof(runs[0].events[0])));
        TEST_MSG("mode=%u aliased=%u: the two engines differ: results %u and "
                 "%u, %u events and %u",
                 m, aliased, results[0], results[1], runs[0].count,
                 runs[1].count);
    }
}

static void test_observed_prefix(void)
{
    compare_observed_prefix(0, 0);
}

static void test_observed_arithmetic(void)
{
    const unsigned binary[] = {1, 9, 0x21, 0x29, 0x31};
    for (unsigned i = 0; i < sizeof(binary) / sizeof(binary[0]); ++i) {
        compare_observed_prefix(binary[i], 0);
    }
}

static void test_observed_steps(void)
{
    const unsigned binary[] = {0, 1, 9, 0x21, 0x29, 0x31};
    for (unsigned i = 0; i < sizeof(binary) / sizeof(binary[0]); ++i) {
        compare_observed_prefix(binary[i], 1);
    }
}

static void test_observed_budget(void)
{
    /* Compare the exact six-instruction budget against the ordinary
     * exit address, including all fault and stop points in the trace. */
    const unsigned binary[] = {0, 1, 9, 0x21, 0x29, 0x31};
    for (unsigned i = 0; i < sizeof(binary) / sizeof(binary[0]); ++i) {
        compare_observed_prefix(binary[i], 6);
    }
}

TEST_LIST = {{"observed_prefix", test_observed_prefix},
             {"observed_budget", test_observed_budget},
             {"observed_steps", test_observed_steps},
             {"observed_arithmetic", test_observed_arithmetic},
             {"observed_fetch", test_observed_fetch},
             {"observed_plain_memory", test_observed_plain_memory},
             {"observed_code_page_store", test_observed_code_page_store},
             {"observed_forward_branches", test_observed_forward_branches},
             {"traced_matrix", test_traced_matrix},
             {"virtual_steps", test_virtual_steps},
             {"bswap", test_bswap},
             {"scalar32", test_scalar32},
             {"scalar64", test_scalar64},
             {"loops32", test_loops32},
             {"loops64", test_loops64},
             {"loop_shift_copy", test_loop_shift_copy},
             {"loop_shift_budget", test_loop_shift_budget},
             {"loop_signed_add", test_loop_signed_add},
             {"loop_register_forms", test_loop_register_forms},
             {"loop_instruction_latch", test_loop_instruction_latch},
             {"loop_shared_compare", test_loop_shared_compare},
             {"loop_flag_readers", test_loop_flag_readers},
             {"loop_byte_forms", test_loop_byte_forms},
             {"loop_code_page", test_loop_code_page},
             {"ascending_loops", test_ascending_loops},
             {"descending_bounds", test_descending_bounds},
             {"conditional_carry", test_conditional_carry},
             {"conditional_output", test_conditional_output},
             {"rotated_loop", test_rotated_loop},
             {"biased_loop", test_biased_loop},
             {"byte_table", test_byte_table},
             {"strided_loops", test_strided_loops},
             {"ascending_sums", test_ascending_sums},
             {"ascending_addends", test_ascending_addends},
             {"ascending_truncation", test_ascending_truncation},
             {"ascending_fault", test_ascending_fault},
             {"ascending_stops", test_ascending_stops},
             {"loop_stops", test_loop_stops},
             {"hot_short", test_hot_short},
             {"short_limits", test_short_limits},
             {"dword_load", test_dword_load},
             {"memory_alu", test_memory_alu},
             {"counted_ram", test_counted_ram},
             {"memory_alu_permissions", test_memory_alu_permissions},
             {"loop_memory_guards", test_loop_memory_guards},
             {"indexed_loop", test_indexed_loop},
             {"moving_base", test_moving_base},
             {"dependent_loads", test_dependent_loads},
             {"scaled_address_wrap", test_scaled_address_wrap},
             {"narrow_loads", test_narrow_loads},
             {"multiply_flags", test_multiply_flags},
             {"packed_loops", test_packed_loops},
             {"packed_products", test_packed_products},
             {"leaf_call_loops", test_leaf_call_loops},
             {"leaf_call_guards", test_leaf_call_guards},
             {"indirect_targets", test_indirect_targets},
             {"indirect_paging", test_indirect_paging},
             {"indirect_cross_page", test_indirect_cross_page},
             {"indirect_dispatch", test_indirect_dispatch},
             {"dispatch_slot_ring", test_dispatch_slot_ring},
             {"dispatch_slot_pages", test_dispatch_slot_pages},
             {"forward_countdown", test_forward_countdown},
             {"forward_countdown_fault", test_forward_countdown_fault},
             {"countdown_invariant", test_countdown_invariant},
             {"countdown_sources", test_countdown_sources},
             {"countdown_range", test_countdown_range},
             {"countdown_doubling", test_countdown_doubling},
             {"countdown_reentry", test_countdown_reentry},
             {"countdown_clear", test_countdown_clear},
             {"countdown_immediates", test_countdown_immediates},
             {"countdown_sums", test_countdown_sums},
             {"indirect_register_loop", test_indirect_register_loop},
             {"indirect_unlinked", test_indirect_unlinked},
             {"indirect_long_register_block", test_indirect_long_register_block},
             {"indirect_call_operand", test_indirect_call_operand},
             {"indirect_carry", test_indirect_carry},
             {"indirect_live_source", test_indirect_live_source},
             {"return_targets", test_return_targets},
             {"loop_cmov", test_loop_cmov},
             {"conditional_loop", test_conditional_loop},
             {"condition_steps", test_condition_steps},
             {"lazy_zero", test_lazy_zero},
             {"extended_index", test_extended_index},
             {"preserve_arithmetic_flags", test_preserve_arithmetic_flags},
             {"shift_operands", test_shift_operands},
             {"immediate_paths", test_immediate_paths},
             {"index_operands", test_index_operands},
             {"rotate_through_carry", test_rotate_through_carry},
             {"stepping_permissions", test_stepping_permissions},
             {"step_code_changes", test_step_code_changes},
             {"resident_programs", test_resident_programs},
             {"resident_sites", test_resident_sites},
             {"resident_tail", test_resident_tail},
             {"resident_flags", test_resident_flags},
             {"resident_ram", test_resident_ram},
             {"gpr_views", test_gpr_views},
             {"vector_views", test_vector_views},
             {"packed_controls", test_packed_controls},
             {"fp_views", test_fp_views},
             {"fp_metadata", test_fp_metadata},
             {"mmx_views", test_mmx_views},
             {"mmx_context", test_mmx_context},
             {"batch_fp_state", test_batch_fp_state},
             {"batch_qword_ids", test_batch_qword_ids},
             {"batch_vector_ids", test_batch_vector_ids},
             {"batch_packed_runs", test_batch_packed_runs},
             {"batch_long_dwords", test_batch_long_dwords},
             {"batch_mixed_ids", test_batch_mixed_ids},
             {"batch_mixed_limits", test_batch_mixed_limits},
             {"batch_order", test_batch_order},
             {"batch_dword_ids", test_batch_dword_ids},
             {"batch_capacity_order", test_batch_capacity_order},
             {"register_batches", test_register_batches},
             {"live_subregisters", test_live_subregisters},
             {"live_vector_views", test_live_vector_views},
             {"live_ip_redirect", test_live_ip_redirect},
             {"pc_widths", test_pc_widths},
             {"fallback", test_fallback},
             {"fetch_boundaries", test_fetch_boundaries},
             {NULL, NULL}};
