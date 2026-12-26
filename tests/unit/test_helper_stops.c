/* Original tests of runs that end in the middle of a C helper, NeverD
 * contributors, 2026-12-26. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

/* Some instructions are carried out by one C function, which makes all of their
 * accesses. The callback of one of these stops the run. The run ends in front
 * of the instruction or behind it, and not after others, whether the code was
 * translated before there was a hook of the accesses, or a device, or after.
 * What has accessed a device is completed, for a device can tell the second
 * access from the first. */
enum {
    Code = 0x10000,
    Data = 0x20000,
    Device = 0x40000,
    Size = 0x4000, /* a page of TriCore */
    Adds = 4,
    Stops = 4,
};

#define CODE(bytes) bytes, sizeof(bytes) - 1

static const struct row {
    const char *name;
    uc_arch arch;
    int mode, model;
    const char *insn;
    unsigned size;
    const char *add; /* one to the counter */
    unsigned add_size;
    int base, shift, counter, pc;
    unsigned in_device; /* bytes from a base in front of a page, or none */
} rows[] = {
#define X86(name, bytes, in_device)                                            \
    {name,           UC_ARCH_X86,          UC_MODE_64,     -1,                 \
     CODE(bytes),    CODE("\x48\xff\xc3"), UC_X86_REG_RDI, 0,                  \
     UC_X86_REG_RBX, UC_X86_REG_RIP,       in_device}
    X86("fxsave (%rdi)", "\x0f\xae\x07", 16),
    X86("fnstenv (%rdi)", "\xd9\x37", 8),
    X86("fstpt (%rdi)", "\xdb\x3f", 8),
    X86("fldt (%rdi)", "\xdb\x2f", 8),
    X86("cmpxchg8b (%rdi)", "\x0f\xc7\x0f", 0),
#define PPC(name, bytes)                                                       \
    {name,         UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN,            \
     -1,           CODE(bytes), CODE("\x38\xa5\0\1"),                          \
     UC_PPC_REG_3, 0,           UC_PPC_REG_5,                                  \
     UC_PPC_REG_PC, 8}
    PPC("lmw 28, 0(3)", "\xbb\x83\0\0"),
    PPC("stmw 28, 0(3)", "\xbf\x83\0\0"),
    {"mvc 32(16, %r4), 0(%r4)", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1,
     CODE("\xd2\x0f\x40\x20\x40\0"), CODE("\xa7\x5a\0\1"), UC_S390X_REG_R4, 0,
     UC_S390X_REG_R5, UC_S390X_REG_PC, 16},
    {"dc zva, x0", UC_ARCH_ARM64, UC_MODE_ARM, -1, CODE("\x20\x74\x0b\xd5"),
     CODE("\xa5\x04\0\x91"), UC_ARM64_REG_X0, 0, UC_ARM64_REG_X5,
     UC_ARM64_REG_PC, 0},
    {"swl $5, 0($4)", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, -1,
     CODE("\xa8\x85\0\0"), CODE("\x25\x08\0\1"), UC_MIPS_REG_4, 0,
     UC_MIPS_REG_8, UC_MIPS_REG_PC, 0},
    /* It crosses the end of a longword. */
    {"bfset (%a0){4, 32}", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_CPU_M68K_M68020,
     CODE("\xee\xd0\1\0"), CODE("\x52\x83"), UC_M68K_REG_A0, 0, UC_M68K_REG_D3,
     UC_M68K_REG_PC, 4},
    /* Into the save area that FCX points to. */
    {"svlcx", UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, -1, CODE("\x0d\0\0\2"),
     CODE("\xc2\x12"), UC_TRICORE_REG_FCX, 6, UC_TRICORE_REG_D2,
     UC_TRICORE_REG_PC, 0},
};

static const char *const kinds[] = {"hook", "device"};

static unsigned calls, stop_at;

static void act(uc_engine *uc)
{
    if (calls++ == stop_at) {
        OK(uc_emu_stop(uc));
    }
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                      int64_t value, void *user_data)
{
    act(uc);
}

static uint64_t device_read(uc_engine *uc, uint64_t at, unsigned size,
                            void *user_data)
{
    act(uc);
    return 0;
}

static void device_write(uc_engine *uc, uint64_t at, unsigned size,
                         uint64_t value, void *user_data)
{
    act(uc);
}

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void set_up(uc_engine *uc, const struct row *row, uint64_t base)
{
    const uint64_t zero = 0;

    base >>= row->shift;
    OK(uc_reg_write(uc, row->base, &base));
    OK(uc_reg_write(uc, row->counter, &zero));
}

/* Returns the number of accesses, and where the run that is stopped at one of
 * them ends. */
static unsigned check(const struct row *row, bool device, bool translated,
                      unsigned stop, uint64_t *stopped_at)
{
    const uint64_t next = Code + row->size;
    const uint64_t end = next + Adds * row->add_size;
    unsigned accesses, told;
    uint64_t pc, counter;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(row->arch, row->mode, &uc));
    if (row->model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, row->model));
    }
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, row->insn, row->size));
    for (unsigned i = 0; i < Adds; i++) {
        OK(uc_mem_write(uc, next + i * row->add_size, row->add, row->add_size));
    }
    /* Often enough for the first runs of x86 code, which is not translated. */
    for (unsigned i = 0; i < (translated ? 200 : 0); i++) {
        set_up(uc, row, Data);
        OK(uc_emu_start(uc, Code, end, 0, 0));
    }
    if (device) {
        OK(uc_mmio_map(uc, Device, Size, device_read, NULL, device_write,
                       NULL));
    } else {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       on_access, NULL, 1, 0));
    }
    stop_at = -1;
    calls = 0;
    set_up(uc, row, device ? Device : Data);
    OK(uc_emu_start(uc, Code, end, 0, 0));
    accesses = calls;

    stop_at = stop;
    calls = 0;
    set_up(uc, row, device ? Device : Data);
    OK(uc_emu_start(uc, Code, end, 0, 0));
    pc = read_reg(uc, row->pc);
    counter = read_reg(uc, row->counter);
    told = calls;
    TEST_CHECK((pc == next || (pc == Code && !device)) && counter == 0);
    TEST_MSG("%s, %s, translated %s it, stop at access %u: the run ends at "
             "%+lld, behind %llu others",
             row->name, kinds[device], translated ? "before" : "after", stop,
             (long long)(pc - Code), (unsigned long long)counter);
    *stopped_at = pc;

    stop_at = -1;
    OK(uc_emu_start(uc, pc, end, 0, 0));
    pc = read_reg(uc, row->pc);
    counter = read_reg(uc, row->counter);
    TEST_CHECK(pc == end && counter == Adds && (!device || calls == accesses) &&
               told > stop);
    TEST_MSG("%s, %s, translated %s it, stop at access %u: the next run ends "
             "at %+lld, with %llu and %u accesses, not %u",
             row->name, kinds[device], translated ? "before" : "after", stop,
             (long long)(pc - Code), (unsigned long long)counter, calls,
             accesses);
    OK(uc_close(uc));
    return accesses;
}

static void test_stop_in_helper(void)
{
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const struct row *row = &rows[i];

        if (!uc_arch_supported(row->arch)) {
            continue;
        }
        for (unsigned device = 0; device < 2; device++) {
            unsigned accesses = 1;

            for (unsigned stop = 0; stop < accesses && stop < Stops; stop++) {
                uint64_t after, before;

                accesses = check(row, device, false, stop, &after);
                check(row, device, true, stop, &before);
                TEST_CHECK(before == after);
                TEST_MSG("%s, %s, stop at access %u: the run ends at %+lld "
                         "with code from before it, else at %+lld",
                         row->name, kinds[device], stop,
                         (long long)(before - Code), (long long)(after - Code));
            }
            TEST_CHECK(accesses > 1);
            TEST_MSG("%s, %s: %u accesses", row->name, kinds[device], accesses);
        }
    }
}

/* The run is stopped at an access of an instruction that begins in a device
 * and ends in the memory behind it: the device is accessed as often as
 * without the stop. */
static unsigned device_calls;

static uint64_t quiet_read(uc_engine *uc, uint64_t at, unsigned size,
                           void *user_data)
{
    device_calls++;
    return 0;
}

static void quiet_write(uc_engine *uc, uint64_t at, unsigned size,
                        uint64_t value, void *user_data)
{
    device_calls++;
}

/* Returns the number of accesses that the hook is told of. */
static unsigned check_device(const struct row *row, unsigned stop)
{
    const uint64_t next = Code + row->size;
    const uint64_t end = next + Adds * row->add_size;
    const uint64_t memory = Device + Size;
    unsigned accesses, once;
    uint64_t pc, counter;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(row->arch, row->mode, &uc));
    if (row->model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, row->model));
    }
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mmio_map(uc, Device, Size, quiet_read, NULL, quiet_write, NULL));
    OK(uc_mem_map(uc, memory, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, row->insn, row->size));
    for (unsigned i = 0; i < Adds; i++) {
        OK(uc_mem_write(uc, next + i * row->add_size, row->add, row->add_size));
    }
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, on_access,
                   NULL, 1, 0));
    stop_at = -1;
    calls = device_calls = 0;
    set_up(uc, row, memory - row->in_device);
    OK(uc_emu_start(uc, Code, end, 0, 0));
    accesses = calls;
    once = device_calls;

    stop_at = stop;
    calls = device_calls = 0;
    set_up(uc, row, memory - row->in_device);
    OK(uc_emu_start(uc, Code, end, 0, 0));
    pc = read_reg(uc, row->pc);
    stop_at = -1;
    OK(uc_emu_start(uc, pc, end, 0, 0));
    counter = read_reg(uc, row->counter);
    TEST_CHECK(once && device_calls == once && counter == Adds);
    TEST_MSG("%s, stop at access %u, at %+lld: %u accesses of the device, not "
             "%u, and behind it %llu others",
             row->name, stop, (long long)(pc - Code), device_calls, once,
             (unsigned long long)counter);
    OK(uc_close(uc));
    return accesses;
}

static void test_stop_behind_device(void)
{
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        unsigned accesses = 1;

        if (!uc_arch_supported(rows[i].arch) || !rows[i].in_device) {
            continue;
        }
        for (unsigned stop = 0; stop < accesses; stop++) {
            accesses = check_device(&rows[i], stop);
        }
        TEST_CHECK(accesses > 1);
        TEST_MSG("%s: %u accesses", rows[i].name, accesses);
    }
}

TEST_LIST = {{"test_stop_in_helper", test_stop_in_helper},
             {"test_stop_behind_device", test_stop_behind_device},
             {NULL, NULL}};
