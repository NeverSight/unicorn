/* Original AArch64 DC ZVA tests, NeverD contributors, 2026-12-25. Licensed
 * under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* DC ZVA zeroes a block of memory. Observers are told of each of its bytes
 * once: a store that only looked whether the page is there used to be told as
 * well. A block that is not mapped is reported at the address that the
 * instruction got. */
enum { Code = 0x10000, Data = 0x20000, Block = 64, Length = 4 };

static struct {
    uint64_t begin; /* of the block */
    unsigned bytes[Block];
    unsigned outside, faults;
    uint64_t fault;
    bool map;
} told;

static void on_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    TEST_CHECK(type == UC_MEM_WRITE && value == 0);
    for (int i = 0; i < size; i++) {
        const uint64_t at = address + i - told.begin;

        if (at < Block) {
            told.bytes[at]++;
        } else {
            told.outside++;
        }
    }
}

static bool on_unmapped(uc_engine *uc, uc_mem_type type, uint64_t address,
                        int size, int64_t value, void *user_data)
{
    told.faults++;
    told.fault = address;
    if (told.map) {
        OK(uc_mem_map(uc, address & ~0xfffull, 0x1000, UC_PROT_ALL));
    }
    return told.map;
}

static uc_engine *machine(uint64_t address)
{
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, "\x21\x74\x0b\xd5", Length)); /* dc zva, x1 */
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &address));
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, on_write, NULL, 1, 0));
    memset(&told, 0, sizeof(told));
    told.begin = address & ~(uint64_t)(Block - 1);
    return uc;
}

static void check_told(uint64_t address, const char *what)
{
    unsigned wrong = 0;

    for (unsigned i = 0; i < Block; i++) {
        wrong += told.bytes[i] != 1;
    }
    TEST_CHECK(wrong == 0 && told.outside == 0);
    TEST_MSG("%llx, %s: %u bytes not told once (the one at the address %u "
             "times), %u outside",
             (unsigned long long)address, what, wrong,
             told.bytes[address - told.begin], told.outside);
}

static void test_arm64_dc_zva_write_hook(void)
{
    static const unsigned offsets[] = {0, 0x40, 0x47, 0x7f, 0xfc0, 0xfff};

    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        const uint64_t address = Data + offsets[i];
        uc_engine *uc = machine(address);
        uint8_t memory[3 * Block], expected[3 * Block];

        OK(uc_mem_map(uc, Data - 0x1000, 0x3000, UC_PROT_ALL));
        memset(memory, 0xa5, sizeof(memory));
        memcpy(expected, memory, sizeof(expected));
        memset(expected + Block, 0, Block);
        OK(uc_mem_write(uc, told.begin - Block, memory, sizeof(memory)));
        OK(uc_emu_start(uc, Code, Code + Length, 0, 0));
        OK(uc_mem_read(uc, told.begin - Block, memory, sizeof(memory)));
        TEST_CHECK(memcmp(memory, expected, sizeof(memory)) == 0);
        check_told(address, "mapped");
        OK(uc_close(uc));
    }
}

static void test_arm64_dc_zva_unmapped(void)
{
    static const unsigned offsets[] = {0, 0x47, 0xfff};

    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        for (int map = 0; map < 2; map++) {
            const uint64_t address = Data + offsets[i];
            uc_engine *uc = machine(address);
            uc_hook hook;
            uint64_t pc = 0;

            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE_UNMAPPED, on_unmapped,
                           NULL, 1, 0));
            told.map = map;
            uc_assert_err((map ? UC_ERR_OK : UC_ERR_WRITE_UNMAPPED),
                          uc_emu_start(uc, Code, Code + Length, 0, 0));
            OK(uc_reg_read(uc, UC_ARM64_REG_PC, &pc));
            TEST_CHECK(told.faults == 1 && told.fault - address + 7 < 8 &&
                       pc == (uint64_t)Code + (map ? Length : 0));
            TEST_MSG("%llx: %u faults, at %llx, PC %llx",
                     (unsigned long long)address, told.faults,
                     (unsigned long long)told.fault, (unsigned long long)pc);
            if (map) {
                check_told(address, "mapped by the callback");
            }
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_arm64_dc_zva_write_hook", test_arm64_dc_zva_write_hook},
             {"test_arm64_dc_zva_unmapped", test_arm64_dc_zva_unmapped},
             {NULL, NULL}};
