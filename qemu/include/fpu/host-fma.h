/*
 * The host's fused multiply-add: a * b + c, rounded once.
 *
 * It is the instruction, or nothing. What a C library computes without one
 * need not be right: the runtime of Visual C++ rounds the product of most
 * operands and then the sum, and that of MinGW rounds to the 64 bits of the
 * x87 first.
 *
 * Original file, NeverD contributors, 2026-12-27.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef FPU_HOST_FMA_H
#define FPU_HOST_FMA_H

#if defined(CONFIG_CPUID_H) && (defined(__x86_64__) || defined(__i386__))
#include "qemu/cpuid.h"
#include <immintrin.h>

static inline bool host_has_fma(void)
{
    const unsigned needed = bit_FMA | bit_OSXSAVE | bit_AVX;
    unsigned a = 0, c = 0;

#ifdef _MSC_VER
    int info[4];

    __cpuid(info, 1);
    c = info[2];
#else
    unsigned b, d;

    if (!__get_cpuid(1, &a, &b, &c, &d)) {
        return false;
    }
#endif
    if ((c & needed) != needed) {
        return false;
    }
    /* The system has to keep the registers in the form that the instruction
     * leaves. */
#ifdef _MSC_VER
    a = (unsigned)_xgetbv(0);
#else
    /* xgetbv, which older assemblers do not know */
    asm(".byte 0x0f, 0x01, 0xd0" : "=a"(a), "=d"(d) : "c"(0));
#endif
    return (a & 6) == 6;
}

#if defined(_MSC_VER) && !defined(__clang__)
static inline float host_fmaf(float a, float b, float c)
{
    return _mm_cvtss_f32(
        _mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
}

static inline double host_fma(double a, double b, double c)
{
    return _mm_cvtsd_f64(
        _mm_fmadd_sd(_mm_set_sd(a), _mm_set_sd(b), _mm_set_sd(c)));
}
#else
static inline float host_fmaf(float a, float b, float c)
{
    __asm__("vfmadd213ss %2, %1, %0" : "+x"(a) : "x"(b), "x"(c));
    return a;
}

static inline double host_fma(double a, double b, double c)
{
    __asm__("vfmadd213sd %2, %1, %0" : "+x"(a) : "x"(b), "x"(c));
    return a;
}
#endif
#elif (defined(__FP_FAST_FMA) && defined(__FP_FAST_FMAF)) ||                   \
    defined(__powerpc64__) || defined(__s390x__) ||                            \
    (defined(__riscv_flen) && __riscv_flen >= 64)
/* The compiler has instructions for these. Clang defines the first two macros
 * for ARM64 only. */
static inline bool host_has_fma(void)
{
    return true;
}

static inline float host_fmaf(float a, float b, float c)
{
    return __builtin_fmaf(a, b, c);
}

static inline double host_fma(double a, double b, double c)
{
    return __builtin_fma(a, b, c);
}
#elif defined(_M_ARM64)
#include <arm64_neon.h>

static inline bool host_has_fma(void)
{
    return true;
}

static inline float host_fmaf(float a, float b, float c)
{
    return vget_lane_f32(vfma_f32(vdup_n_f32(c), vdup_n_f32(a), vdup_n_f32(b)),
                         0);
}

static inline double host_fma(double a, double b, double c)
{
    return vget_lane_f64(vfma_f64(vdup_n_f64(c), vdup_n_f64(a), vdup_n_f64(b)),
                         0);
}
#else
static inline bool host_has_fma(void)
{
    return false;
}

static inline float host_fmaf(float a, float b, float c)
{
    abort();
}

static inline double host_fma(double a, double b, double c)
{
    abort();
}
#endif

#endif
