/* Modified by NeverD contributors, 2026-12-19: callback flag and PC regressions. */
/* Independently authored regressions for lazy flags at observed accesses. */
/* Modified by NeverD contributors, 2027-01-01: register widths. */
#include "test_word.h"

enum { Code = 0x1000, Data = 0x4000, Page = 0x1000, StatusMask = 0x8c5 };

struct Observation {
    uint64_t AccessPC;
    uint32_t ExpectedFlags;
    unsigned Accesses;
    bool ReplaceFlags;
};

static void code_hook(uc_engine *uc, uint64_t address, uint32_t size,
                      void *opaque)
{
    struct Observation *o = opaque;
    (void)size;
    if (address == o->AccessPC && o->ReplaceFlags) {
        uint32_t flags = 0x202;
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
    }
}

static void memory_hook(uc_engine *uc, uc_mem_type type, uint64_t address,
                        int size, int64_t value, void *opaque)
{
    struct Observation *o = opaque;
    uint32_t flags = 0;
    (void)type;
    (void)address;
    (void)size;
    (void)value;
    ++o->Accesses;
    OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
    TEST_CHECK((flags & StatusMask) == o->ExpectedFlags);
}

static uint32_t shift_flags(uint16_t input)
{
    const uint16_t result = (uint16_t)(input << 1);
    unsigned ones = 0;
    for (unsigned bit = 0; bit < 8; ++bit)
        ones += (result >> bit) & 1;
    return ((input >> 15) & 1) | ((ones % 2 == 0) ? 4 : 0) |
           (result == 0 ? 0x40 : 0) | (result & 0x8000 ? 0x80 : 0) |
           (((input ^ result) & 0x8000) ? 0x800 : 0);
}

static uint64_t read_pc(uc_engine *uc, uc_mode mode)
{
    if (mode == UC_MODE_16) {
        uint16_t ip = 0;
        OK(uc_reg_read(uc, UC_X86_REG_IP, &ip));
        return ip;
    }
    return read_word(uc, mode == UC_MODE_32 ? UC_X86_REG_EIP : UC_X86_REG_RIP);
}

static void run_matrix(unsigned fault, bool replace_flags)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const uint16_t inputs[] = {0, 1, 0x7fff, 0x8000, 0x8001, 0xffff};
    for (unsigned m = 0; m < 3; ++m) {
        for (unsigned write = 0; write < 2; ++write) {
            for (unsigned bounded = 0; bounded < 3; ++bounded) {
                if (replace_flags && bounded == 0)
                    continue;
                for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]);
                     ++i) {
                    uc_engine *uc;
                    uc_hook code, memory;
                    uint8_t bytes[16];
                    size_t n = 0;
                    if (m)
                        bytes[n++] = 0x66;
                    bytes[n++] = 0xd1; /* SHL ax, 1 */
                    bytes[n++] = 0xe0;
                    const size_t access_offset = n;
                    if (m)
                        bytes[n++] = 0x66;
                    bytes[n++] =
                        write ? 0x89 : 0x8b; /* MOV [di], dx / reverse */
                    bytes[n++] = m ? 0x17 : 0x15;
                    bytes[n++] = 0x0f; /* SETA bl */
                    bytes[n++] = 0x97;
                    bytes[n++] = 0xc3;
                    struct Observation o = {
                        Code + access_offset,
                        replace_flags ? 0 : shift_flags(inputs[i]), 0,
                        replace_flags};
                    OK(uc_open(UC_ARCH_X86, modes[m], &uc));
                    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
                    OK(uc_mem_write(uc, Code, bytes, n));
                    if (fault != 1)
                        OK(uc_mem_map(uc, Data, Page,
                                      fault == 2 ? UC_PROT_EXEC : UC_PROT_ALL));
                    uint16_t ax = inputs[i], bx = 0;
                    uint32_t flags = 0x202;
                    OK(uc_reg_write(uc, UC_X86_REG_AX, &ax));
                    if (modes[m] == UC_MODE_16) {
                        const uint16_t di = Data;
                        OK(uc_reg_write(uc, UC_X86_REG_DI, &di));
                    } else {
                        bool wide = modes[m] == UC_MODE_64;
                        int reg = wide ? UC_X86_REG_RDI : UC_X86_REG_EDI;
                        write_word(uc, reg, Data, wide);
                    }
                    OK(uc_reg_write(uc, UC_X86_REG_BX, &bx));
                    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
                    if (bounded)
                        OK(uc_hook_add(uc, &code, UC_HOOK_CODE, code_hook, &o,
                                       bounded == 1 ? 1 : o.AccessPC,
                                       bounded == 1 ? 0 : o.AccessPC));
                    OK(uc_hook_add(uc, &memory,
                                   UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                                   memory_hook, &o, 1, 0));
                    const uc_err expected =
                        fault == 0 ? UC_ERR_OK
                        : fault == 1
                            ? (write ? UC_ERR_WRITE_UNMAPPED
                                     : UC_ERR_READ_UNMAPPED)
                            : (write ? UC_ERR_WRITE_PROT : UC_ERR_READ_PROT);
                    uc_assert_err(expected,
                                  uc_emu_start(uc, Code, Code + n, 0, 0));
                    OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
                    TEST_CHECK((flags & StatusMask) == o.ExpectedFlags);
                    TEST_MSG("mode=%d write=%u hooks=%u input=%x fault=%u",
                             modes[m], write, bounded, inputs[i], fault);
                    if (!fault) {
                        OK(uc_reg_read(uc, UC_X86_REG_BX, &bx));
                        TEST_CHECK((bx & 0xff) ==
                                   ((o.ExpectedFlags & 0x41) ? 0 : 1));
                        TEST_CHECK(o.Accesses == 1);
                    } else {
                        TEST_CHECK(read_pc(uc, modes[m]) == o.AccessPC);
                    }
                    OK(uc_close(uc));
                }
            }
        }
    }
}

static void observed_memory(void)
{
    run_matrix(0, false);
}
static void unmapped_memory(void)
{
    run_matrix(1, false);
}
static void protected_memory(void)
{
    run_matrix(2, false);
}
static void hook_replaced_flags(void)
{
    for (unsigned fault = 0; fault < 3; ++fault)
        run_matrix(fault, true);
}

static void save_flags(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    uc_context *saved = opaque;
    uint32_t flags = 0;
    (void)size;
    TEST_CHECK(pc == Code + 3);
    OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
    TEST_CHECK((flags & 0xcd5) == 0x455);
    OK(uc_context_save(uc, saved));
}

static void save_on_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                          int size, int64_t value, void *opaque)
{
    uint32_t pc = 0;
    TEST_CHECK(type == UC_MEM_WRITE && address == Data && size == 1);
    TEST_CHECK(value == 0);
    OK(uc_reg_read(uc, UC_X86_REG_EIP, &pc));
    save_flags(uc, pc, size, opaque);
}

static void flags_api_widths(void)
{
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    const int regs[] = {UC_X86_REG_FLAGS, UC_X86_REG_EFLAGS, UC_X86_REG_RFLAGS};
    uint16_t word = 0x457;
    uint32_t dword = 0x40047;
    uint64_t qword = UINT64_C(0x200457);
    const void *values[] = {&word, &dword, &qword};

    for (unsigned m = 0; m < 3; ++m) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        for (unsigned r = 0; r < (m == 2 ? 3 : 2); ++r) {
            uint8_t buf[sizeof(uint64_t) + 2];
            size_t width = 2u << r;
            size_t size = width - 1;
            memset(buf, 0x5a, sizeof(buf));
            uc_assert_err(UC_ERR_OVERFLOW,
                          uc_reg_write2(uc, regs[r], values[r], &size));
            uc_assert_err(UC_ERR_OVERFLOW,
                          uc_reg_read2(uc, regs[r], buf + 1, &size));
            TEST_CHECK(buf[1] == 0x5a);
            size = sizeof(uint64_t);
            OK(uc_reg_write2(uc, regs[r], values[r], &size));
            TEST_CHECK(size == width);
            size = sizeof(uint64_t);
            OK(uc_reg_read2(uc, regs[r], buf + 1, &size));
            TEST_CHECK(size == width);
            TEST_CHECK(buf[0] == 0x5a && buf[width + 1] == 0x5a);
            TEST_CHECK(memcmp(buf + 1, values[r], width) == 0);
        }
        OK(uc_close(uc));
    }
}

static void flags_between_runs(void)
{
    /* STD / ADD AL,1 / PUSHF / POP BX or EBX or RBX / ADC DX or EDX,0 /
     * LODSB. Save before reading any flags, overwrite them, then verify
     * both the register API and the instructions consuming lazy flags. */
    const uint8_t code[] = {0xfd, 0x04, 1, 0x9c, 0x5b, 0x83, 0xd2, 0, 0xac};
    const uc_mode modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < sizeof(modes) / sizeof(modes[0]); ++m) {
        uc_engine *uc;
        uc_context *ctx;
        uint32_t a = 0xff, si = Data + 4, sp = Data + Page, flags = 2, dx = 0;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_context_alloc(uc, &ctx));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
        OK(uc_reg_write(uc, UC_X86_REG_EDX, &dx));
        OK(uc_reg_write(uc, UC_X86_REG_ESI, &si));
        OK(uc_reg_write(uc, UC_X86_REG_ESP, &sp));
        OK(uc_emu_start(uc, Code, Code + 3, 0, 0));
        OK(uc_context_save(uc, ctx));
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
        OK(uc_context_reg_read(ctx, UC_X86_REG_EFLAGS, &flags));
        TEST_CHECK((flags & 0xcd5) == 0x455);
        OK(uc_context_restore(uc, ctx));
        OK(uc_emu_start(uc, Code + 3, Code + sizeof(code), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EBX, &flags));
        OK(uc_reg_read(uc, UC_X86_REG_EDX, &dx));
        OK(uc_reg_read(uc, UC_X86_REG_ESI, &si));
        TEST_CHECK((flags & 0xcd5) == 0x455);
        TEST_CHECK(dx == 1);
        TEST_CHECK(si == Data + 3);
        OK(uc_context_free(ctx));
        OK(uc_close(uc));
    }
}

static void hook_saved_flags(void)
{
    /* STD / ADD AL,1 / MOV [EDI],AL / CLD / LODSB. Save at the store,
     * restore after CLD and consume the saved direction in LODSB. */
    const uint8_t bytes[] = {0xfd, 0x04, 1, 0x88, 7, 0xfc, 0xac};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned on_write = 0; on_write < 2; ++on_write) {
            uc_engine *uc;
            uc_context *saved;
            uc_hook hook;
            uint32_t a = 0xff, di = Data, si = Data + 4, flags = 0;
            OK(uc_open(UC_ARCH_X86, modes[m], &uc));
            OK(uc_context_alloc(uc, &saved));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
            OK(uc_mem_write(uc, Code, bytes, sizeof(bytes)));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &di));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &si));
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &a));
            if (on_write) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, save_on_write,
                               saved, 1, 0));
            } else {
                OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, save_flags, saved,
                               Code + 3, Code + 3));
            }
            OK(uc_emu_start(uc, Code, Code + 6, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
            TEST_CHECK((flags & 0xcd5) == 0x55);
            OK(uc_context_reg_read(saved, UC_X86_REG_EFLAGS, &flags));
            TEST_CHECK((flags & 0xcd5) == 0x455);
            OK(uc_context_restore(uc, saved));
            OK(uc_emu_start(uc, Code + 6, Code + sizeof(bytes), 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_ESI, &si));
            TEST_CHECK(si == Data + 3);
            TEST_MSG("mode=%d write=%u si=0x%x", modes[m], on_write, si);
            OK(uc_context_free(saved));
            OK(uc_close(uc));
        }
    }
}

static void replace_and_stop(uc_engine *uc, uint64_t pc, uint32_t size,
                             void *opaque)
{
    uint32_t flags = 0xc47; /* OF, DF, ZF, PF, CF */
    TEST_CHECK(pc == Code + 3 && size == 3);
    ++*(unsigned *)opaque;
    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
    OK(uc_emu_stop(uc));
}

static void hook_stopped_flags(void)
{
    /* An observer replaces the lazy ADD flags before the second ADD.
     * Returning through a cached TB must preserve that replacement. */
    const uint8_t bytes[] = {0x83, 0xc0, 1, 0x83, 0xc3, 1, 0xf4};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_hook hook;
        unsigned seen = 0;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, bytes, sizeof(bytes)));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, replace_and_stop, &seen,
                       Code + 3, Code + 3));
        for (unsigned i = 0; i < 128; ++i) {
            uint32_t flags, a, b;
            uint64_t stopped;
            OK(uc_emu_start(uc, Code, UINT64_MAX, 0, 0));
            stopped = read_pc(uc, modes[m]);
            OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
            OK(uc_reg_read(uc, UC_X86_REG_EAX, &a));
            OK(uc_reg_read(uc, UC_X86_REG_EBX, &b));
            TEST_CHECK(stopped == Code + 3 && seen == i + 1);
            TEST_CHECK(a == i + 1 && b == 0);
            TEST_CHECK((flags & 0xcd5) == 0xc45);
            TEST_MSG("mode=%d run=%u flags=0x%x", modes[m], i, flags);
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"observed_memory", observed_memory},
             {"hook_stopped_flags", hook_stopped_flags},
             {"unmapped_memory", unmapped_memory},
             {"protected_memory", protected_memory},
             {"hook_replaced_flags", hook_replaced_flags},
             {"hook_saved_flags", hook_saved_flags},
             {"flags_between_runs", flags_between_runs},
             {"flags_api_widths", flags_api_widths},
             {NULL, NULL}};
