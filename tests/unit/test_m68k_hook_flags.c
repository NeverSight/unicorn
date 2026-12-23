/* Original m68k code hook flags regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The translator keeps the condition codes lazily. A code hook in the
 * middle of a block, after an instruction that set them, saw a stale state
 * in env, and the rest of the block ignored what the hook wrote. */

static const uint64_t base = 0x1000;

/* move #0,ccr; moveq #2,d0; cmpi.l #2,d0: Z set */
static const char compare[] = "\x44\xfc\x00\x00\x70\x02\x0c\x80\x00\x00\x00\x02";
/* scs d1; seq d3 */
static const char record[] = "\x55\xc1\x57\xc3";
/* move.l (0x20000).l,d1, which is not mapped */
static const char load[] = "\x22\x39\x00\x02\x00\x00";

#define AT (base + sizeof(compare) - 1)
#define END (AT + sizeof(record) - 1)

static uc_engine *machine(const char *tail, size_t tail_len)
{
    uc_engine *uc;
    uint32_t sr = 0x2700;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68020));
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, base, compare, sizeof(compare) - 1));
    OK(uc_mem_write(uc, AT, tail, tail_len));
    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
    return uc;
}

/* d1 holds scs (C), d3 holds seq (Z). */
static void check_flags(uc_engine *uc, uint32_t c, uint32_t z)
{
    uint32_t d1 = 0, d3 = 0;

    OK(uc_reg_read(uc, UC_M68K_REG_D1, &d1));
    OK(uc_reg_read(uc, UC_M68K_REG_D3, &d3));
    TEST_CHECK((d1 & 0xff) == c && (d3 & 0xff) == z);
    TEST_MSG("scs %u, seq %u; expected %u, %u", d1 & 0xff, d3 & 0xff, c, z);
}

static void write_pc_once(uc_engine *uc, uint64_t address, uint32_t size,
                          void *user_data)
{
    int *done = user_data;
    uint32_t pc = (uint32_t)address;

    if (!*done) {
        *done = 1;
        OK(uc_reg_write(uc, UC_M68K_REG_PC, &pc));
    }
}

static void read_sr(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    OK(uc_reg_read(uc, UC_M68K_REG_SR, user_data));
}

static void write_sr_carry(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user_data)
{
    uint32_t sr = 0x2701;

    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
}

/* A hook that writes the PC restarts at the hooked instruction with the
 * flags of the compare. */
static void test_m68k_hook_pc_write_keeps_flags(void)
{
    uc_engine *uc = machine(record, sizeof(record) - 1);
    uc_hook hook;
    int done = 0;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, write_pc_once, &done, AT, AT));
    OK(uc_emu_start(uc, base, END, 0, 0));
    check_flags(uc, 0, 0xff);
    OK(uc_close(uc));
}

static void test_m68k_hook_sr_read(void)
{
    uc_engine *uc = machine(record, sizeof(record) - 1);
    uc_hook hook;
    uint32_t sr = 0;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, read_sr, &sr, AT, AT));
    OK(uc_emu_start(uc, base, END, 0, 0));
    TEST_CHECK(sr == 0x2704);
    TEST_MSG("sr 0x%04x", sr);
    OK(uc_close(uc));
}

static void test_m68k_hook_sr_write(void)
{
    uc_engine *uc = machine(record, sizeof(record) - 1);
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, write_sr_carry, NULL, AT, AT));
    OK(uc_emu_start(uc, base, END, 0, 0));
    check_flags(uc, 0xff, 0);
    OK(uc_close(uc));
}

/* The hooked instruction faults: the SR the hook wrote stays. */
static void test_m68k_hook_sr_write_then_fault(void)
{
    uc_engine *uc = machine(load, sizeof(load) - 1);
    uc_hook hook;
    uint32_t sr = 0;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, write_sr_carry, NULL, AT, AT));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(uc, base, AT + sizeof(load) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_SR, &sr));
    TEST_CHECK(sr == 0x2701);
    TEST_MSG("sr 0x%04x", sr);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_m68k_hook_pc_write_keeps_flags",
              test_m68k_hook_pc_write_keeps_flags},
             {"test_m68k_hook_sr_read", test_m68k_hook_sr_read},
             {"test_m68k_hook_sr_write", test_m68k_hook_sr_write},
             {"test_m68k_hook_sr_write_then_fault",
              test_m68k_hook_sr_write_then_fault},
             {NULL, NULL}};
