/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original MIPS callback state regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

/* A memory or TLB fill callback on an access in a branch delay slot sees
 * the instruction's state, but the block goes on with its own: the branch
 * target, itself a branch, is not taken for a branch in a delay slot,
 * which would raise a reserved instruction exception. */
#define CODE 0x10000
#define DATA 0x20000
#define END (CODE + 0x34)

static const uint32_t load_in_slot[] = {
    0x3c090002, /* lui t1, 2 */
    0x10000006, /* beq zero, zero, CODE + 0x20 */
    0x8d280000, /* lw t0, 0(t1): delay slot */
    0,          0,          0, 0, 0,
    0x10000003, /* CODE + 0x20: b CODE + 0x30 */
    0,          /* nop: delay slot */
    0,          0,
    0x24020042, /* CODE + 0x30: addiu v0, zero, 0x42 */
    0,
};

static const uint32_t store_in_slot[] = {
    0x3c090002, /* lui t1, 2 */
    0x10000006, /* beq zero, zero, CODE + 0x20 */
    0xad290000, /* sw t1, 0(t1): delay slot */
    0,          0,          0, 0, 0,
    0x10000003, /* CODE + 0x20: b CODE + 0x30 */
    0,          /* nop: delay slot */
    0,          0,
    0x24020042, /* CODE + 0x30: addiu v0, zero, 0x42 */
    0,
};

typedef struct {
    int accesses;
    int interrupts;
} seen;

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    ((seen *)user_data)->accesses++;
}

static bool on_fill(uc_engine *uc, uint64_t address, uc_mem_type type,
                    uc_tlb_entry *result, void *user_data)
{
    ((seen *)user_data)->accesses++;
    result->paddr = address;
    result->perms = UC_PROT_ALL;
    return true;
}

static void on_interrupt(uc_engine *uc, uint32_t vector, void *user_data)
{
    ((seen *)user_data)->interrupts++;
    OK(uc_emu_stop(uc));
}

static uc_engine *open_code(const uint32_t *code, size_t size, seen *s,
                            bool virtual_tlb)
{
    const uint32_t word = 0xa5a5a5a5;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
    if (virtual_tlb) {
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    }
    OK(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, DATA, 0x1000, UC_PROT_ALL));
    guest_write_le_words(uc, CODE, code, size / sizeof(*code));
    guest_write_le32(uc, DATA, word);
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, s, 1, 0));
    return uc;
}

static void check_run(uc_engine *uc, const seen *s, int accesses)
{
    uint32_t v0 = 0, pc = 0;

    OK(uc_emu_start(uc, CODE, END, 0, 0));
    OK(uc_reg_read(uc, UC_MIPS_REG_V0, &v0));
    OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
    TEST_CHECK(s->interrupts == 0);
    TEST_MSG("%d exceptions", s->interrupts);
    TEST_CHECK(v0 == 0x42 && pc == END);
    TEST_MSG("v0 %#x, pc %#x", v0, pc);
    TEST_CHECK(s->accesses >= accesses);
    TEST_MSG("%d callbacks", s->accesses);
}

static void test_read_hook_in_delay_slot(void)
{
    seen s = {0, 0};
    uc_engine *uc = open_code(load_in_slot, sizeof(load_in_slot), &s, false);
    uc_hook hook;
    uint32_t t0 = 0;

    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, on_access, &s, DATA,
                   DATA + 0xfff));
    check_run(uc, &s, 1);
    OK(uc_reg_read(uc, UC_MIPS_REG_T0, &t0));
    TEST_CHECK(t0 == 0xa5a5a5a5);
    OK(uc_close(uc));
}

static void test_write_hook_in_delay_slot(void)
{
    seen s = {0, 0};
    uc_engine *uc = open_code(store_in_slot, sizeof(store_in_slot), &s, false);
    uc_hook hook;
    uint32_t word = 0;

    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, on_access, &s, DATA,
                   DATA + 0xfff));
    check_run(uc, &s, 1);
    word = guest_read_le32(uc, DATA);
    TEST_CHECK(word == DATA);
    OK(uc_close(uc));
}

/* With a virtual TLB, the load in the delay slot misses and its fill
 * callback restores the state in the middle of the block. */
static void test_tlb_fill_in_delay_slot(void)
{
    seen s = {0, 0};
    uc_engine *uc = open_code(load_in_slot, sizeof(load_in_slot), &s, true);
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, &s, 1, 0));
    check_run(uc, &s, 2);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_read_hook_in_delay_slot", test_read_hook_in_delay_slot},
             {"test_write_hook_in_delay_slot", test_write_hook_in_delay_slot},
             {"test_tlb_fill_in_delay_slot", test_tlb_fill_in_delay_slot},
             {NULL, NULL}};
