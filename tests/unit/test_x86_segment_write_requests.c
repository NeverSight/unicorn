/* Original tests of a segment register that a callback writes when it has
 * asked for something else, NeverD contributors, 2026-12-25. Licensed under
 * the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* In protected mode a write of a segment register reads its descriptor, as an
 * instruction does. It works whatever the callback has asked for in front of
 * it, and a stop or a new PC holds behind it. */
enum {
    Code = 0x10000,
    Table = 0x30000,
    Size = 0x1000,
    At = 2,      /* the instruction of the callback */
    Target = 16, /* the new PC */
    End = 32,
    Selector = 0x10,
};

enum { Stop = 1, NewPc = 2 };

static struct {
    unsigned requests;
    bool done;
    uc_err error;
} c;

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    const uint32_t target = Code + Target, selector = Selector;

    if (at != Code + At || c.done) {
        return;
    }
    c.done = true;
    if (c.requests & NewPc) {
        OK(uc_reg_write(uc, UC_X86_REG_EIP, &target));
    }
    if (c.requests & Stop) {
        OK(uc_emu_stop(uc));
    }
    c.error = uc_reg_write(uc, UC_X86_REG_FS, &selector);
}

static void on_read(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                    int64_t value, void *user_data)
{
}

static void check(unsigned requests, bool hooked)
{
    /* null; code; data with the base 0x1234 */
    static const uint8_t descriptors[24] = {
        0, 0,    0,    0, 0,    0,    0,    0,    0xff, 0xff, 0,    0,
        0, 0x9b, 0xcf, 0, 0xff, 0xff, 0x34, 0x12, 0,    0x93, 0xcf, 0};
    const uc_x86_mmr gdtr = {0, Table, sizeof(descriptors) - 1, 0};
    const unsigned stopped_at = requests & NewPc ? Target : At;
    const uint32_t expected_pc =
        Code + (requests & Stop ? stopped_at : (unsigned)End);
    const uint32_t expected_count = (requests & NewPc ? At : 0) + expected_pc -
                                    Code - (requests & NewPc ? Target : 0);
    const uint32_t cr0 = 0x11, zero = 0;
    uint32_t pc, count, selector = 0;
    char code[End];
    uc_engine *uc;
    uc_hook hook;

    memset(code, 0x40, sizeof(code)); /* inc eax */
    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Table, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_mem_write(uc, Table, descriptors, sizeof(descriptors)));
    OK(uc_reg_write(uc, UC_X86_REG_GDTR, &gdtr));
    OK(uc_reg_write(uc, UC_X86_REG_CR0, &cr0));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    if (hooked) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, on_read, NULL, 1, 0));
    }
    memset(&c, 0, sizeof(c));
    c.requests = requests;
    OK(uc_emu_start(uc, Code, Code + End, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EIP, &pc));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &count));
    OK(uc_reg_read(uc, UC_X86_REG_FS, &selector));
    TEST_CHECK(c.done && c.error == UC_ERR_OK &&
               (selector & 0xffff) == Selector && pc == expected_pc &&
               count == expected_count);
    TEST_MSG("requests %u, %s: the write says \"%s\", FS %x, EIP +%x, not "
             "+%x, %u instructions, not %u",
             requests, hooked ? "a read hook" : "no read hook",
             uc_strerror(c.error), selector, pc - Code, expected_pc - Code,
             count, expected_count);
    OK(uc_close(uc));
}

static void test_x86_segment_write_keeps_requests(void)
{
    for (unsigned requests = 0; requests < 4; requests++) {
        check(requests, false);
        check(requests, true);
    }
}

TEST_LIST = {{"test_x86_segment_write_keeps_requests",
              test_x86_segment_write_keeps_requests},
             {NULL, NULL}};
