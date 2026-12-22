/* Original run timer regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#define CODE 0x10000
#define ONCE (CODE + 0x100)
#define COUNTED (CODE + 0x200)
#define MS 1000           /* microseconds */
#define LONG (30000 * MS) /* far beyond any case */
#define PROMPT 500        /* milliseconds within which a deadline acts */

static const uint8_t Spin[] = {0xff, 0xc0, 0xeb, 0xfc}; /* inc eax; jmp -4 */
static const uint8_t Once[] = {0xff, 0xc0};             /* inc eax */
/* mov ecx, 30000000; dec ecx; jnz -4 */
static const uint8_t Counted[] = {0xb9, 0x80, 0xc3, 0xc9, 0x01,
                                  0xff, 0xc9, 0x75, 0xfc};

static uc_engine *open_engine(void)
{
    uc_engine *uc = NULL;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, CODE, Spin, sizeof(Spin)));
    OK(uc_mem_write(uc, ONCE, Once, sizeof(Once)));
    OK(uc_mem_write(uc, COUNTED, Counted, sizeof(Counted)));
    return uc;
}

static uint64_t now_ms(void)
{
#ifdef _WIN32
    LARGE_INTEGER frequency, counter;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return (uint64_t)(counter.QuadPart * 1000 / frequency.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
#endif
}

static bool timed_out(uc_engine *uc)
{
    size_t result = 0;

    OK(uc_query(uc, UC_QUERY_TIMEOUT, &result));
    return result != 0;
}

/* A short run with a far deadline finishes on its own. */
static void run_once(uc_engine *uc, uint64_t timeout)
{
    OK(uc_emu_start(uc, ONCE, ONCE + sizeof(Once), timeout, 0));
    TEST_CHECK(!timed_out(uc));
}

/* A run of some milliseconds with a far deadline: the timer, started by
 * now, waits for that deadline. */
static void run_counted(uc_engine *uc, uint64_t timeout)
{
    uint64_t ecx = 1;

    OK(uc_emu_start(uc, COUNTED, COUNTED + sizeof(Counted), timeout, 0));
    TEST_CHECK(!timed_out(uc));
    OK(uc_reg_read(uc, UC_X86_REG_RCX, &ecx));
    TEST_CHECK(ecx == 0);
}

/* An endless run stops at its deadline, neither before nor long after. */
static void spin_until(uc_engine *uc, uint64_t timeout_ms)
{
    uint64_t start = now_ms(), elapsed;

    OK(uc_emu_start(uc, CODE, UINT64_MAX, timeout_ms * MS, 0));
    elapsed = now_ms() - start;
    TEST_CHECK(timed_out(uc));
    TEST_CHECK(elapsed + 1 >= timeout_ms);
    TEST_CHECK(elapsed < timeout_ms + PROMPT);
    TEST_MSG("deadline %u ms, stopped after %u ms", (unsigned)timeout_ms,
             (unsigned)elapsed);
}

static void test_x86_run_timer_repeats(void)
{
    uc_engine *uc = open_engine();

    for (int round = 0; round < 3; ++round) {
        for (int i = 0; i < 1000; ++i) {
            run_once(uc, LONG);
        }
        spin_until(uc, 20);
    }
    OK(uc_close(uc));
}

/* A run whose deadline comes before the one the timer waits for. */
static void test_x86_run_timer_earlier_deadline(void)
{
    uc_engine *uc = open_engine();

    run_counted(uc, LONG);
    spin_until(uc, 20);
    OK(uc_close(uc));
}

static void test_x86_run_timer_close_while_waiting(void)
{
    uc_engine *uc = open_engine();
    uint64_t start;

    run_counted(uc, LONG);
    start = now_ms();
    OK(uc_close(uc));
    TEST_CHECK(now_ms() - start < PROMPT);
}

/* A timeout too large to count in nanoseconds never expires. */
static void test_x86_run_timer_huge_timeout(void)
{
    uc_engine *uc = open_engine();

    run_counted(uc, UINT64_MAX / 1000 + 1);
    OK(uc_close(uc));
}

struct nested_state {
    bool started;
    uc_err result;
    bool timed_out;
};

static void nested_run(uc_engine *uc, uint64_t address, uint32_t size,
                       void *data)
{
    struct nested_state *state = data;

    if (!state->started) {
        state->started = true;
        state->result = uc_emu_start(uc, ONCE, ONCE + sizeof(Once), LONG, 0);
        state->timed_out = timed_out(uc);
    }
}

/* After a nested run with a later deadline, the outer one still holds. */
static void test_x86_run_timer_nested(void)
{
    uc_engine *uc = open_engine();
    struct nested_state state = {false, UC_ERR_OK, true};
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, nested_run, &state, CODE, CODE));
    spin_until(uc, 50);
    TEST_CHECK(state.started);
    TEST_CHECK(state.result == UC_ERR_OK);
    TEST_CHECK(!state.timed_out);
    OK(uc_close(uc));
}

#ifndef _WIN32
/* A child forked after the timer started gets a timer of its own. */
static void test_x86_run_timer_forked_child(void)
{
    uc_engine *uc = open_engine();
    int status = 0;
    pid_t child;

    run_once(uc, LONG);
    child = fork();
    TEST_ASSERT(child >= 0);
    if (child == 0) {
        size_t result = 0;
        alarm(10);
        if (uc_emu_start(uc, CODE, UINT64_MAX, 20 * MS, 0) != UC_ERR_OK ||
            uc_query(uc, UC_QUERY_TIMEOUT, &result) != UC_ERR_OK) {
            _exit(2);
        }
        _exit(result ? 0 : 1);
    }
    TEST_ASSERT(waitpid(child, &status, 0) == child);
    TEST_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    TEST_MSG("child status %#x", status);
    spin_until(uc, 20);
    OK(uc_close(uc));
}
#endif

TEST_LIST = {{"test_x86_run_timer_repeats", test_x86_run_timer_repeats},
             {"test_x86_run_timer_earlier_deadline",
              test_x86_run_timer_earlier_deadline},
             {"test_x86_run_timer_close_while_waiting",
              test_x86_run_timer_close_while_waiting},
             {"test_x86_run_timer_huge_timeout",
              test_x86_run_timer_huge_timeout},
             {"test_x86_run_timer_nested", test_x86_run_timer_nested},
#ifndef _WIN32
             {"test_x86_run_timer_forked_child",
              test_x86_run_timer_forked_child},
#endif
             {NULL, NULL}};
