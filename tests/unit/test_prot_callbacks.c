/* Original protection callback regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A read or fetch protection callback that returns true lets the access
 * proceed. If the callback changes permissions, which flushes the TLB, or
 * changes the mapping, the access continues with a fresh entry and does
 * not call the callback a second time. A callback that leaves the page
 * without the permission runs once for each access that faults, whether
 * or not it flushes the TLB. */
#define CODE 0x1000
#define DATA 0x2000
#define OTHER 0x3000
#define PAGE 0x1000

enum action { NOTHING, GRANT, FLUSH_ONLY, UNMAP };

typedef struct {
    enum action action;
    int calls;
    uc_err result;
} callback_state;

static bool on_protection(uc_engine *uc, uc_mem_type type, uint64_t address,
                          int size, int64_t value, void *user_data)
{
    callback_state *state = user_data;
    const uint64_t page = address & ~(uint64_t)(PAGE - 1);

    state->calls++;
    switch (state->action) {
    case NOTHING:
        state->result = UC_ERR_OK;
        break;
    case GRANT:
        state->result = uc_mem_protect(uc, page, PAGE, UC_PROT_ALL);
        break;
    case FLUSH_ONLY:
        /* Changing another page's permissions flushes the TLB too. */
        state->result = uc_mem_protect(uc, OTHER, PAGE, UC_PROT_READ);
        break;
    case UNMAP:
        state->result = uc_mem_unmap(uc, page, PAGE);
        break;
    }
    return true;
}

static uc_engine *open_with_other_page(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, OTHER, PAGE, UC_PROT_ALL));
    return uc;
}

/* inc eax, three times, from a page mapped without execute permission.
 * Returns the number of callbacks. */
static int run_fetch(enum action action, uc_err expected_error,
                     uint32_t expected_eax)
{
    static const uint8_t code[] = {0x40, 0x40, 0x40};
    callback_state state = {action, 0, UC_ERR_ARG};
    uc_engine *uc = open_with_other_page();
    uc_hook hook;
    uint32_t eax = 0;

    OK(uc_mem_map(uc, CODE, PAGE, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, CODE, code, sizeof(code)));
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_protection, &state,
                   1, 0));

    uc_assert_err(expected_error,
                  uc_emu_start(uc, CODE, CODE + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == expected_eax);
    TEST_MSG("eax %u, expected %u", eax, expected_eax);
    TEST_CHECK(state.result == UC_ERR_OK);
    OK(uc_close(uc));
    return state.calls;
}

/* mov eax, [DATA + 0x10] from a data page mapped without read permission.
 * Returns the number of callbacks. */
static int run_read(enum action action, uc_err expected_error,
                    uint32_t expected_eax)
{
    static const uint8_t code[] = {0xa1, 0x10, 0x20, 0x00, 0x00};
    const uint32_t value = 0x41424344;
    callback_state state = {action, 0, UC_ERR_ARG};
    uc_engine *uc = open_with_other_page();
    uc_hook hook;
    uint32_t eax = 0;

    OK(uc_mem_map(uc, CODE, PAGE, UC_PROT_READ | UC_PROT_EXEC));
    OK(uc_mem_map(uc, DATA, PAGE, UC_PROT_WRITE));
    OK(uc_mem_write(uc, CODE, code, sizeof(code)));
    OK(uc_mem_write(uc, DATA + 0x10, &value, sizeof(value)));
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ_PROT, on_protection, &state,
                   1, 0));

    uc_assert_err(expected_error,
                  uc_emu_start(uc, CODE, CODE + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == expected_eax);
    TEST_MSG("eax %#x, expected %#x", eax, expected_eax);
    TEST_CHECK(state.result == UC_ERR_OK);
    OK(uc_close(uc));
    return state.calls;
}

static void check_calls(int calls, int expected)
{
    TEST_CHECK(calls == expected);
    TEST_MSG("%d calls, expected %d", calls, expected);
}

static void test_fetch_prot_callback_grants_execute(void)
{
    check_calls(run_fetch(GRANT, UC_ERR_OK, 3), 1);
}

static void test_fetch_prot_callback_flushes_without_granting(void)
{
    check_calls(run_fetch(FLUSH_ONLY, UC_ERR_OK, 3),
                run_fetch(NOTHING, UC_ERR_OK, 3));
}

static void test_fetch_prot_callback_unmaps_code(void)
{
    check_calls(run_fetch(UNMAP, UC_ERR_FETCH_UNMAPPED, 0), 1);
}

static void test_read_prot_callback_grants_read(void)
{
    check_calls(run_read(GRANT, UC_ERR_OK, 0x41424344), 1);
}

static void test_read_prot_callback_flushes_without_granting(void)
{
    check_calls(run_read(FLUSH_ONLY, UC_ERR_OK, 0x41424344),
                run_read(NOTHING, UC_ERR_OK, 0x41424344));
}

static void test_read_prot_callback_unmaps_data(void)
{
    check_calls(run_read(UNMAP, UC_ERR_READ_UNMAPPED, 0), 1);
}

TEST_LIST = {
    {"test_fetch_prot_callback_grants_execute",
     test_fetch_prot_callback_grants_execute},
    {"test_fetch_prot_callback_flushes_without_granting",
     test_fetch_prot_callback_flushes_without_granting},
    {"test_fetch_prot_callback_unmaps_code",
     test_fetch_prot_callback_unmaps_code},
    {"test_read_prot_callback_grants_read",
     test_read_prot_callback_grants_read},
    {"test_read_prot_callback_flushes_without_granting",
     test_read_prot_callback_flushes_without_granting},
    {"test_read_prot_callback_unmaps_data",
     test_read_prot_callback_unmaps_data},
    {NULL, NULL}};
