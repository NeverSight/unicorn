/* Original s390x unmapped-memory regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* An access to an address outside the mapped memory raised an addressing
 * exception: the unmapped-memory hooks never ran, and without an interrupt
 * hook the run ended with UC_ERR_EXCEPTION. It is now reported as on every
 * other architecture. */

static const uint64_t code_start = 0x10000;
static const uint64_t hole = 0x20000000;
static int unmapped_hits;

static bool map_on_demand(uc_engine *uc, uc_mem_type type, uint64_t address,
                          int size, int64_t value, void *user_data)
{
    unmapped_hits++;
    OK(uc_mem_map(uc, address & ~0xfffULL, 0x1000, UC_PROT_ALL));
    return true;
}

static uc_engine *open_with(const uint8_t *code, size_t len)
{
    uc_engine *uc;
    uint64_t r2 = hole + 0x10, r1 = 0x1122334455667788ULL;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
    OK(uc_reg_write(uc, UC_S390X_REG_R2, &r2));
    return uc;
}

static void test_s390x_unmapped_errors(void)
{
    /* lg %r1, 0(%r2) and stg %r1, 0(%r2) */
    static const uint8_t lg[] = {0xe3, 0x10, 0x20, 0x00, 0x00, 0x04};
    static const uint8_t stg[] = {0xe3, 0x10, 0x20, 0x00, 0x00, 0x24};
    uc_engine *uc;

    uc = open_with(lg, sizeof(lg));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(uc, code_start, code_start + sizeof(lg), 0, 0));
    OK(uc_close(uc));

    uc = open_with(stg, sizeof(stg));
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  uc_emu_start(uc, code_start, code_start + sizeof(stg), 0, 0));
    OK(uc_close(uc));

    uc = open_with(lg, sizeof(lg));
    uc_assert_err(UC_ERR_FETCH_UNMAPPED, uc_emu_start(uc, hole, hole + 6, 0, 0));
    OK(uc_close(uc));
}

/* A hook that maps the page lets the load go on. */
static void test_s390x_unmapped_hook_maps(void)
{
    static const uint8_t lg[] = {0xe3, 0x10, 0x20, 0x00, 0x00, 0x04};
    uc_engine *uc = open_with(lg, sizeof(lg));
    uc_hook hook;
    uint64_t r1 = 0;

    unmapped_hits = 0;
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ_UNMAPPED, map_on_demand, NULL,
                   1, 0));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(lg), 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_R1, &r1));
    TEST_CHECK(unmapped_hits == 1 && r1 == 0);
    TEST_MSG("hook hits %d, r1 0x%llx", unmapped_hits, (unsigned long long)r1);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_unmapped_errors", test_s390x_unmapped_errors},
             {"test_s390x_unmapped_hook_maps", test_s390x_unmapped_hook_maps},
             {NULL, NULL}};
