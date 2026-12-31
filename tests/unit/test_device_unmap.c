/* Modified by NeverD contributors, 2026-12-31:
 * validate a full host access and recheck the map after device callbacks. */
/* Original tests of devices whose callbacks change the map of memory, NeverD
 * contributors, 2026-12-27. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "access_targets.h"

enum {
    Device = 0x400000, /* three pages of Size bytes */
    Unrelated = 0x500000,
    Offset = 0x40, /* of an access in the device */
    Most = 32,     /* bytes of an access */
};

/* What the first call does. */
enum change {
    Nothing,
    Unmaps_it,
    Maps_ram, /* in its place */
    Maps_other_device,
    Unmaps_part, /* another page of the device: this one stays */
    Unmaps_unrelated,
    Changes,
};

static const char *const change_names[] = {
    "nothing", "unmapped", "RAM instead", "another device instead",
    "a part unmapped", "unrelated memory unmapped",
};

struct device {
    enum change change;
    uint8_t salt; /* tells its bytes from those of others */
    bool gone, big_endian;
    unsigned calls, calls_when_gone, wide_values;
    uint8_t written[Most];
    struct device *other;
};

static uint8_t byte_of(uint8_t salt, uint64_t offset)
{
    return (uint8_t)(offset * 7 + salt);
}

static uint64_t on_read(uc_engine *uc, uint64_t offset, unsigned size,
                        void *user_data);
static void on_write(uc_engine *uc, uint64_t offset, unsigned size,
                     uint64_t value, void *user_data);

static void call(uc_engine *uc, struct device *d)
{
    d->calls_when_gone += d->gone;
    if (d->calls++) {
        return;
    }
    switch (d->change) {
    case Unmaps_it:
    case Maps_ram:
    case Maps_other_device:
        OK(uc_mem_unmap(uc, Device, 3 * Size));
        d->gone = true;
        if (d->change == Maps_ram) {
            uint8_t bytes[Most];

            for (unsigned i = 0; i < Most; i++) {
                bytes[i] = byte_of(d->other->salt, Offset + i);
            }
            OK(uc_mem_map(uc, Device, 3 * Size, UC_PROT_ALL));
            OK(uc_mem_write(uc, Device + Offset, bytes, Most));
        } else if (d->change == Maps_other_device) {
            OK(uc_mmio_map(uc, Device, 3 * Size, on_read, d->other, on_write,
                           d->other));
        }
        break;
    case Unmaps_part:
        OK(uc_mem_unmap(uc, Device + Size, Size));
        break;
    case Unmaps_unrelated:
        OK(uc_mem_unmap(uc, Unrelated, Size));
        break;
    default:
        break;
    }
}

static uint64_t on_read(uc_engine *uc, uint64_t offset, unsigned size,
                        void *user_data)
{
    struct device *d = user_data;
    uint64_t value = 0;

    call(uc, d);
    for (unsigned i = 0; i < size; i++) {
        value |= (uint64_t)byte_of(d->salt, offset + i)
                 << 8 * (d->big_endian ? size - 1 - i : i);
    }
    /* Nobody asked for more bits than these. */
    return size < 8 ? value | ~(uint64_t)0 << 8 * size : value;
}

static void on_write(uc_engine *uc, uint64_t offset, unsigned size,
                     uint64_t value, void *user_data)
{
    struct device *d = user_data;

    d->wide_values += size < 8 && value >> 8 * size;
    call(uc, d);
    for (unsigned i = 0; i < size && offset + i - Offset < Most; i++) {
        d->written[offset + i - Offset] =
            value >> 8 * (d->big_endian ? size - 1 - i : i);
    }
}

static void map_devices(uc_engine *uc, struct device devices[2],
                        enum change change, bool big_endian)
{
    memset(devices, 0, 2 * sizeof(*devices));
    devices[0].change = change;
    devices[0].salt = 3;
    devices[0].other = &devices[1];
    devices[1].salt = 0x91;
    devices[0].big_endian = devices[1].big_endian = big_endian;
    OK(uc_mmio_map(uc, Device, 3 * Size, on_read, &devices[0], on_write,
                   &devices[0]));
    OK(uc_mem_map(uc, Unrelated, Size, UC_PROT_ALL));
}

/* The first 4 bytes of SIZE went to the first device, before its callback
 * changed anything, and the others to what was there then. STORED are those of
 * a store, else NULL, and LOADED those of a load. */
static void check(uc_engine *uc, const char *name, const struct device *devices,
                  unsigned size, uc_err error, const uint8_t *stored,
                  const uint8_t *loaded)
{
    const enum change change = devices[0].change;
    const unsigned first = size < 4 ? size : 4;
    const bool leaves = change == Maps_ram || change == Maps_other_device;
    const bool fails = change == Unmaps_it && size > first;
    const char *kind = stored ? "store" : "load";
    uint8_t expected[Most], ram[Most] = {0};
    const uint8_t *actual = loaded;

    TEST_CHECK(error == (!fails   ? UC_ERR_OK
                         : stored ? UC_ERR_WRITE_UNMAPPED
                                  : UC_ERR_READ_UNMAPPED));
    TEST_MSG("%s, %s, %s: %s", name, kind, change_names[change],
             uc_strerror(error));
    TEST_CHECK(!devices[0].calls_when_gone);
    TEST_MSG("%s, %s, %s: called when it was gone", name, kind,
             change_names[change]);
    TEST_CHECK(!devices[0].wide_values && !devices[1].wide_values);
    TEST_MSG("%s, %s, %s: more bits than were stored", name, kind,
             change_names[change]);
    TEST_CHECK(devices[0].calls ==
               (leaves || change == Unmaps_it ? 1 : (size + 3) / 4));
    TEST_MSG("%s, %s, %s: %u calls", name, kind, change_names[change],
             devices[0].calls);
    TEST_CHECK(devices[1].calls ==
               (change == Maps_other_device ? (size - first + 3) / 4 : 0));
    TEST_MSG("%s, %s, %s: %u calls of the other", name, kind,
             change_names[change], devices[1].calls);
    if (fails) {
        return;
    }
    if (stored) {
        /* what the memory or the devices got */
        memcpy(expected, stored, size);
        if (change == Maps_ram) {
            OK(uc_mem_read(uc, Device + Offset, ram, size));
        } else if (change == Maps_other_device) {
            memcpy(ram, devices[1].written, size);
        } else {
            memcpy(ram, devices[0].written, size);
        }
        memcpy(ram, devices[0].written, first);
        actual = ram;
    } else {
        for (unsigned i = 0; i < size; i++) {
            expected[i] =
                byte_of(devices[leaves && i >= first].salt, Offset + i);
        }
    }
    TEST_CHECK(!memcmp(actual, expected, size));
    TEST_MSG("%s, %s, %s: other bytes", name, kind, change_names[change]);
    if (change == Maps_ram && stored) {
        /* The first ones did not get there. */
        for (unsigned i = 0; i < first; i++) {
            expected[i] = byte_of(devices[1].salt, Offset + i);
        }
        OK(uc_mem_read(uc, Device + Offset, ram, first));
        TEST_CHECK(!memcmp(ram, expected, first));
        TEST_MSG("%s: the device's bytes are in the RAM", name);
    }
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    ++*(unsigned *)user_data;
}

/* mov eax, [rdi] and movzx eax, word [rdi] */
static bool zero_extends(const struct access *a)
{
    return a->arch == UC_ARCH_X86 && a->mode == UC_MODE_64 &&
           (!memcmp(a->load, "\x8b\x07", 2) || !memcmp(a->load, "\x0f\xb7", 2));
}

/* Loads and stores of the program. A hook is told of each once, whatever the
 * callback of the device does. */
static void test_device_goes_away(void)
{
    seed = 1;
    FOREACH_ACCESS(a)
    {
        static const int hooks[] = {0, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                                    UC_HOOK_MEM_READ_AFTER};
        unsigned told_of_nothing[LENGTH(hooks)][2] = {{0}};

        for (int n = 0; n < 2 * LENGTH(hooks) * Changes; n++) {
            const bool store = n & 1;
            const int kind = n / 2 % LENGTH(hooks);
            const enum change change = n / 2 / LENGTH(hooks);
            struct device devices[2];
            uint8_t bytes[16];
            uc_engine *uc = open_engine(a);
            unsigned told = 0;
            uc_hook hook;
            uc_err error;

            map_devices(uc, devices, change, a->mode & UC_MODE_BIG_ENDIAN);
            if (kind) {
                OK(uc_hook_add(uc, &hook, hooks[kind], on_access, &told, Device,
                               Device + 3 * Size - 1));
            }
            fill(bytes, sizeof(bytes));
            put_value(uc, a, bytes);
            error = run(uc, a, store, Device + Offset);
            if (!store && !error) {
                get_value(uc, a, bytes);
            }
            if (!store && !error && zero_extends(a)) {
                uint64_t whole = 0;

                OK(uc_reg_read(uc, UC_X86_REG_RAX, &whole));
                TEST_CHECK(whole >> 8 * a->size == 0);
                TEST_MSG("%s: rax is %llx", a->name, (unsigned long long)whole);
            }
            check(uc, a->name, devices, a->size, error, store ? bytes : NULL,
                  bytes);
            if (change == Nothing) {
                told_of_nothing[kind][store] = told;
                TEST_CHECK(!told == (!kind || (kind == 2 && store)));
                TEST_MSG("%s, %s, hooks %d: told %u times", a->name,
                         store ? "store" : "load", kind, told);
            }
            if (!error) {
                TEST_CHECK(told == told_of_nothing[kind][store]);
                TEST_MSG("%s, %s, %s: told %u times, not %u", a->name,
                         store ? "store" : "load", change_names[change], told,
                         told_of_nothing[kind][store]);
            }
            OK(uc_close(uc));
        }
    }
}

/* Reads and writes of the host. */
static void test_device_goes_away_from_the_host(void)
{
    seed = 2;
    for (int n = 0; n < 2 * Changes; n++) {
        FOREACH_ACCESS(a)
        {
            const bool store = n & 1;
            struct device devices[2];
            uint8_t bytes[Most];
            uc_engine *uc;
            uc_err error;

            if (a > accesses && a[-1].arch == a->arch) {
                continue;
            }
            uc = open_engine(a);
            map_devices(uc, devices, n / 2, a->mode & UC_MODE_BIG_ENDIAN);
            fill(bytes, sizeof(bytes));
            error = store ? uc_mem_write(uc, Device + Offset, bytes, 24)
                          : uc_mem_read(uc, Device + Offset, bytes, 24);
            check(uc, a->name, devices, 24, error, store ? bytes : NULL, bytes);
            OK(uc_close(uc));
        }
    }
}

/* A device that permits one kind of access, because it has one callback or is
 * protected, refuses the other one, also when the first has been made. */
static void test_device_refuses(void)
{
    FOREACH_ACCESS(a)
    {
        for (int n = 0; n < 8; n++) {
            const bool stores = n & 1, protects = n & 2, first = n & 4;
            struct device devices[2] = {{0}};
            uint8_t bytes[16] = {0};
            uc_engine *uc = open_engine(a);
            uc_err error;

            OK(uc_mmio_map(uc, Device, Size,
                           stores && !protects ? NULL : on_read, &devices[0],
                           stores || protects ? on_write : NULL, &devices[0]));
            if (protects) {
                OK(uc_mem_protect(uc, Device, Size,
                                  stores ? UC_PROT_WRITE : UC_PROT_READ));
            }
            put_value(uc, a, bytes);
            if (first) {
                OK(run(uc, a, stores, Device + Offset));
                TEST_CHECK(devices[0].calls == (a->size + 3) / 4);
            }
            devices[0].calls = 0;
            error = run(uc, a, !stores, Device + Offset);
            TEST_CHECK(error ==
                       (stores ? UC_ERR_READ_PROT : UC_ERR_WRITE_PROT));
            TEST_CHECK(devices[0].calls == 0);
            TEST_MSG("%s, a device for %s, %s: %s, %u calls", a->name,
                     stores ? "stores" : "loads",
                     protects ? "protected" : "without a callback",
                     uc_strerror(error), devices[0].calls);
            if (protects) {
                OK(uc_mem_protect(uc, Device, Size,
                                  UC_PROT_READ | UC_PROT_WRITE));
                OK(run(uc, a, !stores, Device + Offset));
                TEST_CHECK(devices[0].calls == (a->size + 3) / 4);
            }
            OK(uc_close(uc));
        }
    }
}

/* At any address the bytes are the ones of the device, whatever it is asked
 * for, and a store changes no others. */
static void test_misaligned_accesses(void)
{
    seed = 3;
    FOREACH_ACCESS(a)
    {
        for (int n = 0; n < 2 * 16; n++) {
            const bool store = n & 1;
            const unsigned offset = n / 2;
            struct device devices[2];
            uint8_t bytes[16], expected[Most] = {0};
            uc_engine *uc;

            if (offset % a->step) {
                continue;
            }
            uc = open_engine(a);
            map_devices(uc, devices, Nothing, a->mode & UC_MODE_BIG_ENDIAN);
            fill(bytes, sizeof(bytes));
            put_value(uc, a, bytes);
            OK(run(uc, a, store, Device + Offset + offset));
            if (store) {
                memcpy(expected + offset, bytes, a->size);
                TEST_CHECK(!memcmp(devices[0].written, expected, Most));
            } else {
                get_value(uc, a, bytes);
                for (unsigned i = 0; i < a->size; i++) {
                    expected[i] = byte_of(devices[0].salt, Offset + offset + i);
                }
                TEST_CHECK(!memcmp(bytes, expected, a->size));
            }
            TEST_MSG("%s, %s at %u: other bytes", a->name,
                     store ? "store" : "load", offset);
            OK(uc_close(uc));
        }
    }
}

static void on_exception(uc_engine *uc, uint32_t number, void *user_data)
{
    *(uint32_t *)user_data = number;
    OK(uc_emu_stop(uc));
}

/* An access that must be aligned and is not faults before the device is asked,
 * also where its first part alone would be aligned. */
static void test_alignment_comes_first(void)
{
    FOREACH_ACCESS(a)
    {
        if (a->arch != UC_ARCH_X86 || a->step != 16) {
            continue;
        }
        for (int n = 0; n < 2 * 16; n++) {
            const bool store = n & 1;
            struct device devices[2];
            uint32_t exception = 0;
            uc_engine *uc = open_engine(a);
            uc_hook hook;

            map_devices(uc, devices, Nothing, false);
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_exception, &exception, 1,
                           0));
            OK(run(uc, a, store, Device + Offset + n / 2));
            TEST_CHECK(exception == (n / 2 ? 13 : 0));
            TEST_CHECK(devices[0].calls == (n / 2 ? 0 : a->size / 4));
            TEST_MSG("%s, %s at %d: exception %u, %u calls", a->name,
                     store ? "store" : "load", n / 2, exception,
                     devices[0].calls);
            OK(uc_close(uc));
        }
    }
}

/* movabs rax, IMMEDIATE, executed from a device: the callback that reads the
 * first half of the immediate value, which is aligned, unmaps it. The program
 * executes what is there then. */
enum { Movabs = 6 };
static const uint8_t movabs[] = {0x48, 0xb8, 1, 2, 3, 4, 5, 6, 7, 8};

static uint64_t on_fetch(uc_engine *uc, uint64_t offset, unsigned size,
                         void *user_data)
{
    const bool *const ram = user_data;
    uint64_t value = 0;

    for (unsigned i = 0; i < size; i++) {
        if (offset + i - Movabs < sizeof(movabs)) {
            value |= (uint64_t)movabs[offset + i - Movabs] << 8 * i;
        }
    }
    if (offset == Movabs + 2) {
        OK(uc_mem_unmap(uc, Device, Size));
        if (*ram) {
            static const uint8_t other[] = {0x48, 0xb8, 9, 9, 9, 9, 9, 9, 9, 9};

            OK(uc_mem_map(uc, Device, Size, UC_PROT_ALL));
            OK(uc_mem_write(uc, Device + Movabs, other, sizeof(other)));
        }
    }
    return value;
}

static void test_code_of_a_device_goes_away(void)
{
    for (int n = 0; n < 2; n++) {
        bool ram = n;
        uint64_t rax = 0;
        uc_engine *uc;
        uc_err error;

        if (!uc_arch_supported(UC_ARCH_X86)) {
            return;
        }
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mmio_map(uc, Device, Size, on_fetch, &ram, NULL, NULL));
        OK(uc_mem_protect(uc, Device, Size, UC_PROT_ALL));
        error = uc_emu_start(uc, Device + Movabs,
                             Device + Movabs + sizeof(movabs), 0, 0);
        OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
        TEST_CHECK(error == (ram ? UC_ERR_OK : UC_ERR_FETCH_UNMAPPED));
        TEST_CHECK(rax == (ram ? 0x0909090909090909ull : 0));
        TEST_MSG("%s: %s, rax %llx", ram ? "RAM instead" : "unmapped",
                 uc_strerror(error), (unsigned long long)rax);
        OK(uc_close(uc));
    }
}

/* A host access begins on the last byte of the device. Its callback replaces
 * the next mapping, which may already have been seen by the range check. */
static uint64_t replace_next(uc_engine *uc, uint64_t offset, unsigned size,
                             void *user_data)
{
    const uint8_t value = 0x42;
    unsigned *calls = user_data;

    (*calls)++;
    TEST_CHECK(offset == Size - 1 && size == 1);
    OK(uc_mem_unmap(uc, Device + Size, Size));
    if (*calls == 3) {
        return 0x73;
    }
    OK(uc_mem_map(uc, Device + Size, Size, UC_PROT_READ));
    OK(uc_mem_write(uc, Device + Size, &value, 1));
    return 0x73;
}

static void write_and_replace(uc_engine *uc, uint64_t offset, unsigned size,
                              uint64_t value, void *user_data)
{
    TEST_CHECK(value == 0x51);
    replace_next(uc, offset, size, user_data);
}

static void test_host_across_device(void)
{
    const uint64_t start = Device + Size - 1;

    FOREACH_ACCESS(a)
    {
        uint8_t bytes[Size + 2], first;
        unsigned calls = 0;
        uc_engine *uc;

        if (a > accesses && a[-1].arch == a->arch) {
            continue;
        }
        uc = open_engine(a);
        OK(uc_mmio_map(uc, Device, Size, replace_next, &calls,
                       write_and_replace, &calls));
        OK(uc_mem_map(uc, Device + Size, Size, UC_PROT_READ));

        /* A hole after both mappings must be detected before any I/O. */
        memset(bytes, 0x51, sizeof(bytes));
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_mem_read(uc, start, bytes, sizeof(bytes)));
        TEST_CHECK(calls == 0 && bytes[0] == 0x51 && bytes[1] == 0x51);
        uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                      uc_mem_write(uc, start, bytes, sizeof(bytes)));
        OK(uc_mem_read(uc, Device + Size, &first, 1));
        TEST_CHECK(calls == 0 && first == 0);

        /* A complete range must use the new mapping after each callback. */
        OK(uc_mem_read(uc, start, bytes, 2));
        TEST_CHECK(calls == 1 && bytes[0] == 0x73 && bytes[1] == 0x42);
        bytes[0] = 0x51;
        bytes[1] = 0x62;
        OK(uc_mem_write(uc, start, bytes, 2));
        OK(uc_mem_read(uc, Device + Size, &first, 1));
        TEST_CHECK(calls == 2 && first == 0x62);

        /* This time the callback removes the next page without replacing it. */
        uc_assert_err(UC_ERR_READ_UNMAPPED, uc_mem_read(uc, start, bytes, 2));
        TEST_CHECK(calls == 3 && bytes[0] == 0x73 && bytes[1] == 0x62);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_host_across_device", test_host_across_device},
    {"test_device_goes_away", test_device_goes_away},
    {"test_device_refuses", test_device_refuses},
    {"test_misaligned_accesses", test_misaligned_accesses},
    {"test_alignment_comes_first", test_alignment_comes_first},
    {"test_code_of_a_device_goes_away", test_code_of_a_device_goes_away},
    {"test_device_goes_away_from_the_host",
     test_device_goes_away_from_the_host},
    {NULL, NULL},
};
