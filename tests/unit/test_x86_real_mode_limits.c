/* Original real-mode limit regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* Real-mode code may name offsets past 64 KiB with a 32-bit operand size
 * or address size. As both core types of an Intel Core i9-13900H run such
 * code in a 16-bit segment, a near branch to an offset beyond the CS limit
 * raises #GP(0) before it pushes or pops anything, and an access through
 * an offset beyond its segment's limit raises #GP(0), or #SS(0) through
 * SS. The memory past each segment is mapped, so that only the limit can
 * stop these instructions. */
#define CS_SELECTOR 0x0100
#define DS_SELECTOR 0x2000
#define CODE ((uint64_t)CS_SELECTOR << 4)
#define DATA ((uint64_t)DS_SELECTOR << 4)

typedef struct {
    int count;
    uint32_t vector;
} interrupts;

static void on_interrupt(uc_engine *uc, uint32_t vector, void *seen)
{
    ((interrupts *)seen)->count++;
    ((interrupts *)seen)->vector = vector;
    OK(uc_emu_stop(uc));
}

typedef struct {
    uint32_t eax, ebx, esi, esp;
    uint32_t stack_word; /* stored at SS:ESP before the run */
} inputs;

typedef struct {
    uc_err err;
    interrupts seen;
    uint32_t eax, esp;
    uint16_t ip;
    uint8_t stack[8]; /* SS:ESP - 4 to SS:ESP + 3 after the run */
} outcome;

static outcome run(const uint8_t *bytes, size_t size, const inputs *in,
                   uint64_t until)
{
    uc_engine *uc = NULL;
    uc_hook hook;
    outcome out;
    const uint16_t cs = CS_SELECTOR, ds = DS_SELECTOR;
    const uint64_t stack = DATA + (in->esp & 0xffff);

    memset(&out, 0, sizeof(out));
    OK(uc_open(UC_ARCH_X86, UC_MODE_16, &uc));
    OK(uc_mem_map(uc, CODE, 0x11000, UC_PROT_ALL));
    OK(uc_mem_map(uc, DATA, 0x20000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, CODE, bytes, size));
    OK(uc_mem_write(uc, stack, &in->stack_word, 4));
    OK(uc_reg_write(uc, UC_X86_REG_CS, &cs));
    OK(uc_reg_write(uc, UC_X86_REG_DS, &ds));
    OK(uc_reg_write(uc, UC_X86_REG_ES, &ds));
    OK(uc_reg_write(uc, UC_X86_REG_SS, &ds));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &in->eax));
    OK(uc_reg_write(uc, UC_X86_REG_EBX, &in->ebx));
    OK(uc_reg_write(uc, UC_X86_REG_ESI, &in->esi));
    OK(uc_reg_write(uc, UC_X86_REG_ESP, &in->esp));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &out.seen, 1, 0));
    out.err = uc_emu_start(uc, CODE, until ? until : CODE + size, 0, 0);
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &out.eax));
    OK(uc_reg_read(uc, UC_X86_REG_ESP, &out.esp));
    OK(uc_reg_read(uc, UC_X86_REG_IP, &out.ip));
    if (stack >= DATA + 4) {
        OK(uc_mem_read(uc, stack - 4, out.stack, sizeof(out.stack)));
    }
    OK(uc_close(uc));
    return out;
}

/* The branch faulted at IP 0 and left SP and the stack as they were. */
static void check_branch_fault(const outcome *out, const inputs *in)
{
    uint8_t stack[8] = {0};

    memcpy(stack + 4, &in->stack_word, 4);
    TEST_CHECK(out->err == UC_ERR_OK);
    TEST_CHECK(out->seen.count == 1 && out->seen.vector == 13);
    TEST_CHECK(out->ip == 0);
    TEST_CHECK(out->esp == in->esp);
    TEST_CHECK(memcmp(out->stack, stack, sizeof(stack)) == 0);
}

static void test_real_mode_branch_limits(void)
{
    /* jmp, call and jz rel32 to offset 0x10000; jz is taken (ZF set by
     * xor ax, ax first, at offset 0). */
    static const uint8_t jmp[] = {0x66, 0xe9, 0xfa, 0xff, 0x00, 0x00};
    static const uint8_t call[] = {0x66, 0xe8, 0xfa, 0xff, 0x00, 0x00};
    static const uint8_t jz[] = {0x66, 0x0f, 0x84, 0xf9, 0xff, 0x00, 0x00};
    /* jmp eax, call eax, ret and ret 4 to the offset in EAX or popped */
    static const uint8_t jmp_reg[] = {0x66, 0xff, 0xe0};
    static const uint8_t call_reg[] = {0x66, 0xff, 0xd0};
    static const uint8_t ret[] = {0x66, 0xc3};
    static const uint8_t ret_imm[] = {0x66, 0xc2, 0x04, 0x00};
    inputs in = {0x10000, 0, 0, 0x8000, 0x10000};
    outcome out;

    out = run(jmp, sizeof(jmp), &in, 0);
    check_branch_fault(&out, &in);
    out = run(call, sizeof(call), &in, 0);
    check_branch_fault(&out, &in);
    in.eax = 0;
    {
        /* xor ax, ax; jz rel32: the fault is the jz's, at IP 2 */
        uint8_t code[2 + sizeof(jz)] = {0x31, 0xc0};
        memcpy(code + 2, jz, sizeof(jz));
        code[2 + 3] = 0xf7; /* still offset 0x10000 from IP 9 */
        out = run(code, sizeof(code), &in, 0);
        TEST_CHECK(out.seen.count == 1 && out.seen.vector == 13);
        TEST_CHECK(out.ip == 2);
    }
    in.eax = 0x10000;
    out = run(jmp_reg, sizeof(jmp_reg), &in, 0);
    check_branch_fault(&out, &in);
    out = run(call_reg, sizeof(call_reg), &in, 0);
    check_branch_fault(&out, &in);
    out = run(ret, sizeof(ret), &in, 0);
    check_branch_fault(&out, &in);
    out = run(ret_imm, sizeof(ret_imm), &in, 0);
    check_branch_fault(&out, &in);
}

/* A not-taken branch and a target within the limit run as before; a
 * target that is the run's exit stops the run. */
static void test_real_mode_branch_within_limit(void)
{
    /* jz rel32 to 0x10000, not taken: or ax, 1 first clears ZF */
    static const uint8_t not_taken[] = {0x83, 0xc8, 0x01, 0x66, 0x0f, 0x84,
                                        0xf6, 0xff, 0x00, 0x00};
    /* jmp eax to offset 0xfff0, inside the limit */
    static const uint8_t within[] = {0x66, 0xff, 0xe0};
    /* jmp rel32 to offset 0x10000, the run's exit */
    static const uint8_t to_exit[] = {0x66, 0xe9, 0xfa, 0xff, 0x00, 0x00};
    inputs in = {0, 0, 0, 0x8000, 0};
    outcome out;

    out = run(not_taken, sizeof(not_taken), &in, 0);
    TEST_CHECK(out.err == UC_ERR_OK && out.seen.count == 0);
    TEST_CHECK(out.ip == sizeof(not_taken));
    in.eax = 0xfff0;
    out = run(within, sizeof(within), &in, CODE + 0xfff0);
    TEST_CHECK(out.err == UC_ERR_OK && out.seen.count == 0);
    TEST_CHECK(out.ip == 0xfff0);
    out = run(to_exit, sizeof(to_exit), &in, CODE + 0x10000);
    TEST_CHECK(out.err == UC_ERR_OK && out.seen.count == 0);
}

static void test_real_mode_data_limits(void)
{
    /* mov ax, [ebx]; mov ax, [esp]; movsb with ESI */
    static const uint8_t load[] = {0x67, 0x8b, 0x03};
    static const uint8_t stack_load[] = {0x67, 0x8b, 0x04, 0x24};
    static const uint8_t movsb[] = {0x67, 0xa4};
    inputs in = {0x1234, 0x10000, 0, 0x8000, 0};
    outcome out;

    out = run(load, sizeof(load), &in, 0);
    TEST_CHECK(out.seen.count == 1 && out.seen.vector == 13);
    TEST_CHECK(out.ip == 0 && out.eax == 0x1234);
    in.ebx = 0xfffe;
    out = run(load, sizeof(load), &in, 0);
    TEST_CHECK(out.seen.count == 0 && out.ip == sizeof(load));
    in.esp = 0x10000;
    out = run(stack_load, sizeof(stack_load), &in, 0);
    TEST_CHECK(out.seen.count == 1 && out.seen.vector == 12);
    TEST_CHECK(out.ip == 0);
    in.esp = 0x8000;
    in.esi = 0x10000;
    out = run(movsb, sizeof(movsb), &in, 0);
    TEST_CHECK(out.seen.count == 1 && out.seen.vector == 13);
    TEST_CHECK(out.ip == 0);
}

TEST_LIST = {{"test_real_mode_branch_limits", test_real_mode_branch_limits},
             {"test_real_mode_branch_within_limit",
              test_real_mode_branch_within_limit},
             {"test_real_mode_data_limits", test_real_mode_data_limits},
             {NULL, NULL}};
