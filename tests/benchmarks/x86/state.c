/* SPDX-License-Identifier: GPL-2.0-or-later
 * Measure a complete register import, observed x86-64 step and export.
 */
#define _POSIX_C_SOURCE 200809L
#include <unicorn/unicorn.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The first group is the integer-only frame. Each public register buffer
 * holds at most one XMM value, including padding for the x87 registers. */
static const int ids[] = {
    UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX,
    UC_X86_REG_RSP, UC_X86_REG_RBP, UC_X86_REG_RSI, UC_X86_REG_RDI,
    UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_R10, UC_X86_REG_R11,
    UC_X86_REG_R12, UC_X86_REG_R13, UC_X86_REG_R14, UC_X86_REG_R15,
    UC_X86_REG_RIP, UC_X86_REG_RFLAGS,
    UC_X86_REG_GS_BASE, UC_X86_REG_FS_BASE,
    UC_X86_REG_XMM0, UC_X86_REG_XMM1, UC_X86_REG_XMM2, UC_X86_REG_XMM3,
    UC_X86_REG_XMM4, UC_X86_REG_XMM5, UC_X86_REG_XMM6, UC_X86_REG_XMM7,
    UC_X86_REG_XMM8, UC_X86_REG_XMM9, UC_X86_REG_XMM10, UC_X86_REG_XMM11,
    UC_X86_REG_XMM12, UC_X86_REG_XMM13, UC_X86_REG_XMM14, UC_X86_REG_XMM15,
    UC_X86_REG_MXCSR, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FOP,
    UC_X86_REG_FIP, UC_X86_REG_FDP, UC_X86_REG_FP0, UC_X86_REG_FP1,
    UC_X86_REG_FP2, UC_X86_REG_FP3, UC_X86_REG_FP4, UC_X86_REG_FP5,
    UC_X86_REG_FP6, UC_X86_REG_FP7, UC_X86_REG_FPTAG,
};

enum {
    code_base = 0x100000,
    page_size = 4096,
    integer_count = 18,
    full_count = sizeof(ids) / sizeof(ids[0]),
    warmup = 32,
    iterations = 30000,
};

static const uint8_t code[] = {0x48, 0xff, 0xc0}; /* inc rax */
static const char *const names[] = {"gpr-step", "frame-step", "frame-batch"};

static void check(uc_err status)
{
    if (status != UC_ERR_OK) {
        fprintf(stderr, "%s\n", uc_strerror(status));
        exit(EXIT_FAILURE);
    }
}

static uint64_t now(clockid_t clock)
{
    struct timespec t;
    if (clock_gettime(clock, &t)) {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void observe(uc_engine *uc, uint64_t pc, uint32_t size, void *data)
{
    (void)uc;
    if (pc != code_base || size != sizeof(code)) {
        fprintf(stderr, "unexpected step at %" PRIx64 " of size %u\n", pc, size);
        exit(EXIT_FAILURE);
    }
    ++*(unsigned *)data;
}

static void run(unsigned workload)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t input[full_count][2] = {{0}}, output[full_count][2] = {{0}};
    void *src[full_count], *dst[full_count];
    const unsigned count = workload ? full_count : integer_count;
    unsigned calls = 0;
    check(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    check(uc_mem_map(uc, code_base, page_size, UC_PROT_ALL));
    check(uc_mem_write(uc, code_base, code, sizeof(code)));
    check(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, observe, &calls, 1, 0));
    for (unsigned i = 0; i < count; ++i) {
        src[i] = input[i];
        dst[i] = output[i];
        /* Preserve the configured FP controls. Use distinct integers and
         * vector lanes so a mismatched view cannot pass the state check. */
        check(uc_reg_read(uc, ids[i], src[i]));
        if (ids[i] == UC_X86_REG_RIP) {
            input[i][0] = code_base;
        } else if (ids[i] == UC_X86_REG_RFLAGS) {
            input[i][0] = 2;
        } else if (i < integer_count) {
            input[i][0] = UINT64_C(0x1234567800000001) + i;
        } else if (ids[i] >= UC_X86_REG_XMM0 && ids[i] <= UC_X86_REG_XMM15) {
            input[i][0] = UINT64_C(0xabcdefabc0000000) + i;
            input[i][1] = ~input[i][0];
        } else if (ids[i] >= UC_X86_REG_FP0 && ids[i] <= UC_X86_REG_FP7) {
            uint16_t exponent = 0x3fff;
            input[i][0] = UINT64_C(0x8000000000000000) + i;
            memcpy(&input[i][1], &exponent, sizeof(exponent));
        } else if (ids[i] == UC_X86_REG_FPTAG) {
            input[i][0] = 0; /* Eight finite normal values. */
        }
    }
    for (unsigned pass = 0; pass < 2; ++pass) {
        unsigned steps = pass ? iterations : warmup;
        calls = 0;
        uint64_t cpu = now(CLOCK_THREAD_CPUTIME_ID);
        uint64_t wall = now(CLOCK_MONOTONIC);
        for (unsigned n = 0; n < steps; ++n) {
            if (workload == 2) {
                check(uc_reg_write_batch(uc, ids, src, count));
            } else {
                for (unsigned i = 0; i < count; ++i) {
                    check(uc_reg_write(uc, ids[i], src[i]));
                }
            }
            check(uc_emu_start(uc, code_base, 0, 0, 1));
            if (workload == 2) {
                check(uc_reg_read_batch(uc, ids, dst, count));
            } else {
                for (unsigned i = 0; i < count; ++i) {
                    check(uc_reg_read(uc, ids[i], dst[i]));
                }
            }
        }
        wall = now(CLOCK_MONOTONIC) - wall;
        cpu = now(CLOCK_THREAD_CPUTIME_ID) - cpu;
        if (calls != steps) {
            fprintf(stderr, "expected %u blocks, got %u\n", steps, calls);
            exit(EXIT_FAILURE);
        }
        for (unsigned i = 0; i < count; ++i) {
            uint64_t expected = input[i][0];
            if (ids[i] == UC_X86_REG_RIP) {
                expected += sizeof(code);
            } else if (ids[i] == UC_X86_REG_RAX) {
                ++expected;
            }
            if (output[i][0] != expected || output[i][1] != input[i][1]) {
                fprintf(stderr, "unexpected result for register %d\n", ids[i]);
                exit(EXIT_FAILURE);
            }
        }
        if (pass) {
            printf("64,%s,%u,%" PRIu64 ",%" PRIu64 "\n", names[workload],
                   steps, wall, cpu);
        }
    }
    check(uc_close(uc));
}

int main(int argc, char **argv)
{
    int matched = 0;
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (argc == 2 && !strcmp(argv[1], "--list")) {
            printf("%s,64\n", names[i]);
        } else if (argc == 1 || (argc == 2 && !strcmp(argv[1], names[i]))) {
            run(i);
        } else {
            continue;
        }
        matched = 1;
    }
    return matched ? EXIT_SUCCESS : EXIT_FAILURE;
}
