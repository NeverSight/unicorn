/* Modified by NeverD contributors, 2026-12-30: native register width. */
/* Original tests of the all-zero RISC-V halfword, NeverD contributors,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
#include "test_word.h"

/* 0x0000 is defined to be illegal. A block that begins with it is one of an
 * instruction of 2 bytes: hooks are told of it, and it goes when its code
 * changes. */
enum { Code = 0x10000, Size = 0x1000 };

static struct {
    unsigned count;
    uint64_t at;
    uint32_t size;
} told[2];

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    const size_t i = (size_t)user_data;

    told[i].count++;
    told[i].at = at;
    told[i].size = size;
}

static const uint64_t starts[] = {Code, Code + 0x10, Code + Size};

static void test_riscv_zero_halfword_hooks(void)
{
    for (unsigned i = 0; i < 2 * 3 * 2; i++) {
        const uint64_t start = starts[i / 4];
        const unsigned hooks = 1 + i / 2 % 2;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_RISCV, i % 2 ? UC_MODE_RISCV64 : UC_MODE_RISCV32,
                   &uc));
        OK(uc_mem_map(uc, Code, 2 * Size, UC_PROT_ALL));
        memset(told, 0, sizeof(told));
        for (size_t k = 0; k < hooks; k++) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, (void *)k, 1, 0));
        }
        uc_assert_err(UC_ERR_EXCEPTION,
                      uc_emu_start(uc, start, start + 4, 0, 0));
        for (size_t k = 0; k < hooks; k++) {
            TEST_CHECK(told[k].count == 1 && told[k].at == start &&
                       told[k].size == 2);
            TEST_MSG("riscv%d at %llx, hook %u of %u: %u calls, the last at "
                     "%llx of %u bytes",
                     i % 2 ? 64 : 32, (unsigned long long)start, (unsigned)k,
                     hooks, told[k].count, (unsigned long long)told[k].at,
                     told[k].size);
        }
        OK(uc_close(uc));
    }
}

static void test_riscv_zero_halfword_replaced(void)
{
    static const uint8_t increment[] = {0x13, 0x05, 0x15, 0x00};

    for (unsigned i = 0; i < 2 * 3 * 2; i++) {
        const uint64_t start = starts[i / 4];
        const bool by_host = i / 2 % 2;
        uint8_t *memory = calloc(2, Size);
        uint64_t count;
        uc_engine *uc;

        TEST_ASSERT(memory != NULL);
        OK(uc_open(UC_ARCH_RISCV, i % 2 ? UC_MODE_RISCV64 : UC_MODE_RISCV32,
                   &uc));
        OK(uc_mem_map_ptr(uc, Code, 2 * Size, UC_PROT_ALL, memory));
        uc_assert_err(UC_ERR_EXCEPTION,
                      uc_emu_start(uc, start, start + 4, 0, 0));
        if (by_host) {
            memcpy(memory + (start - Code), increment, sizeof(increment));
            OK(uc_ctl_flush_tb(uc));
        } else {
            OK(uc_mem_write(uc, start, increment, sizeof(increment)));
        }
        OK(uc_emu_start(uc, start, start + 4, 0, 0));
        count = read_word(uc, UC_RISCV_REG_A0);
        TEST_CHECK(count == 1);
        TEST_MSG("riscv%d at %llx, replaced by %s: a0 is %u", i % 2 ? 64 : 32,
                 (unsigned long long)start, by_host ? "the host" : "the API",
                 (unsigned)count);
        OK(uc_close(uc));
        free(memory);
    }
}

TEST_LIST = {
    {"test_riscv_zero_halfword_hooks", test_riscv_zero_halfword_hooks},
    {"test_riscv_zero_halfword_replaced", test_riscv_zero_halfword_replaced},
    {NULL, NULL}};
