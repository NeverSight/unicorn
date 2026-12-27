/* Original tests of the callbacks of memory accesses that end the run, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

enum { Code = 0x100000, Data = 0x200000, Size = 0x4000 };
enum { Observers = 3, MaxEvents = 64, Bytes = 64 };

struct program {
    const char *name;
    uc_arch arch;
    int mode;
    int isa_bit;
    int pc;
    int regs[3]; /* the pointer to Data, a value, and one that is loaded */
    unsigned size;
    const char *code;
    unsigned stores; /* how many, for test_values_of_narrow_stores */
};

#define CODE(bytes) sizeof(bytes) - 1, bytes
#define STORES(count, bytes) CODE(bytes), count
#define X86_64 UC_ARCH_X86, UC_MODE_64, 0, UC_X86_REG_RIP
#define MIPS32 UC_ARCH_MIPS, UC_MODE_MIPS32, 0, UC_MIPS_REG_PC
#define BE(arch, mode, pc) arch, (mode) | UC_MODE_BIG_ENDIAN, 0, pc
#define SPARC32 BE(UC_ARCH_SPARC, UC_MODE_SPARC32, UC_SPARC_REG_PC)

/* Every one with two accesses at least. */
static const struct program programs[] = {
    {"x86-64, add [m], r; mov r, [m]", X86_64,
     {UC_X86_REG_RDI, UC_X86_REG_RAX, UC_X86_REG_RBX},
     CODE("\x48\x01\x07\x48\x8b\x5f\x08")},
    {"x86-64, xadd [m], r; mov r, [m]", X86_64,
     {UC_X86_REG_RDI, UC_X86_REG_RAX, UC_X86_REG_RBX},
     CODE("\x48\x0f\xc1\x07\x48\x8b\x5f\x08")},
    {"x86-64, push [m]; pop [m]", X86_64,
     {UC_X86_REG_RDI, UC_X86_REG_RAX, UC_X86_REG_RSP},
     CODE("\xff\x37\x8f\x47\x10")},
    {"x86-64, movsq; movsq", X86_64,
     {UC_X86_REG_RDI, UC_X86_REG_RAX, UC_X86_REG_RSI},
     CODE("\x48\xa5\x48\xa5")},
    {"x86-64, cmpxchg16b [m]; mov r, [m]", X86_64,
     {UC_X86_REG_RDI, UC_X86_REG_RAX, UC_X86_REG_RBX},
     CODE("\x48\x0f\xc7\x0f\x48\x8b\x5f\x08")},
    /* b +12; lw $8, 0($4) (slot); sw $8, 8($4) (skipped); nop;
     * sw $8, 12($4); nop */
    {"MIPS32, b; lw in the slot; sw", MIPS32,
     {UC_MIPS_REG_A0, UC_MIPS_REG_T0, UC_MIPS_REG_T1},
     CODE("\3\0\0\x10\0\0\x88\x8c\x08\0\x88\xac\0\0\0\0"
          "\x0c\0\x88\xac\0\0\0\0")},
    {"MIPS32, swl; lw", MIPS32,
     {UC_MIPS_REG_A0, UC_MIPS_REG_T0, UC_MIPS_REG_T1},
     CODE("\5\0\x88\xa8\x08\0\x88\x8c\0\0\0\0")},
    {"SPARC32, ldd; std", SPARC32,
     {UC_SPARC_REG_O0, UC_SPARC_REG_O2, UC_SPARC_REG_O3},
     CODE("\xd4\x1a\0\0\xd4\x3a\x20\x10\1\0\0\0")},
    {"SPARC32, swap; ld", SPARC32,
     {UC_SPARC_REG_O0, UC_SPARC_REG_O2, UC_SPARC_REG_O3},
     CODE("\xd4\x7a\0\0\xd6\2\x20\x08\1\0\0\0")},
    {"ARM, ldm; stm", UC_ARCH_ARM, UC_MODE_ARM, 0, UC_ARM_REG_PC,
     {UC_ARM_REG_R0, UC_ARM_REG_R2, UC_ARM_REG_R3},
     CODE("\x0c\0\x90\xe8\x0c\0\xa0\xe8\0\xf0\x20\xe3")},
    {"Thumb, cmp; itt eq; ldreq; streq", UC_ARCH_ARM, UC_MODE_THUMB, 1,
     UC_ARM_REG_PC, {UC_ARM_REG_R0, UC_ARM_REG_R2, UC_ARM_REG_R3},
     CODE("\x92\x42\4\xbf\2\x68\x82\x60\0\xbf\0\xbf")},
    {"ARM64, ldp; stp", UC_ARCH_ARM64, UC_MODE_ARM, 0, UC_ARM64_REG_PC,
     {UC_ARM64_REG_X0, UC_ARM64_REG_X2, UC_ARM64_REG_X3},
     CODE("\2\x0c\x40\xa9\2\x0c\1\xa9\x1f\x20\3\xd5")},
    {"s390x, nc; mvc", BE(UC_ARCH_S390X, 0, UC_S390X_REG_PC),
     {UC_S390X_REG_R2, UC_S390X_REG_R3, UC_S390X_REG_R4},
     CODE("\xd4\3\x20\0\x20\x08\xd2\3\x20\x10\x20\0\7\7\7\7")},
    {"m68k, add.l d, (a); move.l (a), d",
     BE(UC_ARCH_M68K, 0, UC_M68K_REG_PC),
     {UC_M68K_REG_A0, UC_M68K_REG_D0, UC_M68K_REG_D1},
     CODE("\xd1\x90\x22\x10\x4e\x71")},
    {"PPC32, stmw; lwz", BE(UC_ARCH_PPC, UC_MODE_PPC32, UC_PPC_REG_PC),
     {UC_PPC_REG_3, UC_PPC_REG_30, UC_PPC_REG_31},
     CODE("\xbf\xc3\0\0\x80\x83\0\x08\x60\0\0\0")},
    {"RISC-V, sd; ld", UC_ARCH_RISCV, UC_MODE_RISCV64, 0, UC_RISCV_REG_PC,
     {UC_RISCV_REG_A0, UC_RISCV_REG_A1, UC_RISCV_REG_A2},
     CODE("\x23\x30\xb5\0\3\x36\x85\0")},
    /* ld.w d0, [a2]; st.w [a2], d0 */
    {"TriCore, ld.w; st.w", UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, 0,
     UC_TRICORE_REG_PC,
     {UC_TRICORE_REG_A2, UC_TRICORE_REG_D1, UC_TRICORE_REG_D2},
     CODE("\x54\x20\x74\x20")},
};

#define FOREACH_PROGRAM(p)                                                     \
    for (const struct program *p = programs;                                   \
         p < programs + sizeof(programs) / sizeof(programs[0]); p++)           \
        if (!uc_arch_supported(p->arch)) {                                     \
            continue;                                                          \
        } else

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static uc_engine *open_program(const struct program *p, uint64_t data)
{
    const uint64_t values[] = {data, 0x1122334455667788, data + 0x20};
    uint8_t bytes[Bytes];
    uc_engine *uc;

    for (int i = 0; i < Bytes; i++) {
        bytes[i] = (uint8_t)(i * 7 + 1);
    }
    OK(uc_open(p->arch, p->mode, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, p->code, p->size));
    OK(uc_mem_write(uc, Data, bytes, sizeof(bytes)));
    for (int i = 0; i < 3; i++) {
        OK(uc_reg_write(uc, p->regs[i], &values[i]));
    }
    return uc;
}

struct event {
    uint64_t address;
    int type, size;
};

static struct observer {
    unsigned index, count;
    struct event events[MaxEvents];
} observers[Observers];

static struct {
    unsigned observer, at; /* which of them stops, at which of its calls */
    unsigned calls;
} stopping;

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    struct observer *o = user_data;

    if (o->count < MaxEvents) {
        o->events[o->count++] = (struct event){address, type, size};
    }
    if (o->index == stopping.observer && ++stopping.calls == stopping.at) {
        OK(uc_emu_stop(uc));
    }
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
}

static bool has_heard_of(const struct observer *o, const struct event *event)
{
    for (unsigned i = 0; i < o->count; i++) {
        if (o->events[i].address == event->address &&
            o->events[i].type == event->type &&
            o->events[i].size == event->size) {
            return true;
        }
    }
    return false;
}

/* Runs the program to its end, again after each stop. */
static void observe(const struct program *p, int types, bool code_hook,
                    unsigned observer, unsigned at, uint8_t *bytes)
{
    uc_engine *uc = open_program(p, Data);
    const uint64_t end = Code + p->size;
    uint64_t pc = Code;
    uc_hook hook;

    for (unsigned i = 0; i < Observers; i++) {
        observers[i].index = i;
        observers[i].count = 0;
        OK(uc_hook_add(uc, &hook, types, on_access, &observers[i], 1, 0));
    }
    if (code_hook) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    }
    stopping.observer = observer;
    stopping.at = at;
    stopping.calls = 0;
    for (int i = 0; i < 3 && pc != end; i++) {
        OK(uc_emu_start(uc, pc | (uint64_t)p->isa_bit, end, 0, 0));
        pc = read_reg(uc, p->pc);
    }
    TEST_CHECK(pc == end);
    TEST_MSG("%s, stopped by hook %u at call %u: ends at +%llx", p->name,
             observer, at, (unsigned long long)(pc - Code));
    OK(uc_mem_read(uc, Data, bytes, Bytes));
    OK(uc_close(uc));
}

/* An access that is made is told to every hook, whichever of them has
 * stopped the run at it. */
static void test_all_hooks_hear_of_an_access(void)
{
    static const int kinds[] = {
        UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
        UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE | UC_HOOK_MEM_READ_AFTER |
            UC_HOOK_MEM_WRITE_AFTER,
    };

    FOREACH_PROGRAM (p) {
        for (int k = 0; k < 4; k++) {
            static struct observer plain;
            uint8_t want[Bytes], got[Bytes];

            observe(p, kinds[k / 2], k % 2, 0, 0, want);
            plain = observers[0];
            TEST_CHECK(plain.count >= 2 && plain.count < MaxEvents);
            for (unsigned i = 0; i < Observers * plain.count; i++) {
                const unsigned at = i / Observers + 1;

                observe(p, kinds[k / 2], k % 2, i % Observers, at, got);
                TEST_CHECK(!memcmp(got, want, sizeof(got)));
                TEST_MSG("%s, stopped by hook %u at call %u: other data",
                         p->name, i % Observers, at);
                for (unsigned o = 0; o < Observers; o++) {
                    for (unsigned e = 0; e < plain.count; e++) {
                        TEST_CHECK(
                            has_heard_of(&observers[o], &plain.events[e]));
                        TEST_MSG("%s, %s hooks%s, stopped by hook %u at call "
                                 "%u: hook %u has not heard of access %u",
                                 p->name, k / 2 ? "all" : "two",
                                 k % 2 ? " and a code hook" : "",
                                 i % Observers, at, o, e + 1);
                    }
                }
            }
        }
    }
}

/* What a hook of a failed access does. */
enum { Maps = 1, Stops = 2 };

static struct asked {
    int action;
    unsigned calls;
} asked[2];

/* Memory with the same bytes as Data. */
static void map_other_data(uc_engine *uc)
{
    uint8_t bytes[Bytes];

    OK(uc_mem_map(uc, 2 * Data, Size, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_read(uc, Data, bytes, sizeof(bytes)));
    OK(uc_mem_write(uc, 2 * Data, bytes, sizeof(bytes)));
}

static bool on_unmapped(uc_engine *uc, uc_mem_type type, uint64_t address,
                        int size, int64_t value, void *user_data)
{
    struct asked *a = user_data;

    a->calls++;
    if (a->action & Maps) {
        map_other_data(uc);
    }
    if (a->action & Stops) {
        OK(uc_emu_stop(uc));
    }
    return a->action & Maps;
}

/* The hooks of a failed access are asked in turn until one of them has dealt
 * with it. A stop that one of them asks for is no answer: the run ends without
 * an error if the memory is there, with one if it is not, and in front of the
 * instruction either way. */
static void test_hooks_of_a_failed_access(void)
{
    static const int actions[] = {0, Stops, Maps, Maps | Stops};

    FOREACH_PROGRAM (p) {
        const uint64_t begin = Code | (uint64_t)p->isa_bit;
        const uint64_t end = Code + p->size;
        uint8_t want[Bytes];
        uc_engine *uc = open_program(p, 2 * Data);

        map_other_data(uc);
        OK(uc_emu_start(uc, begin, end, 0, 0));
        OK(uc_mem_read(uc, 2 * Data, want, sizeof(want)));
        OK(uc_close(uc));
        for (unsigned i = 0; i < 32; i++) {
            const bool code_hook = i & 16;
            bool mapped, stopped;
            uint8_t got[Bytes];
            uc_hook hook;
            uint64_t pc;
            uc_err err;

            uc = open_program(p, 2 * Data);
            for (int k = 0; k < 2; k++) {
                asked[k].action = actions[i >> 2 * k & 3];
                asked[k].calls = 0;
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_UNMAPPED, on_unmapped,
                               &asked[k], 1, 0));
            }
            if (code_hook) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
            }
            mapped = (asked[0].action | asked[1].action) & Maps;
            stopped = asked[0].action & Stops ||
                      (!(asked[0].action & Maps) && asked[1].action & Stops);
            err = uc_emu_start(uc, begin, end, 0, 0);
            pc = read_reg(uc, p->pc);
            TEST_CHECK(asked[0].calls == 1 &&
                       asked[1].calls == !(asked[0].action & Maps));
            TEST_CHECK(mapped ? err == UC_ERR_OK
                              : err == UC_ERR_READ_UNMAPPED ||
                                    err == UC_ERR_WRITE_UNMAPPED);
            TEST_CHECK((pc == end) == (mapped && !stopped));
            TEST_MSG("%s, actions %d and %d%s: %u and %u calls, %s, PC +%llx",
                     p->name, asked[0].action, asked[1].action,
                     code_hook ? ", code hook" : "", asked[0].calls,
                     asked[1].calls, uc_strerror(err),
                     (unsigned long long)(pc - Code));
            if (!mapped) {
                asked[0].action = Maps;
                asked[1].action = 0;
            }
            if (pc != end) {
                OK(uc_emu_start(uc, pc | (uint64_t)p->isa_bit, end, 0, 0));
            }
            OK(uc_mem_read(uc, 2 * Data, got, sizeof(got)));
            TEST_CHECK(read_reg(uc, p->pc) == end &&
                       !memcmp(got, want, sizeof(got)));
            TEST_MSG("%s, actions %u%s: the data differs", p->name, i & 15,
                     code_hook ? ", code hook" : "");
            OK(uc_close(uc));
        }
    }
}

/* Runs the program to its end, again after each stop, and returns the runs
 * that this takes. */
static unsigned run_to_end(const struct program *p, uc_engine *uc)
{
    const uint64_t end = Code + p->size;
    uint64_t pc = Code;
    unsigned runs = 0;

    while (pc != end && runs < 4) {
        OK(uc_emu_start(uc, pc | (uint64_t)p->isa_bit, end, 0, 0));
        pc = read_reg(uc, p->pc);
        runs++;
    }
    TEST_CHECK(pc == end);
    TEST_MSG("%s: ends at +%llx", p->name, (unsigned long long)(pc - Code));
    return runs;
}

static struct {
    unsigned calls, stop_at;
} fills;

static bool on_tlb_fill(uc_engine *uc, uint64_t address, uc_mem_type type,
                        uc_tlb_entry *result, void *user_data)
{
    result->paddr = address & ~(uint64_t)0xfff;
    result->perms = UC_PROT_ALL;
    if (++fills.calls == fills.stop_at) {
        OK(uc_emu_stop(uc));
    }
    return true;
}

static void test_stop_in_tlb_hook(void)
{
    static const char *const hooks[] = {"no", "code", "memory"};

    FOREACH_PROGRAM (p) {
        for (int kind = 0; kind < 3; kind++) {
            uint8_t want[Bytes], got[Bytes];
            unsigned count = 0, runs;

            for (unsigned at = 0; at <= count; at++) {
                uc_engine *uc = open_program(p, Data);
                uc_hook hook;

                OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
                OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_tlb_fill, NULL,
                               1, 0));
                if (kind == 1) {
                    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1,
                                   0));
                } else if (kind == 2) {
                    stopping.at = 0;
                    OK(uc_hook_add(uc, &hook,
                                   UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                                   on_access, &observers[0], 1, 0));
                }
                fills.calls = 0;
                fills.stop_at = at;
                runs = run_to_end(p, uc);
                OK(uc_mem_read(uc, Data, at ? got : want, Bytes));
                if (at == 0) {
                    count = fills.calls;
                    TEST_CHECK(count >= 2 && runs == 1);
                } else {
                    const bool same = !memcmp(got, want, sizeof(got));

                    TEST_CHECK(runs == 2 && same);
                    TEST_MSG("%s, %s hooks, stopped at fill %u of %u: %u "
                             "runs%s",
                             p->name, hooks[kind], at, count, runs,
                             same ? "" : ", other data");
                }
                OK(uc_close(uc));
            }
        }
    }
}

/* A device that is memory. */
static struct {
    const struct program *p;
    uint8_t bytes[Size];
    unsigned calls, stop_at;
    uint64_t pc[Bytes]; /* of the last access to each byte */
} device;

static void device_accessed(uc_engine *uc, uint64_t offset, unsigned size)
{
    const uint64_t pc = read_reg(uc, device.p->pc);

    for (uint64_t i = offset; i < offset + size && i < Bytes; i++) {
        device.pc[i] = pc;
    }
    if (++device.calls == device.stop_at) {
        OK(uc_emu_stop(uc));
    }
}

static uint64_t on_device_read(uc_engine *uc, uint64_t offset, unsigned size,
                               void *user_data)
{
    uint64_t value = 0;

    memcpy(&value, device.bytes + offset, size);
    if (user_data) {
        value = 0;
        for (unsigned i = 0; i < size; i++) {
            value = value << 8 | device.bytes[offset + i];
        }
    }
    device_accessed(uc, offset, size);
    return value;
}

static void on_device_write(uc_engine *uc, uint64_t offset, unsigned size,
                            uint64_t value, void *user_data)
{
    for (unsigned i = 0; i < size; i++) {
        device.bytes[offset + i] =
            (uint8_t)(value >> 8 * (user_data ? size - 1 - i : i));
    }
    device_accessed(uc, offset, size);
}

static void on_ram(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                   int64_t value, void *user_data)
{
    device_accessed(uc, address - 2 * Data, (unsigned)size);
}

/* What a device sees, and where it is stopped, is what memory has: the PC of
 * the instruction, which is done over or completed. */
static void test_stop_in_device_callback(void)
{
    FOREACH_PROGRAM (p) {
        void *const big_endian =
            p->mode & UC_MODE_BIG_ENDIAN ? (void *)1 : NULL;
        uint64_t want_pc[Bytes];
        uint8_t want[Bytes];
        uc_engine *uc = open_program(p, 2 * Data);
        uc_hook hook;

        memset(&device, 0, sizeof(device));
        device.p = p;
        map_other_data(uc);
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, on_ram,
                       NULL, 1, 0));
        run_to_end(p, uc);
        OK(uc_mem_read(uc, 2 * Data, want, sizeof(want)));
        memcpy(want_pc, device.pc, sizeof(want_pc));
        OK(uc_close(uc));
        for (unsigned code_hook = 0; code_hook < 2; code_hook++) {
            unsigned count = 0;

            for (unsigned at = 0; at <= count; at++) {
                memset(&device, 0, sizeof(device));
                device.p = p;
                device.stop_at = at;
                uc = open_program(p, 2 * Data);
                OK(uc_mem_read(uc, Data, device.bytes, Bytes));
                OK(uc_mmio_map(uc, 2 * Data, Size, on_device_read, big_endian,
                               on_device_write, big_endian));
                if (code_hook) {
                    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1,
                                   0));
                }
                run_to_end(p, uc);
                count = at ? count : device.calls;
                TEST_CHECK(!memcmp(device.bytes, want, sizeof(want)));
                TEST_CHECK(!memcmp(device.pc, want_pc, sizeof(want_pc)));
                TEST_MSG("%s%s, stopped at access %u of %u: %s", p->name,
                         code_hook ? ", code hook" : "", at, count,
                         memcmp(device.bytes, want, sizeof(want))
                             ? "other data"
                             : "another PC");
                OK(uc_close(uc));
            }
        }
    }
}

/* A byte, a halfword, a word and, from a 64-bit register, a doubleword: the
 * low parts of a register whose other bits are set. */
static const struct program stores[] = {
    {"x86-64",
     X86_64,
     {UC_X86_REG_RDI, UC_X86_REG_RAX, UC_X86_REG_RBX},
     STORES(4, "\x88\x07\x66\x89\x47\x08\x89\x47\x10\x48\x89\x47\x18")},
    {"x86-32",
     UC_ARCH_X86,
     UC_MODE_32,
     0,
     UC_X86_REG_EIP,
     {UC_X86_REG_EDI, UC_X86_REG_EAX, UC_X86_REG_EBX},
     STORES(3, "\x88\x07\x66\x89\x47\x08\x89\x47\x10")},
    {"ARM64",
     UC_ARCH_ARM64,
     UC_MODE_ARM,
     0,
     UC_ARM64_REG_PC,
     {UC_ARM64_REG_X0, UC_ARM64_REG_X2, UC_ARM64_REG_X3},
     STORES(4, "\2\0\0\x39\2\x10\0\x79\2\x10\0\xb9\2\x0c\0\xf9")},
    {"ARM",
     UC_ARCH_ARM,
     UC_MODE_ARM,
     0,
     UC_ARM_REG_PC,
     {UC_ARM_REG_R0, UC_ARM_REG_R2, UC_ARM_REG_R3},
     STORES(3, "\0\x20\xc0\xe5\xb8\x20\xc0\xe1\x10\x20\x80\xe5")},
    {"Thumb",
     UC_ARCH_ARM,
     UC_MODE_THUMB,
     1,
     UC_ARM_REG_PC,
     {UC_ARM_REG_R0, UC_ARM_REG_R2, UC_ARM_REG_R3},
     STORES(3, "\2\x70\2\x81\2\x61")},
    {"MIPS32",
     MIPS32,
     {UC_MIPS_REG_A0, UC_MIPS_REG_T0, UC_MIPS_REG_T1},
     STORES(3, "\0\0\x88\xa0\x08\0\x88\xa4\x10\0\x88\xac\0\0\0\0")},
    {"MIPS64",
     BE(UC_ARCH_MIPS, UC_MODE_MIPS64, UC_MIPS_REG_PC),
     {UC_MIPS_REG_A0, UC_MIPS_REG_T0, UC_MIPS_REG_T1},
     STORES(4, "\xa0\x88\0\0\xa4\x88\0\x08\xac\x88\0\x10\xfc\x88\0\x18"
               "\0\0\0\0")},
    {"SPARC32",
     SPARC32,
     {UC_SPARC_REG_O0, UC_SPARC_REG_O2, UC_SPARC_REG_O3},
     STORES(3, "\xd4\x2a\0\0\xd4\x32\x20\x08\xd4\x22\x20\x10\1\0\0\0")},
    {"SPARC64",
     BE(UC_ARCH_SPARC, UC_MODE_SPARC64, UC_SPARC_REG_PC),
     {UC_SPARC_REG_O0, UC_SPARC_REG_O2, UC_SPARC_REG_O3},
     STORES(4, "\xd4\x2a\0\0\xd4\x32\x20\x08\xd4\x22\x20\x10\xd4\x72\x20\x18"
               "\1\0\0\0")},
    {"PPC32",
     BE(UC_ARCH_PPC, UC_MODE_PPC32, UC_PPC_REG_PC),
     {UC_PPC_REG_3, UC_PPC_REG_30, UC_PPC_REG_31},
     STORES(3, "\x9b\xc3\0\0\xb3\xc3\0\x08\x93\xc3\0\x10")},
    {"PPC64",
     BE(UC_ARCH_PPC, UC_MODE_PPC64, UC_PPC_REG_PC),
     {UC_PPC_REG_3, UC_PPC_REG_30, UC_PPC_REG_31},
     STORES(4, "\x9b\xc3\0\0\xb3\xc3\0\x08\x93\xc3\0\x10\xfb\xc3\0\x18")},
    {"s390x",
     BE(UC_ARCH_S390X, 0, UC_S390X_REG_PC),
     {UC_S390X_REG_R2, UC_S390X_REG_R3, UC_S390X_REG_R4},
     STORES(4, "\x42\x30\x20\0\x40\x30\x20\x08\x50\x30\x20\x10"
               "\xe3\x30\x20\x18\0\x24")},
    {"m68k",
     BE(UC_ARCH_M68K, 0, UC_M68K_REG_PC),
     {UC_M68K_REG_A0, UC_M68K_REG_D0, UC_M68K_REG_D1},
     STORES(3, "\x10\x80\x31\x40\0\x08\x21\x40\0\x10")},
    {"RISC-V",
     UC_ARCH_RISCV,
     UC_MODE_RISCV64,
     0,
     UC_RISCV_REG_PC,
     {UC_RISCV_REG_A0, UC_RISCV_REG_A1, UC_RISCV_REG_A2},
     STORES(4, "\x23\0\xb5\0\x23\x14\xb5\0\x23\x28\xb5\0\x23\x3c\xb5\0")},
    {"TriCore",
     UC_ARCH_TRICORE,
     UC_MODE_LITTLE_ENDIAN,
     0,
     UC_TRICORE_REG_PC,
     {UC_TRICORE_REG_A2, UC_TRICORE_REG_D1, UC_TRICORE_REG_D2},
     STORES(3, "\x34\x21\xb4\x21\x74\x21")},
};

struct told {
    unsigned count;
    int sizes[4];
    uint64_t values[4];
};

static void on_store(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    struct told *told = user_data;

    if (told->count < 4) {
        told->sizes[told->count] = size;
        told->values[told->count] = value;
    }
    told->count++;
}

/* The hooks of a store are told of what it stores, not of the other bits of
 * the register: in a program that runs for the first time, in one that has
 * run often, and in single steps. */
static void test_values_of_narrow_stores(void)
{
    static const char *const ways[] = {"first run", "warm", "steps"};
    const uint64_t value = 0x8182838485868788;

    for (unsigned i = 0; i < 3 * sizeof(stores) / sizeof(stores[0]); i++) {
        const struct program *p = &stores[i / 3];
        const unsigned count = p->stores, way = i % 3;
        const uint64_t end = Code + p->size;
        struct told told[2] = {{0}, {0}};
        uint64_t pc = Code;
        uc_engine *uc;
        uc_hook hook;

        if (!uc_arch_supported(p->arch)) {
            continue;
        }
        uc = open_program(p, Data);
        OK(uc_reg_write(uc, p->regs[1], &value));
        for (int k = 0; way == 1 && k < 300; k++) {
            OK(uc_emu_start(uc, Code | (uint64_t)p->isa_bit, end, 0, 0));
        }
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, on_store, &told[0], 1, 0));
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE_AFTER, on_store, &told[1],
                       1, 0));
        for (int k = 0; k < 8 && pc != end; k++) {
            OK(uc_emu_start(uc, pc | (uint64_t)p->isa_bit, end, 0, way == 2));
            pc = read_reg(uc, p->pc);
        }
        TEST_CHECK(pc == end);
        TEST_MSG("%s, %s: ends at +%llx", p->name, ways[way],
                 (unsigned long long)(pc - Code));
        for (unsigned k = 0; k < 2 * count; k++) {
            const struct told *t = &told[k / count];
            const unsigned n = k % count;
            const uint64_t want = value & (UINT64_MAX >> (64 - (8 << n)));

            TEST_CHECK(t->count == count && t->sizes[n] == 1 << n &&
                       t->values[n] == want);
            TEST_MSG("%s, %s, %s the store: %u stores told, number %u of "
                     "%d bytes with %llx, not %llx",
                     p->name, ways[way], k < count ? "before" : "behind",
                     t->count, n, t->sizes[n], (unsigned long long)t->values[n],
                     (unsigned long long)want);
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_all_hooks_hear_of_an_access", test_all_hooks_hear_of_an_access},
    {"test_hooks_of_a_failed_access", test_hooks_of_a_failed_access},
    {"test_stop_in_tlb_hook", test_stop_in_tlb_hook},
    {"test_stop_in_device_callback", test_stop_in_device_callback},
    {"test_values_of_narrow_stores", test_values_of_narrow_stores},
    {NULL, NULL}};
