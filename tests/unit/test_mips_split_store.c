/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original MIPS page-crossing unaligned store regression, NeverD
 * contributors, 2026-12-23. Licensed under the same terms as the Unicorn
 * unit tests. */
#include "test_guest_values.h"

static const uint64_t code_start = 0x10000;
static const uint64_t data_start = 0x20000;
static int hook_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    OK(uc_emu_stop(uc));
}

static uc_engine *open_model(int model, const uint32_t *setup, size_t n)
{
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x2000, UC_PROT_ALL));
    if (n) {
        guest_write_le_words(uc, code_start, setup, n);
        OK(uc_emu_start(uc, code_start, code_start + n * 4, 0, 0));
    }
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    return uc;
}

static void run(uc_engine *uc, uint32_t insn)
{
    guest_write_le32(uc, code_start + 0x100, insn);
    OK(uc_emu_start(uc, code_start + 0x100, code_start + 0x104, 0, 0));
}

/* An MSA store need not be aligned to its elements. One that also crossed
 * a page took an address error: the byte stores it was split into checked
 * the halfword alignment again at each byte. */
static void test_mips_msa_split_store(void)
{
    static const uint32_t enable_msa[] = {
        0x40088005, /* mfc0 $8, $16, 5 */
        0x3c090800, /* lui $9, 0x0800 */
        0x01094025, /* or $8, $8, $9 */
        0x40888005, /* mtc0 $8, $16, 5 */
        0x000000c0, /* ehb */
    };
    uc_engine *uc = open_model(UC_CPU_MIPS32_P5600, enable_msa, 5);
    uint64_t w1[2] = {0x0807060504030201ULL, 0x100f0e0d0c0b0a09ULL};
    uint32_t addr = (uint32_t)data_start + 0xff5, status;
    uint8_t mem[16];

    OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
    status |= (1u << 29) | (1u << 26); /* CU1, FR */
    OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
    OK(uc_reg_write(uc, UC_MIPS_REG_W1, w1));
    OK(uc_reg_write(uc, UC_MIPS_REG_8, &addr));
    run(uc, 0x78004065); /* st.h $w1, 0($8) */
    TEST_CHECK(hook_count == 0);
    OK(uc_mem_read(uc, addr, mem, sizeof(mem)));
    for (unsigned i = 0; i < sizeof(mem); i++) {
        TEST_CHECK(mem[i] == i + 1);
    }
    OK(uc_close(uc));
}

/* Release 6 allows unaligned loads and stores. */
static void test_mips_r6_split_store(void)
{
    uc_engine *uc = open_model(UC_CPU_MIPS32_MIPS32R6_GENERIC, NULL, 0);
    uint32_t addr = (uint32_t)data_start + 0xffe, value = 0x44332211;
    uint8_t mem[4];

    OK(uc_reg_write(uc, UC_MIPS_REG_8, &addr));
    OK(uc_reg_write(uc, UC_MIPS_REG_9, &value));
    run(uc, 0xad090000); /* sw $9, 0($8) */
    TEST_CHECK(hook_count == 0);
    OK(uc_mem_read(uc, addr, mem, sizeof(mem)));
    TEST_CHECK(mem[0] == 0x11 && mem[1] == 0x22 && mem[2] == 0x33 &&
               mem[3] == 0x44);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_mips_msa_split_store", test_mips_msa_split_store},
             {"test_mips_r6_split_store", test_mips_r6_split_store},
             {NULL, NULL}};
