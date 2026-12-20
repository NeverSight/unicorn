/* SPDX-License-Identifier: GPL-2.0-or-later
 * Shared clocks, guest access and validation for the x86 benchmarks.
 */
#ifndef UNICORN_BENCH_X86_H
#define UNICORN_BENCH_X86_H

#include <unicorn/unicorn.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static inline void check(uc_err err)
{
    if (err != UC_ERR_OK) {
        fprintf(stderr, "%s\n", uc_strerror(err));
        exit(EXIT_FAILURE);
    }
}

static inline uint64_t now(clockid_t clock)
{
    struct timespec ts;
    if (clock_gettime(clock, &ts)) {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static inline void verify(const char *field, uint64_t actual, uint64_t expected)
{
    if (actual != expected) {
        fprintf(stderr, "%s = 0x%" PRIx64 ", expected 0x%" PRIx64 "\n", field,
                actual, expected);
        exit(EXIT_FAILURE);
    }
}

static inline uint64_t read_reg(uc_engine *uc, int reg, bool wide)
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

static inline void write_reg(uc_engine *uc, int reg, uint64_t value, bool wide)
{
    uint32_t low = (uint32_t)value;
    check(wide ? uc_reg_write(uc, reg, &value) : uc_reg_write(uc, reg, &low));
}

static inline void put_le(uint8_t *bytes, uint64_t value, unsigned width)
{
    for (unsigned i = 0; i < width; i++) {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
}

#endif
