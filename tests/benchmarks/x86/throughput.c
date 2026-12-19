/* SPDX-License-Identifier: GPL-2.0-or-later
 * Reproducible x86 execution measurements through the public Unicorn API.
 * See README.md for state checks, timing boundaries and workload definitions.
 */
#define _POSIX_C_SOURCE 200809L
#include <unicorn/unicorn.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    code_base = 0x100000,
    data_base = 0x200000,
    page_size = 4096,
    stream_words = 4096,
    data_size = stream_words * 4,
    stack_top = data_base + data_size,
    cold_groups = 8192,
    warm_iterations = 32,
    hot_iterations = 1000000,
    step_iterations = 20000,
};

enum workload {
    cold_linear,
    cold_branches,
    cold_memory,
    integer_loop,
    wide_integer,
    conditional,
    memory_loop,
    wide_memory,
    stream,
    calls,
    distant_hook,
    local_hook,
    counted,
    traced,
    single_step,
    step_memory,
    workload_count
};

static const char *const names[] = {
    "cold-linear",  "cold-branches", "cold-memory",  "integer",
    "wide-integer", "conditional",   "memory",       "wide-memory",
    "stream",       "calls",         "distant-hook", "local-hook",
    "counted",      "traced",        "single-step",  "step-memory"};

static void check(uc_err err)
{
    if (err != UC_ERR_OK) {
        fprintf(stderr, "%s\n", uc_strerror(err));
        exit(EXIT_FAILURE);
    }
}

static uint64_t now(clockid_t clock)
{
    struct timespec ts;
    if (clock_gettime(clock, &ts)) {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void trace(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    (void)uc;
    (void)pc;
    (void)size;
    (*(uint64_t *)opaque)++;
}

static void observe(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                    int64_t value, void *opaque)
{
    (void)uc;
    (void)type;
    (void)address;
    (void)size;
    (void)value;
    (*(uint64_t *)opaque)++;
}

static void verify(const char *field, uint64_t actual, uint64_t expected)
{
    if (actual != expected) {
        fprintf(stderr, "%s = 0x%" PRIx64 ", expected 0x%" PRIx64 "\n", field,
                actual, expected);
        exit(EXIT_FAILURE);
    }
}

static uint64_t read_reg(uc_engine *uc, int reg, bool wide)
{
    if (wide) {
        uint64_t value;
        check(uc_reg_read(uc, reg, &value));
        return value;
    }
    uint32_t value;
    check(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_reg(uc_engine *uc, int reg, uint64_t value, bool wide)
{
    uint32_t low = (uint32_t)value;
    check(wide ? uc_reg_write(uc, reg, &value) : uc_reg_write(uc, reg, &low));
}

static void put_le(uint8_t *bytes, uint64_t value, unsigned width)
{
    for (unsigned i = 0; i < width; i++) {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
}

/* Build the guest program and its independent reference result before timing.
 */
struct program {
    uint8_t code[cold_groups * 16];
    size_t length;
    uint64_t instructions, a, d;
    uint8_t expected[data_size];
};

static void build(struct program *p, enum workload w, unsigned loops, bool cold,
                  bool wide, bool long_mode)
{
    /* add eax,edx / xor eax,imm8 / rol eax,5 / add edx,3 */
    static const uint8_t mix[] = {0x01, 0xd0, 0x83, 0xf0, 0x01, 0xc1,
                                  0xc0, 0x05, 0x83, 0xc2, 0x03};
    static const uint8_t mix64[] = {0x48, 0x01, 0xd0, 0x48, 0x83,
                                    0xf0, 0x01, 0x48, 0xc1, 0xc0,
                                    0x05, 0x48, 0x83, 0xc2, 0x03};
    /* mov eax,[edi] / add eax,edx / mov [edi],eax / add edx,3 */
    static const uint8_t ram[] = {0x8b, 0x07, 0x01, 0xd0, 0x89,
                                  0x07, 0x83, 0xc2, 0x03};
    static const uint8_t ram64[] = {0x48, 0x8b, 0x07, 0x48, 0x01, 0xd0, 0x48,
                                    0x89, 0x07, 0x48, 0x83, 0xc2, 0x03};
    /* test al,4 / jz skip / add eax,edx / rol eax,5 / xor eax,edx / add edx,3
     */
    static const uint8_t branch[] = {0xa8, 4, 0x74, 2,    0x01, 0xd0, 0xc1,
                                     0xc0, 5, 0x31, 0xd0, 0x83, 0xc2, 3};
    /* Add to successive words using [edi + ebx*4], wrapping at 4096. */
    static const uint8_t walk[] = {0x8b, 0x04, 0x9f, 0x01, 0xd0, 0x89, 0x04,
                                   0x9f, 0x83, 0xc2, 3,    0xff, 0xc3, 0x81,
                                   0xe3, 0xff, 0x0f, 0,    0};
    /* call sub / add edx,3 / dec ecx / jnz start / jmp end /
     * sub: push edx / add eax,edx / pop edx / ret */
    static const uint8_t call_loop[] = {
        0xe8, 9,    0,    0, 0,    0x83, 0xc2, 3,    0xff, 0xc9,
        0x75, 0xf4, 0xeb, 5, 0x52, 0x01, 0xd0, 0x5a, 0xc3};
    bool memory = w == memory_loop || w == wide_memory || w == cold_memory ||
                  w == distant_hook || w == local_hook || w == step_memory;
    const uint64_t mask = wide ? UINT64_MAX : UINT32_MAX;
    uint32_t words[stream_words] = {17};
    p->expected[0] = 17;
    for (unsigned i = 0; i < loops; i++) {
        uint8_t imm = cold ? 1 + i % 127 : 1;
        if (cold || !i) {
            const uint8_t *body = memory ? ram : mix;
            size_t size = memory ? sizeof(ram) : sizeof(mix);
            if (w == conditional) {
                body = branch;
                size = sizeof(branch);
            } else if (w == stream) {
                body = walk;
                size = sizeof(walk);
            } else if (w == calls) {
                body = call_loop;
                size = sizeof(call_loop);
            } else if (wide) {
                body = memory ? ram64 : mix64;
                size = memory ? sizeof(ram64) : sizeof(mix64);
            }
            memcpy(p->code + p->length, body, size);
            if (body == mix) {
                p->code[p->length + 4] = imm;
            }
            p->length += size;
            if (w == cold_branches) {
                p->code[p->length++] = 0xeb; /* jmp over int3 */
                p->code[p->length++] = 1;
                p->code[p->length++] = 0xcc;
            }
        }
        if (w == stream) {
            p->a = words[i % stream_words] += (uint32_t)p->d;
            p->instructions += 8;
        } else if (w == conditional) {
            if (p->a & 4) {
                p->a = (p->a + p->d) & mask;
                p->instructions++;
            }
            p->a = (((p->a << 5) | (p->a >> 27)) ^ p->d) & mask;
            p->instructions += 7;
        } else {
            p->a = (p->a + p->d) & mask;
            if (!memory && w != calls) {
                p->a ^= imm;
                p->a = ((p->a << 5) | (p->a >> (wide ? 59 : 27))) & mask;
            }
            p->instructions +=
                cold ? 4 + (w == cold_branches) : (w == calls ? 8 : 6);
        }
        p->d = (p->d + 3) & mask;
    }
    if (!cold && w != calls) {
        p->code[p->length++] = 0xff; /* dec ecx */
        p->code[p->length++] = 0xc9;
        p->code[p->length++] = 0x75; /* jnz start */
        p->code[p->length] = (uint8_t)(0 - (p->length + 1));
        p->length++;
    }
    if (memory) {
        put_le(p->expected, p->a, wide ? 8 : 4);
    } else if (w == stream) {
        for (unsigned i = 0; i < stream_words; ++i) {
            put_le(p->expected + 4 * i, words[i], 4);
        }
    } else if (w == calls) {
        unsigned width = long_mode ? 8 : 4;
        put_le(p->expected + data_size - width, code_base + 5, width);
        put_le(p->expected + data_size - 2 * width, p->d - 3, width);
        p->instructions++; /* final jump */
    }
}

static void run(uc_mode mode, enum workload w)
{
    const bool cold =
        w == cold_linear || w == cold_branches || w == cold_memory;
    const bool wide = w == wide_integer || w == wide_memory;
    const bool step = w == single_step || w == step_memory;
    const bool long_mode = mode == UC_MODE_64;
    const unsigned loops = cold   ? cold_groups
                           : step ? step_iterations
                                  : hot_iterations;
    const int pc_reg = long_mode ? UC_X86_REG_RIP : UC_X86_REG_EIP;
    const int sp_reg = long_mode ? UC_X86_REG_RSP : UC_X86_REG_ESP;
    const int a_reg = wide ? UC_X86_REG_RAX : UC_X86_REG_EAX;
    const int d_reg = wide ? UC_X86_REG_RDX : UC_X86_REG_EDX;
    const uint64_t a = wide ? UINT64_C(0x1234567800000011) : 17;
    const uint64_t d = wide ? UINT64_C(0xabcdef010000001d) : 29;
    struct program p = {.a = a, .d = d};
    uint8_t data[data_size] = {0};
    uc_engine *uc;
    uc_hook hook;
    uint64_t events = 0;
    build(&p, w, loops, cold, wide, long_mode);
    uint64_t end = code_base + p.length;
    check(uc_open(UC_ARCH_X86, mode, &uc));
    check(uc_mem_map(uc, code_base, (p.length / page_size + 1) * page_size,
                     UC_PROT_ALL));
    check(uc_mem_write(uc, code_base, p.code, p.length));
    check(uc_mem_map(uc, data_base, data_size, UC_PROT_READ | UC_PROT_WRITE));
    write_reg(uc, UC_X86_REG_EDI, data_base, false);
    if (w == distant_hook || w == local_hook) {
        uint64_t watched = data_base + (w == distant_hook ? page_size : 0);
        check(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                          observe, &events, watched, watched + page_size - 1));
    } else if (w == traced) {
        check(uc_hook_add(uc, &hook, UC_HOOK_CODE, trace, &events, 1, 0));
    }

    uint64_t elapsed = 0, cpu_ns = 0;
    for (unsigned pass = cold ? 1 : 0; pass <= 1; pass++) {
        unsigned remaining = pass ? loops : warm_iterations;
        write_reg(uc, a_reg, a, wide);
        write_reg(uc, d_reg, d, wide);
        write_reg(uc, UC_X86_REG_EBX, 0, false);
        write_reg(uc, UC_X86_REG_ECX, remaining, false);
        write_reg(uc, sp_reg, stack_top, long_mode);
        put_le(data, w == wide_memory ? a : 17, 8);
        check(uc_mem_write(uc, data_base, data, sizeof(data)));
        events = 0;
        uint64_t cpu_start = now(CLOCK_THREAD_CPUTIME_ID);
        uint64_t start = now(CLOCK_MONOTONIC);
        if (step) {
            uint64_t pc = code_base;
            for (uint64_t i = 0; i < 6 * remaining; i++) {
                check(uc_emu_start(uc, pc, 0, 0, 1));
                pc = read_reg(uc, pc_reg, long_mode);
            }
        } else {
            check(uc_emu_start(uc, code_base, end, 0,
                               w == counted ? p.instructions : 0));
        }
        elapsed = now(CLOCK_MONOTONIC) - start;
        cpu_ns = now(CLOCK_THREAD_CPUTIME_ID) - cpu_start;
    }

    verify("pc", read_reg(uc, pc_reg, long_mode), end);
    verify("a", read_reg(uc, a_reg, wide), p.a);
    verify("d", read_reg(uc, d_reg, wide), p.d);
    verify("ebx", read_reg(uc, UC_X86_REG_EBX, false),
           w == stream ? loops % stream_words : 0);
    verify("ecx", read_reg(uc, UC_X86_REG_ECX, false), cold ? loops : 0);
    verify("sp", read_reg(uc, sp_reg, long_mode), stack_top);
    if (!cold) {
        /* Final dec ecx yields zero, preserving carry from the body. */
        verify("status", read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d4, 0x44);
    }
    check(uc_mem_read(uc, data_base, data, sizeof(data)));
    verify("ram mismatch", memcmp(data, p.expected, sizeof(data)) != 0, 0);
    verify("callbacks", events,
           w == traced       ? p.instructions
           : w == local_hook ? 2 * loops
                             : 0);
    check(uc_close(uc));
    printf("%d,%s,%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n", long_mode ? 64 : 32,
           names[w], p.instructions, elapsed, cpu_ns);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    bool matched = false;
    for (unsigned i = 0; i < workload_count; i++) {
        if (argc == 1 || (argc == 2 && !strcmp(argv[1], names[i]))) {
            run(UC_MODE_64, i);
            if (i != wide_integer && i != wide_memory) {
                run(UC_MODE_32, i);
            }
            matched = true;
        }
    }
    return matched ? EXIT_SUCCESS : EXIT_FAILURE;
}
