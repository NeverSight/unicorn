/*
 * The modes of the host's floating-point unit while a guest runs.
 *
 * Helpers and translated code let that unit compute for the guest where its
 * results are the guest's: rounding to nearest, with denormal numbers, and
 * without a signal at an exception. A program that runs an engine can have
 * asked for something else in its thread.
 *
 * Original file, NeverD contributors, 2026-12-27.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef FPU_HOST_MODES_H
#define FPU_HOST_MODES_H

#if defined(__SSE__) || defined(_M_X64) ||                                     \
    (defined(_M_IX86_FP) && _M_IX86_FP > 0)
#include <xmmintrin.h>

typedef uint32_t HostFloatModes;

/* MXCSR as a program finds it, and its exception flags */
#define HOST_FLOAT_DEFAULT 0x1f80
#define HOST_FLOAT_FLAGS 0x3f

static inline HostFloatModes host_float_get(void)
{
    return _mm_getcsr();
}

static inline void host_float_set(HostFloatModes modes)
{
    _mm_setcsr(modes);
}
#elif defined(__aarch64__) || defined(_M_ARM64)
typedef uint64_t HostFloatModes;

/* FPCR; the flags are in FPSR */
#define HOST_FLOAT_DEFAULT 0
#define HOST_FLOAT_FLAGS 0

static inline HostFloatModes host_float_get(void)
{
#ifdef __aarch64__
    HostFloatModes modes;

    asm volatile("mrs %0, fpcr" : "=r"(modes));
    return modes;
#else
    return _ReadStatusReg(ARM64_FPCR);
#endif
}

static inline void host_float_set(HostFloatModes modes)
{
#ifdef __aarch64__
    asm volatile("msr fpcr, %0" : : "r"(modes));
#else
    _WriteStatusReg(ARM64_FPCR, modes);
#endif
}
#else
#include <fenv.h>

typedef int HostFloatModes;

/* The rounding is what every C library knows. */
#define HOST_FLOAT_DEFAULT FE_TONEAREST
#define HOST_FLOAT_FLAGS 0

static inline HostFloatModes host_float_get(void)
{
    return fegetround();
}

static inline void host_float_set(HostFloatModes modes)
{
    fesetround(modes);
}
#endif

static inline bool host_float_changed(HostFloatModes modes)
{
    return (modes ^ HOST_FLOAT_DEFAULT) & ~(HostFloatModes)HOST_FLOAT_FLAGS;
}

/* Begins a run. The result is for its end. */
static inline HostFloatModes host_float_begin(void)
{
    const HostFloatModes modes = host_float_get();

    if (unlikely(host_float_changed(modes))) {
        host_float_set(HOST_FLOAT_DEFAULT);
    }
    return modes;
}

static inline void host_float_end(HostFloatModes modes)
{
    if (unlikely(host_float_changed(modes))) {
        host_float_set(modes);
    }
}

#endif
