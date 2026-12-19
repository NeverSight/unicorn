/* SPDX-License-Identifier: GPL-2.0-or-later
 * Counted execution must work with pre-existing and chained translations.
 */
#include "unicorn_test.h"

enum { Code = 0x1000, Page = 0x1000, Far = 0x8000 };

static void check_reg(uc_engine *uc, int reg, uint64_t expected)
{
    uint64_t actual = 0;
    OK(uc_reg_read(uc, reg, &actual));
    TEST_CHECK(actual == expected);
    TEST_MSG("reg %d: expected 0x%llx, got 0x%llx", reg,
             (unsigned long long)expected, (unsigned long long)actual);
}

static void test_warm_loop(void)
{
    /* inc eax / dec ecx / jnz start / jmp over int3 */
    const uint8_t code[] = {0xff, 0xc0, 0xff, 0xc9, 0x75, 0xfa, 0xeb, 1, 0xcc};
    const size_t counts[] = {0, 2, 3, 1, 4, 1025, 1023, 1024, 0, 7, 8, 9};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        for (unsigned j = 0; j < sizeof(counts) / sizeof(counts[0]); j++) {
            size_t count = counts[j];
            uint32_t zero = 0, loops = 1000;
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &loops));
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, count));
            check_reg(uc, UC_X86_REG_EAX, count ? (count + 2) / 3 : loops);
            check_reg(uc, UC_X86_REG_ECX, count ? loops - (count + 1) / 3 : 0);
            check_reg(uc, UC_X86_REG_EIP,
                      Code + (count ? 2 * (count % 3) : sizeof(code)));
        }
        OK(uc_close(uc));
    }
}

static void test_indirect_at_limit(void)
{
    /* inc eax / jmp rdi */
    const uint8_t code[] = {0xff, 0xc0, 0xff, 0xe7};
    uc_engine *uc;
    uint64_t target = Far;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &target));
    OK(uc_emu_start(uc, Code, 0, 0, 2));
    check_reg(uc, UC_X86_REG_RIP, Far);
    check_reg(uc, UC_X86_REG_EAX, 1);
    uc_assert_err(UC_ERR_FETCH_UNMAPPED, uc_emu_start(uc, Code, 0, 0, 3));
    check_reg(uc, UC_X86_REG_EAX, 2);
    OK(uc_close(uc));
}

static void test_smc_retry(void)
{
    /* mov [rdi],eax / inc ebx / inc ecx. The store replaces the first
     * INC with two NOPs, forcing a restart before the store commits. */
    const uint8_t code[] = {0x89, 0x07, 0xff, 0xc3, 0xff, 0xc1, 0x90};
    uc_engine *uc;
    uint64_t ptr = Code + 2;
    uint32_t patch = 0xc1ff9090;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &patch));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 4));
    check_reg(uc, UC_X86_REG_RIP, Code + 6);
    check_reg(uc, UC_X86_REG_EBX, 0);
    check_reg(uc, UC_X86_REG_ECX, 1);
    OK(uc_close(uc));
}

static void traced_instruction(uc_engine *uc, uint64_t pc, uint32_t size,
                               void *opaque)
{
    unsigned *n = opaque;
    TEST_CHECK(pc == Code + 2 * (*n % 3));
    ++*n;
}

static void test_callback_transition(void)
{
    const uint8_t code[] = {0xff, 0xc0, 0xff, 0xc9, 0x75, 0xfa, 0xeb, 1, 0xcc};
    uc_engine *uc;
    uc_hook hook;
    unsigned calls = 0;
    uint32_t loops = 12;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &loops));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &loops));
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, traced_instruction, &calls, 1, 0));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 8));
    TEST_CHECK(calls == 8);
    check_reg(uc, UC_X86_REG_RIP, Code + 4);
    check_reg(uc, UC_X86_REG_ECX, 9);
    OK(uc_hook_del(uc, hook));
    OK(uc_close(uc));
}

static void test_page_tail_and_fault(void)
{
    /* inc eax / mov ecx,[rdi] */
    const uint8_t code[] = {0xff, 0xc0, 0x8b, 0x0f};
    uc_engine *uc;
    uint64_t ptr = Far, start = Code + Page - sizeof(code);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Far, Page, UC_PROT_READ));
    OK(uc_mem_write(uc, start, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_emu_start(uc, start, 0, 0, 2));
    check_reg(uc, UC_X86_REG_RIP, Code + Page);
    check_reg(uc, UC_X86_REG_EAX, 1);
    OK(uc_mem_protect(uc, Far, Page, UC_PROT_NONE));
    uc_assert_err(UC_ERR_READ_PROT, uc_emu_start(uc, start, 0, 0, 2));
    check_reg(uc, UC_X86_REG_RIP, start + 2);
    check_reg(uc, UC_X86_REG_EAX, 2);
    OK(uc_close(uc));
}

static void test_repeat(void)
{
    /* A repeated string instruction can branch back to itself. Count
     * exactly as many iterations as the instruction hook would see. */
    const uint8_t code[] = {0xf3, 0xaa, 0xff, 0xc3}; /* rep stosb / inc ebx */
    uc_engine *uc;
    uint64_t ptr = Far;
    uint32_t iterations = 12, byte = 0x5a;
    uint8_t out[12] = {0};
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Far, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &iterations));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &byte));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 7));
    check_reg(uc, UC_X86_REG_RIP, Code);
    check_reg(uc, UC_X86_REG_ECX, 5);
    check_reg(uc, UC_X86_REG_RDI, Far + 7);
    check_reg(uc, UC_X86_REG_EBX, 0);
    OK(uc_mem_read(uc, Far, out, sizeof(out)));
    for (unsigned i = 0; i < sizeof(out); ++i) {
        TEST_CHECK(out[i] == (i < 7 ? byte : 0));
    }
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 20));
    check_reg(uc, UC_X86_REG_RIP, Code + sizeof(code));
    check_reg(uc, UC_X86_REG_ECX, 0);
    check_reg(uc, UC_X86_REG_RDI, Far + sizeof(out));
    check_reg(uc, UC_X86_REG_EBX, 1);
    OK(uc_close(uc));
}

TEST_LIST = {{"repeat", test_repeat},
             {"callback_transition", test_callback_transition},
             {"page_tail_and_fault", test_page_tail_and_fault},
             {"warm_loop", test_warm_loop},
             {"indirect_at_limit", test_indirect_at_limit},
             {"smc_retry", test_smc_retry},
             {NULL, NULL}};
