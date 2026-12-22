/* Original device code regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Code in an executable MMIO region is fetched from the device each time
 * it runs, so a change in what the device returns takes effect at once:
 * across runs, and within a run that calls the code again. */
#define CODE 0x1000
#define DEVICE 0x10000
#define STACK 0x30000

/* mov eax, imm32; ret */
static uint8_t device_code[8] = {0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3};

static uint64_t device_read(uc_engine *uc, uint64_t offset, unsigned size,
                            void *user_data)
{
    uint64_t value = 0;

    for (unsigned i = 0; i < size && offset + i < sizeof(device_code); i++) {
        value |= (uint64_t)device_code[offset + i] << (8 * i);
    }
    return value;
}

static void device_write(uc_engine *uc, uint64_t offset, unsigned size,
                         uint64_t value, void *user_data)
{
}

static uc_engine *open_device(const uint8_t *code, size_t size)
{
    uc_engine *uc;
    const uint64_t rsp = STACK - 0x100;

    device_code[1] = 1;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, STACK - 0x1000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mmio_map(uc, DEVICE, 0x1000, device_read, NULL, device_write, NULL));
    OK(uc_mem_protect(uc, DEVICE, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, CODE, code, size));
    OK(uc_reg_write(uc, UC_X86_REG_RSP, &rsp));
    return uc;
}

static void test_device_code_across_runs(void)
{
    /* mov eax, DEVICE; call rax */
    static const uint8_t code[] = {0xb8, 0x00, 0x00, 0x01, 0x00, 0xff, 0xd0};
    uc_engine *uc = open_device(code, sizeof(code));
    const uint64_t rsp = STACK - 0x100;
    uint64_t rax = 0;

    OK(uc_emu_start(uc, CODE, CODE + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
    TEST_CHECK(rax == 1);

    device_code[1] = 2;
    OK(uc_reg_write(uc, UC_X86_REG_RSP, &rsp));
    OK(uc_emu_start(uc, CODE, CODE + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
    TEST_CHECK(rax == 2);
    TEST_MSG("the second run returned %llu", (unsigned long long)rax);
    OK(uc_close(uc));
}

static void on_call(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    device_code[1]++;
}

static void test_device_code_within_a_run(void)
{
    /* mov ecx, 3; xor ebx, ebx; loop: mov eax, DEVICE; call rax;
     * add ebx, eax; loop loop */
    static const uint8_t code[] = {0xb9, 0x03, 0x00, 0x00, 0x00, 0x31, 0xdb,
                                   0xb8, 0x00, 0x00, 0x01, 0x00, 0xff, 0xd0,
                                   0x01, 0xc3, 0xe2, 0xf5};
    uc_engine *uc = open_device(code, sizeof(code));
    uc_hook hook;
    uint32_t ebx = 0;

    /* Before each call: the device returns 2, 3 and then 4. */
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_call, NULL, CODE + 12,
                   CODE + 12));
    OK(uc_emu_start(uc, CODE, CODE + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EBX, &ebx));
    TEST_CHECK(ebx == 2 + 3 + 4);
    TEST_MSG("ebx %u", ebx);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_device_code_across_runs", test_device_code_across_runs},
             {"test_device_code_within_a_run",
              test_device_code_within_a_run},
             {NULL, NULL}};
