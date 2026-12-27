/* SPDX-License-Identifier: GPL-2.0-or-later
 * Counted execution must work with pre-existing and chained translations.
 */
#include "unicorn_test.h"

enum { Code = 0x1000, Page = 0x1000, Data = 0x4000, Far = 0x8000 };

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

static void test_counted_loop_tail(void)
{
    /* add rax,rcx / inc edx / dec (r|e)cx / jnz. A 32-bit counter can
     * start with high bits that are visible until the first decrement. */
    uint8_t code[] = {0x48, 0x01, 0xc8, 0xff, 0xc2, 0x48, 0xff, 0xc9,
                      0x75, 0xf6, 0xeb, 1, 0xcc};
    uc_engine *uc;
    const size_t limits[] = {4097, 4096, 4095, 20, 19, 18, 17, 16, 15, 8, 1};
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    for (unsigned wide = 0; wide < 2; ++wide) {
        code[5] = wide ? 0x48 : 0x40;
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_ctl_remove_cache(uc, Code, Code + Page));
        for (unsigned k = 0; k < sizeof(limits) / sizeof(limits[0]); ++k) {
            uint64_t c = UINT64_C(0xabc0000000000400), a = 0, d = 0;
            size_t budget = limits[k];
            unsigned offset = 0;
            OK(uc_reg_write(uc, UC_X86_REG_RCX, &c));
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &a));
            OK(uc_reg_write(uc, UC_X86_REG_RDX, &d));
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, budget));
            for (size_t i = 0; i < budget; ++i) {
                if (offset == 0) {
                    a += c;
                    offset = 3;
                } else if (offset == 3) {
                    d++;
                    offset = 5;
                } else if (offset == 5) {
                    c = wide ? c - 1 : (uint32_t)(c - 1);
                    offset = 8;
                } else if (offset == 8) {
                    offset = c ? 0 : 10;
                } else {
                    offset = sizeof(code);
                    break;
                }
            }
            check_reg(uc, UC_X86_REG_RCX, c);
            check_reg(uc, UC_X86_REG_RAX, a);
            check_reg(uc, UC_X86_REG_RDX, d);
            check_reg(uc, UC_X86_REG_RIP, Code + offset);
        }
    }
    OK(uc_close(uc));
}

static void test_counted_leaf(void)
{
    /* call leaf / add edx,3 / dec ecx / jnz / jmp end
     * leaf: push edx / add eax,edx / pop edx / ret */
    const uint8_t code[] = {0xe8, 9, 0, 0, 0, 0x83, 0xc2, 3, 0xff, 0xc9,
                            0x75, 0xf4, 0xeb, 5, 0x52, 1, 0xd0, 0x5a, 0xc3};
    const uint8_t offsets[] = {0, 14, 15, 17, 18, 5, 8, 10};
    const uint8_t depth[] = {0, 1, 2, 2, 1, 0, 0, 0};
    const uint32_t top = Data + Page, rounds = 43, zero = 0;
    for (unsigned wide = 0; wide < 2; ++wide) {
        uc_engine *uc;
        unsigned slot = wide ? 8 : 4;
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        /* Every position in a complete iteration, including a suspended
         * callee with a live return address and a saved register. */
        for (unsigned i = 0; i < sizeof(offsets); ++i) {
            unsigned done = 16 + i;
            unsigned sum = 3 * done * (done - 1) / 2;
            OK(uc_reg_write(uc, UC_X86_REG_ESP, &top));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &rounds));
            OK(uc_reg_write(uc, UC_X86_REG_EDX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0,
                            done * sizeof(offsets) + i));
            check_reg(uc, UC_X86_REG_EIP, Code + offsets[i]);
            check_reg(uc, UC_X86_REG_ESP, top - slot * depth[i]);
            check_reg(uc, UC_X86_REG_ECX, rounds - done - (i >= 7));
            check_reg(uc, UC_X86_REG_EDX, 3 * (done + (i >= 6)));
            check_reg(uc, UC_X86_REG_EAX, sum + (i >= 3 ? 3 * done : 0));
            uint32_t saved, ret;
            OK(uc_mem_read(uc, top - 2 * slot, &saved, sizeof(saved)));
            OK(uc_mem_read(uc, top - slot, &ret, sizeof(ret)));
            TEST_CHECK(LEINT32(saved) == 3 * (done - (i < 2)));
            TEST_CHECK(LEINT32(ret) == Code + 5);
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

static const uc_mode all_modes[] = {UC_MODE_16, UC_MODE_32, UC_MODE_64};

/* A store into the code of its own block is executed again, alone, before it
 * changes anything: it counts once, wherever the run ends. The byte that is
 * incremented tells how often it has been made. */
static void test_counted_self_store(void)
{
    enum { Nops = 12, Before = 4, After = 3, Warm = 200 };

    for (unsigned i = 0; i < 3 * 2 * Before * (Before + After); i++) {
        const uc_mode mode = all_modes[i % 3];
        const bool warm = i / 3 % 2;
        const unsigned before = i / 6 % Before;
        const unsigned count = i / 6 / Before + 1;
        const uint64_t byte = Code + Nops - 1, data = Data;
        const bool stored = count > before;
        uint8_t code[Nops], value;
        uc_engine *uc;

        if (count > before + After) {
            continue;
        }
        memset(code, 0x90, sizeof(code));
        /* incb (%bx) or (%ebx) or (%rbx) */
        memcpy(code + before, mode == UC_MODE_16 ? "\xfe\x07" : "\xfe\x03", 2);
        OK(uc_open(UC_ARCH_X86, mode, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_EBX, &data));
        for (unsigned j = 0; j < (warm ? Warm : 0); j++) {
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, count));
        }
        OK(uc_reg_write(uc, UC_X86_REG_EBX, &byte));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, count));
        check_reg(uc, UC_X86_REG_EIP, Code + count + stored);
        OK(uc_mem_read(uc, byte, &value, 1));
        TEST_CHECK(value == 0x90 + stored);
        TEST_MSG("%u bits, behind %u others, count %u%s: the byte is %x", mode * 8,
                 before, count, warm ? ", after other runs" : "", value);
        OK(uc_close(uc));
    }
}

static void count_exception(uc_engine *uc, uint32_t number, void *data)
{
    unsigned *calls = data;

    TEST_CHECK(number == 0);
    if (++*calls == 1000) {
        OK(uc_emu_stop(uc));
    }
}

/* A callback of an exception that changes nothing lets the instruction be
 * tried again. Each attempt counts, so that the run ends. */
static void test_counted_attempts(void)
{
    /* nop; nop; div cx or ecx; nop */
    const uint8_t code[] = {0x90, 0x90, 0xf7, 0xf1, 0x90};

    for (unsigned i = 0; i < 3 * 2 * 8; i++) {
        const uc_mode mode = all_modes[i % 3];
        const bool warm = i / 3 % 2;
        const unsigned count = i / 6 + 2;
        uint64_t divisor = 1;
        unsigned calls = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_X86, mode, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, count_exception, &calls, 1, 0));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &divisor));
        for (unsigned j = 0; j < (warm ? 200 : 0); j++) {
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 1000));
        }
        divisor = 0;
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &divisor));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, count));
        check_reg(uc, UC_X86_REG_EIP, Code + 2);
        TEST_CHECK(calls == count - 2);
        TEST_MSG("%u bits, count %u%s: %u attempts", mode * 8, count,
                 warm ? ", after other runs" : "", calls);
        OK(uc_close(uc));
    }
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

struct block_budget {
    unsigned calls, last;
    bool stop, redirect, nest;
};

static void budget_block(uc_engine *uc, uint64_t pc, uint32_t size, void *data)
{
    struct block_budget *s = data;
    TEST_CHECK(pc == Code);
    if (s->calls) {
        TEST_CHECK(s->last == 6);
    }
    ++s->calls;
    s->last = size;
    if (s->calls == 2) {
        if (s->stop) {
            OK(uc_emu_stop(uc));
        } else if (s->redirect) {
            uint32_t dest = Code + 16;
            OK(uc_reg_write(uc, UC_X86_REG_EIP, &dest));
        } else if (s->nest) {
            OK(uc_emu_start(uc, Code + 16, Code + 18, 0, 0));
        }
    }
}

static void test_counted_blocks(void)
{
    /* INC EAX / DEC ECX / JNZ start, plus an independent INC EDX. */
    const uint8_t code[] = {0xff, 0xc0, 0xff, 0xc9, 0x75, 0xfa};
    const uint8_t other[] = {0xff, 0xc2};
    const unsigned counts[] = {2, 387, 4, 1, 3, 8, 6, 17, 18, 2, 13, 15};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_hook h;
        struct block_budget s;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_mem_write(uc, Code + 16, other, sizeof(other)));
        OK(uc_hook_add(uc, &h, UC_HOOK_BLOCK, budget_block, &s, Code, Code));
        for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); ++i) {
            uint32_t zero = 0, loops = 200, n = counts[i];
            s = (struct block_budget){0};
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &loops));
            OK(uc_emu_start(uc, Code, Code + 6, 0, n));
            check_reg(uc, UC_X86_REG_EIP, Code + 2 * (n % 3));
            check_reg(uc, UC_X86_REG_EAX, (n + 2) / 3);
            check_reg(uc, UC_X86_REG_ECX, loops - (n + 1) / 3);
            TEST_CHECK(s.calls == (n + 2) / 3);
            TEST_MSG("budget %u, callbacks %u", n, s.calls);
            TEST_CHECK(s.last == 2 * (1 + (n - 1) % 3));
            TEST_MSG("budget %u, final block size %u", n, s.last);
        }
        for (unsigned action = 0; action < 3; ++action) {
            uint32_t zero = 0, loops = 8;
            s = (struct block_budget){.stop = action == 0,
                                      .redirect = action == 1,
                                      .nest = action == 2};
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_EDX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &loops));
            OK(uc_emu_start(uc, Code, Code + 6, 0, 4));
            TEST_CHECK(s.calls == 2);
            check_reg(uc, UC_X86_REG_EIP, s.stop ? Code :
                      s.redirect ? Code + 18 : Code + 2);
            check_reg(uc, UC_X86_REG_EAX, s.nest ? 2 : 1);
            check_reg(uc, UC_X86_REG_EDX, s.stop ? 0 : 1);
        }
        OK(uc_close(uc));
    }
}

/* An instruction that writes the x87 control word ends its block where that
 * unmasks an exception, or masks the last one. The rest of the block, which
 * is charged when it begins, was not given back: a counted run ended early by
 * as many instructions. */
static void test_counted_exception_mask(void)
{
    static const struct {
        const char *name;
        uint8_t code[2];
    } writers[] = {
        {"fldcw [esi]", {0xd9, 0x2e}},
        {"fldenv [esi]", {0xd9, 0x26}},
        {"frstor [esi]", {0xdd, 0x26}},
        {"fnstenv [esi]", {0xd9, 0x36}}, /* masks every exception */
    };
    /* five times inc eax */
    static const uint8_t rest[] = {0xff, 0xc0, 0xff, 0xc0, 0xff,
                                   0xc0, 0xff, 0xc0, 0xff, 0xc0};
    static const uint16_t controls[] = {0x037f, 0x037e};
    static const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned k = 0; k < 2 * 4 * 2 * 2; k++) {
        const unsigned writer = k >> 2 & 3;
        const uint16_t now = controls[k & 1], loaded = controls[k >> 1 & 1];
        uint8_t image[108] = {loaded & 0xff, loaded >> 8};
        uc_engine *uc;

        OK(uc_open(UC_ARCH_X86, modes[k >> 4], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, writers[writer].code, 2));
        OK(uc_mem_write(uc, Code + 2, rest, sizeof(rest)));
        for (unsigned count = 1; count < 14; count++) {
            const uint32_t n = (count - 1) % 6 + 1; /* and all of it twice */
            uint32_t eax = 0, eip = 0, data = Data;

            OK(uc_mem_write(uc, Data, image, sizeof(image)));
            OK(uc_reg_write(uc, UC_X86_REG_FPCW, &now));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &data));
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
            OK(uc_emu_start(uc, Code, Code + 2 + sizeof(rest), 0, n));
            OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
            OK(uc_reg_read(uc, UC_X86_REG_EIP, &eip));
            TEST_CHECK(eax == n - 1 && eip == Code + 2 * n);
            TEST_MSG("%s, %x to %x, a count of %u: %u behind it, eip %x",
                     writers[writer].name, now, loaded, n, eax, eip);
        }
        OK(uc_close(uc));
    }
}

struct changing_blocks {
    uc_hook other;
    unsigned calls;
    unsigned events;
    unsigned count;
    bool stop;
};

static void later_block(uc_engine *uc, uint64_t pc, uint32_t size, void *data)
{
    struct changing_blocks *s = data;
    TEST_CHECK(pc == Code && size == 2 * s->count);
    ++s->events;
}

static void change_blocks(uc_engine *uc, uint64_t pc, uint32_t size, void *data)
{
    struct changing_blocks *s = data;
    ++s->calls;
    if (!s->other) {
        OK(uc_hook_add(uc, &s->other, UC_HOOK_BLOCK, later_block, data,
                       Code, Code));
    } else if (s->stop) {
        OK(uc_emu_stop(uc));
    } else {
        OK(uc_hook_del(uc, s->other));
        s->other = 0;
    }
}

static void test_changing_blocks(void)
{
    /* Counted blocks walk the live callback list. A new observer can
     * see the current block. Stopped and deleted entries are skipped. */
    const uint8_t code[] = {0xff, 0xc0, 0xff, 0xc3, 0xcc};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        struct changing_blocks s = {0};
        unsigned full_blocks = 0;
        uc_engine *uc;
        uc_hook h;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_hook_add(uc, &h, UC_HOOK_BLOCK, change_blocks, &s, 1, 0));
        for (unsigned i = 1; i <= 4; ++i) {
            s.count = (i & 1) ? 2 : 1;
            full_blocks += s.count == 2;
            OK(uc_emu_start(uc, Code, 0, 0, s.count));
            TEST_CHECK(s.events == i);
            s.stop = true;
            OK(uc_emu_start(uc, Code, 0, 0, s.count));
            check_reg(uc, UC_X86_REG_EIP, Code);
            TEST_CHECK(s.events == i);
            s.stop = false;
            OK(uc_emu_start(uc, Code, 0, 0, s.count));
            TEST_CHECK(s.calls == 3 * i && s.events == i);
            check_reg(uc, UC_X86_REG_EAX, 2 * i);
            check_reg(uc, UC_X86_REG_EBX, 2 * full_blocks);
        }
        OK(uc_close(uc));
    }
}

enum probe_action {
    WritePC, WritePC2, BatchPC, BatchPC2, NestedRun, NestedCount, StopProbe
};

struct budget_probe {
    enum probe_action action;
    unsigned calls;
};

static void redirect_probe(uc_engine *uc, uint64_t pc, uint32_t size, void *data)
{
    struct budget_probe *p = data;
    uint32_t target = Code + 16;
    int reg = UC_X86_REG_EIP;
    size_t width = sizeof(target);
    void *value = &target;
    const void *input = &target;
    TEST_CHECK(pc == Code + 2 && size == 2);
    check_reg(uc, UC_X86_REG_EIP, pc);
    ++p->calls;
    switch (p->action) {
    case WritePC:
        OK(uc_reg_write(uc, reg, &target));
        break;
    case WritePC2:
        OK(uc_reg_write2(uc, reg, &target, &width));
        break;
    case BatchPC:
        OK(uc_reg_write_batch(uc, &reg, &value, 1));
        break;
    case BatchPC2:
        OK(uc_reg_write_batch2(uc, &reg, &input, &width, 1));
        break;
    case NestedRun:
        OK(uc_emu_start(uc, target, target + 2, 0, 0));
        break;
    case NestedCount:
        OK(uc_emu_start(uc, target, target + 4, 0, 1));
        break;
    case StopProbe:
        OK(uc_emu_stop(uc));
        break;
    }
}

static void test_counted_probes(void)
{
    /* INC EAX / INC EBX / INC ECX / INC EDX. A redirect consumes one
     * instruction at the probe, leaving one INC ESI at its destination. */
    const uint8_t code[] = {0xff, 0xc0, 0xff, 0xc3, 0xff, 0xc1, 0xff, 0xc2};
    const uint8_t other[] = {0xff, 0xc6, 0xff, 0xc6, 0xf4};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned a = WritePC; a <= StopProbe; ++a) {
            struct budget_probe p = {.action = a};
            bool nested = a == NestedRun || a == NestedCount;
            uint32_t next = a == StopProbe ? Code + 2 :
                            nested ? Code + 6 : Code + 18;
            uc_engine *uc;
            uc_hook h;
            OK(uc_open(UC_ARCH_X86, modes[m], &uc));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            OK(uc_mem_write(uc, Code, code, sizeof(code)));
            OK(uc_mem_write(uc, Code + 16, other, sizeof(other)));
            OK(uc_hook_add(uc, &h, UC_HOOK_CODE, redirect_probe, &p,
                           Code + 2, Code + 2));
            OK(uc_emu_start(uc, Code, Code + 8, 0, 3));
            TEST_CHECK(p.calls == 1);
            TEST_MSG("mode %d action %u", modes[m], a);
            check_reg(uc, UC_X86_REG_EIP, next);
            check_reg(uc, UC_X86_REG_EAX, 1);
            check_reg(uc, UC_X86_REG_EBX, nested);
            check_reg(uc, UC_X86_REG_ECX, nested);
            check_reg(uc, UC_X86_REG_EDX, 0);
            check_reg(uc, UC_X86_REG_ESI, a != StopProbe);
            OK(uc_close(uc));
        }
    }
}

static void redirect_access(uc_engine *uc, uc_mem_type type, uint64_t addr,
                            int size, int64_t value, void *opaque)
{
    struct budget_probe *p = opaque;
    TEST_CHECK(type == UC_MEM_READ && addr == Data && size == 4);
    redirect_probe(uc, Code + 2, 2, p);
}

static void test_counted_memory_redirect(void)
{
    /* INC EAX / MOV ECX,[EDI] / INC EBX / INC EBX. The read hook
     * redirects to INC ESI without changing the remaining allowance. */
    const uint8_t code[] = {0xff, 0xc0, 0x8b, 7, 0xff, 0xc3, 0xff, 0xc3};
    const uint8_t other[] = {0xff, 0xc6, 0xff, 0xc6, 0xf4};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned a = WritePC; a <= BatchPC2; ++a) {
            struct budget_probe p = {.action = a};
            uint32_t ptr = Data;
            uc_engine *uc;
            uc_hook h;
            OK(uc_open(UC_ARCH_X86, modes[m], &uc));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
            OK(uc_mem_write(uc, Code, code, sizeof(code)));
            OK(uc_mem_write(uc, Code + 16, other, sizeof(other)));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &ptr));
            OK(uc_hook_add(uc, &h, UC_HOOK_MEM_READ, redirect_access, &p, 1, 0));
            OK(uc_emu_start(uc, Code, Code + 8, 0, 3));
            TEST_CHECK(p.calls == 1);
            TEST_MSG("mode %d action %u", modes[m], a);
            check_reg(uc, UC_X86_REG_EIP, Code + 18);
            check_reg(uc, UC_X86_REG_EAX, 1);
            check_reg(uc, UC_X86_REG_EBX, 0);
            check_reg(uc, UC_X86_REG_ESI, 1);
            OK(uc_close(uc));
        }
    }
}

struct special_probe {
    unsigned calls;
    bool redirect;
};

static int finish_special(uc_engine *uc, void *data)
{
    struct special_probe *p = data;
    check_reg(uc, UC_X86_REG_EIP, Code + 2);
    ++p->calls;
    if (p->redirect) {
        uint32_t dest = Code + 16;
        OK(uc_reg_write(uc, UC_X86_REG_EIP, &dest));
    } else {
        OK(uc_emu_stop(uc));
    }
    return 1;
}

static uint32_t finish_input(uc_engine *uc, uint32_t port, int size, void *data)
{
    TEST_CHECK(port == 12 && size == 1);
    finish_special(uc, data);
    return 9;
}

static void finish_output(uc_engine *uc, uint32_t port, int size, uint32_t value,
                          void *data)
{
    TEST_CHECK(port == 12 && size == 1);
    finish_special(uc, data);
}

static void test_special_probe(void)
{
    const int ids[] = {UC_X86_INS_CPUID, UC_X86_INS_RDTSC, UC_X86_INS_RDTSCP,
                       UC_X86_INS_IN, UC_X86_INS_OUT};
    const uint8_t ops[][3] = {{0x0f, 0xa2}, {0x0f, 0x31}, {0x0f, 1, 0xf9},
                              {0xe4, 12}, {0xe6, 12}};
    const unsigned limits[] = {0, 2, 3};
    for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        /* INC EBX / hooked instruction / INC ECX / INC ECX, with
         * two INC ESI instructions at the redirect destination. */
        uint8_t code[20] = {0xff, 0xc3};
        unsigned next = ids[i] == UC_X86_INS_RDTSCP ? 5 : 4;
        memcpy(code + 2, ops[i], next - 2);
        memcpy(code + next, "\xff\xc1\xff\xc1\xf4", 5);
        memcpy(code + 16, "\xff\xc6\xff\xc6", 4);
        uc_engine *uc;
        uc_hook hook;
        struct special_probe s;
        void *callback = ids[i] == UC_X86_INS_IN ? (void *)finish_input :
                         ids[i] == UC_X86_INS_OUT ? (void *)finish_output :
                                                   (void *)finish_special;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_X86_HASWELL));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        /* Install the hook after both forms have been translated. */
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 3));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INSN, callback, &s, Code + 2,
                       Code + 2, ids[i]));
        for (unsigned l = 0; l < sizeof(limits) / sizeof(limits[0]); ++l) {
            for (unsigned redirect = 0; redirect < 2; ++redirect) {
                unsigned remaining = limits[l] ? limits[l] - 2 : 2;
                uint32_t zero = 0;
                s = (struct special_probe){.redirect = redirect};
                OK(uc_reg_write(uc, UC_X86_REG_ECX, &zero));
                OK(uc_reg_write(uc, UC_X86_REG_ESI, &zero));
                OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, limits[l]));
                TEST_CHECK(s.calls == 1);
                TEST_MSG("id %d limit %u redirect %u", ids[i], limits[l],
                         redirect);
                check_reg(uc, UC_X86_REG_EIP,
                          Code + (redirect ? 16 + 2 * remaining : next));
                check_reg(uc, UC_X86_REG_ECX, 0);
                check_reg(uc, UC_X86_REG_ESI, redirect ? remaining : 0);
            }
        }
        OK(uc_close(uc));
    }
}

struct step_events {
    unsigned blocks, instructions;
    uint64_t pc;
    bool stop_block, stop_code, redirect;
};

static void step_block(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    struct step_events *events = opaque;
    TEST_CHECK(pc == events->pc);
    TEST_CHECK(size == 2);
    check_reg(uc, UC_X86_REG_EIP, pc);
    ++events->blocks;
    if (events->stop_block) {
        OK(uc_emu_stop(uc));
    }
}

static void step_code(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    struct step_events *events = opaque;
    TEST_CHECK(pc == events->pc);
    TEST_CHECK(size == 2);
    TEST_CHECK(events->blocks == 1);
    ++events->instructions;
    if (events->stop_code) {
        OK(uc_emu_stop(uc));
    } else if (events->redirect) {
        uint32_t target = Code + 4;
        OK(uc_reg_write(uc, UC_X86_REG_EIP, &target));
    }
}

static void test_cold_observed_step(void)
{
    const uint8_t inc[] = {0xff, 0xc0};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned pass = 0; pass < 4; ++pass) {
            uc_engine *uc;
            uc_hook block, insn;
            struct step_events events = {.pc = Code,
                                         .stop_block = pass == 0,
                                         .stop_code = pass == 1};
            OK(uc_open(UC_ARCH_X86, modes[m], &uc));
            if (pass != 3) {
                OK(uc_mem_map(uc, Code, Page,
                              pass == 2 ? UC_PROT_READ : UC_PROT_EXEC));
                OK(uc_mem_write(uc, Code, inc, sizeof(inc)));
            }
            OK(uc_hook_add(uc, &block, UC_HOOK_BLOCK, step_block, &events,
                           1, 0));
            OK(uc_hook_add(uc, &insn, UC_HOOK_CODE, step_code, &events, 1, 0));
            uc_err expected = pass == 3 ? UC_ERR_FETCH_UNMAPPED :
                              pass == 2 ? UC_ERR_FETCH_PROT : UC_ERR_OK;
            uc_assert_err(expected, uc_emu_start(uc, Code, 0, 0, 1));
            TEST_CHECK(events.blocks == (pass < 2));
            TEST_CHECK(events.instructions == (pass == 1));
            check_reg(uc, UC_X86_REG_EIP, Code);
            check_reg(uc, UC_X86_REG_EAX, 0);
            if (pass == 3) {
                OK(uc_mem_map(uc, Code, Page, UC_PROT_EXEC));
                OK(uc_mem_write(uc, Code, inc, sizeof(inc)));
            } else if (pass == 2) {
                OK(uc_mem_protect(uc, Code, Page, UC_PROT_EXEC));
            }
            events = (struct step_events){.pc = Code};
            OK(uc_emu_start(uc, Code, 0, 0, 1));
            TEST_CHECK(events.blocks == 1 && events.instructions == 1);
            check_reg(uc, UC_X86_REG_EIP, Code + sizeof(inc));
            check_reg(uc, UC_X86_REG_EAX, 1);
            OK(uc_close(uc));
        }
    }
}

static void test_observed_step(void)
{
    /* INC EAX / ADD EAX,[EDI] / JNZ start */
    const uint8_t code[] = {0xff, 0xc0, 3, 7, 0x75, 0xfa};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_hook block, insn;
        uint32_t ptr = Data, word = LEINT32(7);
        struct step_events events;

        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
        OK(uc_mem_write(uc, Data, &word, sizeof(word)));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &ptr));
        OK(uc_hook_add(uc, &block, UC_HOOK_BLOCK, step_block, &events, 1, 0));
        OK(uc_hook_add(uc, &insn, UC_HOOK_CODE, step_code, &events, 1, 0));

        for (unsigned i = 0; i < 60; ++i) {
            uint64_t pc = Code + 2 * (i % 3);
            events = (struct step_events){.pc = pc};
            OK(uc_emu_start(uc, pc, 0, 0, 1));
            check_reg(uc, UC_X86_REG_EIP, Code + 2 * ((i + 1) % 3));
            TEST_CHECK(events.blocks == 1 && events.instructions == 1);
        }
        check_reg(uc, UC_X86_REG_EAX, 160);
        events = (struct step_events){.pc = Code, .stop_block = true};
        OK(uc_emu_start(uc, Code, 0, 0, 1));
        TEST_CHECK(events.blocks == 1 && events.instructions == 0);
        check_reg(uc, UC_X86_REG_EIP, Code);
        events = (struct step_events){.pc = Code, .stop_code = true};
        OK(uc_emu_start(uc, Code, 0, 0, 1));
        TEST_CHECK(events.blocks == 1 && events.instructions == 1);
        check_reg(uc, UC_X86_REG_EIP, Code);
        events = (struct step_events){.pc = Code, .redirect = true};
        OK(uc_emu_start(uc, Code, 0, 0, 1));
        TEST_CHECK(events.blocks == 1 && events.instructions == 1);
        check_reg(uc, UC_X86_REG_EIP, Code + 4);
        check_reg(uc, UC_X86_REG_EAX, 160);
        OK(uc_mem_protect(uc, Data, Page, UC_PROT_WRITE));
        events = (struct step_events){.pc = Code + 2};
        uc_assert_err(UC_ERR_READ_PROT, uc_emu_start(uc, Code + 2, 0, 0, 1));
        TEST_CHECK(events.blocks == 1 && events.instructions == 1);
        check_reg(uc, UC_X86_REG_EIP, Code + 2);
        check_reg(uc, UC_X86_REG_EAX, 160);

        OK(uc_hook_del(uc, block));
        OK(uc_hook_del(uc, insn));
        OK(uc_mem_protect(uc, Data, Page, UC_PROT_READ));
        OK(uc_emu_start(uc, Code, 0, 0, 2));
        check_reg(uc, UC_X86_REG_EAX, 168);
        check_reg(uc, UC_X86_REG_EIP, Code + 4);
        OK(uc_close(uc));
    }
}

struct nested_step {
    uc_hook remove;
    unsigned visits, removed;
};

static void nested_callback(uc_engine *uc, uint64_t pc, uint32_t size,
                            void *opaque)
{
    struct nested_step *s = opaque;
    TEST_CHECK(pc == Code && size == 2);
    ++s->visits;
    if (s->remove) {
        OK(uc_hook_del(uc, s->remove));
        s->remove = 0;
    }
    /* The nested instruction maps to the same decoded slot. */
    OK(uc_emu_start(uc, Code + 32, Code + 34, 0, 0));
}

static void removed_callback(uc_engine *uc, uint64_t pc, uint32_t size,
                             void *opaque)
{
    struct nested_step *s = opaque;
    ++s->removed;
}

static void test_nested_step(void)
{
    const uint8_t inc[] = {0xff, 0xc0}, dec[] = {0xff, 0xca};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        struct nested_step s = {0};
        uc_engine *uc;
        uc_hook first;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, inc, sizeof(inc)));
        OK(uc_mem_write(uc, Code + 32, dec, sizeof(dec)));
        OK(uc_emu_start(uc, Code, Code + 2, 0, 1));
        OK(uc_hook_add(uc, &first, UC_HOOK_CODE, nested_callback, &s,
                       Code, Code));
        OK(uc_hook_add(uc, &s.remove, UC_HOOK_CODE, removed_callback, &s,
                       Code, Code));
        for (unsigned i = 1; i <= 4; ++i) {
            OK(uc_emu_start(uc, Code, Code + 2, 0, 1));
            TEST_CHECK(s.visits == i && !s.removed);
            check_reg(uc, UC_X86_REG_EAX, 1 + i);
            check_reg(uc, UC_X86_REG_EDX, (uint32_t)-i);
            check_reg(uc, UC_X86_REG_EIP, Code + 2);
        }
        OK(uc_close(uc));
    }
}

struct recursion {
    unsigned calls;
    unsigned rejected;
};

static void run_nested(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    struct recursion *r = opaque;
    ++r->calls;
    uc_err err = uc_emu_start(uc, Code, 0, 0, 2);
    if (err == UC_ERR_RESOURCE) {
        ++r->rejected;
        /* The failed start must leave the in-flight instruction alone. */
        check_reg(uc, UC_X86_REG_EIP, pc);
    } else {
        OK(err);
        check_reg(uc, UC_X86_REG_EIP, Code + 4);
    }
}

static void test_nested_limit(void)
{
    /* inc eax / inc ebx / int3. Stop each level by count alone. */
    const uint8_t code[] = {0xff, 0xc0, 0xff, 0xc3, 0xcc};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_hook hook;
        struct recursion r = {0};
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, run_nested, &r, Code, Code));
        OK(uc_emu_start(uc, Code, 0, 0, 2));
        TEST_CHECK(r.rejected == 1 && r.calls > 1);
        check_reg(uc, UC_X86_REG_EIP, Code + 4);
        check_reg(uc, UC_X86_REG_EAX, r.calls);
        check_reg(uc, UC_X86_REG_EBX, r.calls);
        OK(uc_hook_del(uc, hook));
        OK(uc_emu_start(uc, Code, 0, 0, 1));
        check_reg(uc, UC_X86_REG_EAX, r.calls + 1);
        check_reg(uc, UC_X86_REG_EBX, r.calls);
        OK(uc_close(uc));
    }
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

/* Compare the sign bit against itself or one. The subtraction must
 * publish exactly the flags of the last comparison, in either direction. */
static void test_rep_compare(void)
{
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, 3 * Page, UC_PROT_READ));
        OK(uc_mem_map(uc, Far, 3 * Page, UC_PROT_READ));
        for (unsigned kind = 0; kind < 8; ++kind) {
            bool reverse = kind & 1, compare = kind & 2, repz = kind & 4;
            for (unsigned k = 0; k < 3 + m; ++k) {
                unsigned width = 1u << k, length = 2 + (k & 1);
                uint8_t code[] = {repz ? 0xf3 : 0xf2, k == 1 ? 0x66 : 0x48, 0};
                code[length - 1] = (compare ? 0xa6 : 0xae) + (k != 0);
                uint8_t a[3 * Page] = {0}, b[3 * Page] = {0};
                uint64_t sign = UINT64_C(1) << (8 * width - 1);
                uint32_t low = (uint32_t)sign;
                unsigned count = 2 * Page / width + 5;
                unsigned stops[] = {0, 1, Page / width - 3, count - 1, count};
                unsigned offset = k & 1 ? 3 : 2 * width;
                for (unsigned i = 0; i < count; ++i) {
                    a[offset + i * width + width - 1] = 0x80;
                }
                OK(uc_mem_write(uc, Code, code, length));
                OK(uc_ctl_flush_tb(uc));
                OK(uc_mem_write(uc, Data, a, sizeof(a)));
                if (m) {
                    OK(uc_reg_write(uc, UC_X86_REG_RAX, &sign));
                } else {
                    OK(uc_reg_write(uc, UC_X86_REG_EAX, &low));
                }
                for (unsigned j = 0; j < sizeof(stops) / sizeof(stops[0]); ++j) {
                    unsigned n = stops[j];
                    unsigned done = n < count ? n + 1 : count;
                    for (unsigned i = 0; i < count; ++i) {
                        unsigned pos = offset + (reverse ? count - 1 - i : i) * width;
                        bool equal = (i != n) == repz;
                        memset(b + pos, 0, width);
                        b[pos + (equal ? width - 1 : 0)] = equal ? 0x80 : 1;
                    }
                    uint32_t start = offset + (reverse ? (count - 1) * width : 0);
                    uint32_t si = Data + start, di = Far + start;
                    uint32_t flags = 3 | (reverse << 10);
                    uint32_t delta = reverse ? 0u - done * width : done * width;
                    uint32_t mismatch = k ? 0x814 : 0x810;
                    bool equal = (n == count) == repz;
                    OK(uc_mem_write(uc, Far, b, sizeof(b)));
                    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
                    OK(uc_reg_write(uc, UC_X86_REG_ESI, &si));
                    OK(uc_reg_write(uc, UC_X86_REG_EDI, &di));
                    OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
                    OK(uc_emu_start(uc, Code, Code + length, 0, 0));
                    check_reg(uc, UC_X86_REG_EIP, Code + length);
                    check_reg(uc, UC_X86_REG_ECX, count - done);
                    check_reg(uc, UC_X86_REG_ESI, si + (compare ? delta : 0));
                    check_reg(uc, UC_X86_REG_EDI, di + delta);
                    check_reg(uc, m ? UC_X86_REG_RAX : UC_X86_REG_EAX, sign);
                    check_reg(uc, UC_X86_REG_EFLAGS,
                              (flags & ~1u) | (equal ? 0x44 : mismatch));
                }
            }
        }
        OK(uc_close(uc));
    }
}

static void test_rep_compare_fault(void)
{
    /* REPE CMPSB reaches an inaccessible source, then resumes and stops
     * on the first unequal byte. A zero count must touch neither page. */
    const uint8_t code[] = {0xf3, 0xa6};
    uint32_t si = Data + Page - 3, di = Far, count = 7, flags = 3;
    uint8_t one = 1;
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
    OK(uc_reg_write(uc, UC_X86_REG_ESI, &si));
    OK(uc_reg_write(uc, UC_X86_REG_EDI, &di));
    OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
    check_reg(uc, UC_X86_REG_EFLAGS, flags);
    check_reg(uc, UC_X86_REG_EDI, di);
    check_reg(uc, UC_X86_REG_ESI, si);
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
    OK(uc_mem_map(uc, Far, Page, UC_PROT_READ));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
    OK(uc_emu_start(uc, Code, Code + 2, 0, 2));
    check_reg(uc, UC_X86_REG_EIP, Code);
    check_reg(uc, UC_X86_REG_ECX, count - 2);
    uc_assert_err(UC_ERR_READ_UNMAPPED, uc_emu_start(uc, Code, Code + 2, 0, 0));
    check_reg(uc, UC_X86_REG_EIP, Code);
    check_reg(uc, UC_X86_REG_EDI, di + 3);
    check_reg(uc, UC_X86_REG_ESI, si + 3);
    check_reg(uc, UC_X86_REG_ECX, count - 3);
    /* The comparison that sets the flags has not been made. */
    check_reg(uc, UC_X86_REG_EFLAGS, flags);
    OK(uc_mem_map(uc, Data + Page, Page, UC_PROT_READ));
    OK(uc_mem_write(uc, di + 3, &one, 1));
    OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
    check_reg(uc, UC_X86_REG_EIP, Code + 2);
    check_reg(uc, UC_X86_REG_EDI, di + 4);
    check_reg(uc, UC_X86_REG_ESI, si + 4);
    check_reg(uc, UC_X86_REG_ECX, count - 4);
    check_reg(uc, UC_X86_REG_EFLAGS, 0x97);
    OK(uc_close(uc));
}

static void test_rep_overlap(void)
{
    /* The destination overlaps later source elements. A snapshot-style
     * memmove produces the wrong bytes for this direction of propagation. */
    static const uint8_t movs[][3] = {
        {0xf3, 0xa4}, {0xf3, 0x66, 0xa5}, {0xf3, 0xa5}, {0xf3, 0x48, 0xa5}};
    for (unsigned k = 0; k < 4; ++k) {
        for (unsigned reverse = 0; reverse < 2; ++reverse) {
            unsigned width = 1u << k;
            uint8_t expected[2 * Page], actual[2 * Page];
            uint32_t count = 513;
            uint32_t src = reverse ? Data + 2 * Page - 16 : Data + 8;
            uint32_t dst = reverse ? src - 1 : src + 1;
            uint32_t flags = 0x47 | (reverse << 10);
            int delta = reverse ? -(int)width : (int)width;
            uc_engine *uc;
            for (unsigned i = 0; i < sizeof(expected); ++i) {
                expected[i] = (uint8_t)(i * 77 + 41);
            }
            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            OK(uc_mem_map(uc, Data, sizeof(expected),
                          UC_PROT_READ | UC_PROT_WRITE));
            OK(uc_mem_write(uc, Data, expected, sizeof(expected)));
            unsigned length = 2 + (k & 1);
            OK(uc_mem_write(uc, Code, movs[k], length));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &src));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &dst));
            OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
            OK(uc_emu_start(uc, Code, Code + length, 0, 0));
            for (unsigned i = 0; i < count; ++i) {
                memmove(expected + (dst - Data), expected + (src - Data),
                        width);
                src += delta;
                dst += delta;
            }
            uint32_t live_flags = 0;
            OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &live_flags));
            TEST_CHECK(live_flags == flags);
            check_reg(uc, UC_X86_REG_RSI, src);
            check_reg(uc, UC_X86_REG_RDI, dst);
            check_reg(uc, UC_X86_REG_RCX, 0);
            OK(uc_mem_read(uc, Data, actual, sizeof(actual)));
            TEST_CHECK(memcmp(expected, actual, sizeof(expected)) == 0);
            OK(uc_close(uc));
        }
    }
}

static void test_rep_fault_resume(void)
{
    const uint8_t code[] = {0xf3, 0xa4}; /* rep movsb */
    uc_engine *uc;
    uint32_t src = Data, dst = Far + 7, count = Page + 17;
    uint8_t input[Page + 17], output[Page + 17];
    for (unsigned i = 0; i < count; ++i) {
        input[i] = (uint8_t)(i * 17 + (i >> 8));
    }
    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, Far, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, Far + Page, Page, UC_PROT_READ));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_mem_write(uc, src, input, sizeof(input)));
    OK(uc_reg_write(uc, UC_X86_REG_ESI, &src));
    OK(uc_reg_write(uc, UC_X86_REG_EDI, &dst));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
    uc_assert_err(UC_ERR_WRITE_PROT, uc_emu_start(uc, Code, Code + 2, 0, 0));
    check_reg(uc, UC_X86_REG_EIP, Code);
    check_reg(uc, UC_X86_REG_EDI, Far + Page);
    check_reg(uc, UC_X86_REG_ESI, Data + Page - 7);
    check_reg(uc, UC_X86_REG_ECX, 24);
    OK(uc_mem_read(uc, dst, output, sizeof(output)));
    TEST_CHECK(memcmp(input, output, Page - 7) == 0);
    TEST_CHECK(output[Page - 7] == 0);
    OK(uc_mem_protect(uc, Far + Page, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
    check_reg(uc, UC_X86_REG_ECX, 0);
    check_reg(uc, UC_X86_REG_ESI, src + count);
    check_reg(uc, UC_X86_REG_EDI, dst + count);
    OK(uc_mem_read(uc, dst, output, sizeof(output)));
    TEST_CHECK(memcmp(input, output, sizeof(input)) == 0);
    OK(uc_close(uc));
}

static void test_rep_ranges(void)
{
    /* Cross multiple pages in each direction with different source and
     * destination alignments. A protected source must stop before its
     * first inaccessible element, even with the rest of the range mapped. */
    const uint8_t movsd[] = {0xf3, 0xa5};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    enum { Size = 3 * Page, Width = 4, Bytes = Size - 24 };
    uint8_t input[Size], output[Size];
    for (unsigned i = 0; i < Size; ++i) {
        input[i] = (uint8_t)(i * 11 + (i >> 12) + 1);
    }
    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned reverse = 0; reverse < 2; ++reverse) {
            for (unsigned fault = 0; fault < 2; ++fault) {
                uc_engine *uc;
                uint32_t offset = reverse ? Bytes - Width : 0;
                uint32_t src = Data + 12 + offset, dst = Far + 5 + offset;
                uint32_t count = Bytes / Width, flags = 2 | (reverse << 10);
                int sign = reverse ? -1 : 1;
                OK(uc_open(UC_ARCH_X86, modes[m], &uc));
                OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
                OK(uc_mem_map(uc, Data, Size, UC_PROT_READ));
                OK(uc_mem_map(uc, Far, Size, UC_PROT_WRITE));
                OK(uc_mem_write(uc, Code, movsd, sizeof(movsd)));
                OK(uc_mem_write(uc, Data, input, Size));
                OK(uc_reg_write(uc, UC_X86_REG_ESI, &src));
                OK(uc_reg_write(uc, UC_X86_REG_EDI, &dst));
                OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
                OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
                if (fault) {
                    int moved = sign * (Page - 12);
                    OK(uc_mem_protect(uc, Data + Page, Page, UC_PROT_WRITE));
                    uc_assert_err(UC_ERR_READ_PROT,
                                  uc_emu_start(uc, Code, Code + 2, 0, 0));
                    check_reg(uc, UC_X86_REG_ESI, src + moved);
                    check_reg(uc, UC_X86_REG_EDI, dst + moved);
                    check_reg(uc, UC_X86_REG_ECX, count - (Page - 12) / Width);
                    OK(uc_mem_protect(uc, Data + Page, Page, UC_PROT_READ));
                }
                OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
                check_reg(uc, UC_X86_REG_ESI, src + sign * Bytes);
                check_reg(uc, UC_X86_REG_EDI, dst + sign * Bytes);
                check_reg(uc, UC_X86_REG_ECX, 0);
                OK(uc_mem_read(uc, Far, output, Size));
                TEST_CHECK(output[4] == 0 && output[5 + Bytes] == 0);
                TEST_CHECK(memcmp(output + 5, input + 12, Bytes) == 0);
                OK(uc_close(uc));
            }
        }
    }
}

static void test_rep_fill_edges(void)
{
    static const uint8_t stos[][3] = {
        {0xf3, 0xaa}, {0xf3, 0x66, 0xab}, {0xf3, 0xab}, {0xf3, 0x48, 0xab}};
    const uint64_t pattern = UINT64_C(0xdef06543897123ab);
    uint8_t actual[2 * Page], expected[2 * Page];
    for (unsigned k = 0; k < 4; ++k) {
        uc_engine *uc;
        unsigned width = 1u << k;
        unsigned length = 2 + (k & 1);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, sizeof(actual), UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Code, stos[k], length));
        OK(uc_reg_write(uc, UC_X86_REG_RAX, &pattern));
        for (unsigned n = 1; n <= 9; ++n) {
            uint32_t count = Page / width + n;
            uint32_t di = Data + 3;
            memset(expected, 0x5a, sizeof(expected));
            OK(uc_mem_write(uc, Data, expected, sizeof(expected)));
            for (unsigned i = 0; i < count * width; ++i) {
                expected[3 + i] = (uint8_t)(pattern >> (8 * (i % width)));
            }
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &count));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &di));
            OK(uc_emu_start(uc, Code, Code + length, 0, 0));
            check_reg(uc, UC_X86_REG_RDI, di + count * width);
            check_reg(uc, UC_X86_REG_RCX, 0);
            OK(uc_mem_read(uc, Data, actual, sizeof(actual)));
            TEST_CHECK(memcmp(actual, expected, sizeof(actual)) == 0);
            TEST_MSG("width=%u count=%u", width, count);
        }
        OK(uc_close(uc));
    }
}

static void test_rep_fill_backward(void)
{
    const uint8_t code[] = {0xf3, 0x48, 0xab}; /* rep stosq */
    const uint64_t pattern = UINT64_C(0xaded25961f03aab2);
    uint64_t count = Page / 8 + 9, end = Data + 2 * Page;
    uint64_t dst = end - 8, zero = 0;
    uint32_t flags = 0x447;
    uint8_t bytes[2 * Page];
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &pattern));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &dst));
    OK(uc_reg_write(uc, UC_X86_REG_RCX, &zero));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    check_reg(uc, UC_X86_REG_RDI, dst);
    OK(uc_mem_map(uc, Data, sizeof(bytes), UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_reg_write(uc, UC_X86_REG_RCX, &count));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    check_reg(uc, UC_X86_REG_RDI, dst - count * 8);
    check_reg(uc, UC_X86_REG_RCX, 0);
    check_reg(uc, UC_X86_REG_EFLAGS, flags);
    OK(uc_mem_read(uc, Data, bytes, sizeof(bytes)));
    for (unsigned i = 0; i < sizeof(bytes); ++i) {
        uint8_t expect = Data + i < end - count * 8
                             ? 0
                             : (uint8_t)(pattern >> (8 * (i % 8)));
        TEST_CHECK(bytes[i] == expect);
    }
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

static void count_generated(uc_engine *uc, uc_tb *current, uc_tb *previous,
                            void *opaque)
{
    ++*(unsigned *)opaque;
}

static void test_repeated_exit(void)
{
    /* A branch ending exactly at the exit owns only real instructions.
     * Reusing the same exit should not generate this block twice. */
    const uint8_t code[] = {0xeb, 1, 0xcc, 0x83, 0xc0, 1, 0xff, 0xc9, 0x75,
                            0xf9, 0xff, 0xc3, 0xf4};
    const uint64_t loop = Code + 3;
    const uint64_t end = Code + 10;
    uint32_t n = 16;
    unsigned generated = 0;
    uc_engine *uc;
    uc_hook hook;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_hook_add(uc, &hook, UC_HOOK_EDGE_GENERATED, count_generated,
                   &generated, loop, loop));
    for (unsigned i = 0; i < 2; ++i) {
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
        OK(uc_emu_start(uc, Code, end, 0, 0));
        check_reg(uc, UC_X86_REG_RIP, end);
        check_reg(uc, UC_X86_REG_EAX, (i + 1) * n);
        TEST_CHECK(generated == 1);
    }
    /* Changing a hook outside the cached interval must leave the loop
     * and its incoming edge intact, even for an unmapped hook address. */
    uc_hook other;
    unsigned other_calls = 0;
    OK(uc_hook_add(uc, &other, UC_HOOK_CODE, traced_instruction,
                   &other_calls, Far, Far));
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
    OK(uc_emu_start(uc, Code, end, 0, 0));
    TEST_CHECK(generated == 1 && !other_calls);
    OK(uc_hook_del(uc, other));
    check_reg(uc, UC_X86_REG_EAX, 3 * n);

    /* Move the exit into the loop, then past the former exit. */
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &n));
    OK(uc_emu_start(uc, Code, loop + 3, 0, 0));
    check_reg(uc, UC_X86_REG_ECX, n);
    check_reg(uc, UC_X86_REG_EAX, 3 * n + 1);
    OK(uc_emu_start(uc, Code, end + 2, 0, 0));
    check_reg(uc, UC_X86_REG_ECX, 0);
    check_reg(uc, UC_X86_REG_EAX, 4 * n + 1);
    check_reg(uc, UC_X86_REG_EBX, 1);
    OK(uc_close(uc));
}

static void count_blocks(uc_engine *uc, uint64_t pc, uint32_t size, void *p)
{
    ++*(unsigned *)p;
}

static void run_trace_loop(uc_engine *uc)
{
    uint32_t loops = 16;
    OK(uc_reg_write(uc, UC_X86_REG_ECX, &loops));
    OK(uc_emu_start(uc, Code, Code + 6, 0, 0));
    check_reg(uc, UC_X86_REG_RIP, Code + 6);
    check_reg(uc, UC_X86_REG_ECX, 0);
}

static void test_cached_trace_changes(void)
{
    /* A branch block ending exactly at the exit is reusable. A new
     * observer in its middle must be visible on the very next start. */
    const uint8_t code[] = {0xff, 0xc0, 0xff, 0xc9, 0x75, 0xfa};
    uc_engine *uc;
    uc_hook code_hook, block_hook;
    unsigned first = 0, second = 0, blocks = 0;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    run_trace_loop(uc);
    OK(uc_hook_add(uc, &code_hook, UC_HOOK_CODE, count_blocks, &first,
                   Code + 2, Code + 2));
    run_trace_loop(uc);
    TEST_CHECK(first == 16);
    OK(uc_hook_set_user_data(uc, code_hook, &second));
    run_trace_loop(uc);
    TEST_CHECK(first == 16 && second == 16);
    OK(uc_hook_add(uc, &block_hook, UC_HOOK_BLOCK, count_blocks, &blocks,
                   Code, Code));
    run_trace_loop(uc);
    TEST_CHECK(first == 16 && second == 32 && blocks == 16);
    OK(uc_hook_del(uc, code_hook));
    run_trace_loop(uc);
    TEST_CHECK(first == 16 && second == 32 && blocks == 32);
    OK(uc_hook_del(uc, block_hook));
    run_trace_loop(uc);
    TEST_CHECK(first == 16 && second == 32 && blocks == 32);
    check_reg(uc, UC_X86_REG_EAX, 96);

    /* One handle can also share its callback across both call sites. */
    unsigned combined = 0;
    OK(uc_hook_add(uc, &code_hook, UC_HOOK_CODE | UC_HOOK_BLOCK, count_blocks,
                   &combined, 1, 0));
    run_trace_loop(uc);
    TEST_CHECK(combined == 16 * (1 + 3));
    OK(uc_hook_del(uc, code_hook));
    run_trace_loop(uc);
    TEST_CHECK(combined == 16 * (1 + 3));
    OK(uc_close(uc));
}

static void run_slices(bool traced)
{
    /* Vary the live exit across a translated instruction, then extend it
     * past a previous end on the last executable page. Use ADC EAX,EDX
     * without hooks to exercise TCG even on short intervals. */
    const uint8_t inc[] = {0xff, 0xc0, 0xff, 0xc0, 0xff, 0xc0, 0xff, 0xc0};
    const uint8_t adc[] = {0x11, 0xd0, 0x11, 0xd0, 0x11, 0xd0, 0x11, 0xd0};
    uint32_t one = 1;
    const unsigned ends[] = {8, 4, 6, 2, 8};
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};
    uint64_t start = Code + Page - sizeof(inc);

    for (unsigned m = 0; m < 2; ++m) {
        uc_engine *uc;
        uc_hook hook;
        unsigned events = 0, expected = 0;
        int pc = modes[m] == UC_MODE_32 ? UC_X86_REG_EIP : UC_X86_REG_RIP;
        OK(uc_open(UC_ARCH_X86, modes[m], &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, start, traced ? inc : adc, sizeof(inc)));
        OK(uc_reg_write(uc, UC_X86_REG_EDX, &one));
        if (traced) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, count_blocks, &events, 1, 0));
        }
        for (unsigned i = 0; i < sizeof(ends) / sizeof(ends[0]); ++i) {
            for (unsigned rep = 0; rep < 128; ++rep) {
                OK(uc_emu_start(uc, start, start + ends[i], 0, 0));
                expected += ends[i] / 2;
                check_reg(uc, pc, start + ends[i]);
                check_reg(uc, UC_X86_REG_EAX, expected);
                TEST_CHECK(events == (traced ? expected : 0));
            }
        }
        /* A user code write must invalidate the retained block as usual. */
        const uint8_t subtract = traced ? 0xc8 : 0x19; /* DEC or SBB */
        OK(uc_mem_write(uc, start + traced, &subtract, 1));
        OK(uc_emu_start(uc, start, start + sizeof(inc), 0, 0));
        check_reg(uc, UC_X86_REG_EAX, expected + 2);
        TEST_CHECK(events == (traced ? expected + 4 : 0));
        OK(uc_close(uc));
    }
}

static void test_traced_slices(void)
{
    run_slices(false);
    run_slices(true);
}

struct sub_trace {
    uint64_t pc;
    unsigned count;
};

static void record_sub(uc_engine *uc, uint64_t pc, uint64_t left, uint64_t right,
                       uint32_t size, void *opaque)
{
    struct sub_trace *trace = opaque;
    TEST_CHECK(pc == trace->pc);
    trace->count++;
}

static void finish_sub(uc_engine *uc, uint64_t pc, uint64_t left, uint64_t right,
                       uint32_t size, void *opaque)
{
    struct special_probe *s = opaque;
    TEST_CHECK(pc == Code + 2);
    ++s->calls;
    if (s->redirect) {
        uint32_t dest = Code + 8;
        OK(uc_reg_write(uc, UC_X86_REG_EIP, &dest));
    } else {
        OK(uc_emu_stop(uc));
    }
}

static void test_opcode_stop(void)
{
    /* INC EAX / SUB EAX,EBX / INC ECX / INC ECX / INC ESI / INC ESI */
    const uint8_t code[] = {0xff, 0xc0, 0x29, 0xd8, 0xff, 0xc1,
                            0xff, 0xc1, 0xff, 0xc6, 0xff, 0xc6};
    const unsigned limits[] = {0, 2, 3};
    uc_engine *uc;
    uc_hook h;
    struct special_probe s;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_hook_add(uc, &h, UC_HOOK_TCG_OPCODE, finish_sub, &s, Code + 2,
                   Code + 2, UC_TCG_OP_SUB, UC_TCG_OP_FLAG_DIRECT));
    for (unsigned i = 0; i < sizeof(limits) / sizeof(limits[0]); ++i) {
        for (unsigned redirect = 0; redirect < 2; ++redirect) {
            unsigned remaining = limits[i] ? limits[i] - 2 : 2;
            uint32_t zero = 0, two = 2;
            s = (struct special_probe){.redirect = redirect};
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_EBX, &two));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &zero));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &zero));
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, limits[i]));
            TEST_CHECK(s.calls == 1);
            check_reg(uc, UC_X86_REG_EIP,
                      Code + (redirect ? 8 + 2 * remaining : 4));
            check_reg(uc, UC_X86_REG_EAX, UINT32_MAX);
            check_reg(uc, UC_X86_REG_ECX, 0);
            check_reg(uc, UC_X86_REG_ESI, redirect ? remaining : 0);
        }
    }
    OK(uc_close(uc));
}

static void test_cached_opcode_changes(void)
{
    /* A cached back edge survives the end of each run. Both observers use
     * the same callback with disjoint bounds in the middle of one TB. */
    const uint8_t code[] = {0x90, 0x29, 0xd8, 0x29, 0xd8, 0xff, 0xc9, 0x75, 0xf7};
    struct sub_trace one = {Code + 1}, two = {Code + 3};
    uc_engine *uc;
    uc_hook first, second;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    for (unsigned i = 0; i < 6; ++i) {
        uint32_t trips = 8;
        if (i == 1 || i == 2) {
            struct sub_trace *trace = i == 1 ? &one : &two;
            OK(uc_hook_add(uc, i == 1 ? &first : &second, UC_HOOK_TCG_OPCODE,
                           record_sub, trace, trace->pc, trace->pc,
                           UC_TCG_OP_SUB, UC_TCG_OP_FLAG_DIRECT));
        } else if (i == 3 || i == 4) {
            OK(uc_hook_del(uc, i == 3 ? first : second));
        }
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &trips));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(one.count == (i == 0 ? 0 : i == 1 ? 8 : 16));
        TEST_CHECK(two.count == (i < 2 ? 0 : i == 2 ? 8 : 16));
        check_reg(uc, UC_X86_REG_RIP, Code + sizeof(code));
    }
    OK(uc_close(uc));
}

/* Repeating one observed interval past its cold-trace phase takes a short
 * start. Callback actions must give the same state as on a fresh engine,
 * where the interval is cold, and must leave later repeats intact. A hook
 * added or deleted by a callback takes effect by the next block boundary,
 * which a cold interval reaches after every instruction, so for those two
 * actions only the registers and the following run are compared. */
enum repeat_action {
    RepeatCount, RepeatStop, RepeatRedirect, RepeatAdd, RepeatDelete
};

struct repeat_probe {
    enum repeat_action action;
    uint64_t at; /* Act on the instruction at this address. */
    unsigned calls, extra;
    uc_hook self, added;
    bool wide;
};

struct repeat_case {
    enum repeat_action action;
    unsigned at, end;
    size_t pre_count; /* A counted run just before, when nonzero. */
};

struct repeat_result {
    uint64_t pc, eax;
    unsigned calls, extra;
};

static void repeat_extra(uc_engine *uc, uint64_t pc, uint32_t size, void *data)
{
    ++((struct repeat_probe *)data)->extra;
}

static void repeat_probe(uc_engine *uc, uint64_t pc, uint32_t size, void *data)
{
    struct repeat_probe *p = data;
    uint64_t target = Code + 6;

    ++p->calls;
    if (pc != p->at) {
        return;
    }
    switch (p->action) {
    case RepeatStop:
        OK(uc_emu_stop(uc));
        break;
    case RepeatRedirect:
        OK(uc_reg_write(uc, p->wide ? UC_X86_REG_RIP : UC_X86_REG_EIP,
                        &target));
        break;
    case RepeatAdd:
        OK(uc_hook_add(uc, &p->added, UC_HOOK_CODE, repeat_extra, p, 1, 0));
        break;
    case RepeatDelete:
        OK(uc_hook_del(uc, p->self));
        break;
    default:
        break;
    }
}

static struct repeat_result run_repeat(uc_mode mode, bool warm,
                                       const struct repeat_case *c)
{
    /* Five INC EAX. Warm repeats always end after the fourth. */
    const uint8_t code[] = {0xff, 0xc0, 0xff, 0xc0, 0xff, 0xc0,
                            0xff, 0xc0, 0xff, 0xc0};
    const bool wide = mode == UC_MODE_64;
    const int pc = wide ? UC_X86_REG_RIP : UC_X86_REG_EIP;
    struct repeat_probe probe = {RepeatCount, 0, 0, 0, 0, 0, wide};
    struct repeat_result r;
    uint32_t zero = 0;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_hook_add(uc, &probe.self, UC_HOOK_CODE, repeat_probe, &probe, 1, 0));
    for (unsigned i = 0; warm && i < 100; ++i) {
        OK(uc_emu_start(uc, Code, Code + 8, 0, 0));
    }
    if (c->pre_count) {
        OK(uc_emu_start(uc, Code, Code + 8, 0, c->pre_count));
    }
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
    probe.calls = 0;
    probe.action = c->action;
    probe.at = Code + c->at;
    OK(uc_emu_start(uc, Code, Code + c->end, 0, 0));
    r.pc = 0;
    r.eax = 0;
    OK(uc_reg_read(uc, pc, &r.pc));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &r.eax));
    if (!wide) {
        r.pc = (uint32_t)r.pc;
    }
    r.calls = probe.calls;
    r.extra = probe.extra;

    /* The next repeat of the interval sees the changed observers. */
    probe.action = RepeatCount;
    unsigned calls = probe.calls, extra = probe.extra;
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &zero));
    OK(uc_emu_start(uc, Code, Code + 8, 0, 0));
    check_reg(uc, UC_X86_REG_EAX, 4);
    check_reg(uc, pc, Code + 8);
    TEST_CHECK(probe.calls == calls + (c->action == RepeatDelete ? 0 : 4));
    TEST_CHECK(probe.extra == extra + (c->action == RepeatAdd ? 4 : 0));
    TEST_MSG("next run: calls %u -> %u, extra %u -> %u", calls, probe.calls,
             extra, probe.extra);
    if (c->action == RepeatAdd) {
        OK(uc_hook_del(uc, probe.added));
    }
    OK(uc_close(uc));
    return r;
}

static void test_observed_repeats(void)
{
    const struct repeat_case cases[] = {
        {RepeatCount, 0, 8, 0},    {RepeatStop, 4, 8, 0},
        {RepeatStop, 0, 8, 0},     {RepeatRedirect, 2, 8, 0},
        {RepeatAdd, 2, 8, 0},      {RepeatDelete, 4, 8, 0},
        {RepeatCount, 0, 6, 0},    {RepeatCount, 0, 10, 0},
        {RepeatCount, 0, 8, 2},    {RepeatStop, 2, 8, 3},
    };
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            struct repeat_result cold = run_repeat(modes[m], false, &cases[i]);
            struct repeat_result warm = run_repeat(modes[m], true, &cases[i]);
            bool changed = cases[i].action == RepeatAdd ||
                           cases[i].action == RepeatDelete;
            TEST_CHECK(cold.pc == warm.pc && cold.eax == warm.eax &&
                       (changed || (cold.calls == warm.calls &&
                                    cold.extra == warm.extra)));
            TEST_MSG("mode %u case %u: cold pc %llx eax %llu calls %u extra "
                     "%u, warm pc %llx eax %llu calls %u extra %u",
                     m, i, (unsigned long long)cold.pc,
                     (unsigned long long)cold.eax, cold.calls, cold.extra,
                     (unsigned long long)warm.pc,
                     (unsigned long long)warm.eax, warm.calls, warm.extra);
        }
    }
}

/* One-instruction runs with observers. A register or branch step returns
 * when an observer stops or redirects it; a memory step keeps an exception
 * target for faults and stops. The expected states match the ordinary
 * translated path. */
enum obs_step_action {
    StepNone, StepStopCode, StepStopBlock, StepRedirectCode,
    StepRedirectBlock, StepWriteEax, StepStopRead, StepMapHole
};

struct obs_step_probe {
    enum obs_step_action action;
    bool wide;
    unsigned code, block, reads, unmapped;
};

enum { StepTarget = Code + 0x40, Hole = 0x6000 };

static void obs_step_redirect(uc_engine *uc, struct obs_step_probe *p)
{
    uint64_t target = StepTarget;
    OK(uc_reg_write(uc, p->wide ? UC_X86_REG_RIP : UC_X86_REG_EIP, &target));
    p->action = StepNone;
}

static void obs_step_code(uc_engine *uc, uint64_t pc, uint32_t size, void *data)
{
    struct obs_step_probe *p = data;
    uint32_t eax = 0x1000;
    ++p->code;
    if (p->action == StepStopCode) {
        OK(uc_emu_stop(uc));
    } else if (p->action == StepRedirectCode) {
        obs_step_redirect(uc, p);
    } else if (p->action == StepWriteEax) {
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
    }
}

static void obs_step_block(uc_engine *uc, uint64_t pc, uint32_t size, void *data)
{
    struct obs_step_probe *p = data;
    ++p->block;
    if (p->action == StepStopBlock) {
        OK(uc_emu_stop(uc));
    } else if (p->action == StepRedirectBlock) {
        obs_step_redirect(uc, p);
    }
}

static void obs_step_read(uc_engine *uc, uc_mem_type type, uint64_t addr, int size,
                      int64_t value, void *data)
{
    struct obs_step_probe *p = data;
    ++p->reads;
    if (p->action == StepStopRead) {
        OK(uc_emu_stop(uc));
    }
}

static bool obs_step_unmapped(uc_engine *uc, uc_mem_type type, uint64_t addr,
                          int size, int64_t value, void *data)
{
    struct obs_step_probe *p = data;
    uint32_t word = 0x55;
    ++p->unmapped;
    if (p->action != StepMapHole) {
        return false;
    }
    OK(uc_mem_map(uc, Hole, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Hole, &word, sizeof(word)));
    return true;
}

struct obs_step_case {
    const char *name;
    uint8_t code[4];
    enum obs_step_action action;
    bool block_hook;
    uc_err err;
    uint64_t pc;   /* After the first step. */
    uint32_t eax;  /* After the first step. */
    unsigned code_calls, block_calls, reads;
};

static void test_observed_steps(void)
{
    static const struct obs_step_case cases[] = {
        /* inc eax: register path. */
        {"stop code", {0xff, 0xc0}, StepStopCode, false, UC_ERR_OK, 0, 0, 1, 0, 0},
        {"stop block", {0xff, 0xc0}, StepStopBlock, true, UC_ERR_OK, 0, 0, 0, 1, 0},
        {"redirect code", {0xff, 0xc0}, StepRedirectCode, false, UC_ERR_OK, 0x40, 0, 1, 0, 0},
        {"redirect block", {0xff, 0xc0}, StepRedirectBlock, true, UC_ERR_OK, 0x41, 0, 0, 2, 0},
        {"write eax", {0xff, 0xc0}, StepWriteEax, false, UC_ERR_OK, 2, 0x1001, 1, 0, 0},
        /* jmp +2: branch path. */
        {"stop branch", {0xeb, 0x02}, StepStopCode, false, UC_ERR_OK, 0, 0, 1, 0, 0},
        {"branch", {0xeb, 0x02}, StepNone, true, UC_ERR_OK, 4, 0, 0, 1, 0},
        /* mov eax,[edi]: memory path. */
        {"stop load", {0x8b, 0x07}, StepStopCode, false, UC_ERR_OK, 0, 0, 1, 0, 0},
        {"stop in read", {0x8b, 0x07}, StepStopRead, false, UC_ERR_OK, 0, 0, 1, 0, 1},
        {"load", {0x8b, 0x07}, StepNone, true, UC_ERR_OK, 2, 0x1234, 0, 1, 1},
        /* mov eax,[esi] from an unmapped page. */
        {"fault", {0x8b, 0x06}, StepNone, false, UC_ERR_READ_UNMAPPED, 0, 0, 1, 0, 0},
        {"mapped fault", {0x8b, 0x06}, StepMapHole, false, UC_ERR_OK, 2, 0x55, 1, 0, 0},
    };
    const uc_mode modes[] = {UC_MODE_32, UC_MODE_64};

    for (unsigned m = 0; m < 2; ++m) {
        for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            const struct obs_step_case *c = &cases[i];
            struct obs_step_probe p = {c->action, modes[m] == UC_MODE_64};
            uint8_t code[0x60];
            uint32_t edi = Data, esi = Hole, word = 0x1234;
            uint64_t pc = 0, eax = 0;
            uc_engine *uc;
            uc_hook hook;

            memset(code, 0x90, sizeof(code));
            memcpy(code, c->code, 2);
            OK(uc_open(UC_ARCH_X86, modes[m], &uc));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            OK(uc_mem_write(uc, Code, code, sizeof(code)));
            OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
            OK(uc_mem_write(uc, Data, &word, sizeof(word)));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &edi));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &esi));
            if (c->block_hook) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, obs_step_block, &p, 1, 0));
            } else {
                OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, obs_step_code, &p, 1, 0));
            }
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, obs_step_read, &p, Data,
                           Data + Page - 1));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_UNMAPPED, obs_step_unmapped, &p,
                           1, 0));
            uc_assert_err(c->err, uc_emu_start(uc, Code, Code + 0x100, 0, 1));
            OK(uc_reg_read(uc, p.wide ? UC_X86_REG_RIP : UC_X86_REG_EIP, &pc));
            OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
            if (!p.wide) {
                pc = (uint32_t)pc;
            }
            TEST_CHECK(pc == Code + c->pc && (uint32_t)eax == c->eax &&
                       p.code == c->code_calls && p.block == c->block_calls &&
                       p.reads == c->reads);
            TEST_MSG("mode %u %s: pc %llx eax %x code %u block %u reads %u",
                     m, c->name, (unsigned long long)pc, (unsigned)eax,
                     p.code, p.block, p.reads);
            OK(uc_close(uc));
        }
    }
}

static void test_exit_page_boundary(void)
{
    /* JMP to the next page, where the first run must not fetch anything.
     * A later run must execute the real INC, even if the previous exit
     * had a mapped page and the new exit is on a third page. */
    const uint8_t jump[] = {0xeb, 0};
    const uint8_t body[] = {0xff, 0xc0, 0xf4}; /* inc eax / hlt */
    uc_engine *uc;
    uc_hook hook;
    uint64_t dest = Code + Page;
    unsigned blocks = 0;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, dest - 2, jump, sizeof(jump)));
    OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, count_blocks, &blocks, 1, 0));
    OK(uc_emu_start(uc, dest - 2, dest, 0, 0));
    check_reg(uc, UC_X86_REG_RIP, dest);
    OK(uc_mem_map(uc, dest, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, dest, body, sizeof(body)));
    OK(uc_emu_start(uc, dest - 2, dest, 0, 0));
    check_reg(uc, UC_X86_REG_RIP, dest);
    TEST_CHECK(blocks == 2);
    OK(uc_emu_start(uc, dest, Far, 0, 0));
    check_reg(uc, UC_X86_REG_EAX, 1);
    TEST_CHECK(blocks == 3);
    OK(uc_close(uc));
}

TEST_LIST = {{"repeat", test_repeat},
             {"rep_compare", test_rep_compare},
             {"rep_compare_fault", test_rep_compare_fault},
             {"rep_overlap", test_rep_overlap},
             {"rep_fill_backward", test_rep_fill_backward},
             {"rep_fill_edges", test_rep_fill_edges},
             {"rep_ranges", test_rep_ranges},
             {"rep_fault_resume", test_rep_fault_resume},
             {"exit_page_boundary", test_exit_page_boundary},
             {"repeated_exit", test_repeated_exit},
             {"callback_transition", test_callback_transition},
             {"cold_observed_step", test_cold_observed_step},
             {"observed_step", test_observed_step},
             {"counted_blocks", test_counted_blocks},
             {"counted_exception_mask", test_counted_exception_mask},
             {"changing_blocks", test_changing_blocks},
             {"counted_probes", test_counted_probes},
             {"special_probe", test_special_probe},
             {"opcode_stop", test_opcode_stop},
             {"counted_memory_redirect", test_counted_memory_redirect},
             {"nested_step", test_nested_step},
             {"nested_limit", test_nested_limit},
             {"cached_trace_changes", test_cached_trace_changes},
             {"traced_slices", test_traced_slices},
             {"observed_repeats", test_observed_repeats},
             {"observed_steps", test_observed_steps},
             {"cached_opcode_changes", test_cached_opcode_changes},
             {"page_tail_and_fault", test_page_tail_and_fault},
             {"warm_loop", test_warm_loop},
             {"counted_loop_tail", test_counted_loop_tail},
             {"counted_leaf", test_counted_leaf},
             {"indirect_at_limit", test_indirect_at_limit},
             {"smc_retry", test_smc_retry},
             {"counted_self_store", test_counted_self_store},
             {"counted_attempts", test_counted_attempts},
             {NULL, NULL}};
