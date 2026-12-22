/* Original block instruction count regression, NeverD contributors,
 * 2026-12-22. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* UC_HOOK_BLOCK_ICOUNT reports each block with its instruction count on
 * every path that reports blocks: translated code, counted runs, a block
 * cut short by the count, and single steps. */
#define CODE 0x1000
#define SECOND (CODE + 5)
#define END (CODE + 7)

/* inc eax three times, jmp to the next instruction, then inc ebx twice:
 * a first block of 4 instructions in 5 bytes and a second of 2 in 2. */
static const uint8_t code[] = {0x40, 0x40, 0x40, 0xeb, 0x00, 0x43, 0x43};

typedef struct {
    int count;
    uint64_t address[8];
    uint32_t size[8];
    uint64_t stop_at;
} blocks;

static void on_block(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    blocks *seen = user_data;

    if (seen->count < 8) {
        seen->address[seen->count] = address;
        seen->size[seen->count] = size;
    }
    seen->count++;
    if (address == seen->stop_at) {
        OK(uc_emu_stop(uc));
    }
}

static uc_engine *open_code(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, CODE, code, sizeof(code)));
    return uc;
}

static void check_blocks(const blocks *seen, int count, const uint64_t *address,
                         const uint32_t *size)
{
    TEST_CHECK(seen->count == count);
    TEST_MSG("%d blocks, expected %d", seen->count, count);
    for (int i = 0; i < count && i < seen->count; i++) {
        TEST_CHECK(seen->address[i] == address[i] && seen->size[i] == size[i]);
        TEST_MSG("block %d at %#llx size %u, expected %#llx size %u", i,
                 (unsigned long long)seen->address[i], seen->size[i],
                 (unsigned long long)address[i], size[i]);
    }
}

static void check_registers(uc_engine *uc, uint32_t eax, uint32_t ebx)
{
    uint32_t value;

    OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
    TEST_CHECK(value == eax);
    TEST_MSG("eax %u, expected %u", value, eax);
    OK(uc_reg_read(uc, UC_X86_REG_EBX, &value));
    TEST_CHECK(value == ebx);
    TEST_MSG("ebx %u, expected %u", value, ebx);
}

/* Run the code from the start with an instruction count, 0 for none. */
static void run_counted(size_t count, int expected, const uint64_t *address,
                        const uint32_t *size, uint32_t eax, uint32_t ebx)
{
    blocks seen = {0};
    uc_engine *uc = open_code();
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK_ICOUNT, on_block, &seen, 1, 0));
    OK(uc_emu_start(uc, CODE, END, 0, count));
    check_blocks(&seen, expected, address, size);
    check_registers(uc, eax, ebx);
    OK(uc_close(uc));
}

static void test_block_icount_translated(void)
{
    const uint64_t address[] = {CODE, SECOND};
    const uint32_t size[] = {4, 2};

    run_counted(0, 2, address, size, 3, 2);
}

static void test_block_icount_counted(void)
{
    const uint64_t address[] = {CODE, SECOND};
    const uint32_t size[] = {4, 2};

    run_counted(6, 2, address, size, 3, 2);
}

/* A count beyond the end: the halt at the end is not an instruction. */
static void test_block_icount_counted_past_end(void)
{
    const uint64_t address[] = {CODE, SECOND};
    const uint32_t size[] = {4, 2};

    run_counted(100, 2, address, size, 3, 2);
}

/* The count ends inside the second block, which runs as a block of one. */
static void test_block_icount_cut_by_count(void)
{
    const uint64_t address[] = {CODE, SECOND};
    const uint32_t size[] = {4, 1};

    run_counted(5, 2, address, size, 3, 1);
}

static void test_block_icount_single_steps(void)
{
    const uint64_t starts[] = {CODE, CODE + 1, CODE + 2, CODE + 3, SECOND,
                               SECOND + 1};
    const uint32_t ones[] = {1, 1, 1, 1, 1, 1};
    blocks seen = {0};
    uc_engine *uc = open_code();
    uc_hook hook;
    uint32_t pc = CODE;

    OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK_ICOUNT, on_block, &seen, 1, 0));
    for (int i = 0; i < 6; i++) {
        TEST_CHECK(pc == starts[i]);
        TEST_MSG("step %d at %#x", i, pc);
        OK(uc_emu_start(uc, pc, END, 0, 1));
        OK(uc_reg_read(uc, UC_X86_REG_EIP, &pc));
    }
    TEST_CHECK(pc == END);
    check_blocks(&seen, 6, starts, ones);
    check_registers(uc, 3, 2);
    OK(uc_close(uc));
}

/* A hook added after the code was translated sees the cached blocks. */
static void test_block_icount_added_after_translation(void)
{
    const uint64_t address[] = {CODE, SECOND};
    const uint32_t size[] = {4, 2};
    blocks seen = {0};
    uc_engine *uc = open_code();
    uc_hook hook;
    uint32_t zero = 0;

    OK(uc_emu_start(uc, CODE, END, 0, 0));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
    OK(uc_reg_write(uc, UC_X86_REG_EBX, &zero));
    OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK_ICOUNT, on_block, &seen, 1, 0));
    OK(uc_emu_start(uc, CODE, END, 0, 0));
    check_blocks(&seen, 2, address, size);
    check_registers(uc, 3, 2);
    OK(uc_close(uc));
}

/* Counted runs pick the helper that reports instruction counts when they
 * translate a block. Adding the hook after a counted run translated the
 * blocks must still report them, and deleting it must stop the reports. */
static void test_block_icount_counted_hook_changes(void)
{
    const uint64_t address[] = {CODE, SECOND};
    const uint32_t size[] = {4, 2};
    blocks seen = {0};
    uc_engine *uc = open_code();
    uc_hook hook;
    uint32_t zero = 0;

    OK(uc_emu_start(uc, CODE, END, 0, 6));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
    OK(uc_reg_write(uc, UC_X86_REG_EBX, &zero));
    OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK_ICOUNT, on_block, &seen, 1, 0));
    OK(uc_emu_start(uc, CODE, END, 0, 6));
    check_blocks(&seen, 2, address, size);
    check_registers(uc, 3, 2);

    OK(uc_hook_del(uc, hook));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
    OK(uc_reg_write(uc, UC_X86_REG_EBX, &zero));
    OK(uc_emu_start(uc, CODE, END, 0, 6));
    TEST_CHECK(seen.count == 2);
    TEST_MSG("%d blocks after the hook was deleted", seen.count);
    check_registers(uc, 3, 2);
    OK(uc_close(uc));
}

/* A callback that stops the run stops it before its block, counted or
 * not. */
static void test_block_icount_stop(void)
{
    const uint64_t address[] = {CODE, SECOND};
    const uint32_t size[] = {4, 2};

    for (size_t count = 0; count <= 6; count += 6) {
        blocks seen = {0};
        uc_engine *uc = open_code();
        uc_hook hook;
        uint32_t pc;

        seen.stop_at = SECOND;
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK_ICOUNT, on_block, &seen, 1,
                       0));
        OK(uc_emu_start(uc, CODE, END, 0, count));
        check_blocks(&seen, 2, address, size);
        check_registers(uc, 3, 0);
        OK(uc_reg_read(uc, UC_X86_REG_EIP, &pc));
        TEST_CHECK(pc == SECOND);
        TEST_MSG("count %zu: stopped at %#x", count, pc);
        OK(uc_close(uc));
    }
}

/* Block and instruction count hooks may watch different ranges. */
static void test_block_icount_beside_block_hook(void)
{
    const uint64_t first[] = {CODE};
    const uint32_t first_size[] = {5};
    const uint64_t second[] = {SECOND};
    const uint32_t second_count[] = {2};
    blocks sizes = {0}, counts = {0};
    uc_engine *uc = open_code();
    uc_hook block, icount;

    OK(uc_hook_add(uc, &block, UC_HOOK_BLOCK, on_block, &sizes, CODE,
                   SECOND - 1));
    OK(uc_hook_add(uc, &icount, UC_HOOK_BLOCK_ICOUNT, on_block, &counts,
                   SECOND, END - 1));
    uc_assert_err(UC_ERR_HOOK_EXIST,
                  uc_hook_add(uc, &block, UC_HOOK_BLOCK, on_block, &sizes,
                              SECOND, SECOND));
    OK(uc_emu_start(uc, CODE, END, 0, 0));
    check_blocks(&sizes, 1, first, first_size);
    check_blocks(&counts, 1, second, second_count);
    OK(uc_close(uc));
}

TEST_LIST = {
    {"test_block_icount_translated", test_block_icount_translated},
    {"test_block_icount_counted", test_block_icount_counted},
    {"test_block_icount_counted_past_end", test_block_icount_counted_past_end},
    {"test_block_icount_cut_by_count", test_block_icount_cut_by_count},
    {"test_block_icount_single_steps", test_block_icount_single_steps},
    {"test_block_icount_added_after_translation",
     test_block_icount_added_after_translation},
    {"test_block_icount_counted_hook_changes",
     test_block_icount_counted_hook_changes},
    {"test_block_icount_stop", test_block_icount_stop},
    {"test_block_icount_beside_block_hook",
     test_block_icount_beside_block_hook},
    {NULL, NULL}};
