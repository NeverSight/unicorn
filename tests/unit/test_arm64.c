/* Modified by NeverD contributors, 2026-12-31: ordered vector batches. */
/* Modified by NeverD contributors, 2026-12-31: ordered AArch64 batch sizes. */
/* Modified by NeverD contributors, 2026-12-19: match the public hook ABI. */
/* Modified by NeverD contributors, 2026-12-23: register access in a context. */
/* Modified by NeverD contributors, 2026-12-28: live and saved batch reads. */
/* Modified by NeverD contributors, 2026-12-30: packed register buffers and
 * ordered batch transfers, FP control and status, CPACR_EL1 width. */
/* Modified by NeverD contributors, 2026-12-31: SIMD constants and shifts. */
/* Modified by NeverD contributors, 2026-12-31: signed RDM lanes. */
#include "acutest.h"
#include "unicorn/unicorn.h"
#include "unicorn_test.h"
#include <stddef.h>
#include <stdbool.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>

const uint64_t code_start = 0x1000;
const uint64_t code_len = 0x4000;

static void uc_common_setup(uc_engine **uc, uc_arch arch, uc_mode mode,
                            const char *code, uint64_t size, uc_cpu_arm64 cpu)
{
    OK(uc_open(arch, mode, uc));
    OK(uc_ctl_set_cpu_model(*uc, cpu));
    OK(uc_mem_map(*uc, code_start, code_len, UC_PROT_ALL));
    OK(uc_mem_write(*uc, code_start, code, size));
}

typedef struct _WFI_HOOK_INSN_RESULT {
    bool called;
} WFI_HOOK_INSN_RESULT;

static void test_arm64_until(void)
{
    uc_engine *uc;
    char code[] = "\x30\x00\x80\xd2\x11\x04\x80\xd2\x9c\x23\x00\x91";

    /*
    mov x16, #1
    mov x17, #0x20
    add x28, x28, 8
    */

    uint64_t r_x16 = 0x12341234;
    uint64_t r_x17 = 0x78907890;
    uint64_t r_pc = 0x00000000;
    uint64_t r_x28 = 0x12341234;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_A72);

    // initialize machine registers
    OK(uc_reg_write(uc, UC_ARM64_REG_X16, &r_x16));
    OK(uc_reg_write(uc, UC_ARM64_REG_X17, &r_x17));
    OK(uc_reg_write(uc, UC_ARM64_REG_X28, &r_x28));

    // emulate the three instructions
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 3));

    OK(uc_reg_read(uc, UC_ARM64_REG_X16, &r_x16));
    OK(uc_reg_read(uc, UC_ARM64_REG_X17, &r_x17));
    OK(uc_reg_read(uc, UC_ARM64_REG_X28, &r_x28));
    OK(uc_reg_read(uc, UC_ARM64_REG_PC, &r_pc));

    TEST_CHECK(r_x16 == 0x1);
    TEST_CHECK(r_x17 == 0x20);
    TEST_CHECK(r_x28 == 0x1234123c);
    TEST_CHECK(r_pc == (code_start + sizeof(code) - 1));

    OK(uc_close(uc));
}

static void test_arm64_code_patching(void)
{
    uc_engine *uc;
    char code[] = "\x00\x04\x00\x11"; // add w0, w0, 0x1
    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_A72);
    // zero out x0
    uint64_t r_x0 = 0x0;
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &r_x0));
    // emulate the instruction
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
    // check value
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &r_x0));
    TEST_CHECK(r_x0 == 0x1);
    // patch instruction
    char patch_code[] = "\x00\xfc\x1f\x11"; // add w0, w0, 0x7FF
    OK(uc_mem_write(uc, code_start, patch_code, sizeof(patch_code) - 1));
    // zero out x0
    r_x0 = 0x0;
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &r_x0));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(patch_code) - 1, 0, 0));
    // check value
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &r_x0));
    TEST_CHECK(r_x0 != 0x1);
    TEST_CHECK(r_x0 == 0x7ff);

    OK(uc_close(uc));
}

// Need to flush the cache before running the emulation after patching
static void test_arm64_code_patching_count(void)
{
    uc_engine *uc;
    char code[] = "\x00\x04\x00\x11"; // add w0, w0, 0x1
    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_A72);
    // zero out x0
    uint64_t r_x0 = 0x0;
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &r_x0));
    // emulate the instruction
    OK(uc_emu_start(uc, code_start, -1, 0, 1));
    // check value
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &r_x0));
    TEST_CHECK(r_x0 == 0x1);
    // patch instruction
    char patch_code[] = "\x00\xfc\x1f\x11"; // add w0, w0, 0x7FF
    OK(uc_mem_write(uc, code_start, patch_code, sizeof(patch_code) - 1));
    OK(uc_ctl_remove_cache(uc, code_start,
                           code_start + sizeof(patch_code) - 1));
    // zero out x0
    r_x0 = 0x0;
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &r_x0));
    OK(uc_emu_start(uc, code_start, -1, 0, 1));
    // check value
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &r_x0));
    TEST_CHECK(r_x0 != 0x1);
    TEST_CHECK(r_x0 == 0x7ff);

    OK(uc_close(uc));
}

static void test_arm64_v8_cas(void)
{
    uc_engine *uc;
    char code[] = "\x28\xfd\xea\xc8"; // casal x10, x8, [x9]
    uint64_t r_x9, r_x8, mem;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_MAX);

    OK(uc_mem_map(uc, 0x40000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x40000, "\x00\x00\x00\x00\x00\x00\x00\x00", 8));
    r_x9 = 0x40000;
    OK(uc_reg_write(uc, UC_ARM64_REG_X9, &r_x9));
    r_x8 = 0xdeadbeafdeadbeaf;
    OK(uc_reg_write(uc, UC_ARM64_REG_X8, &r_x8));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_mem_read(uc, 0x40000, (void *)&mem, 8));

    TEST_CHECK(LEINT64(mem) == r_x8);

    OK(uc_close(uc));
}

static void test_arm64_read_sctlr(void)
{
    uc_engine *uc;
    uc_arm64_cp_reg reg;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_LITTLE_ENDIAN | UC_MODE_ARM, &uc));

    // SCTLR_EL1. See arm reference.
    reg.crn = 1;
    reg.crm = 0;
    reg.op0 = 0b11;
    reg.op1 = 0;
    reg.op2 = 0;

    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &reg));

    TEST_CHECK((reg.val >> 58) == 0);

    OK(uc_close(uc));
}

static uint32_t test_arm64_hook_insn_mrs_cb(uc_engine *uc, uc_arm64_reg reg,
                                            const uc_arm64_cp_reg *cp_reg,
                                            void *user_data)
{
    uint64_t r_x2 = 0x114514;

    OK(uc_reg_write(uc, reg, &r_x2));

    // Skip
    return 1;
}

static void test_arm64_hook_insn_mrs(void)
{
    uc_engine *uc;
    uc_hook hk;
    uint64_t r_x2;
    // mrs        x2, tpidrro_el0
    char code[] = "\x62\xd0\x3b\xd5";

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_LITTLE_ENDIAN | UC_MODE_ARM,
                    code, sizeof(code) - 1, UC_CPU_ARM64_A72);

    OK(uc_hook_add(uc, &hk, UC_HOOK_INSN, (void *)test_arm64_hook_insn_mrs_cb, NULL,
                   1, 0, UC_ARM64_INS_MRS));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_ARM64_REG_X2, &r_x2));

    TEST_CHECK(r_x2 == 0x114514);

    OK(uc_hook_del(uc, hk));

    OK(uc_close(uc));
}

static int test_arm64_hook_insn_wfi_callback(uc_engine *uc, void *user_data)
{
    WFI_HOOK_INSN_RESULT *result = (WFI_HOOK_INSN_RESULT *)user_data;
    result->called = true;
    return 0;
}

static void test_arm64_hook_insn_wfi(void)
{
    uc_engine *uc;
    uc_hook hook;
    char code[] = "\x7f\x20\x03\xd5"; // wfi
    WFI_HOOK_INSN_RESULT result = {false};

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_LITTLE_ENDIAN | UC_MODE_ARM,
                    code, sizeof(code) - 1, UC_CPU_ARM64_A72);
    OK(uc_hook_add(uc, &hook, UC_HOOK_INSN, test_arm64_hook_insn_wfi_callback, &result, 1, 0,
                   UC_ARM64_INS_WFI));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
    TEST_CHECK(result.called == true);

    OK(uc_hook_del(uc, hook));
    OK(uc_close(uc));
}

static bool test_arm64_correct_address_in_small_jump_hook_callback(
    uc_engine *uc, uc_mem_type type, uint64_t address, int size,
    int64_t value, void *user_data)
{
    // Check registers
    uint64_t r_x0 = 0x0;
    uint64_t r_pc = 0x0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &r_x0));
    OK(uc_reg_read(uc, UC_ARM64_REG_PC, &r_pc));
    TEST_CHECK(r_x0 == 0x7F00);
    TEST_CHECK(r_pc == 0x7F00);

    // Check address
    // printf("%lx\n", address);
    TEST_CHECK(address == 0x7F00);

    return false;
}

static void test_arm64_correct_address_in_small_jump_hook(void)
{
    uc_engine *uc;
    // mov x0, 0x7F00;
    // br x0
    char code[] = "\x00\xe0\x8f\xd2\x00\x00\x1f\xd6";

    uint64_t r_x0 = 0x0;
    uint64_t r_pc = 0x0;
    uc_hook hook;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_A72);
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_UNMAPPED,
                   test_arm64_correct_address_in_small_jump_hook_callback, NULL,
                   1, 0));

    uc_assert_err(
        UC_ERR_FETCH_UNMAPPED,
        uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &r_x0));
    OK(uc_reg_read(uc, UC_ARM64_REG_PC, &r_pc));
    TEST_CHECK(r_x0 == 0x7F00);
    TEST_CHECK(r_pc == 0x7F00);

    OK(uc_close(uc));
}

static bool test_arm64_correct_address_in_long_jump_hook_callback(
    uc_engine *uc, uc_mem_type type, uint64_t address, int size,
    int64_t value, void *user_data)
{
    // Check registers
    uint64_t r_x0 = 0x0;
    uint64_t r_pc = 0x0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &r_x0));
    OK(uc_reg_read(uc, UC_ARM64_REG_PC, &r_pc));
    TEST_CHECK(r_x0 == 0x7FFFFFFFFFFFFF00);
    TEST_CHECK(r_pc == 0x7FFFFFFFFFFFFF00);

    // Check address
    // printf("%lx\n", address);
    TEST_CHECK(address == 0x7FFFFFFFFFFFFF00);

    return false;
}

static void test_arm64_correct_address_in_long_jump_hook(void)
{
    uc_engine *uc;
    // mov x0, 0x7FFFFFFFFFFFFF00;
    // br x0
    char code[] = "\xe0\xdb\x78\xb2\x00\x00\x1f\xd6";

    uint64_t r_x0 = 0x0;
    uint64_t r_pc = 0x0;
    uc_hook hook;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_A72);
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_UNMAPPED,
                   test_arm64_correct_address_in_long_jump_hook_callback, NULL,
                   1, 0));

    uc_assert_err(
        UC_ERR_FETCH_UNMAPPED,
        uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &r_x0));
    OK(uc_reg_read(uc, UC_ARM64_REG_PC, &r_pc));
    TEST_CHECK(r_x0 == 0x7FFFFFFFFFFFFF00);
    TEST_CHECK(r_pc == 0x7FFFFFFFFFFFFF00);

    OK(uc_close(uc));
}

static void test_arm64_block_sync_pc_cb(uc_engine *uc, uint64_t addr,
                                        uint32_t size, void *data)
{
    uint64_t pc;
    OK(uc_reg_read(uc, UC_ARM64_REG_PC, (void *)&pc));
    TEST_CHECK(pc == addr);
    uint64_t val = code_start;
    bool first = *(bool *)data;
    if (first) {
        OK(uc_reg_write(uc, UC_ARM64_REG_PC, (void *)&val));
        *(bool *)data = false;
    }
}

static void test_arm64_block_sync_pc(void)
{
    uc_engine *uc;
    // add x0, x0, #1234;bl t;t:mov x1, #5678;
    const char code[] = "\x00\x48\x13\x91\x01\x00\x00\x94\xc1\xc5\x82\xd2";
    uc_hook hk;
    uint64_t x0;
    bool data = true;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_A72);
    OK(uc_hook_add(uc, &hk, UC_HOOK_BLOCK, test_arm64_block_sync_pc_cb,
                   (void *)&data, code_start + 8, code_start + 12));

    x0 = 0;
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, (void *)&x0));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_ARM64_REG_X0, (void *)&x0));

    TEST_CHECK(x0 == (1234 * 2));

    OK(uc_hook_del(uc, hk));
    OK(uc_close(uc));
}

static bool
test_arm64_block_invalid_mem_read_write_sync_cb(uc_engine *uc, int type,
                                                uint64_t address, int size,
                                                int64_t value, void *user_data)
{
    return 0;
}

static void test_arm64_block_invalid_mem_read_write_sync(void)
{
    uc_engine *uc;
    // mov x0, #1
    // mov x1, #2
    // ldr x0, [x1]
    const char code[] = "\x20\x00\x80\xd2\x41\x00\x80\xd2\x20\x00\x40\xf9";
    uint64_t r_pc, r_x0, r_x1;
    uc_hook hk;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_A72);

    OK(uc_hook_add(uc, &hk, UC_HOOK_MEM_READ,
                   test_arm64_block_invalid_mem_read_write_sync_cb, NULL, 1,
                   0));

    uc_assert_err(
        UC_ERR_READ_UNMAPPED,
        uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_ARM64_REG_PC, &r_pc));
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &r_x0));
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &r_x1));

    TEST_CHECK(r_pc == code_start + 8);
    TEST_CHECK(r_x0 == 1);
    TEST_CHECK(r_x1 == 2);

    OK(uc_close(uc));
}

static void test_arm64_mmu(void)
{
    uc_engine *uc;
    char *data;
    char tlbe[8];
    uint64_t x0, x1, x2;
    /*
     * Not exact the binary, but aarch64-linux-gnu-as generate this code and
     reference sometimes data after ttb0_base.
     * // Read data from physical address
     * ldr X0, =0x40000000
     * ldr X1, [X0]

     * // Initialize translation table control registers
     * ldr X0, =0x180803F20
     * msr TCR_EL1, X0
     * ldr X0, =0xFFFFFFFF
     * msr MAIR_EL1, X0

     * // Set translation table
     * adr X0, ttb0_base
     * msr TTBR0_EL1, X0

     * // Enable caches and the MMU
     * mrs X0, SCTLR_EL1
     * orr X0, X0, #(0x1 << 2) // The C bit (data cache).
     * orr X0, X0, #(0x1 << 12) // The I bit (instruction cache)
     * orr X0, X0, #0x1 // The M bit (MMU).
     * msr SCTLR_EL1, X0
     * dsb SY
     * isb

     * // Read the same memory area through virtual address
     * ldr X0, =0x80000000
     * ldr X2, [X0]
     *
     * // Stop
     * b .
     */
    char code[] = "\x00\x81\x00\x58\x01\x00\x40\xf9\x00\x81\x00\x58\x40\x20\x18"
                  "\xd5\x00\x81\x00\x58\x00\xa2\x18\xd5\x40\x7f\x00\x10\x00\x20"
                  "\x18\xd5\x00\x10\x38\xd5\x00\x00\x7e\xb2\x00\x00\x74\xb2\x00"
                  "\x00\x40\xb2\x00\x10\x18\xd5\x9f\x3f\x03\xd5\xdf\x3f\x03\xd5"
                  "\xe0\x7f\x00\x58\x02\x00\x40\xf9\x00\x00\x00\x14\x1f\x20\x03"
                  "\xd5\x1f\x20\x03\xd5\x1F\x20\x03\xD5\x1F\x20\x03\xD5";

    data = malloc(0x1000);
    TEST_CHECK(data != NULL);

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_CPU));
    OK(uc_mem_map(uc, 0, 0x2000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0, code, sizeof(code) - 1));

    // generate tlb entries, for EL1 alone: it does not execute a page that EL0
    // may write
    tlbe[0] = 0x01;
    tlbe[1] = 0x07;
    tlbe[2] = 0;
    tlbe[3] = 0;
    tlbe[4] = 0;
    tlbe[5] = 0;
    tlbe[6] = 0;
    tlbe[7] = 0;
    OK(uc_mem_write(uc, 0x1000, tlbe, sizeof(tlbe)));
    tlbe[3] = 0x40;
    OK(uc_mem_write(uc, 0x1008, tlbe, sizeof(tlbe)));
    OK(uc_mem_write(uc, 0x1010, tlbe, sizeof(tlbe)));
    OK(uc_mem_write(uc, 0x1018, tlbe, sizeof(tlbe)));

    // mentioned data referenced by the asm generated my aarch64-linux-gnu-as
    tlbe[0] = 0;
    tlbe[1] = 0;
    OK(uc_mem_write(uc, 0x1020, tlbe, sizeof(tlbe)));
    tlbe[0] = 0x20;
    tlbe[1] = 0x3f;
    tlbe[2] = 0x80;
    tlbe[3] = 0x80;
    tlbe[4] = 0x1;
    OK(uc_mem_write(uc, 0x1028, tlbe, sizeof(tlbe)));
    tlbe[0] = 0xff;
    tlbe[1] = 0xff;
    tlbe[2] = 0xff;
    tlbe[3] = 0xff;
    tlbe[4] = 0x00;
    OK(uc_mem_write(uc, 0x1030, tlbe, sizeof(tlbe)));
    tlbe[0] = 0x00;
    tlbe[1] = 0x00;
    tlbe[2] = 0x00;
    tlbe[3] = 0x80;
    OK(uc_mem_write(uc, 0x1038, tlbe, sizeof(tlbe)));

    for (size_t i = 0; i < 0x1000; i++) {
        data[i] = 0x44;
    }
    OK(uc_mem_map_ptr(uc, 0x40000000, 0x1000, UC_PROT_READ, data));

    OK(uc_emu_start(uc, 0, 0x44, 0, 0));
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &x0));
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &x1));
    OK(uc_reg_read(uc, UC_ARM64_REG_X2, &x2));

    TEST_CHECK(x0 == 0x80000000);
    TEST_CHECK(x1 == 0x4444444444444444);
    TEST_CHECK(x2 == 0x4444444444444444);
    free(data);
    OK(uc_close(uc));
}

static void test_arm64_pc_wrap(void)
{
    uc_engine *uc;
    // add x1 x2
    char add_x1_x2[] = "\x20\x00\x02\x8b";
    // add x1 x3
    char add_x1_x3[] = "\x20\x00\x03\x8b";
    uint64_t x0, x1, x2, x3;
    uint64_t pc = 0xFFFFFFFFFFFFFFFCULL;
    uint64_t page = 0xFFFFFFFFFFFFF000ULL;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_mem_map(uc, page, 4096, UC_PROT_READ | UC_PROT_EXEC));
    OK(uc_mem_write(uc, pc, add_x1_x2, sizeof(add_x1_x2) - 1));

    x1 = 1;
    x2 = 2;
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &x1));
    OK(uc_reg_write(uc, UC_ARM64_REG_X2, &x2));

    OK(uc_emu_start(uc, pc, pc + 4, 0, 1));

    OK(uc_mem_unmap(uc, page, 4096));

    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &x0));

    TEST_CHECK((x0 == 1 + 2));

    OK(uc_mem_map(uc, page, 4096, UC_PROT_READ | UC_PROT_EXEC));
    OK(uc_mem_write(uc, pc, add_x1_x3, sizeof(add_x1_x3) - 1));

    x1 = 5;
    x2 = 0;
    x3 = 5;
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &x1));
    OK(uc_reg_write(uc, UC_ARM64_REG_X2, &x2));
    OK(uc_reg_write(uc, UC_ARM64_REG_X3, &x3));

    OK(uc_emu_start(uc, pc, pc + 4, 0, 1));

    OK(uc_mem_unmap(uc, page, 4096));

    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &x0));

    TEST_CHECK((x0 == 5 + 5));

    OK(uc_close(uc));
}

static void test_arm64_mem_prot_regress_hook_mem(uc_engine *uc,
                                                 uc_mem_type type,
                                                 uint64_t address, int size,
                                                 int64_t value, void *user_data)
{
    // fprintf(stderr, "%s %p %d\n", (type == UC_MEM_WRITE) ? "UC_MEM_WRITE" :
    // "UC_MEM_READ", (void *)address, size);
}

static bool test_arm64_mem_prot_regress_hook_prot(uc_engine *uc,
                                                  uc_mem_type type,
                                                  uint64_t address, int size,
                                                  int64_t value,
                                                  void *user_data)
{
    // fprintf(stderr, "%s %p %d\n", (type == UC_MEM_WRITE_PROT) ?
    // "UC_MEM_WRITE_PROT" : ((type == UC_MEM_FETCH_PROT) ? "UC_MEM_FETCH_PROT"
    // : "UC_MEM_READ_PROT"), (void *)address, size);
    return false;
}

static bool test_arm64_mem_prot_regress_hook_unm(uc_engine *uc,
                                                 uc_mem_type type,
                                                 uint64_t address, int size,
                                                 int64_t value, void *user_data)
{
    // fprintf(stderr, "%s %p %d\n", (type == UC_MEM_WRITE_UNMAPPED) ?
    // "UC_MEM_WRITE_UNMAPPED" : ((type == UC_MEM_FETCH_UNMAPPED) ?
    // "UC_MEM_FETCH_UNMAPPED" : "UC_MEM_READ_UNMAPPED"), (void *)address,
    // size);
    return false;
}

// https://github.com/unicorn-engine/unicorn/issues/2078
static void test_arm64_mem_prot_regress(void)
{
    const uint8_t code[] = {
        0x08, 0x40, 0x5e, 0x78, // ldurh w8, [x0, #-0x1c]
    };

    uc_engine *uc;
    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));

    OK(uc_mem_map(uc, 0, 0x4000, UC_PROT_READ | UC_PROT_EXEC));
    OK(uc_mem_map(uc, 0x4000, 0xC000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, 0, code, sizeof(code)));
    uc_hook hh_mem;
    OK(uc_hook_add(uc, &hh_mem, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                   test_arm64_mem_prot_regress_hook_mem, NULL, 1, 0));

    uc_hook hh_prot;
    OK(uc_hook_add(uc, &hh_prot, UC_HOOK_MEM_PROT,
                   test_arm64_mem_prot_regress_hook_prot, NULL, 1, 0));

    uc_hook hh_unm;
    OK(uc_hook_add(uc, &hh_unm, UC_HOOK_MEM_UNMAPPED,
                   test_arm64_mem_prot_regress_hook_unm, NULL, 1, 0));

    const uint64_t value = 0x801b;
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &value));

    OK(uc_emu_start(uc, 0, sizeof(code), 0, 0));

    OK(uc_close(uc));
}

static void test_arm64_mem_read_write_cb(uc_engine *uc, uc_mem_type type,
                                         uint64_t address, int size,
                                         int64_t value, void *user_data)
{
    uint64_t *count = user_data;
    switch (type) {
    case UC_MEM_READ:
        count[0]++;
        break;
    case UC_MEM_WRITE:
        count[1]++;
        break;
    default:
        TEST_CHECK(false);
        break;
    }
}

static void test_arm64_mem_hook_read_write(void)
{
    uc_engine *uc;
    // ldp x1, x2, [sp]
    // stp x1, x2,[sp]
    // ldp x1, x2, [sp]
    // stp x1, x2,[sp]
    const char code[] = {0xe1, 0x0b, 0x40, 0xa9, 0xe1, 0x0b, 0x00, 0xa9,
                         0xe1, 0x0b, 0x40, 0xa9, 0xe1, 0x0b, 0x00, 0xa9};
    uint64_t r_sp;
    r_sp = 0x16db6a040;
    uc_hook hk;
    uint64_t counter[2] = {0, 0};

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code),
                    UC_CPU_ARM64_A72);

    uc_reg_write(uc, UC_ARM64_REG_SP, &r_sp);
    uc_mem_map(uc, 0x16db68000, 1024 * 16, UC_PROT_ALL);

    OK(uc_hook_add(uc, &hk, UC_HOOK_MEM_READ, test_arm64_mem_read_write_cb,
                   counter, 1, 0));
    OK(uc_hook_add(uc, &hk, UC_HOOK_MEM_WRITE, test_arm64_mem_read_write_cb,
                   counter, 1, 0));

    uc_assert_err(UC_ERR_OK, uc_emu_start(uc, code_start,
                                          code_start + sizeof(code), 0, 0));

    TEST_CHECK(counter[0] == 4 && counter[1] == 4);
    OK(uc_close(uc));
}

static void test_arm64_pc_guarantee(void)
{
    uc_engine *uc;
    // ks.asm("mov x0, #1; mov x1, #2; ldr x0, [x1]")
    const char code[] = "\x20\x00\x80\xd2\x41\x00\x80\xd2\x20\x00\x40\xf9";
    uint64_t rip;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code),
                    UC_CPU_ARM64_A72);

    uc_assert_err(UC_ERR_READ_UNMAPPED, uc_emu_start(uc, code_start,
                                          code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_ARM64_REG_PC, (void*)&rip));
    TEST_CHECK(rip == code_start + 8);
    OK(uc_close(uc));
}

static uint64_t test_arm64_pauth_cp_reg_read(uc_engine *uc, const uint32_t cpregid[5])
{
    uc_arm64_cp_reg reg = {
        .op0 = cpregid[0],
        .op1 = cpregid[1],
        .crn = cpregid[2],
        .crm = cpregid[3],
        .op2 = cpregid[4],
        .val = 0,
    };
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &reg));
    return reg.val;
}

static void test_arm64_pauth_cp_reg_write(uc_engine *uc, const uint32_t cpregid[5], uint64_t value)
{
    uc_arm64_cp_reg reg = {
        .op0 = cpregid[0],
        .op1 = cpregid[1],
        .crn = cpregid[2],
        .crm = cpregid[3],
        .op2 = cpregid[4],
        .val = value,
    };
    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &reg));
}

static bool test_arm64_pauth_cp_reg_update(uc_engine *uc, const uint32_t cpregid[5], uint64_t clearmask, uint64_t setmask)
{
    uc_arm64_cp_reg reg = {
        .op0 = cpregid[0],
        .op1 = cpregid[1],
        .crn = cpregid[2],
        .crm = cpregid[3],
        .op2 = cpregid[4],
        .val = 0,
    };
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &reg));
    reg.val &= ~clearmask;
    reg.val |= setmask;
    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &reg));
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &reg));
    return (((reg.val & setmask) == setmask) && ((reg.val & clearmask) == 0));
}

static void test_arm64_pauth_check_cpu_feat(uc_engine *uc)
{
    // Check the CPU actually supports any form of PAuth, i.e. any APA or API
    // bits are set.  At the time of writing, UC_CPU_ARM64_A72 does not support
    // PAuth, but UC_CPU_ARM64_MAX does.  This check is not required for any of
    // the PAuth tests to work, but helps with diagnostics when the selected
    // CPU does not support PAuth.

    const uint32_t ID_AA64ISAR1_EL1[5] = { 0b11, 0b000, 0b0000, 0b0110, 0b001 };
    const uint64_t ID_AA64ISAR1_EL1_APA_API_MASK = (0b1111ULL << 4) | (0b1111ULL << 8);
    uint64_t ID_AA64ISAR1_EL1_bits = test_arm64_pauth_cp_reg_read(uc, ID_AA64ISAR1_EL1);
    TEST_CHECK((ID_AA64ISAR1_EL1_bits & ID_AA64ISAR1_EL1_APA_API_MASK) != 0);
}

#define SCTLR_EL1_EnIA (1ULL << 31)
#define SCTLR_EL1_EnIB (1ULL << 30)
#define SCTLR_EL1_EnDA (1ULL << 27)
#define SCTLR_EL1_EnDB (1ULL << 13)
static void test_arm64_pauth_setup(uc_engine *uc, uint64_t SCTLR_EL1_En_bits)
{
    // Minimal PAuth setup.  The tests are agnostic to VA size and MTE config,
    // so don't bother touching TCR_EL1 for now.  Proper setup for PAuth would
    // also involve configuring TCR_EL1 TxSZ, TBIx, TBDIx too.

    const uint32_t SCR_EL3[5] = { 0b11, 0b110, 0b0001, 0b0001, 0b000 };
    const uint64_t SCR_EL3_NS_RW_API = 1ULL | (1ULL << 10) | (1ULL << 17);
    TEST_CHECK(test_arm64_pauth_cp_reg_update(uc, SCR_EL3, 0, SCR_EL3_NS_RW_API));

    const uint32_t HCR_EL2[5] = { 0b11, 0b100, 0b0001, 0b0001, 0b000 };
    const uint64_t HCR_EL2_API = 1ULL << 41;
    TEST_CHECK(test_arm64_pauth_cp_reg_update(uc, HCR_EL2, 0, HCR_EL2_API));

    const uint32_t SCTLR_EL1[5] = { 0b11, 0b000, 0b0001, 0b0000, 0b000 };
    TEST_CHECK(test_arm64_pauth_cp_reg_update(uc, SCTLR_EL1, 0, SCTLR_EL1_En_bits));

    // Set up all keys.  Tests expect them being set even when not enabled.
    const uint32_t APIAKeyLo_EL1[5] = { 0b11, 0b000, 0b0010, 0b0001, 0b000 };
    const uint32_t APIAKeyHi_EL1[5] = { 0b11, 0b000, 0b0010, 0b0001, 0b001 };
    const uint32_t APIBKeyLo_EL1[5] = { 0b11, 0b000, 0b0010, 0b0001, 0b010 };
    const uint32_t APIBKeyHi_EL1[5] = { 0b11, 0b000, 0b0010, 0b0001, 0b011 };
    const uint32_t APDAKeyLo_EL1[5] = { 0b11, 0b000, 0b0010, 0b0010, 0b000 };
    const uint32_t APDAKeyHi_EL1[5] = { 0b11, 0b000, 0b0010, 0b0010, 0b001 };
    const uint32_t APDBKeyLo_EL1[5] = { 0b11, 0b000, 0b0010, 0b0010, 0b010 };
    const uint32_t APDBKeyHi_EL1[5] = { 0b11, 0b000, 0b0010, 0b0010, 0b011 };
    const uint32_t APGAKeyLo_EL1[5] = { 0b11, 0b000, 0b0010, 0b0011, 0b000 };
    const uint32_t APGAKeyHi_EL1[5] = { 0b11, 0b000, 0b0010, 0b0011, 0b001 };
    test_arm64_pauth_cp_reg_write(uc, APIAKeyLo_EL1, 0xAAAAAAAAAAAAAAAAULL);
    test_arm64_pauth_cp_reg_write(uc, APIAKeyHi_EL1, 0xBBBBBBBBBBBBBBBBULL);
    test_arm64_pauth_cp_reg_write(uc, APIBKeyLo_EL1, 0xCCCCCCCCCCCCCCCCULL);
    test_arm64_pauth_cp_reg_write(uc, APIBKeyHi_EL1, 0xDDDDDDDDDDDDDDDDULL);
    test_arm64_pauth_cp_reg_write(uc, APDAKeyLo_EL1, 0xAAAAAAAAAAAAAAAAULL); // == IA
    test_arm64_pauth_cp_reg_write(uc, APDAKeyHi_EL1, 0xBBBBBBBBBBBBBBBBULL);
    test_arm64_pauth_cp_reg_write(uc, APDBKeyLo_EL1, 0xEEEEEEEEEEEEEEEEULL);
    test_arm64_pauth_cp_reg_write(uc, APDBKeyHi_EL1, 0xFFFFFFFFFFFFFFFFULL);
    test_arm64_pauth_cp_reg_write(uc, APGAKeyLo_EL1, 0x0123456789ABCDEFULL);
    test_arm64_pauth_cp_reg_write(uc, APGAKeyHi_EL1, 0x0123456789ABCDEFULL);
}

static void test_arm64_pauth_vanilla(void) {
    // PAuth test w/o using any uc_ctl interfaces, just PAuth on the CPU.

    uc_engine *uc;
    const char code_paciza_x1[] = "\xe1\x23\xc1\xda"; // paciza x1
    const char code_autiza_x1[] = "\xe1\x33\xc1\xda"; // autiza x1
    const char code_autizb_x1[] = "\xe1\x37\xc1\xda"; // autizb x1
    const char code_autdza_x1[] = "\xe1\x3b\xc1\xda"; // autdza x1
    const char code_autia_x1_x0[] = "\x01\x10\xc1\xda"; // autia x1, x0
    const char code_xpaci_x1[] = "\xe1\x43\xc1\xda"; // xpaci x1

    // We expect a PAC added somewhere in pac_mask bits in order to make the
    // test agnostic of TxSZ and TBI.

    const uint64_t some_unsigned_pointer = 0x0000aaaabbbbccccULL;
    const uint64_t pac_mask = 0xffff000000000000ULL & ~(1ULL << 55);

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX));
    OK(uc_mem_map(uc, code_start, code_len, UC_PROT_ALL));

    test_arm64_pauth_check_cpu_feat(uc);
    test_arm64_pauth_setup(uc, SCTLR_EL1_EnIA | SCTLR_EL1_EnIB);

    // Verify that paciza signs a pointer.

    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &some_unsigned_pointer));
    OK(uc_mem_write(uc, code_start, code_paciza_x1, sizeof(code_paciza_x1)));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code_paciza_x1) - 1, 0, 0));
    uint64_t signed_pointer = 0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &signed_pointer));
    TEST_CHECK(signed_pointer != some_unsigned_pointer);
    TEST_CHECK((signed_pointer & pac_mask) != 0);

    // Verify that xpaci results in original pointer.

    OK(uc_mem_write(uc, code_start, code_xpaci_x1, sizeof(code_xpaci_x1)));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code_xpaci_x1) - 1, 0, 0));
    uint64_t stripped_pointer = 0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &stripped_pointer));
    TEST_CHECK(stripped_pointer == some_unsigned_pointer);

    // Verify autia behaviour.

    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &some_unsigned_pointer));
    OK(uc_mem_write(uc, code_start, code_autiza_x1, sizeof(code_autiza_x1)));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code_autiza_x1) - 1, 0, 0));
    uint64_t authenticated_pointer = 0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &authenticated_pointer));
    TEST_CHECK((authenticated_pointer & pac_mask) != 0); // unsigned pointer is invalid

    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &signed_pointer));
    OK(uc_mem_write(uc, code_start, code_autiza_x1, sizeof(code_autiza_x1)));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code_autiza_x1) - 1, 0, 0));
    authenticated_pointer = 0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &authenticated_pointer));
    TEST_CHECK((authenticated_pointer & pac_mask) == 0); // signed pointer is valid

    uint64_t diversifier = 1337;
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &signed_pointer));
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &diversifier));
    OK(uc_mem_write(uc, code_start, code_autia_x1_x0, sizeof(code_autia_x1_x0)));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code_autia_x1_x0) - 1, 0, 0));
    authenticated_pointer = 0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &authenticated_pointer));
    TEST_CHECK((authenticated_pointer & pac_mask) != 0); // wrong diversifier is invalid

    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &signed_pointer));
    OK(uc_mem_write(uc, code_start, code_autizb_x1, sizeof(code_autizb_x1)));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code_autizb_x1) - 1, 0, 0));
    authenticated_pointer = 0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &authenticated_pointer));
    TEST_CHECK((authenticated_pointer & pac_mask) != 0); // wrong but enabled key is invalid

    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &signed_pointer));
    OK(uc_mem_write(uc, code_start, code_autdza_x1, sizeof(code_autdza_x1)));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code_autdza_x1) - 1, 0, 0));
    authenticated_pointer = 0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &authenticated_pointer));
    TEST_CHECK((authenticated_pointer & pac_mask) != 0); // disabled but same value key is invalid

    OK(uc_close(uc));
}

static void test_arm64_pauth_ctl(void)
{
    // PAuth test for the uc_ctl interfaces.

    uc_engine *uc;
    const char code_paciza_x1[] = "\xe1\x23\xc1\xda"; // paciza x1

    // We expect a PAC added somewhere in pac_mask bits in order to make the
    // test agnostic of TxSZ and TBI.

    const uint64_t some_unsigned_pointer = 0x0000aaaabbbbccccULL;
    const uint64_t pac_mask = 0xffff000000000000ULL & ~(1ULL << 55);

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX));
    OK(uc_mem_map(uc, code_start, code_len, UC_PROT_ALL));

    test_arm64_pauth_check_cpu_feat(uc);
    test_arm64_pauth_setup(uc, SCTLR_EL1_EnIA | SCTLR_EL1_EnIB);

    // Verify that paciza and uc_ctl_pauth_sign() result in the same signed
    // pointer.

    OK(uc_mem_write(uc, code_start, code_paciza_x1, sizeof(code_paciza_x1)));
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &some_unsigned_pointer));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code_paciza_x1) - 1, 0, 0));
    uint64_t signed_pointer_paciza = 0;
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, &signed_pointer_paciza));
    TEST_CHECK(signed_pointer_paciza != some_unsigned_pointer);
    TEST_CHECK((signed_pointer_paciza & pac_mask) != 0);

    uint64_t signed_pointer = 0;
    OK(uc_ctl_pauth_sign(uc, some_unsigned_pointer, UC_ARM64_PAUTH_KEY_IA, 0, &signed_pointer));
    TEST_CHECK(signed_pointer == signed_pointer_paciza);

    // Verify that stripping the PAC results in the original pointer.

    uint64_t stripped_pointer = 0;
    OK(uc_ctl_pauth_strip(uc, signed_pointer, UC_ARM64_PAUTH_KEY_IA, &stripped_pointer));
    TEST_CHECK(stripped_pointer == some_unsigned_pointer);

    // Verify that authenticating works as expected.

    bool valid = true;
    OK(uc_ctl_pauth_auth(uc, some_unsigned_pointer, UC_ARM64_PAUTH_KEY_IA, 0, &valid));
    TEST_CHECK(!valid); // unsigned pointer
    valid = false;
    OK(uc_ctl_pauth_auth(uc, signed_pointer, UC_ARM64_PAUTH_KEY_IA, 0, &valid));
    TEST_CHECK(valid);  // signed pointer
    valid = true;
    OK(uc_ctl_pauth_auth(uc, signed_pointer, UC_ARM64_PAUTH_KEY_IA, 1337, &valid));
    TEST_CHECK(!valid); // wrong diversifier
    valid = true;
    OK(uc_ctl_pauth_auth(uc, signed_pointer, UC_ARM64_PAUTH_KEY_IB, 0, &valid));
    TEST_CHECK(!valid); // wrong but enabled key
    valid = true;
    OK(uc_ctl_pauth_auth(uc, signed_pointer, UC_ARM64_PAUTH_KEY_DA, 0, &valid));
    TEST_CHECK(!valid); // disabled but same value key

    OK(uc_close(uc));
}

enum Arm64AtomicKind {
#define UC_ARM64_ATOMIC_KIND(Name) Arm64Atomic##Name,
#include "arm64_atomic_cases.inc"
#undef UC_ARM64_ATOMIC_KIND
};

static void test_arm64_atomic_minmax(void)
{
#define UC_ARM64_ATOMIC_VALUE(Name, Value) enum { Name = Value };
#define UC_ARM64_ATOMIC_WIDE(Name, Value) const uint64_t Name = Value;
#define UC_ARM64_ATOMIC_TEXT(Name, Value) const char Name[] = Value;
#include "arm64_atomic_cases.inc"
#undef UC_ARM64_ATOMIC_VALUE
#undef UC_ARM64_ATOMIC_WIDE
#undef UC_ARM64_ATOMIC_TEXT
    static const struct {
        const char *Name;
        enum Arm64AtomicKind Kind;
        unsigned Width;
        uint32_t Word;
    } Cases[] = {
#define UC_ARM64_ATOMIC_CASE(Name, Kind, Width, Word)                          \
    {#Name, Arm64Atomic##Kind, Width, Word},
#include "arm64_atomic_cases.inc"
#undef UC_ARM64_ATOMIC_CASE
    };
    static const struct {
        unsigned Width;
        uint64_t Before, Source, Expected[4];
    } Inputs[] = {
#define UC_ARM64_ATOMIC_INPUT(Width, Before, Source, SMin, SMax, UMin, UMax)   \
    {Width, Before, Source, {SMin, SMax, UMin, UMax}},
#include "arm64_atomic_cases.inc"
#undef UC_ARM64_ATOMIC_INPUT
    };
    const unsigned Results[] = {0, ResultRegister, AddressRegister,
                                RegisterMask};
    for (unsigned C = 0; C < sizeof(Cases) / sizeof(Cases[0]); ++C) {
        const unsigned Width = Cases[C].Width;
        const uint64_t Mask = Width == sizeof(uint64_t)
                                  ? UINT64_MAX
                                  : (UINT64_C(1) << (Width * CHAR_BIT)) - 1;
        for (unsigned R = 0; R < sizeof(Results) / sizeof(Results[0]); ++R) {
            const unsigned Result = Results[R];
            const uint32_t Word = (Cases[C].Word & ~RegisterMask) | Result;
            unsigned char Code[InstructionBytes];
            for (unsigned B = 0; B < sizeof(Code); ++B)
                Code[B] = (unsigned char)(Word >> (B * CHAR_BIT));
            uc_engine *UC;
            uc_common_setup(&UC, UC_ARCH_ARM64, UC_MODE_ARM, (const char *)Code,
                            sizeof(Code), UC_CPU_ARM64_MAX);
            for (unsigned I = 0; I < sizeof(Inputs) / sizeof(Inputs[0]); ++I) {
                if (Inputs[I].Width != Width)
                    continue;
                unsigned char Memory[sizeof(uint64_t)];
                for (unsigned B = 0; B < sizeof(Memory); ++B)
                    Memory[B] =
                        (unsigned char)(Inputs[I].Before >> (B * CHAR_BIT));
                OK(uc_mem_write(UC, DataAddress, Memory, sizeof(Memory)));
                uint64_t Source = Inputs[I].Source, Target = ResultSeed;
                uint64_t Address = DataAddress, Flags = InitialFlags;
                uint64_t Stack = StackSeed, PC;
                OK(uc_reg_write(UC, UC_ARM64_REG_X0, &Source));
                OK(uc_reg_write(UC, UC_ARM64_REG_X2, &Target));
                OK(uc_reg_write(UC, UC_ARM64_REG_X4, &Address));
                OK(uc_reg_write(UC, UC_ARM64_REG_NZCV, &Flags));
                OK(uc_reg_write(UC, UC_ARM64_REG_SP, &Stack));
                OK(uc_emu_start(UC, code_start, code_start + sizeof(Code), 0,
                                1));
                OK(uc_mem_read(UC, DataAddress, Memory, sizeof(Memory)));
                uint64_t After = 0;
                for (unsigned B = 0; B < sizeof(Memory); ++B)
                    After |= (uint64_t)Memory[B] << (B * CHAR_BIT);
                TEST_CHECK(After == ((Inputs[I].Before & ~Mask) |
                                     Inputs[I].Expected[Cases[C].Kind]));
                TEST_MSG(CaseFailure, Cases[C].Name, I, Result);
                OK(uc_reg_read(UC, UC_ARM64_REG_X0, &Source));
                OK(uc_reg_read(UC, UC_ARM64_REG_X2, &Target));
                OK(uc_reg_read(UC, UC_ARM64_REG_X4, &Address));
                OK(uc_reg_read(UC, UC_ARM64_REG_NZCV, &Flags));
                OK(uc_reg_read(UC, UC_ARM64_REG_SP, &Stack));
                OK(uc_reg_read(UC, UC_ARM64_REG_PC, &PC));
                const uint64_t Old = Inputs[I].Before & Mask;
                TEST_CHECK(Source == (Result == 0 ? Old : Inputs[I].Source));
                TEST_CHECK(Target ==
                           (Result == ResultRegister ? Old : ResultSeed));
                TEST_CHECK(Address ==
                           (Result == AddressRegister ? Old : DataAddress));
                TEST_CHECK(Flags == InitialFlags);
                TEST_CHECK(Stack == StackSeed);
                TEST_CHECK(PC == code_start + sizeof(Code));
                TEST_MSG(CaseFailure, Cases[C].Name, I, Result);
            }
            OK(uc_close(UC));
        }
    }
}

/* Guest instructions can set exception flags and saturation independently.
 * Replacing one half of FPSCR must preserve the other half. */
static void test_arm64_fp_control_and_status(void)
{
    static const char code[] = {
        0x02, 0x18, 0x21, 0x1e, /* fdiv s2, s0, s1 */
        0x64, 0x0c, 0x23, 0x4e, /* sqadd v4.16b, v3.16b, v3.16b */
        0x08, 0x44, 0x3b, 0xd5, /* mrs x8, fpcr */
        0x29, 0x44, 0x3b, 0xd5, /* mrs x9, fpsr */
    };
    const uint64_t q3[] = {0, UINT64_C(0x7f00000000000000)};
    const uint32_t one = 0x3f800000, zero = 0;
    uint32_t control = (1u << 22) | (1u << 19);
    uint32_t status = 0xa0000000, pending = 0, after = 0;
    uint64_t x8 = 0, x9 = 0;
    uc_engine *uc;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code),
                    UC_CPU_ARM64_MAX);
    OK(uc_reg_write(uc, UC_ARM64_REG_S0, &one));
    OK(uc_reg_write(uc, UC_ARM64_REG_S1, &zero));
    OK(uc_reg_write(uc, UC_ARM64_REG_Q3, q3));
    OK(uc_reg_write(uc, UC_ARM64_REG_FPSR, &status));
    OK(uc_emu_start(uc, code_start, code_start + 8, 0, 0));
    OK(uc_reg_write(uc, UC_ARM64_REG_FPCR, &control));
    OK(uc_reg_read(uc, UC_ARM64_REG_FPSR, &pending));
    TEST_CHECK(pending == (status | 0x08000002)); /* QC and DZC */

    status = 0x50000001;
    OK(uc_reg_write(uc, UC_ARM64_REG_FPSR, &status));
    OK(uc_reg_read(uc, UC_ARM64_REG_FPCR, &after));
    TEST_CHECK(after == control);
    OK(uc_emu_start(uc, code_start + 8, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_ARM64_REG_X8, &x8));
    OK(uc_reg_read(uc, UC_ARM64_REG_X9, &x9));
    TEST_CHECK(x8 == control && x9 == status);
    OK(uc_close(uc));
}

// FPCR and FPSR are computed from the saved CPU state, including fields that an
// x86 compiler reads with aligned vector operands.
static void test_arm64_context_reads_fp_status(void)
{
    uc_engine *uc;
    uc_context *context;
    uint32_t fpcr = 0, fpsr = 0, saved_fpcr = 0, saved_fpsr = 0;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    fpcr = 0x00c00000;
    fpsr = 0x10;
    OK(uc_reg_write(uc, UC_ARM64_REG_FPCR, &fpcr));
    OK(uc_reg_write(uc, UC_ARM64_REG_FPSR, &fpsr));
    OK(uc_context_alloc(uc, &context));
    OK(uc_context_save(uc, context));
    OK(uc_context_reg_read(context, UC_ARM64_REG_FPCR, &saved_fpcr));
    OK(uc_context_reg_read(context, UC_ARM64_REG_FPSR, &saved_fpsr));
    TEST_CHECK(saved_fpcr == fpcr);
    TEST_CHECK(saved_fpsr == fpsr);
    OK(uc_context_free(context));
    OK(uc_close(uc));
}

static void test_arm64_context(void)
{
    for (int model = 0; model < UC_CPU_ARM64_ENDING; model++) {
        uc_engine *uc;
        uc_engine *uc2;
        uc_context *ctx;

        OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
        OK(uc_ctl_set_cpu_model(uc, model));

        OK(uc_context_alloc(uc, &ctx));
        OK(uc_context_save(uc, ctx));

        OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc2));
        OK(uc_ctl_set_cpu_model(uc2, model));

        OK(uc_context_restore(uc2, ctx));

        // One of these will abort on a double-free for bug-afflicted CPU models.
        OK(uc_context_free(ctx));
        OK(uc_close(uc));
        OK(uc_close(uc2));
    }
}

static void test_arm64_context_hw_breakpoint(void)
{
    uc_engine *uc;
    uc_context *ctx;
    // msr dbgbcr0_el1, x0
    // msr dbgbcr0_el1, x1
    // msr dbgbcr0_el1, x0
    char code[] = "\xa0\x00\x10\xd5\xa1\x00\x10\xd5\xa0\x00\x10\xd5";
    // E=1, BAS=0b1111: unlinked address match breakpoint
    uint64_t r_x0 = 0x1e1;
    uint64_t r_x1 = 0;
    uc_arm64_cp_reg dbgbcr0 = {0, 0, 2, 0, 5, 0};

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_A72);
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &r_x0));
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &r_x1));

    // The guest enabling the breakpoint allocates it.
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));

    // Disabling it frees it again, then the restore re-enables it.
    OK(uc_emu_start(uc, code_start + 4, code_start + 8, 0, 0));
    OK(uc_context_restore(uc, ctx));
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &dbgbcr0));
    TEST_CHECK(dbgbcr0.val == r_x0);

    // Updating the breakpoint must not touch the freed one.
    OK(uc_emu_start(uc, code_start + 8, code_start + 12, 0, 0));

    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* The dedicated register takes four bytes. Read the full system register
 * to catch a sign extension into the high word. */
static void test_arm64_cpacr_word(void)
{
    uc_engine *uc;
    uc_arm64_cp_reg cpacr = {1, 0, 3, 0, 2, 0};
    uint32_t value = 0x80330000;
    size_t size = sizeof(value);

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_reg_write2(uc, UC_ARM64_REG_CPACR_EL1, &value, &size));
    TEST_CHECK(size == sizeof(value));
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &cpacr));
    TEST_CHECK(cpacr.val == value);
    OK(uc_close(uc));
}

/* Values embedded in a byte buffer have no alignment guarantee. Keep
 * surrounding bytes and the selector fields of a system register intact. */
static void test_arm64_register_buffers(void)
{
    uc_engine *uc;
    uc_arm64_cp_reg nzcv = {4, 2, 3, 3, 0, 0xa0000000};
    uint64_t x = 0x0123456789abcdefULL;
    uint32_t w = 0xc0ffee01;
    uint64_t q[2] = {0x8877665544332211ULL, 0xff00abba01020304ULL};
    uint16_t h = 0xabcd;
    int regs[] = {UC_ARM64_REG_X3, UC_ARM64_REG_W4, UC_ARM64_REG_Q5,
                  UC_ARM64_REG_H6, UC_ARM64_REG_CP_REG};
    const void *data[] = {&x, &w, q, &h, &nzcv};
    size_t sizes[] = {sizeof(x), sizeof(w), sizeof(q), sizeof(h),
                      sizeof(nzcv)};
    enum { Count = sizeof(regs) / sizeof(regs[0]) };
    union buffer {
        uint64_t align;
        unsigned char bytes[sizeof(nzcv) + 2];
    } in[Count], out[Count];
    void *src[Count], *dst[Count];

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    memset(in, 0x55, sizeof(in));
    memset(out, 0x55, sizeof(out));
    for (int i = 0; i < Count; i++) {
        src[i] = in[i].bytes + 1;
        dst[i] = out[i].bytes + 1;
        memcpy(src[i], data[i], sizes[i]);
        memset(dst[i], 0, sizes[i]);
    }
    memcpy(dst[Count - 1], &nzcv, offsetof(uc_arm64_cp_reg, val));
    OK(uc_reg_write_batch(uc, regs, src, Count));
    regs[2] = UC_ARM64_REG_V5;
    OK(uc_reg_read_batch(uc, regs, dst, Count));
    TEST_CHECK(!memcmp(in, out, sizeof(in)));
    OK(uc_close(uc));
}

/* Later aliases see earlier writes. Only a live CPU can look up NZCV
 * through the system register table. */
static void test_arm64_batch_writes(void)
{
    uc_engine *uc;
    uc_context *ctx;
    uint64_t x = 0x123456789abcdef0ULL, got = 0;
    uint32_t w = 0xfedcba98, flags = 0;
    uint64_t v[2] = {0x0102030405060708ULL, 0x1112131415161718ULL};
    uint64_t q[2] = {0};
    uc_arm64_cp_reg nzcv = {4, 2, 3, 3, 0, 0x60000000};
    int regs[] = {UC_ARM64_REG_X29, UC_ARM64_REG_V31, UC_ARM64_REG_CP_REG,
                  UC_ARM64_REG_W29, UC_ARM64_REG_D31};
    void *vals[] = {&x, v, &nzcv, &w, &x};
    const void *limited[] = {&x, v, &nzcv};
    size_t sizes[] = {sizeof(v), sizeof(v) - 1, sizeof(nzcv)};

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));

    OK(uc_reg_write_batch(uc, regs, vals, 5));
    OK(uc_reg_read(uc, UC_ARM64_REG_X29, &got));
    OK(uc_reg_read(uc, UC_ARM64_REG_Q31, q));
    OK(uc_reg_read(uc, UC_ARM64_REG_NZCV, &flags));
    TEST_CHECK(got == 0x12345678fedcba98ULL);
    TEST_CHECK(q[0] == x && q[1] == v[1]);
    TEST_CHECK(flags == nzcv.val);

    /* A short vector stops the batch before the system register. */
    nzcv.val = 0;
    uc_assert_err(UC_ERR_OVERFLOW,
                  uc_reg_write_batch2(uc, regs, limited, sizes, 3));
    TEST_CHECK(sizes[0] == sizeof(x) && sizes[1] == sizeof(v) - 1);
    OK(uc_reg_read(uc, UC_ARM64_REG_X29, &got));
    OK(uc_reg_read(uc, UC_ARM64_REG_Q31, q));
    OK(uc_reg_read(uc, UC_ARM64_REG_NZCV, &flags));
    TEST_CHECK(got == x && q[0] == x && q[1] == v[1]);
    TEST_CHECK(flags == 0x60000000);

    uc_assert_err(UC_ERR_ARG, uc_context_reg_write_batch(ctx, regs, vals, 5));
    OK(uc_context_reg_read(ctx, UC_ARM64_REG_X29, &got));
    OK(uc_context_reg_read(ctx, UC_ARM64_REG_Q31, q));
    TEST_CHECK(got == x);
    TEST_CHECK(q[0] == v[0] && q[1] == v[1]);
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* Keep program order across register classes, including repeated outputs
 * and a caller that reuses a later register ID as an output slot. */
static void test_arm64_batch_reads(void)
{
    uc_engine *uc;
    uint32_t next = UC_ARM64_REG_X28, w = 0;
    uint64_t x = 0xabcdef0112345678ULL, last = 0;
    uint64_t v[2] = {0x123456789abcdef0ULL, 0xffeeddccbbaa9988ULL};
    uint64_t q[2] = {0x1020304050607080ULL, 0x0102030405060708ULL};
    uint64_t got[2] = {0}, a[2] = {0}, b[2] = {0};
    uint64_t alias[2] = {0};
    int regs[] = {UC_ARM64_REG_W28, UC_ARM64_REG_W0, UC_ARM64_REG_Q0,
                  UC_ARM64_REG_X0,  UC_ARM64_REG_V0, UC_ARM64_REG_V31,
                  UC_ARM64_REG_Q31, UC_ARM64_REG_Q0, UC_ARM64_REG_X29};
    void *out[] = {&w, &regs[2], got, &last, a, b, alias, alias, &last};

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_reg_write(uc, UC_ARM64_REG_W0, &next));
    OK(uc_reg_write(uc, UC_ARM64_REG_X28, &x));
    OK(uc_reg_write(uc, UC_ARM64_REG_X29, &x));
    OK(uc_reg_write(uc, UC_ARM64_REG_Q0, q));
    OK(uc_reg_write(uc, UC_ARM64_REG_V31, v));
    OK(uc_reg_read_batch(uc, regs, out, sizeof(regs) / sizeof(regs[0])));
    TEST_CHECK(w == (uint32_t)x && regs[2] == UC_ARM64_REG_X28);
    TEST_CHECK(got[0] == x && got[1] == 0);
    TEST_CHECK(!memcmp(a, q, sizeof(q)) && !memcmp(b, v, sizeof(v)));
    TEST_CHECK(!memcmp(alias, q, sizeof(q)));
    TEST_CHECK(last == x);
    OK(uc_close(uc));
}

/* The W read chooses the next register. Its Q read then sets the
 * capacities for the following Q and X reads, in host byte order. */
static void test_arm64_batch_read_sizes(void)
{
    uc_engine *uc;
    uint32_t next = UC_ARM64_REG_Q0;
    uint64_t q[2] = {0x0102030405060708ULL, 0xffeeddccbbaa9988ULL};
    uint64_t x = 0x987654321abcdef0ULL, last = 0;
    uint64_t got[2] = {0};
    int regs[] = {UC_ARM64_REG_W0, UC_ARM64_REG_X1, UC_ARM64_REG_Q1,
                  UC_ARM64_REG_X30};
    size_t limits[sizeof(q) / sizeof(size_t)] = {sizeof(q) - 1, sizeof(x)};
    size_t sizes[2 + sizeof(q) / sizeof(size_t)] = {
        sizeof(q), sizeof(q), sizeof(q), sizeof(x) - 1};
    void *out[] = {&regs[1], &sizes[2], got, &last};

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_reg_write(uc, UC_ARM64_REG_W0, &next));
    OK(uc_reg_write(uc, UC_ARM64_REG_Q0, limits));
    OK(uc_reg_write(uc, UC_ARM64_REG_Q1, q));
    OK(uc_reg_write(uc, UC_ARM64_REG_X30, &x));

    OK(uc_reg_read_batch2(uc, NULL, NULL, NULL, 0));
    OK(uc_reg_read_batch2(uc, NULL, NULL, NULL, -1));
    uc_assert_err(UC_ERR_OVERFLOW,
                  uc_reg_read_batch2(uc, regs + 3, out + 3, sizes + 3, 1));
    TEST_CHECK(sizes[3] == sizeof(x) - 1 && last == 0);
    sizes[3] = sizeof(q);
    OK(uc_reg_read_batch2(uc, regs + 3, out + 3, sizes + 3, 1));
    TEST_CHECK(sizes[3] == sizeof(x) && last == x);

    last = 0;
    sizes[3] = 0;
    uc_assert_err(UC_ERR_OVERFLOW,
                  uc_reg_read_batch2(uc, regs, out, sizes, 4));
    TEST_CHECK(regs[1] == UC_ARM64_REG_Q0);
    TEST_CHECK(sizes[0] == sizeof(next) && sizes[1] == sizeof(q));
    TEST_CHECK(sizes[2] == sizeof(q) - 1 && sizes[3] == sizeof(x));
    TEST_CHECK(got[0] == 0 && got[1] == 0 && last == 0);

    limits[0] = sizeof(q);
    OK(uc_reg_write(uc, UC_ARM64_REG_Q0, limits));
    OK(uc_reg_read_batch2(uc, regs, out, sizes, 4));
    TEST_CHECK(sizes[2] == sizeof(q) && sizes[3] == sizeof(x));
    TEST_CHECK(!memcmp(got, q, sizeof(q)) && last == x);
    OK(uc_close(uc));
}

/* The first Q result replaces four more Q IDs. Honor the new IDs even
 * if a transfer stays in the same register bank. */
static void test_arm64_batch_vector_ids(void)
{
    uc_engine *uc;
    int next[] = {UC_ARM64_REG_Q31, UC_ARM64_REG_V31, UC_ARM64_REG_X30,
                  UC_ARM64_REG_Q31};
    int regs[] = {UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2,
                  UC_ARM64_REG_Q3, UC_ARM64_REG_Q4};
    uint64_t vec[2] = {0x123456789abcdef0ULL, 0xcafebabefeedfaceULL};
    uint64_t x = 0x11445566ffff2222ULL;
    uint64_t got[4][2] = {0};
    void *out[] = {regs + 1, got[0], got[1], got[2], got[3]};

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_reg_write(uc, UC_ARM64_REG_Q0, next));
    OK(uc_reg_write(uc, UC_ARM64_REG_V31, vec));
    OK(uc_reg_write(uc, UC_ARM64_REG_X30, &x));
    OK(uc_reg_read_batch(uc, regs, out, 5));
    TEST_CHECK(!memcmp(regs + 1, next, sizeof(next)));
    TEST_CHECK(!memcmp(got[0], vec, sizeof(vec)));
    TEST_CHECK(!memcmp(got[1], vec, sizeof(vec)));
    TEST_CHECK(got[2][0] == x && got[2][1] == 0);
    TEST_CHECK(!memcmp(got[3], vec, sizeof(vec)));
    OK(uc_close(uc));
}

/* The second Q uses the size array as input. Both widths must already
 * be updated. A short third write must leave both vectors intact. */
static void test_arm64_batch_vector_sizes(void)
{
    uc_engine *uc;
    int regs[] = {UC_ARM64_REG_Q0, UC_ARM64_REG_Q31, UC_ARM64_REG_Q0,
                  UC_ARM64_REG_V31};
    uint64_t vec[4] = {0x8899889988998899ULL, 0x55aa55aa55aa55aaULL};
    uint64_t zero[4] = {0}, got[2] = {0};
    size_t sizes[sizeof(vec) / sizeof(size_t)] = {
        sizeof(vec), sizeof(vec), sizeof(got) - 1, sizeof(zero)};
    const void *values[] = {vec, sizes, zero, zero};

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_reg_write_batch2(uc, NULL, NULL, NULL, 0));
    OK(uc_reg_write_batch2(uc, NULL, NULL, NULL, -1));
    uc_assert_err(UC_ERR_OVERFLOW,
                  uc_reg_write_batch2(uc, regs, values, sizes, 4));
    TEST_CHECK(sizes[0] == sizeof(got) && sizes[1] == sizeof(got));
    TEST_CHECK(sizes[2] == sizeof(got) - 1 && sizes[3] == sizeof(zero));
    OK(uc_reg_read(uc, UC_ARM64_REG_V0, got));
    TEST_CHECK(!memcmp(got, vec, sizeof(got)));
    OK(uc_reg_read(uc, UC_ARM64_REG_V31, got));
    TEST_CHECK(!memcmp(got, sizes, sizeof(got)));
    OK(uc_close(uc));
}

static void test_arm64_context_cp_reg(void)
{
    uc_engine *uc;
    uc_context *ctx;
    uc_arm64_cp_reg sctlr = {1, 0, 3, 0, 0, 0x1234};
    uc_arm64_cp_reg nzcv = {4, 2, 3, 3, 0, 0};
    uint32_t flags = 0x60000000;
    uint64_t input = 0xfedcba9876543210ULL, first = 0, last = 0;
    int regs[] = {UC_ARM64_REG_X0, UC_ARM64_REG_CP_REG, UC_ARM64_REG_X0};
    void *values[] = {&first, &nzcv, &last};
    size_t sizes[] = {sizeof(first), 0, sizeof(last)};

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &input));
    OK(uc_reg_write(uc, UC_ARM64_REG_NZCV, &flags));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));

    // A live batch can look up a coprocessor register.
    OK(uc_reg_read_batch(uc, regs, values, 3));
    TEST_CHECK(first == input && nzcv.val == flags && last == input);

    // A saved context has no cp_regs table. Reject before checking capacity
    // or writing the current or any later result.
    uc_assert_err(UC_ERR_ARG,
                  uc_context_reg_read(ctx, UC_ARM64_REG_CP_REG, &sctlr));
    uc_assert_err(UC_ERR_ARG, uc_context_reg_read2(ctx, UC_ARM64_REG_CP_REG,
                                                   &sctlr, &sizes[1]));
    TEST_CHECK(sctlr.val == 0x1234);
    TEST_CHECK(sizes[1] == 0);
    uc_assert_err(UC_ERR_ARG,
                  uc_context_reg_write(ctx, UC_ARM64_REG_CP_REG, &sctlr));

    first = last = nzcv.val = 0;
    uc_assert_err(UC_ERR_ARG, uc_context_reg_read_batch(ctx, regs, values, 3));
    TEST_CHECK(first == input && nzcv.val == 0 && last == 0);
    first = 0;
    uc_assert_err(UC_ERR_ARG,
                  uc_context_reg_read_batch2(ctx, regs, values, sizes, 3));
    TEST_CHECK(first == input && nzcv.val == 0 && last == 0);
    TEST_CHECK(sizes[1] == 0);

    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* A context holds the CPU state alone. FPCR and FPSR writes, whose helper
 * reads the CPU's ID registers, read past it and are refused; the hflags a
 * PSTATE write changes are rebuilt when the context is restored. */
static void test_arm64_context_regs(void)
{
    static const char code[] = "\xe0\x17\x9f\x9a"; /* cset x0, eq */
    uc_engine *uc;
    uc_context *ctx;
    uint32_t fpcr = 0x00c00000, fpsr = 0x1f, pstate = 0;
    uint64_t x0 = 0;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_A72);
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    uc_assert_err(UC_ERR_ARG,
                  uc_context_reg_write(ctx, UC_ARM64_REG_FPCR, &fpcr));
    uc_assert_err(UC_ERR_ARG,
                  uc_context_reg_write(ctx, UC_ARM64_REG_FPSR, &fpsr));
    OK(uc_context_reg_read(ctx, UC_ARM64_REG_PSTATE, &pstate));
    pstate |= 1u << 30; /* Z */
    OK(uc_context_reg_write(ctx, UC_ARM64_REG_PSTATE, &pstate));
    OK(uc_context_restore(uc, ctx));
    OK(uc_context_free(ctx));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &x0));
    TEST_CHECK(x0 == 1);
    OK(uc_close(uc));
}

/* Repetition at 16 or 32 bits would change these 32- and 64-bit lanes. */
static void test_arm64_simd_immediates(void)
{
    const char code[] =
        "\x40\x47\x02\x4f"  // movi v0.4s, #0x5a, lsl #16
        "\x41\xe5\x02\x6f"  // movi v1.2d, #0x00ff0000ff00ff00
        "\x22\xe4\x00\x6f"  // movi v2.2d, #0xff
        "\x03\xe6\x07\x6f"; // movi v3.2d, #0xffffffff00000000
    const uint64_t expected[] = {
        UINT64_C(0x005a0000005a0000), UINT64_C(0x00ff0000ff00ff00),
        UINT64_C(0x00000000000000ff), UINT64_C(0xffffffff00000000),
    };
    uc_engine *uc;
    uint64_t q[2];

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_MAX);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        OK(uc_reg_read(uc, UC_ARM64_REG_Q0 + i, q));
        TEST_CHECK(q[0] == expected[i]);
        TEST_CHECK(q[1] == expected[i]);
    }
    OK(uc_close(uc));
}

static void test_arm64_simd_shift_widths(void)
{
    const char code[] =
        "\x20\x44\xa2\x6e"  // ushl v0.4s, v1.4s, v2.4s
        "\x23\x44\xe2\x6e"; // ushl v3.2d, v1.2d, v2.2d
    const uint64_t values[] = {UINT64_C(0x0123456789abcdef),
                               UINT64_C(0xfedcba9876543210)};
    /* Only the low byte of each count matters. Each 64-bit shift crosses
     * the boundary between its two 32-bit halves. */
    const uint64_t counts[] = {UINT64_C(0xabcd0010ffff0008),
                               UINT64_C(0xffffffff000000f0)};
    uc_engine *uc;
    uint64_t q[2];

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_MAX);
    OK(uc_reg_write(uc, UC_ARM64_REG_Q1, values));
    OK(uc_reg_write(uc, UC_ARM64_REG_Q2, counts));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_ARM64_REG_Q0, q));
    TEST_CHECK(q[0] == UINT64_C(0x45670000abcdef00));
    TEST_CHECK(q[1] == UINT64_C(0x7f6e5d4c00007654));
    OK(uc_reg_read(uc, UC_ARM64_REG_Q3, q));
    TEST_CHECK(q[0] == UINT64_C(0x23456789abcdef00));
    TEST_CHECK(q[1] == UINT64_C(0x0000fedcba987654));
    OK(uc_close(uc));
}

/* MIN * MIN contributes one more than the largest signed lane. Adding
 * it to -1 fits exactly. Subtracting it from -1 must saturate. */
static void test_arm64_rdm_accumulator(void)
{
    static const char code[] =
        "\x20\x84\x42\x6e"  // sqrdmlah v0.8h, v1.8h, v2.8h
        "\x20\x8c\x42\x6e"  // sqrdmlsh v0.8h, v1.8h, v2.8h
        "\x20\x84\x82\x6e"  // sqrdmlah v0.4s, v1.4s, v2.4s
        "\x20\x8c\x82\x6e"; // sqrdmlsh v0.4s, v1.4s, v2.4s
    const uint64_t min_lane[] = {UINT64_C(0x8000800080008000),
                                 UINT64_C(0x8000000080000000)};
    uc_engine *uc;

    uc_common_setup(&uc, UC_ARCH_ARM64, UC_MODE_ARM, code, sizeof(code) - 1,
                    UC_CPU_ARM64_MAX);
    for (unsigned i = 0; i < 4; ++i) {
        uint64_t pc = code_start + 4 * i;
        uint64_t sign = min_lane[i / 2];
        uint64_t src[] = {sign, sign}, dst[] = {UINT64_MAX, UINT64_MAX};
        uint64_t expected = i & 1 ? sign : ~sign;
        uint32_t fpsr = 0;

        OK(uc_reg_write(uc, UC_ARM64_REG_FPSR, &fpsr));
        OK(uc_reg_write(uc, UC_ARM64_REG_Q0, dst));
        OK(uc_reg_write(uc, UC_ARM64_REG_Q1, src));
        OK(uc_reg_write(uc, UC_ARM64_REG_Q2, src));
        OK(uc_emu_start(uc, pc, pc + 4, 0, 0));
        OK(uc_reg_read(uc, UC_ARM64_REG_Q0, dst));
        OK(uc_reg_read(uc, UC_ARM64_REG_FPSR, &fpsr));
        TEST_CHECK(dst[0] == expected && dst[1] == expected);
        TEST_CHECK(fpsr == (i & 1 ? 1u << 27 : 0));
    }
    OK(uc_close(uc));
}

TEST_LIST = {{"test_arm64_context_regs", test_arm64_context_regs},
             {"test_arm64_until", test_arm64_until},
             {"test_arm64_simd_immediates", test_arm64_simd_immediates},
             {"test_arm64_simd_shift_widths", test_arm64_simd_shift_widths},
#define UC_ARM64_ATOMIC_TEST(Name) {#Name, Name},
#include "arm64_atomic_cases.inc"
#undef UC_ARM64_ATOMIC_TEST
             {"test_arm64_code_patching", test_arm64_code_patching},
             {"test_arm64_code_patching_count", test_arm64_code_patching_count},
             {"test_arm64_v8_cas", test_arm64_v8_cas},
             {"test_arm64_read_sctlr", test_arm64_read_sctlr},
             {"test_arm64_hook_insn_mrs", test_arm64_hook_insn_mrs},
             {"test_arm64_hook_insn_wfi", test_arm64_hook_insn_wfi},
             {"test_arm64_correct_address_in_small_jump_hook",
              test_arm64_correct_address_in_small_jump_hook},
             {"test_arm64_correct_address_in_long_jump_hook",
              test_arm64_correct_address_in_long_jump_hook},
             {"test_arm64_block_sync_pc", test_arm64_block_sync_pc},
             {"test_arm64_block_invalid_mem_read_write_sync",
              test_arm64_block_invalid_mem_read_write_sync},
             {"test_arm64_mmu", test_arm64_mmu},
             {"test_arm64_pc_wrap", test_arm64_pc_wrap},
             {"test_arm64_mem_prot_regress", test_arm64_mem_prot_regress},
             {"test_arm64_mem_hook_read_write", test_arm64_mem_hook_read_write},
             {"test_arm64_pc_guarantee", test_arm64_pc_guarantee},
             {"test_arm64_pauth_vanilla", test_arm64_pauth_vanilla},
             {"test_arm64_pauth_ctl", test_arm64_pauth_ctl},
             {"test_arm64_fp_control_and_status",
              test_arm64_fp_control_and_status},
             {"test_arm64_context_reads_fp_status",
              test_arm64_context_reads_fp_status},
             {"test_arm64_context", test_arm64_context},
             {"test_arm64_context_hw_breakpoint",
              test_arm64_context_hw_breakpoint},
             {"test_arm64_cpacr_word", test_arm64_cpacr_word},
             {"test_arm64_register_buffers", test_arm64_register_buffers},
             {"test_arm64_batch_reads", test_arm64_batch_reads},
             {"test_arm64_batch_read_sizes", test_arm64_batch_read_sizes},
             {"test_arm64_batch_writes", test_arm64_batch_writes},
             {"test_arm64_batch_vector_ids", test_arm64_batch_vector_ids},
             {"test_arm64_batch_vector_sizes", test_arm64_batch_vector_sizes},
             {"test_arm64_context_cp_reg", test_arm64_context_cp_reg},
             {"test_arm64_rdm_accumulator", test_arm64_rdm_accumulator},
             {NULL, NULL}};
