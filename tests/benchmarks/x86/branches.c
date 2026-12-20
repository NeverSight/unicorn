/* SPDX-License-Identifier: GPL-2.0-or-later
 * Branch throughput as the number of guest targets changes.
 */
#define _POSIX_C_SOURCE 200809L
#include "bench.h"

#include <string.h>

enum {
    code_base = 0x100000,
    page_size = 4096,
    slot_size = 23,
    short_trips = 1 << 19,
    long_trips = 1 << 24,
    tail_trips = 37
};

enum workload {
    indirect, alternating, countdown, sum, spaced, dispatch, scattered,
    workload_count
};

static const char *const names[] = {"indirect", "alternating", "countdown",
                                    "sum", "spaced", "dispatch",
                                    "scattered"};
static const unsigned sizes[] = {1, 8, 64, 256, 1024};

static void emit_indirect(uint8_t *code, uint32_t target, bool vary, bool wide)
{
    /* MOV EBX,next / INC EAX / DEC ECX / CMOVZ EBX,EDX / JMP EBX. */
    unsigned n = 0;
    code[n++] = 0xbb;
    put_le(code + n, target, 4);
    n += 4;
    code[n++] = 0xff;
    code[n++] = 0xc0;
    if (vary && !wide) {
        /* SUB changes carry, which the next INC must preserve. */
        code[n++] = 0x83;
        code[n++] = 0xe9;
        code[n++] = 1;
    } else {
        if (vary) {
            code[n++] = 0x48; /* DEC RCX */
        }
        code[n++] = 0xff;
        code[n++] = 0xc9;
    }
    code[n++] = 0x0f;
    code[n++] = 0x44;
    code[n++] = 0xda;
    code[n++] = 0xff;
    code[n++] = 0xe3;
}

static void emit_conditional(uint8_t *code, uint32_t pc, uint32_t target,
                             uint32_t stop, bool dependent)
{
    /* INC EAX or ADD EAX,ECX / DEC ECX / JNZ next / JMP stop. */
    code[0] = dependent ? 0x01 : 0xff;
    code[1] = dependent ? 0xc8 : 0xc0;
    code[2] = 0xff;
    code[3] = 0xc9;
    code[4] = 0x0f;
    code[5] = 0x85;
    put_le(code + 6, target - (pc + 10), 4);
    code[10] = 0xe9;
    put_le(code + 11, stop - (pc + 15), 4);
}

static void emit_dispatched(uint8_t *code, uint32_t pc, uint32_t target,
                            uint32_t addend)
{
    /* ADD EAX,addend / MOV EBX,next / DEC ECX / CMOVZ EBX,EDX / JMP to the
     * shared JMP EBX at the start of the code. */
    code[0] = 0x05;
    put_le(code + 1, addend, 4);
    code[5] = 0xbb;
    put_le(code + 6, target, 4);
    code[10] = 0xff;
    code[11] = 0xc9;
    code[12] = 0x0f;
    code[13] = 0x44;
    code[14] = 0xda;
    code[15] = 0xe9;
    put_le(code + 16, code_base - (pc + 20), 4);
}

static void run(enum workload kind, unsigned sites, const char *name,
                uc_mode mode)
{
    bool wide = mode == UC_MODE_64;
    bool shared = kind == dispatch || kind == scattered;
    bool jump = kind == indirect || kind == alternating || kind == spaced ||
                shared;
    unsigned stride =
        slot_size + (kind == spaced || kind == scattered ? page_size : 0);
    unsigned first = code_base + (shared ? slot_size : 0);
    unsigned stop = first + stride * sites;
    unsigned count = (jump ? short_trips : long_trips) + tail_trips;
    size_t size = stop - code_base;
    uint8_t *code = malloc(size);
    uc_engine *uc;
    if (!code) {
        exit(EXIT_FAILURE);
    }
    memset(code, 0xcc, size);
    if (shared) {
        code[0] = 0xff; /* JMP EBX */
        code[1] = 0xe3;
    }
    for (unsigned i = 0; i < sites; ++i) {
        uint32_t pc = first + stride * i;
        uint32_t next = first + stride * ((i + 1) % sites);
        if (shared) {
            emit_dispatched(code + (pc - code_base), pc, next, i + 1);
        } else if (jump) {
            emit_indirect(code + stride * i, next,
                          kind == alternating && (i & 1), wide);
        } else {
            emit_conditional(code + stride * i, code_base + stride * i, next,
                             stop, kind == sum);
        }
    }
    check(uc_open(UC_ARCH_X86, mode, &uc));
    check(uc_mem_map(uc, code_base,
                     (size + page_size) & ~(size_t)(page_size - 1),
                     UC_PROT_ALL));
    check(uc_mem_write(uc, code_base, code, size));
    free(code);

    /* Cover the complete ring twice and the same partial final pass
     * before timing. Validate the warmup independently. */
    for (unsigned i = 0; i < 2; ++i) {
        unsigned trips = i ? count : 2 * sites + tail_trips;
        unsigned rest = trips % sites;
        uint32_t expected =
            kind == sum ? (uint64_t)trips * (trips + 1) / 2 :
            shared ? (uint64_t)trips / sites * sites * (sites + 1) / 2 +
                         rest * (rest + 1) / 2 :
            trips;
        write_reg(uc, UC_X86_REG_EAX, 0, false);
        write_reg(uc, UC_X86_REG_EBX, shared ? first : 0, false);
        write_reg(uc, UC_X86_REG_ECX, trips, false);
        write_reg(uc, UC_X86_REG_EDX, stop, false);
        write_reg(uc, UC_X86_REG_EFLAGS, 2, false);
        uint64_t cpu = now(CLOCK_THREAD_CPUTIME_ID);
        uint64_t wall = now(CLOCK_MONOTONIC);
        check(uc_emu_start(uc, code_base, stop, 0, 0));
        wall = now(CLOCK_MONOTONIC) - wall;
        cpu = now(CLOCK_THREAD_CPUTIME_ID) - cpu;
        verify("PC", read_reg(uc, wide ? UC_X86_REG_RIP : UC_X86_REG_EIP, wide),
               stop);
        verify("EAX", read_reg(uc, UC_X86_REG_EAX, false), expected);
        verify("EBX", read_reg(uc, UC_X86_REG_EBX, false), jump ? stop : 0);
        verify("ECX", read_reg(uc, UC_X86_REG_ECX, false), 0);
        verify("EDX", read_reg(uc, UC_X86_REG_EDX, false), stop);
        verify("flags", read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5, 0x44);
        if (i) {
            unsigned insns = shared ? count * 6 + 1 :
                             jump ? count * 5 : count * 3 + 1;
            printf("%u,%s,%u,%" PRIu64 ",%" PRIu64 "\n", wide ? 64 : 32, name,
                   insns, wall, cpu);
        }
    }
    check(uc_close(uc));
}

int main(int argc, char **argv)
{
    bool list = argc == 2 && !strcmp(argv[1], "--list");
    bool run64 = argc < 3 || (argc == 3 && !strcmp(argv[2], "64"));
    bool run32 = argc < 3 || (argc == 3 && !strcmp(argv[2], "32"));
    bool matched = false;

    for (unsigned kind = 0; kind < workload_count; ++kind) {
        for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
            char name[48];
            if ((kind == alternating || kind == spaced || kind == scattered) &&
                sizes[i] == 1) {
                continue;
            }
            snprintf(name, sizeof(name), "%s-%u", names[kind], sizes[i]);
            if (list) {
                printf("%s,64,32\n", name);
                matched = true;
            } else if (argc == 1 || !strcmp(argv[1], name)) {
                if (run64) {
                    run(kind, sizes[i], name, UC_MODE_64);
                    matched = true;
                }
                if (run32) {
                    run(kind, sizes[i], name, UC_MODE_32);
                    matched = true;
                }
            }
        }
    }
    if (!matched) {
        fprintf(stderr, "usage: %s [--list | workload [32 | 64]]\n", argv[0]);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
