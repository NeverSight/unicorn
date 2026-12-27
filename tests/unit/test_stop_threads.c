/* Original tests of stops from another thread, NeverD contributors,
 * 2026-12-26. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <time.h>
#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

/* Any thread can stop a run, once the run has begun, and asks only once. What
 * it does for that must not be lost, wherever the run is, nor reach the run
 * that comes next. */
enum { Code = 0x4000, Data = 0x8000, Size = 0x4000, Limit = 20 };

struct program {
    const char *name;
    uc_arch arch;
    int mode;
    int pointer;     /* the register with the address of the counter */
    unsigned length; /* an endless loop, which adds 1 to the counter: its */
    unsigned insns;  /* bytes and its instructions */
    const char *code;
};

static const struct program programs[] = {
    {"x86-16", UC_ARCH_X86, UC_MODE_16, UC_X86_REG_DI, 4, 2, "\xff\5\xeb\xfc"},
    {"x86", UC_ARCH_X86, UC_MODE_32, UC_X86_REG_EDI, 4, 2, "\xff\7\xeb\xfc"},
    {"x86-64", UC_ARCH_X86, UC_MODE_64, UC_X86_REG_RDI, 4, 2, "\xff\7\xeb\xfc"},
    {"arm", UC_ARCH_ARM, UC_MODE_ARM, UC_ARM_REG_R3, 16, 4,
     "\0\x20\x93\xe5\1\x20\x82\xe2\0\x20\x83\xe5\xfb\xff\xff\xea"},
    {"arm64", UC_ARCH_ARM64, UC_MODE_ARM, UC_ARM64_REG_X3, 16, 4,
     "\x62\0\x40\xb9\x42\4\0\x11\x62\0\0\xb9\xfd\xff\xff\x17"},
    {"mips", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, UC_MIPS_REG_T1,
     20, 5, "\x8d\x28\0\0\x25\x08\0\1\xad\x28\0\0\x10\0\xff\xfc\0\0\0\0"},
    {"sparc", UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN,
     UC_SPARC_REG_O1, 20, 5,
     "\xd0\2\x40\0\x90\2\x20\1\xd0\x22\x40\0\x10\xbf\xff\xfd\1\0\0\0"},
    {"ppc", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, UC_PPC_REG_4, 16,
     4, "\x80\x64\0\0\x38\x63\0\1\x90\x64\0\0\x4b\xff\xff\xf4"},
    {"riscv", UC_ARCH_RISCV, UC_MODE_RISCV64, UC_RISCV_REG_A1, 16, 4,
     "\3\xa5\5\0\x13\5\x15\0\x23\xa0\xa5\0\x6f\xf0\x5f\xff"},
    {"s390x", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, UC_S390X_REG_R3, 16, 4,
     "\x58\x20\x30\0\xa7\x2a\0\1\x50\x20\x30\0\xa7\xf4\xff\xfa"},
    {"m68k", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_M68K_REG_A0, 4, 2,
     "\x52\x90\x60\xfc"},
    {"tricore", UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, UC_TRICORE_REG_A2, 8, 4,
     "\x54\x20\xc2\x10\x74\x20\x3c\xfd"},
};

static uint8_t memory[2 * Size];

struct stopper {
    uc_engine *uc;
    bool always;              /* all the time, or once when the guest runs: */
    volatile uint32_t *count; /* what it writes, or NULL to only watch */
    unsigned delay;
    volatile int ended;
    int lost;
};

static void wait_a_little(void)
{
#ifdef _WIN32
    Sleep(1);
#else
    usleep(1000);
#endif
}

/* Asks for the stop while the guest runs. A run that goes on regardless is
 * stopped again after a long time, for the test to report it. */
static void stop_the_run(struct stopper *s)
{
    const time_t begin = time(NULL);

    while (s->always && !s->ended) {
        uc_emu_stop(s->uc);
    }
    if (s->count) {
        const uint32_t before = *s->count;

        while (*s->count == before && !s->ended && time(NULL) - begin < Limit) {
        }
        for (volatile unsigned i = 0; i < s->delay; i++) {}
        uc_emu_stop(s->uc);
    }
    for (unsigned i = 0; !s->ended; i++) {
        if (i < 1000 && s->count) {
            continue;
        }
        wait_a_little();
        if (time(NULL) - begin > Limit) {
            s->lost = 1;
            uc_emu_stop(s->uc);
        }
    }
}

#ifdef _WIN32
typedef HANDLE thread;

static unsigned __stdcall run_stopper(void *argument)
{
    stop_the_run(argument);
    return 0;
}

static bool start_stopper(thread *t, struct stopper *s)
{
    *t = (HANDLE)_beginthreadex(NULL, 0, run_stopper, s, 0, NULL);
    return *t != NULL;
}

static void join_stopper(thread t)
{
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}
#else
typedef pthread_t thread;

static void *run_stopper(void *argument)
{
    stop_the_run(argument);
    return NULL;
}

static bool start_stopper(thread *t, struct stopper *s)
{
    return !pthread_create(t, NULL, run_stopper, s);
}

static void join_stopper(thread t)
{
    pthread_join(t, NULL);
}
#endif

static unsigned told;

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    told++;
}

static uc_engine *open_program(const struct program *p, uint32_t **count)
{
    const uint64_t pointer = Data;
    uint8_t *page = memory + Size - (uintptr_t)memory % Size;
    uc_engine *uc;

    if (uc_open(p->arch, p->mode, &uc)) {
        return NULL;
    }
    *count = (uint32_t *)page;
    memset(page, 0, sizeof(uint32_t));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map_ptr(uc, Data, Size, UC_PROT_READ | UC_PROT_WRITE, page));
    OK(uc_mem_write(uc, Code, p->code, p->length));
    OK(uc_reg_write(uc, p->pointer, &pointer));
    return uc;
}

/* The next run is told of its instructions once each and executes them all:
 * nothing of the stop is left. COUNT must not end the run between a branch and
 * its delay slot, which belong together. */
static void check_next(uc_engine *uc, const struct program *p, unsigned count,
                       bool hooked, const char *when)
{
    uc_hook hook;
    const uc_err err =
        hooked ? UC_ERR_OK
               : uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0);

    TEST_CHECK(err == UC_ERR_OK);
    told = 0;
    OK(uc_emu_start(uc, Code, 0, 0, count));
    TEST_CHECK(told == count);
    TEST_MSG("%s, %u instructions %s: %u told", p->name, count, when, told);
    if (!hooked) {
        OK(uc_hook_del(uc, hook));
    }
}

static void check_program(const struct program *p, bool hooked, size_t limit,
                          unsigned rounds)
{
    struct stopper s = {0};
    uint32_t *count;
    uint32_t random = 2463534242;
    uc_hook hook;

    s.uc = open_program(p, &count);
    if (!s.uc) {
        return;
    }
    if (hooked) {
        OK(uc_hook_add(s.uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    }
    s.count = count;
    for (unsigned i = 0; i < rounds && !s.lost; i++) {
        thread t;

        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        s.delay = random % 3000;
        s.ended = 0;
        if (!TEST_CHECK(start_stopper(&t, &s))) {
            break;
        }
        OK(uc_emu_start(s.uc, Code, 0, 0, limit));
        s.ended = 1;
        join_stopper(t);
        TEST_CHECK(!s.lost);
        TEST_MSG("%s%s%s: the stop of run %u was lost", p->name,
                 hooked ? ", hooked" : "", limit ? ", counted" : "", i);
        check_next(s.uc, p, 1 + i % 3, hooked, "behind a stop");
    }
    OK(uc_close(s.uc));
}

static void test_another_thread(void)
{
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        check_program(&programs[i], false, 0, 150);
        check_program(&programs[i], true, 0, 50);
        check_program(&programs[i], false, 0x7fffffff, 50);
    }
}

/* The thread of the timer stops a run as well. */
static void test_timeouts(void)
{
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        const struct program *p = &programs[i];
        struct stopper watch = {0};
        uint32_t *count;
        thread t;

        watch.uc = open_program(p, &count);
        if (!watch.uc) {
            continue;
        }
        if (!TEST_CHECK(start_stopper(&t, &watch))) {
            break;
        }
        for (unsigned j = 0; j < 100; j++) {
            OK(uc_emu_start(watch.uc, Code, 0, 1 + j % 40, 0));
            check_next(watch.uc, p, 1 + j % 3, false, "behind a timeout");
        }
        watch.ended = 1;
        join_stopper(t);
        TEST_CHECK(!watch.lost);
        TEST_MSG("%s: a timeout did not end the run", p->name);
        OK(uc_close(watch.uc));
    }
}

/* Outside a run there is nothing to stop. */
static void test_between_runs(void)
{
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        const struct program *p = &programs[i];
        uint32_t *count;
        uc_engine *uc;

        /* also before the engine is set up */
        if (uc_open(p->arch, p->mode, &uc)) {
            continue;
        }
        OK(uc_emu_stop(uc));
        OK(uc_close(uc));
        uc = open_program(p, &count);
        for (unsigned j = 0; j < 200; j++) {
            OK(uc_emu_stop(uc));
            if (j % 2) {
                /* A run that nothing observes tells in memory how far it
                 * went: twice around the loop. */
                memset(count, 0, sizeof(*count));
                OK(uc_emu_start(uc, Code, 0, 0, 2 * p->insns));
                TEST_CHECK(((uint8_t *)count)[0] + ((uint8_t *)count)[3] +
                               ((uint8_t *)count)[1] ==
                           2);
                TEST_MSG("%s: the run behind a stop went another way", p->name);
            } else {
                check_next(uc, p, 1 + j % 3, false, "behind a stop in between");
            }
        }
        OK(uc_close(uc));
    }
}

/* The first call sets the engine up. No run has begun then, and a stop has
 * nothing to do with it. */
static void test_first_call(void)
{
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        const struct program *p = &programs[i];

        for (unsigned j = 0; j < 20; j++) {
            struct stopper s = {0};
            uc_err err;
            thread t;

            if (uc_open(p->arch, p->mode, &s.uc)) {
                break;
            }
            s.always = true;
            if (TEST_CHECK(start_stopper(&t, &s))) {
                /* There is no code, if the run gets as far as that. */
                err = uc_emu_start(s.uc, Code, Code + Size, 0, 0);
                s.ended = 1;
                join_stopper(t);
                TEST_CHECK(err == UC_ERR_OK || err == UC_ERR_FETCH_UNMAPPED);
                TEST_MSG("%s: %s", p->name, uc_strerror(err));
            }
            OK(uc_close(s.uc));
        }
    }
}

TEST_LIST = {{"another_thread", test_another_thread},
             {"first_call", test_first_call},
             {"timeouts", test_timeouts},
             {"between_runs", test_between_runs},
             {NULL, NULL}};
