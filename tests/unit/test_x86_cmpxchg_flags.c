/* Modified by NeverD contributors, 2026-12-31:
 * size the register operands and encode both RAM and device images. */
/* Original CMPXCHG8B and CMPXCHG16B tests, NeverD contributors,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include "test_word.h"

/* CMPXCHG8B and CMPXCHG16B set ZF and leave the other flags alone. The helper
 * computes them all from the last instruction that set them, and used to take
 * the one that the CPU state last had been told of for it. */
enum {
    Code = 0x1000,
    Compare = 0x1100,
    Before = 0x1200,
    Data = 0x2000,
    ZF = 0x40
};

static const struct {
    const char *name;
    uc_mode mode;
    size_t size; /* of the operand */
    /* cmp ecx, ebp; the instruction with the operand at ESI */
    uint8_t code[8];
    uint8_t length;
} cases[] = {
    {"cmpxchg8b, 32-bit", UC_MODE_32, 8, {0x39, 0xe9, 0x0f, 0xc7, 0x0e}, 5},
    {"cmpxchg8b", UC_MODE_64, 8, {0x39, 0xe9, 0x0f, 0xc7, 0x0e}, 5},
    {"lock cmpxchg8b", UC_MODE_64, 8, {0x39, 0xe9, 0xf0, 0x0f, 0xc7, 0x0e}, 6},
    {"cmpxchg16b", UC_MODE_64, 16, {0x39, 0xe9, 0x48, 0x0f, 0xc7, 0x0e}, 6},
};

static void test_x86_cmpxchg_flags(void)
{
    /* add ecx, ebp and xor ecx, ebp leave another kind of result behind */
    static const uint8_t before[][2] = {{0x01, 0xe9}, {0x31, 0xe9}};
    static const uint32_t operands[][2] = {
        {1, 2}, {2, 1},    {0x80000000, 1}, {0x7fffffff, 0xffffffff},
        {5, 5}, {0x10, 1}, {0, 0x80000000}};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const bool wide = cases[i].mode == UC_MODE_64;
        const size_t half = cases[i].size / 2;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_X86, cases[i].mode, &uc));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, cases[i].code, sizeof(cases[i].code)));
        OK(uc_mem_write(uc, Compare, cases[i].code, 2));
        OK(uc_mem_write(uc, Before, before, sizeof(before)));
        /* A breakpoint that is armed keeps cold code out of the interpreter,
         * which stores the flags of each instruction. */
        write_word(uc, UC_X86_REG_DR7, 0x402, wide);
        for (unsigned k = 0; k < 16 * 7; k++) {
            const bool equal = k & 1;
            const uint8_t memory[16] = {1, 2, 3, 4, 5, 6, 7, 8};
            uint32_t ecx = operands[k / 16][0], ebp = operands[k / 16][1];
            uint32_t flags = 0, expected = 0, esi = Data;
            uint64_t low = load_x86_le(memory, half) + !equal;
            uint64_t high = load_x86_le(memory + half, half);

            OK(uc_mem_write(uc, Data, memory, sizeof(memory)));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &esi));
            OK(uc_reg_write(uc, UC_X86_REG_EBP, &ebp));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
            /* what the comparison of the registers says */
            OK(uc_emu_start(uc, Compare, Compare + 2, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &expected));
            expected = (expected & ~ZF) | (equal ? ZF : 0);
            OK(uc_emu_start(uc, Before + (k & 2), Before + (k & 2) + 2, 0, 0));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
            write_word(uc, wide ? UC_X86_REG_RAX : UC_X86_REG_EAX, low, wide);
            write_word(uc, wide ? UC_X86_REG_RDX : UC_X86_REG_EDX, high, wide);
            OK(uc_emu_start(uc, Code, Code + cases[i].length, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
            TEST_CHECK(flags == expected);
            TEST_MSG("%s behind cmp of %x and %x: flags %x, not %x",
                     cases[i].name, ecx, ebp, flags, expected);
        }
        OK(uc_close(uc));
    }
}

typedef struct {
    int count, interrupt;
    struct {
        uc_mem_type type;
        uint64_t address;
        int size;
        uint64_t value;
    } told[8];
} Accesses;

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *data)
{
    Accesses *a = data;

    if (a->count < 8) {
        a->told[a->count].type = type;
        a->told[a->count].address = address;
        a->told[a->count].size = size;
        a->told[a->count].value = (uint64_t)value;
    }
    a->count++;
}

static void on_interrupt(uc_engine *uc, uint32_t number, void *data)
{
    ((Accesses *)data)->interrupt = (int)number;
    OK(uc_emu_stop(uc));
}

/* The registers, the memory and what the hooks are told. The instruction
 * stores in any case: what it has read when that is not the value asked for. */
static void test_x86_cmpxchg_pairs(void)
{
    static const int ids[] = {UC_X86_REG_RAX, UC_X86_REG_RDX, UC_X86_REG_RBX,
                              UC_X86_REG_RCX};
    static const uint64_t high = 0xa5a5a5a500000000;
    /* the instruction with the operand at RSI; hlt */
    static const uint8_t code[2][5] = {{0x0f, 0xc7, 0x0e, 0xf4},
                                       {0x48, 0x0f, 0xc7, 0x0e, 0xf4}};
    int wide, equal, hooked, translated, i;

    for (i = 0; i < 16; i++) {
        /* of the memory, of RBX and RCX */
        const uint64_t old[2] = {0x1122334455667788, 0x99aabbccddeeff00};
        const uint64_t new[2] = {0x0123456789abcdef, 0xfedcba9876543210};
        uint64_t in[4], out[4], wanted[4], memory[2], stored[2];
        uint64_t rsi = Data, exits = 0x7ffffff0;
        Accesses a = {0, -1};
        uc_engine *uc;
        uc_hook hooks[3];
        int k;

        wide = i & 1;
        equal = i >> 1 & 1;
        hooked = i >> 2 & 1;
        translated = i >> 3 & 1;

        if (wide) {
            in[0] = old[0] ^ !equal;
            in[1] = old[1];
            in[2] = new[0];
            in[3] = new[1];
        } else {
            in[0] = high | (uint32_t)old[0];
            in[1] = high | (old[0] >> 32 ^ !equal);
            in[2] = high | (uint32_t)new[0];
            in[3] = high | new[0] >> 32;
        }
        memcpy(wanted, in, sizeof(wanted));
        memcpy(stored, old, sizeof(stored));
        if (equal) {
            stored[0] = new[0];
            stored[1] = wide ? new[1] : old[1];
        } else if (wide) {
            wanted[0] = old[0];
        } else {
            /* registers of 32 bits */
            wanted[0] = (uint32_t)old[0];
            wanted[1] = old[0] >> 32;
        }

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code[wide], sizeof(code[wide])));
        OK(WRITE_VALUES(uc, Data, old, sizeof(old)));
        for (k = 0; k < 4; k++) {
            OK(uc_reg_write(uc, ids[k], &in[k]));
        }
        OK(uc_reg_write(uc, UC_X86_REG_RSI, &rsi));
        OK(uc_hook_add(uc, &hooks[0], UC_HOOK_INTR, on_interrupt, &a, 1, 0));
        if (hooked) {
            OK(uc_hook_add(uc, &hooks[1], UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                           on_access, &a, 1, 0));
        }
        if (translated) {
            OK(uc_ctl_exits_enable(uc));
            OK(uc_ctl_set_exits(uc, &exits, 1));
        }
        OK(uc_emu_start(uc, Code, exits, 0, 0));
        for (k = 0; k < 4; k++) {
            OK(uc_reg_read(uc, ids[k], &out[k]));
        }
        OK(READ_VALUES(uc, Data, memory, sizeof(memory)));
        TEST_CHECK(a.interrupt == -1 && !memcmp(out, wanted, sizeof(out)) &&
                   !memcmp(memory, stored, sizeof(memory)));
        TEST_MSG("%d: %llx %llx %llx %llx, memory %llx %llx", i,
                 (unsigned long long)out[0], (unsigned long long)out[1],
                 (unsigned long long)out[2], (unsigned long long)out[3],
                 (unsigned long long)memory[0], (unsigned long long)memory[1]);
        if (hooked) {
            const int parts = wide ? 2 : 1;

            TEST_CHECK(a.count == 2 * parts);
            for (k = 0; k < 2 * parts && k < a.count; k++) {
                const bool write = k >= parts;

                TEST_CHECK(a.told[k].type ==
                               (write ? UC_MEM_WRITE : UC_MEM_READ) &&
                           a.told[k].address == Data + 8u * (k % parts) &&
                           a.told[k].size == 8 &&
                           (!write || a.told[k].value == stored[k % parts]));
                TEST_MSG("%d: access %d is of type %d, %d bytes at %llx", i, k,
                         (int)a.told[k].type, a.told[k].size,
                         (unsigned long long)a.told[k].address);
            }
        }

        /* An operand of 16 bytes has to be aligned. */
        a.count = 0;
        rsi = Data + 8;
        OK(uc_reg_write(uc, UC_X86_REG_RSI, &rsi));
        OK(uc_emu_start(uc, Code, exits, 0, 0));
        TEST_CHECK(a.interrupt == (wide ? 13 : -1) && (!wide || a.count == 0));
        TEST_MSG("%d: exception %d, %d accesses", i, a.interrupt, a.count);
        OK(uc_close(uc));
    }
}

/* The two halves of the operand, in memory or in a device, and the access at
 * which the run is stopped. */
typedef struct {
    uint64_t half[2]; /* little-endian device image */
    int count, stop_at;
} Stopped;

static void count_access(uc_engine *uc, Stopped *s)
{
    if (s->count++ == s->stop_at) {
        OK(uc_emu_stop(uc));
    }
}

static void on_stopping_access(uc_engine *uc, uc_mem_type type,
                               uint64_t address, int size, int64_t value,
                               void *data)
{
    count_access(uc, data);
}

static uint64_t device_read(uc_engine *uc, uint64_t offset, unsigned size,
                            void *data)
{
    Stopped *s = data;
    uint64_t value = 0;

    count_access(uc, s);
    if (offset + size <= sizeof(s->half)) {
        value = load_x86_le((const uint8_t *)s->half + offset, size);
    }
    return value;
}

static void device_write(uc_engine *uc, uint64_t offset, unsigned size,
                         uint64_t value, void *data)
{
    Stopped *s = data;

    count_access(uc, s);
    if (offset + size <= sizeof(s->half)) {
        store_x86_le((uint8_t *)s->half + offset, size, value);
    }
}

/* A run that a callback stops at one of the accesses ends in front of the
 * instruction as long as nothing is written, or behind it: never between two
 * stores. A hook is told of a store before it is made, a device makes it. The
 * next run completes the instruction. CMPXCHG does the same. */
static void test_x86_cmpxchg_pairs_stopped(void)
{
    /* cmpxchg [rsi], rbx; cmpxchg8b [rsi]; cmpxchg16b [rsi] */
    static const struct {
        uint8_t code[4], size, bytes;
    } insns[] = {{{0x48, 0x0f, 0xb1, 0x1e}, 4, 8},
                 {{0x0f, 0xc7, 0x0e}, 3, 8},
                 {{0x48, 0x0f, 0xc7, 0x0e}, 4, 16}};
    static const uint64_t old[2] = {0x1122334455667788, 0x99aabbccddeeff00};
    static const uint64_t new[2] = {0x0123456789abcdef, 0xfedcba9876543210};
    static const uint8_t hlt = 0xf4;
    int i, stop;

    for (i = 0; i < 24; i++) {
        const int insn = i % 3;
        const bool device = i / 3 & 1, equal = i / 6 & 1;
        const bool translated = i / 12 & 1;
        const int half = insns[insn].bytes / (device ? 4 : 8);
        const uint64_t at = device ? 0x40000 : Data, behind = Code + 0x10;

        for (stop = 0; stop < 2 * half; stop++) {
            uint64_t rax = old[0], rdx = old[1], rbx = new[0], rcx = new[1];
            uint64_t rsi = at, exits = 0x7ffffff0, pc, first[2], memory[2];
            uint64_t wanted[2] = {new[0], new[1]};
            Stopped s = {{LEINT64(old[0]), LEINT64(old[1])}, 0, stop};
            uc_engine *uc;
            uc_hook hook;
            uint32_t flags = 0;

            if (insn == 1) {
                rax = (uint32_t)old[0];
                rdx = old[0] >> 32;
                rbx = (uint32_t)new[0];
                rcx = new[0] >> 32;
            }
            rax ^= !equal;
            if (!equal) {
                wanted[0] = old[0];
            }
            if (!equal || insns[insn].bytes == 8) {
                wanted[1] = old[1];
            }

            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
            OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
            OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
            OK(uc_mem_write(uc, Code, insns[insn].code, insns[insn].size));
            OK(uc_mem_write(uc, Code + insns[insn].size, &hlt, 1));
            OK(WRITE_VALUES(uc, Data, old, sizeof(old)));
            if (device) {
                OK(uc_mmio_map(uc, at, 0x1000, device_read, &s, device_write,
                               &s));
            } else {
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                               on_stopping_access, &s, 1, 0));
            }
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
            OK(uc_reg_write(uc, UC_X86_REG_RDX, &rdx));
            OK(uc_reg_write(uc, UC_X86_REG_RBX, &rbx));
            OK(uc_reg_write(uc, UC_X86_REG_RCX, &rcx));
            OK(uc_reg_write(uc, UC_X86_REG_RSI, &rsi));
            if (translated) {
                OK(uc_ctl_exits_enable(uc));
                OK(uc_ctl_set_exits(uc, &exits, 1));
            }
            OK(uc_emu_start(uc, Code, translated ? exits : behind, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
            OK(uc_mem_read(uc, Data, memory, sizeof(memory)));
            copy_x86_groups(first, device ? s.half : memory, sizeof(first),
                            sizeof(first[0]), 1);
            TEST_CHECK(pc == Code ? stop < half + !device &&
                                        !memcmp(first, old, sizeof(old))
                                  : pc == Code + insns[insn].size &&
                                        !memcmp(first, wanted, sizeof(wanted)));
            TEST_MSG("%d, stop at %d: the run ends at %+d with %llx %llx", i,
                     stop, (int)(pc - Code), (unsigned long long)first[0],
                     (unsigned long long)first[1]);

            s.stop_at = -1;
            OK(uc_emu_start(uc, pc, translated ? exits : behind, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
            OK(uc_mem_read(uc, Data, memory, sizeof(memory)));
            copy_x86_groups(first, device ? s.half : memory, sizeof(first),
                            sizeof(first[0]), 1);
            TEST_CHECK(!memcmp(first, wanted, sizeof(wanted)) &&
                       (flags >> 6 & 1) == equal);
            TEST_MSG("%d, stop at %d: flags %x, %llx %llx in the end", i, stop,
                     flags, (unsigned long long)first[0],
                     (unsigned long long)first[1]);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_x86_cmpxchg_flags", test_x86_cmpxchg_flags},
             {"test_x86_cmpxchg_pairs", test_x86_cmpxchg_pairs},
             {"test_x86_cmpxchg_pairs_stopped", test_x86_cmpxchg_pairs_stopped},
             {NULL, NULL}};
