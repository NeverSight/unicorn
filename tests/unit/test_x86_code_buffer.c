/* SPDX-License-Identifier: GPL-2.0-or-later
 * Check first translation, allocation failure and retry on Linux.
 * Copyright (c) 2026 NeverD contributors
 */
#include "unicorn_test.h"

#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>

enum {
    Code = 0x10000,
    Page = 4096,
    InitialSize = 4u << 20,
    ExecuteSize = 6u << 20,
    ReuseSize = 10u << 20,
    OtherSize = 12u << 20,
    LaterSize = 8u << 20,
    Increment = 3,
    Steps = 32,
};

static unsigned attempts;
static bool refuse;
static size_t expected_size = InitialSize;

extern void *__real_mmap(void *, size_t, int, int, int, off_t);

void *__wrap_mmap(void *addr, size_t size, int prot, int flags, int fd,
                  off_t offset)
{
    if (prot & PROT_EXEC) {
        __atomic_add_fetch(&attempts, 1, __ATOMIC_RELAXED);
        TEST_CHECK(size == expected_size);
        if (refuse) {
            errno = ENOMEM;
            return MAP_FAILED;
        }
    }
    return __real_mmap(addr, size, prot, flags, fd, offset);
}

/* Both names use the same offset type on 64-bit Linux. */
void *__wrap_mmap64(void *addr, size_t size, int prot, int flags, int fd,
                    off_t offset)
{
    return __wrap_mmap(addr, size, prot, flags, fd, offset);
}

static uc_engine *prepare(uc_mode mode, uint32_t size)
{
    const uint8_t code[] = {
        0x83, 0xc0, 1, 0x83, 0xc0, 2, /* add eax,1; add eax,2 */
        0x2e, 0x0f, 0xc8, 0xeb, 0     /* prefixed bswap eax; jmp +0 */
    };
    uc_engine *uc;
    uint32_t bytes, eax = 0;

    attempts = 0;
    refuse = false;
    expected_size = size;
    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_ctl_set_tcg_buffer_size(uc, size));
    OK(uc_ctl_get_tcg_buffer_size(uc, &bytes));
    TEST_CHECK(bytes == size);
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_emu_start(uc, Code, Code + 3, 0, 1));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 1);
    OK(uc_ctl_flush_tb(uc));
    TEST_CHECK(attempts == 0);
    return uc;
}

static void test_scalar_only(void)
{
    uc_engine *uc = prepare(UC_MODE_64, InitialSize);
    uint32_t eax;

    /* An optional native compilation failure must leave the prefix usable. */
    refuse = true;
    for (unsigned i = 0; i < Steps; ++i) {
        OK(uc_emu_start(uc, Code, Code + 6, 0, 2));
    }
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 1 + Steps * Increment);
    OK(uc_close(uc));
}

static void test_retry(bool request)
{
    /* Distinct sizes keep a buffer released by one case from satisfying
     * the other when every case runs in one process. */
    uint32_t size = request ? InitialSize : ExecuteSize;
    uc_engine *uc = prepare(request ? UC_MODE_32 : UC_MODE_64, size);
    uc_tb tb;
    uint32_t bytes, eax;
    uint64_t rip;

    /* A control write after initialization never resizes a live engine. */
    OK(uc_ctl_set_tcg_buffer_size(uc, LaterSize));
    refuse = true;
    if (request) {
        uc_assert_err(UC_ERR_NOMEM, uc_ctl_request_cache(uc, Code + 6, &tb));
    } else {
        uc_assert_err(UC_ERR_NOMEM, uc_emu_start(uc, Code + 6, Code + 11, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_RIP, &rip));
        TEST_CHECK(rip == Code + 6);
    }
    TEST_CHECK(attempts == 1);
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 1);
    OK(uc_ctl_flush_tb(uc));
    refuse = false;
    if (request) {
        OK(uc_ctl_request_cache(uc, Code + 6, &tb));
        TEST_CHECK(tb.pc == Code + 6 && tb.size == 5);
    }
    OK(uc_emu_start(uc, Code + 6, Code + 11, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == (1u << 24));
    OK(uc_ctl_get_tcg_buffer_size(uc, &bytes));
    TEST_CHECK(bytes == LaterSize);
    TEST_CHECK(attempts == 2);
    OK(uc_close(uc));
}

/* One translated block per 16-byte slot: prefixed bswap eax, then a jump
 * to the next slot. The last slot jumps to the exit at the region end. */
enum { Slot = 16, Slots = 8192, Region = Slot * Slots };

static void fill_slots(uint8_t *code)
{
    for (unsigned i = 0; i < Slots; ++i) {
        uint8_t *p = code + i * Slot;
        memset(p, 0xcc, Slot);
        p[0] = 0x2e; /* cs: bswap eax */
        p[1] = 0x0f;
        p[2] = 0xc8;
        p[3] = 0xeb; /* jmp next slot */
        p[4] = Slot - 5;
    }
}

/* Open an engine with a code buffer of the given size, translate one block
 * or every slot, check the result and optionally flush before closing. */
static void lifetime(uc_mode mode, uint32_t size, const uint8_t *code,
                     unsigned blocks, bool flush)
{
    uc_engine *uc;
    uint32_t eax = 0x11223344;

    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_ctl_set_tcg_buffer_size(uc, size));
    OK(uc_mem_map(uc, Code, Region, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, Region));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
    for (unsigned i = 1; i < blocks; ++i) {
        uc_tb tb;
        OK(uc_ctl_request_cache(uc, Code + i * Slot, &tb));
    }
    /* Run two slots: two byte swaps restore the value. */
    OK(uc_emu_start(uc, Code, Code + 2 * Slot, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 0x11223344);
    if (flush) {
        OK(uc_ctl_flush_tb(uc));
    }
    OK(uc_close(uc));
}

/* A closed engine leaves its code buffer for the next engine of the same
 * size. The buffer may hold a flushed cache or more than the resident
 * limit of code; a different size still maps a buffer of its own. */
static void test_reuse(void)
{
    static uint8_t code[Region];

    fill_slots(code);
    refuse = false;
    expected_size = ReuseSize;
    attempts = 0;
    lifetime(UC_MODE_64, ReuseSize, code, 1, false);
    TEST_CHECK(attempts <= 1);
    for (unsigned i = 0; i < 6; ++i) {
        attempts = 0;
        /* Large rounds generate well over a mebibyte of host code. */
        lifetime(i & 1 ? UC_MODE_32 : UC_MODE_64, ReuseSize, code,
                 i % 3 == 2 ? Slots : 1, i % 3 == 1);
        TEST_CHECK(attempts == 0);
        TEST_MSG("round %u mapped %u new buffers", i, attempts);
    }
    expected_size = OtherSize;
    attempts = 0;
    lifetime(UC_MODE_64, OtherSize, code, 1, false);
    TEST_CHECK(attempts == 1);
    expected_size = ReuseSize;
    attempts = 0;
    lifetime(UC_MODE_64, ReuseSize, code, 1, false);
    TEST_CHECK(attempts <= 1);
}

static void *concurrent_lifetimes(void *arg)
{
    const uint8_t *code = arg;
    for (unsigned i = 0; i < 16; ++i) {
        lifetime(i & 1 ? UC_MODE_32 : UC_MODE_64, ReuseSize, code, 1,
                 i % 4 == 3);
    }
    return NULL;
}

/* Engines on different threads open and close at the same time. */
static void test_concurrent_reuse(void)
{
    static uint8_t code[Region];
    pthread_t threads[8];

    fill_slots(code);
    refuse = false;
    expected_size = ReuseSize;
    for (unsigned i = 0; i < 8; ++i) {
        TEST_CHECK(pthread_create(&threads[i], NULL, concurrent_lifetimes,
                                  code) == 0);
    }
    for (unsigned i = 0; i < 8; ++i) {
        TEST_CHECK(pthread_join(threads[i], NULL) == 0);
    }
}

static void test_request(void)
{
    test_retry(true);
}

static void test_execute(void)
{
    test_retry(false);
}

TEST_LIST = {
    {"scalar_only", test_scalar_only},
    {"request", test_request},
    {"execute", test_execute},
    {"reuse", test_reuse},
    {"concurrent_reuse", test_concurrent_reuse},
    {NULL, NULL},
};
