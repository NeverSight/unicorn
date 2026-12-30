/* Modified by NeverD contributors, 2026-12-30: distinguish register widths
   from the byte order of x86 memory. */
/* Modified by NeverD contributors, 2026-12-29: select tests by guest ISA. */
/* Modified by NeverD contributors, 2026-12-24: the exits uc_ctl sets across
   runs, changes of the set, writes and runs from a hook. */
#include "test_word.h"
#include <time.h>
#include <string.h>

#ifdef UNICORN_HAS_X86
// We have to copy this for Android.
#ifdef _WIN32

#include <process.h>
#include "windows.h"

#define NANOSECONDS_PER_SECOND 1000000000LL

static inline uint64_t muldiv64(uint64_t a, uint32_t b, uint32_t c)
{
    union {
        uint64_t ll;
        struct {
            uint32_t low, high;
        } l;
    } u, res;
    uint64_t rl, rh;

    u.ll = a;
    rl = (uint64_t)u.l.low * (uint64_t)b;
    rh = (uint64_t)u.l.high * (uint64_t)b;
    rh += (rl >> 32);
    res.l.high = rh / c;
    res.l.low = (((rh % c) << 32) + (rl & 0xffffffff)) / c;
    return res.ll;
}

static int64_t get_freq(void)
{
    LARGE_INTEGER freq;
    int ret = QueryPerformanceFrequency(&freq);
    if (ret == 0) {
        fprintf(stderr, "Could not calibrate ticks\n");
        exit(1);
    }
    return freq.QuadPart;
}

static inline int64_t get_clock_realtime(void)
{
    LARGE_INTEGER ti;
    QueryPerformanceCounter(&ti);
    return muldiv64(ti.QuadPart, NANOSECONDS_PER_SECOND, get_freq());
}

#else

#include <pthread.h>
#include <sys/time.h>
#include "sys/mman.h"

/* get host real time in nanosecond */
static inline int64_t get_clock_realtime(void)
{
    struct timeval tv;

    gettimeofday(&tv, NULL);
    return tv.tv_sec * 1000000000LL + (tv.tv_usec * 1000);
}

#endif

const uint64_t code_start = 0x1000;
const uint64_t code_len = 0x4000;

static void uc_common_setup(uc_engine **uc, uc_arch arch, uc_mode mode,
                            const char *code, uint64_t size)
{
    OK(uc_open(arch, mode, uc));
    OK(uc_mem_map(*uc, code_start, code_len, UC_PROT_ALL));
    OK(uc_mem_write(*uc, code_start, code, size));
}

#define GEN_SIMPLE_READ_TEST(field, ctl_type, arg_type, expected)              \
    static void test_uc_ctl_##field(void)                                      \
    {                                                                          \
        uc_engine *uc;                                                         \
        arg_type arg;                                                          \
        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));                             \
        OK(uc_ctl(uc, UC_CTL_READ(ctl_type, 1), &arg));                        \
        TEST_CHECK(arg == expected);                                           \
        OK(uc_close(uc));                                                      \
    }

GEN_SIMPLE_READ_TEST(mode, UC_CTL_UC_MODE, int, 4)
GEN_SIMPLE_READ_TEST(arch, UC_CTL_UC_ARCH, int, 4)
GEN_SIMPLE_READ_TEST(page_size, UC_CTL_UC_PAGE_SIZE, uint32_t, 4096)
GEN_SIMPLE_READ_TEST(time_out, UC_CTL_UC_TIMEOUT, uint64_t, 0)

static void test_uc_ctl_exits(void)
{
    uc_engine *uc;
    //   cmp eax, 0;
    //   jg lb;
    //   inc eax;
    //   nop;       <---- exit1
    // lb:
    //   inc ebx;
    //   nop;      <---- exit2
    char code[] = "\x83\xf8\x00\x7f\x02\x40\x90\x43\x90";
    int r_eax;
    int r_ebx;
    uint64_t exits[] = {code_start + 6, code_start + 8};

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_32, code, sizeof(code) - 1);
    OK(uc_ctl_exits_enable(uc));
    OK(uc_ctl_set_exits(uc, exits, 2));
    r_eax = 0;
    r_ebx = 0;
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &r_eax));
    OK(uc_reg_write(uc, UC_X86_REG_EBX, &r_ebx));

    // Run two times.
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));

    OK(uc_reg_read(uc, UC_X86_REG_EAX, &r_eax));
    OK(uc_reg_read(uc, UC_X86_REG_EBX, &r_ebx));

    TEST_CHECK(r_eax == 1);
    TEST_CHECK(r_ebx == 1);

    OK(uc_close(uc));
}

static void exits_kept_nested_hook(uc_engine *uc, uint64_t address,
                                   uint32_t size, void *user_data)
{
    int *done = user_data;

    (void)size;
    if (address == code_start && !*done) {
        *done = 1;
        /* the same exits apply: this run stops where the outer one will */
        OK(uc_emu_start(uc, code_start + 4, 0, 0, 0));
    }
}

/* The exits uc_ctl sets stay from run to run, and the blocks translated
 * for them stay with them. Every change of the set, and of whether it
 * applies, has to drop those blocks: a run with other exits must not stop
 * at an old one, and must stop at a new one inside a block it once
 * crossed. */
static void test_uc_ctl_exits_kept(void)
{
    /* eight times inc eax, then nop */
    char code[] = "\x40\x40\x40\x40\x40\x40\x40\x40\x90";
    uint64_t exits[2];
    uc_engine *uc;
    uc_hook hook;
    int eax = 0, ebx = 0, done = 0;

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_32, code, sizeof(code) - 1);
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
    OK(uc_ctl_exits_enable(uc));

    /* the same exit three times: the second and third run use what the
     * first translated */
    exits[0] = code_start + 3;
    OK(uc_ctl_set_exits(uc, exits, 1));
    for (int i = 0; i < 3; i++) {
        OK(uc_emu_start(uc, code_start, 0, 0, 0));
    }
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 9);
    TEST_MSG("one exit: eax %d", eax);

    /* a later exit: the block that ends at the old one is gone */
    exits[0] = code_start + 5;
    OK(uc_ctl_set_exits(uc, exits, 1));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 19);
    TEST_MSG("later exit: eax %d", eax);

    /* an earlier exit inside the block the last runs used, and one after */
    exits[0] = code_start + 2;
    exits[1] = code_start + 6;
    OK(uc_ctl_set_exits(uc, exits, 2));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 21);
    TEST_MSG("earlier exit: eax %d", eax);
    OK(uc_emu_start(uc, code_start + 3, 0, 0, 0));
    OK(uc_emu_start(uc, code_start + 3, 0, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 27);
    TEST_MSG("second exit: eax %d", eax);

    /* the set no longer applies: an until address decides, past them all */
    OK(uc_ctl_exits_disable(uc));
    OK(uc_emu_start(uc, code_start, code_start + 8, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 35);
    TEST_MSG("until: eax %d", eax);

    /* and applies again, with a new exit inside the block until used */
    OK(uc_ctl_exits_enable(uc));
    exits[0] = code_start + 4;
    OK(uc_ctl_set_exits(uc, exits, 1));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 43);
    TEST_MSG("again: eax %d", eax);

    /* a write to the code between runs still counts */
    OK(uc_mem_write(uc, code_start + 1, "\x43", 1)); /* inc ebx */
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    OK(uc_reg_read(uc, UC_X86_REG_EBX, &ebx));
    TEST_CHECK(eax == 46 && ebx == 1);
    TEST_MSG("write: eax %d ebx %d", eax, ebx);

    /* a run started from a hook has the same exits: it runs from the
     * fifth instruction to the exit at the seventh, then the outer run
     * goes from the first to that exit */
    exits[0] = code_start + 6;
    OK(uc_ctl_set_exits(uc, exits, 1));
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, exits_kept_nested_hook, &done, 1,
                   0));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_hook_del(uc, hook));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    OK(uc_reg_read(uc, UC_X86_REG_EBX, &ebx));
    TEST_CHECK(eax == 46 + 2 + 5 + 5 && ebx == 3);
    TEST_MSG("nested: eax %d ebx %d", eax, ebx);

    OK(uc_close(uc));
}

/* The control accepts an int. Enabling the exit set with a high bit
 * must still override until, including on a previously linked path. */
static void test_uc_ctl_exit_mode_change(void)
{
    const char code[] = {0x40, (char)0xeb, 1, (char)0xcc,
                         0x43, (char)0xeb, 1, (char)0xcc};
    uint64_t exits[] = {code_start + 4, code_start + sizeof(code)};
    uc_engine *uc;
    uint32_t value;

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_32, code, sizeof(code));
    for (unsigned i = 0; i < 3; ++i) {
        OK(uc_emu_start(uc, code_start, exits[1], 0, 0));
    }
    OK(uc_ctl(uc, UC_CTL_WRITE(UC_CTL_UC_USE_EXITS, 1), 1 << 16));
    OK(uc_ctl_set_exits(uc, exits, 2));
    OK(uc_emu_start(uc, code_start, exits[1], 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EIP, &value));
    TEST_CHECK(value == exits[0]);
    OK(uc_ctl_exits_disable(uc));
    OK(uc_emu_start(uc, code_start, exits[1], 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
    TEST_CHECK(value == 5);
    OK(uc_reg_read(uc, UC_X86_REG_EBX, &value));
    TEST_CHECK(value == 4);
    OK(uc_close(uc));
}

static void test_uc_invalid_hook_cb(uc_engine *uc, uint64_t address,
                                    uint32_t size, void *user_data)
{
    uint32_t *calls = (uint32_t *)user_data;

    (*calls)++;
}

static void test_uc_invalid_hook_types(void)
{
    const char code[] = "\x90";
    const int unknown_type = 1U << 30;
    uint32_t calls = 0;
    uc_hook hook;
    uc_engine *uc;

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_32, code, sizeof(code) - 1);

    hook = UINTPTR_MAX;
    uc_assert_err(
        UC_ERR_HOOK,
        uc_hook_add(uc, &hook, 0, test_uc_invalid_hook_cb, &calls, 1, 0));
    TEST_CHECK(hook == UINTPTR_MAX);
    hook = UINTPTR_MAX;
    uc_assert_err(UC_ERR_HOOK,
                  uc_hook_add(uc, &hook, unknown_type, test_uc_invalid_hook_cb,
                              &calls, 1, 0));
    TEST_CHECK(hook == UINTPTR_MAX);
    hook = UINTPTR_MAX;
    uc_assert_err(UC_ERR_HOOK,
                  uc_hook_add(uc, &hook, UC_HOOK_CODE | unknown_type,
                              test_uc_invalid_hook_cb, &calls, 1, 0));
    TEST_CHECK(hook == UINTPTR_MAX);

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 1));
    TEST_CHECK(calls == 0);
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, test_uc_invalid_hook_cb, &calls, 1,
                   0));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 1));
    TEST_CHECK(calls == 1);
    OK(uc_close(uc));
}

static void test_uc_ctl_exits_boundaries(void)
{
    const char code[] = "\x90";
    uint64_t exits[] = {
        code_start + 0x30,
        code_start + 0x10,
        code_start + 0x30,
        code_start + 0x20,
    };
    uint64_t output[4] = {
        UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX,
    };
    size_t count;
    uc_engine *uc;

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_32, code,
                    sizeof(code) - 1);
    uc_assert_err(UC_ERR_ARG, uc_ctl_get_exits_cnt(uc, &count));
    uc_assert_err(UC_ERR_ARG, uc_ctl_set_exits(uc, exits, 4));

    OK(uc_ctl_exits_enable(uc));
    OK(uc_ctl_set_exits(uc, exits, 4));
    OK(uc_ctl_get_exits_cnt(uc, &count));
    TEST_CHECK(count == 3);
    uc_assert_err(UC_ERR_ARG, uc_ctl_get_exits(uc, output, 2));
    TEST_CHECK(output[0] == UINT64_MAX && output[1] == UINT64_MAX);
    OK(uc_ctl_get_exits(uc, output, 4));
    TEST_CHECK(output[0] == code_start + 0x10);
    TEST_CHECK(output[1] == code_start + 0x20);
    TEST_CHECK(output[2] == code_start + 0x30);
    TEST_CHECK(output[3] == UINT64_MAX);

    OK(uc_ctl_exits_disable(uc));
    uc_assert_err(UC_ERR_ARG, uc_ctl_get_exits_cnt(uc, &count));
    OK(uc_ctl_exits_enable(uc));
    OK(uc_ctl_get_exits_cnt(uc, &count));
    TEST_CHECK(count == 0);

    OK(uc_close(uc));
}

double time_emulation(uc_engine *uc, uint64_t start, uint64_t end)
{
    int64_t t1, t2;

    t1 = get_clock_realtime();

    OK(uc_emu_start(uc, start, end, 0, 0));

    t2 = get_clock_realtime();

    return t2 - t1;
}

#define TB_COUNT (8)
#define TCG_MAX_INSNS (512) // from tcg.h
#define CODE_LEN TB_COUNT *TCG_MAX_INSNS

/* Populate thousands of distinct blocks, invalidate individual entries,
 * then repeat after a complete reset. Exercise lookup in a different order
 * from insertion, including entries copied during hash table growth. */
static void request_many_blocks(bool small_buffer)
{
    enum { Slots = 4096, Stride = 8 };
    uint8_t program[Slots * Stride];
    uc_tb published[Slots];
    uc_engine *uc;
    uint64_t base = 0x10000;
    for (unsigned i = 0; i < Slots; ++i) {
        uint8_t *p = program + i * Stride;
        p[0] = 0xb8; /* mov eax,i */
        p[1] = i;
        p[2] = i >> 8;
        p[3] = p[4] = 0;
        p[5] = 0xeb; /* jmp next */
        p[6] = 1;
        p[7] = 0xcc;
    }
    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    if (small_buffer) {
        OK(uc_ctl_set_tcg_buffer_size(uc, 1u << 20));
    }
    OK(uc_mem_map(uc, base, sizeof(program), UC_PROT_ALL));
    OK(uc_mem_write(uc, base, program, sizeof(program)));
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned i = 0; i < Slots; ++i) {
            uint64_t pc = base + i * Stride;
            OK(uc_ctl_request_cache(uc, pc, &published[i]));
        }
        for (unsigned j = 0; j < Slots; ++j) {
            unsigned i = (j * 251) % Slots;
            uint64_t pc = base + i * Stride;
            uc_tb tb = {0};
            OK(uc_ctl_request_cache(uc, pc, &tb));
            /* TCG can end the block after MOV near a page boundary. */
            TEST_CHECK(tb.pc == pc && tb.size == published[i].size &&
                       tb.icount == published[i].icount &&
                       ((tb.size == 7 && tb.icount == 2) ||
                        (tb.size == 5 && tb.icount == 1)));
            TEST_MSG("slot=%u addr=%llx size=%u count=%u", i,
                     (unsigned long long)tb.pc, tb.size, tb.icount);
            if (!(j % 61)) {
                uint8_t high = pass + 1;
                uint32_t value = 0;
                OK(uc_mem_write(uc, pc + 4, &high, 1));
                OK(uc_ctl_remove_cache(uc, pc, pc + Stride));
                OK(uc_emu_start(uc, pc, pc + Stride, 0, 0));
                OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
                TEST_CHECK(value == (i | ((uint32_t)high << 24)));
            }
        }
        /* Also close with the expanded table still populated. */
        if (pass == 0) {
            OK(uc_ctl_flush_tb(uc));
        }
    }
    OK(uc_close(uc));
}

static void test_uc_ctl_tb_growth(void)
{
    request_many_blocks(false);
}

static void test_uc_ctl_tb_capacity(void)
{
    request_many_blocks(true);
}

/* A prefetch from a hook cannot discard the block that owns the return
 * address. It can be retried once emulation has returned to the caller. */
enum { PrefetchBase = 0x10000, PrefetchBytes = 32768, JumpSize = 2 };
struct PrefetchResult {
    unsigned calls;
    uint64_t retry;
};

static void fill_in_hook(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    struct PrefetchResult *result = opaque;

    if (++result->calls > 1) {
        return;
    }
    for (unsigned i = 0; i < PrefetchBytes; i += JumpSize) {
        uint64_t addr = PrefetchBase + i;
        uc_err err = uc_ctl_request_cache(uc, addr, NULL);
        if (err == UC_ERR_NOMEM) {
            result->retry = addr;
            return;
        }
        OK(err);
    }
}

static void test_uc_ctl_tb_capacity_in_hook(void)
{
    const uint8_t code[] = {0x2e, 0x0f, 0xc8, 0xeb, 0}; /* bswap eax; jmp +0 */
    uint8_t program[PrefetchBytes] = {0};
    const uint64_t start = PrefetchBase + sizeof(program);
    struct PrefetchResult result = {0};
    uc_engine *uc;
    uc_hook hook;
    uc_tb tb;
    uint32_t eax = 7;

    for (unsigned i = 0; i < sizeof(program); i += JumpSize) {
        program[i] = 0xeb;
    }
    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_ctl_set_tcg_buffer_size(uc, 1u << 20));
    OK(uc_mem_map(uc, PrefetchBase, sizeof(program) + 4096, UC_PROT_ALL));
    OK(uc_mem_write(uc, PrefetchBase, program, sizeof(program)));
    OK(uc_mem_write(uc, start, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
    OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, fill_in_hook, &result, start, start));
    OK(uc_emu_start(uc, start, start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == (7u << 24));
    TEST_CHECK(result.calls == 1);
    TEST_CHECK(result.retry > PrefetchBase && result.retry < start);
    if (result.retry) {
        OK(uc_ctl_request_cache(uc, result.retry, &tb));
        TEST_CHECK(tb.pc == result.retry && tb.size == JumpSize);
    }
    OK(uc_close(uc));
}

/* Keep the same page offset across widely separated addresses. A
 * cross-page immediate must be invalidated by writing just page two. */
static void test_uc_ctl_sparse_pages(void)
{
    static const uint64_t boundaries[] = {
        0x40000, 0x80000, 0x1000000, 0x40000000, UINT64_C(0x100000000),
        UINT64_C(0x1000000000), UINT64_C(0x40000000000),
        UINT64_C(0x400000000000),
    };
    enum { Count = sizeof(boundaries) / sizeof(boundaries[0]), Page = 4096 };
    uc_engine *uc;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    for (unsigned i = 0; i < Count; ++i) {
        uint64_t addr = boundaries[i];
        uint8_t code[] = {0xb8, i, 0, 0, 0, 0xeb, 1, 0xcc};
        OK(uc_mem_map(uc, addr - Page, 2 * Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, addr - 3, code, sizeof(code)));
        OK(uc_ctl_request_cache(uc, addr - 3, NULL));
    }
    for (unsigned pass = 0; pass < 3; ++pass) {
        for (unsigned j = 0; j < Count; ++j) {
            unsigned i = (j * 3 + pass) % Count;
            uint64_t addr = boundaries[i], pc = addr - 3;
            uint32_t value;
            if (pass == 1) {
                uint8_t byte = i + 1;
                OK(uc_mem_write(uc, addr, &byte, 1));
                OK(uc_ctl_remove_cache(uc, addr, addr + 1));
            }
            OK(uc_emu_start(uc, pc, pc + 8, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
            TEST_CHECK(value == (i | (pass ? (i + 1) << 16 : 0)));
        }
        if (pass == 1) {
            OK(uc_ctl_flush_tb(uc));
        }
    }
    OK(uc_close(uc));
}

/* Independent engines translate different instructions at identical
 * addresses. Keep all test-framework calls in the joining thread. */
enum { TranslationsPerWorker = 16 };
struct translation_worker {
    unsigned id;
    unsigned completed;
};

#ifdef _WIN32
static unsigned __stdcall translate_independently(void *opaque)
#else
static void *translate_independently(void *opaque)
#endif
{
    struct translation_worker *w = opaque;
    for (unsigned i = 0; i < TranslationsPerWorker; ++i) {
        uc_engine *uc;
        uint32_t input = w->id * 37 + i, result = 0;
        uint8_t code[] = {
            0x2e, 0x6b, 0xc0, (uint8_t)(w->id + 1), /* imul eax,eax,id+1 */
            0x83, 0xf0, (uint8_t)i,         /* xor eax,i */
            0xeb, 1, 0xcc,
        };
        uc_mode mode = (w->id ^ i) & 1 ? UC_MODE_32 : UC_MODE_64;
        if (uc_open(UC_ARCH_X86, mode, &uc) != UC_ERR_OK) {
            break;
        }
        bool ok = uc_mem_map(uc, code_start, 4096, UC_PROT_ALL) == UC_ERR_OK &&
                  uc_mem_write(uc, code_start, code, sizeof(code)) == UC_ERR_OK &&
                  uc_reg_write(uc, UC_X86_REG_EAX, &input) == UC_ERR_OK &&
                  uc_ctl_request_cache(uc, code_start, NULL) == UC_ERR_OK &&
                  uc_emu_start(uc, code_start, code_start + sizeof(code),
                               0, 0) == UC_ERR_OK &&
                  uc_reg_read(uc, UC_X86_REG_EAX, &result) == UC_ERR_OK &&
                  result == ((input * (w->id + 1)) ^ i);
        if (uc_close(uc) != UC_ERR_OK || !ok) {
            break;
        }
        ++w->completed;
    }
    return 0;
}

static void test_uc_ctl_parallel_translation(void)
{
    enum { Workers = 8 };
    struct translation_worker workers[Workers] = {0};
    unsigned started = 0;
#ifdef _WIN32
    HANDLE threads[Workers];
#else
    pthread_t threads[Workers];
#endif
    while (started < Workers) {
        workers[started].id = started;
#ifdef _WIN32
        threads[started] = (HANDLE)_beginthreadex(
            NULL, 0, translate_independently, &workers[started], 0, NULL);
        if (!threads[started]) {
            break;
        }
#else
        if (pthread_create(&threads[started], NULL, translate_independently,
                           &workers[started])) {
            break;
        }
#endif
        ++started;
    }
    TEST_CHECK(started == Workers);
    for (unsigned i = 0; i < started; ++i) {
#ifdef _WIN32
        TEST_CHECK(WaitForSingleObject(threads[i], INFINITE) == WAIT_OBJECT_0);
        CloseHandle(threads[i]);
#else
        TEST_CHECK(pthread_join(threads[i], NULL) == 0);
#endif
        TEST_CHECK(workers[i].completed == TranslationsPerWorker);
    }
}

static void first_translation_hook(uc_engine *uc, uint64_t address,
                                   uint32_t size, void *user_data)
{
    ++*(unsigned *)user_data;
}

/* Repeated stores to data on a translated page build an SMC bitmap.
 * Keep the code, its bitmap and the hook live until the engine closes. */
static void test_uc_ctl_close_translated_page(void)
{
    const uint8_t code[] = {
        0xb9, 32, 0, 0, 0,            /* mov ecx,32 */
        0x89, 0x0d, 0, 0x18, 0, 0,    /* mov [0x1800],ecx */
        0xe2, 0xf8,                    /* loop back to mov */
    };
    uc_engine *uc;
    uc_hook hook;
    unsigned calls = 0;
    uint32_t stored = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0x1000, 4096, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code)));
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, first_translation_hook, &calls,
                   1, 0));
    OK(uc_emu_start(uc, 0x1000, 0x1000 + sizeof(code), 0, 0));
    OK(uc_mem_read(uc, 0x1800, &stored, sizeof(stored)));
    TEST_CHECK(calls == 65);
    TEST_CHECK(LEINT32(stored) == 1);
    OK(uc_close(uc));
}

/* Closing or flushing after scalar-only work must be safe. Both an
 * explicit translation request and ordinary execution can be the first
 * user of the translator, including with a hook installed after a flush. */
static void test_uc_ctl_first_translation(void)
{
    const uint8_t code[] = {
        0x83, 0xc0, 42,           /* add eax,42 */
        0x2e, 0x0f, 0xc8,         /* prefixed bswap eax via TCG */
        0xeb, 1, 0xcc             /* jmp over int3 */
    };
    const uint64_t start = 0x10000;
    for (unsigned pass = 0; pass < 3; ++pass) {
        uc_engine *uc;
        uc_hook hook;
        uint32_t bytes, eax = 0;
        unsigned calls = 0;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_ctl_set_tcg_buffer_size(uc, 4u << 20));
        OK(uc_ctl_get_tcg_buffer_size(uc, &bytes));
        TEST_CHECK(bytes == (4u << 20));
        OK(uc_mem_map(uc, start, 4096, UC_PROT_ALL));
        OK(uc_mem_write(uc, start, code, sizeof(code)));
        OK(uc_ctl_flush_tb(uc));
        OK(uc_emu_start(uc, start, start + 3, 0, 1));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
        TEST_CHECK(eax == 42);
        OK(uc_ctl_flush_tb(uc));
        if (pass) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, first_translation_hook,
                           &calls, 1, 0));
            if (pass == 1) {
                uc_tb tb;
                OK(uc_ctl_request_cache(uc, start + 3, &tb));
                TEST_CHECK(tb.pc == start + 3 && tb.icount == 2 &&
                           tb.size == 5);
            }
            for (unsigned i = 0; i < 2; ++i) {
                OK(uc_emu_start(uc, start + 3, start + sizeof(code), 0, 0));
                OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
                TEST_CHECK(eax == (i ? 42u : 42u << 24));
                TEST_CHECK(calls == 2 * (i + 1));
                OK(uc_ctl_flush_tb(uc));
            }
            OK(uc_ctl_get_tcg_buffer_size(uc, &bytes));
            TEST_CHECK(bytes == (4u << 20));
            OK(uc_hook_del(uc, hook));
        }
        OK(uc_close(uc));
    }
}

static void test_uc_ctl_tb_cache(void)
{
    uc_engine *uc;
    char code[CODE_LEN + 1];
    double standard, cached, evicted;

    memset(code, 0x90, CODE_LEN);
    code[CODE_LEN] = 0;

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_32, code, sizeof(code) - 1);

    standard = time_emulation(uc, code_start, code_start + sizeof(code) - 1);

    for (int i = 0; i < TB_COUNT; i++) {
        OK(uc_ctl_request_cache(uc, code_start + i * TCG_MAX_INSNS, NULL));
    }

    cached = time_emulation(uc, code_start, code_start + sizeof(code) - 1);

    for (int i = 0; i < TB_COUNT; i++) {
        OK(uc_ctl_remove_cache(uc, code_start + i * TCG_MAX_INSNS,
                               code_start + i * TCG_MAX_INSNS + 1));
    }
    evicted = time_emulation(uc, code_start, code_start + sizeof(code) - 1);

    // In fact, evicted is also slightly faster than standard but we don't do
    // this guarantee.
    TEST_CHECK(cached < standard);
    TEST_CHECK(evicted > cached);

    OK(uc_close(uc));
}

static void test_uc_ctl_tb_cache_at_zero(void)
{
    uc_engine *uc;
    // inc eax; inc eax; inc eax; inc eax; hlt
    char code[] = "\x40\x40\x40\x40\xf4";
    uc_tb tb;
    uint32_t r_eax = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0, code, sizeof(code) - 1));

    // There is no @until before uc_emu_start(), so the block at address 0
    // must not be translated as an exit.
    OK(uc_ctl_request_cache(uc, (uint64_t)0, &tb));
    TEST_CHECK(tb.icount == 5);
    TEST_CHECK(tb.size == sizeof(code) - 1);

    OK(uc_emu_start(uc, 0, sizeof(code) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &r_eax));
    TEST_CHECK(r_eax == 4);

    OK(uc_close(uc));
}
#endif

// Test requires UC_ARCH_ARM.
#ifdef UNICORN_HAS_ARM
static void test_uc_ctl_change_page_size(void)
{
    uc_engine *uc;
    uc_engine *uc2;
    uint32_t pg = 0;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc2));

    OK(uc_ctl_set_page_size(uc, 4096));
    OK(uc_ctl_get_page_size(uc, &pg));
    TEST_CHECK(pg == 4096);

    OK(uc_mem_map(uc2, 1 << 10, 1 << 10, UC_PROT_ALL));
    uc_assert_err(UC_ERR_ARG, uc_mem_map(uc, 1 << 10, 1 << 10, UC_PROT_ALL));

    OK(uc_close(uc));
    OK(uc_close(uc2));
}

static void test_uc_ctl_invalid_page_size(void)
{
    uc_engine *uc;
    uc_engine *uc2;
    uint32_t page_size;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_page_size(uc, 4096));
    uc_assert_err(UC_ERR_ARG, uc_ctl_set_page_size(uc, 0));
    OK(uc_ctl_get_page_size(uc, &page_size));
    TEST_CHECK(page_size == 4096);
    OK(uc_close(uc));

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc2));
    uc_assert_err(UC_ERR_ARG, uc_ctl_set_page_size(uc2, 1536));
    OK(uc_close(uc2));
}
#endif

// Test requires UC_ARCH_ARM64.
#ifdef UNICORN_HAS_ARM64
static void test_uc_ctl_change_page_size_arm64(void)
{
    uc_engine *uc;
    uc_engine *uc2;
    uint32_t pg = 0;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc2));

    OK(uc_ctl_set_page_size(uc, 16384));
    OK(uc_ctl_get_page_size(uc, &pg));
    TEST_CHECK(pg == 16384);

    OK(uc_mem_map(uc2, 1 << 10, 1 << 10, UC_PROT_ALL));
    uc_assert_err(UC_ERR_ARG, uc_mem_map(uc, 1 << 10, 1 << 10, UC_PROT_ALL));

    OK(uc_close(uc));
    OK(uc_close(uc2));
}
#endif

// Test requires UC_ARCH_ARM.
#ifdef UNICORN_HAS_ARM
// Copy from test_arm.c but with new API.
static void test_uc_ctl_arm_cpu(void)
{
    uc_engine *uc;
    int r_control, r_msp, r_psp;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB, &uc));

    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_M7));

    r_control = 0; // Make sure we are using MSP.
    OK(uc_reg_write(uc, UC_ARM_REG_CONTROL, &r_control));

    r_msp = 0x1000;
    OK(uc_reg_write(uc, UC_ARM_REG_R13, &r_msp));

    r_control = 0b10; // Make the switch.
    OK(uc_reg_write(uc, UC_ARM_REG_CONTROL, &r_control));

    OK(uc_reg_read(uc, UC_ARM_REG_R13, &r_psp));
    TEST_CHECK(r_psp != r_msp);

    r_psp = 0x2000;
    OK(uc_reg_write(uc, UC_ARM_REG_R13, &r_psp));

    r_control = 0; // Switch again
    OK(uc_reg_write(uc, UC_ARM_REG_CONTROL, &r_control));

    OK(uc_reg_read(uc, UC_ARM_REG_R13, &r_msp));
    TEST_CHECK(r_psp != r_msp);
    TEST_CHECK(r_msp == 0x1000);

    OK(uc_close(uc));
}
#endif

#ifdef UNICORN_HAS_X86
/* Modified by NeverD contributors, 2026-12-19: match uc_cb_hookcode_t. */
static void test_uc_hook_cached_cb(uc_engine *uc, uint64_t addr, uint32_t size,
                                   void *user_data)
{
    uint64_t *p = (uint64_t *)user_data;
    (*p)++;
    return;
}

static void test_uc_hook_cached_uaf(void)
{
    uc_engine *uc;
    // "INC ecx; DEC edx; jmp t; t: nop"
    char code[] = "\x41\x4a\xeb\x00\x90";
    uc_hook h;
    uint64_t count = 0;

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_32, code, sizeof(code) - 1);

    OK(uc_hook_add(uc, &h, UC_HOOK_CODE, test_uc_hook_cached_cb,
                   (void *)&count, 1, 0));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    // Move the hook to the deleted hooks list.
    OK(uc_hook_del(uc, h));

    // This will clear deleted hooks and SHOULD clear cache.
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    // Now hooks are deleted and thus this _should not_ call
    // test_uc_hook_cached_cb anymore. If the hook is allocated like from
    // malloc, and the code region is free-ed, this call _shall not_ call the
    // hook anymore to avoid UAF.
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    // Only 4 calls
    TEST_CHECK(count == 4);

    OK(uc_close(uc));
}

static void test_uc_emu_stop_set_ip_callback(uc_engine *uc, uint64_t address,
                                             uint32_t size, void *userdata)
{
    uint64_t rip = code_start + 0xb;

    if (address == code_start + 0x7) {
        uc_emu_stop(uc);
        uc_reg_write(uc, UC_X86_REG_RIP, &rip);
    }
}

static void test_uc_emu_stop_set_ip(void)
{
    uc_engine *uc;
    uc_hook h;
    uint64_t rip;

    char code[] =
        "\x48\x31\xc0" // 0x0    xor rax, rax    : rax = 0
        "\x90"         // 0x3    nop             :
        "\x48\xff\xc0" // 0x4    inc rax         : rax++
        "\x90"         // 0x7    nop             : <-- going to stop here
        "\x48\xff\xc0" // 0x8    inc rax         : rax++
        "\x90"         // 0xb    nop             :
        "\x0f\x0b"     // 0xc    ud2             : <-- will raise
                       // UC_ERR_INSN_INVALID, but should not never be reached
        "\x90"         // 0xe    nop             :
        "\x90";        // 0xf    nop             :

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_64, code, sizeof(code) - 1);
    OK(uc_hook_add(uc, &h, UC_HOOK_CODE, test_uc_emu_stop_set_ip_callback, NULL,
                   1, 0));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_RIP, &rip));
    TEST_CHECK(rip == code_start + 0xb);
    OK(uc_close(uc));
}

typedef enum TestPcWriteMethod {
    TEST_PC_WRITE_SINGLE,
    TEST_PC_WRITE_BATCH,
    TEST_PC_WRITE_BATCH2,
    TEST_PC_WRITE_SIZED,
    TEST_PC_WRITE_METHOD_COUNT,
} TestPcWriteMethod;

typedef struct TestPcWriteData {
    TestPcWriteMethod method;
    uint32_t count;
} TestPcWriteData;

static void test_uc_set_ip_callback(uc_engine *uc, uint64_t address,
                                   uint32_t size, void *user_data)
{
    TestPcWriteData *data = (TestPcWriteData *)user_data;
    uint64_t rip = code_start + 0xb;
    int regs[] = { UC_X86_REG_RIP };
    void *values[] = { &rip };
    const void *const_values[] = { &rip };
    size_t sizes[] = { sizeof(rip) };

    if (address != code_start + 0x7) {
        return;
    }
    data->count++;
    switch (data->method) {
    case TEST_PC_WRITE_SINGLE:
        OK(uc_reg_write(uc, UC_X86_REG_RIP, &rip));
        break;
    case TEST_PC_WRITE_BATCH:
        OK(uc_reg_write_batch(uc, regs, values, 1));
        break;
    case TEST_PC_WRITE_BATCH2:
        OK(uc_reg_write_batch2(uc, regs, const_values, sizes, 1));
        break;
    case TEST_PC_WRITE_SIZED:
        OK(uc_reg_write2(uc, UC_X86_REG_RIP, &rip, sizes));
        break;
    default:
        TEST_CHECK(false);
        break;
    }
}

static void test_uc_set_ip_write_apis(void)
{
    const char code[] =
        "\x48\x31\xc0" /* xor rax, rax */
        "\x90"         /* nop */
        "\x48\xff\xc0" /* inc rax */
        "\x90"         /* callback changes RIP */
        "\x48\xff\xc0" /* must not execute */
        "\x90";        /* destination */
    TestPcWriteMethod method;

    for (method = TEST_PC_WRITE_SINGLE;
         method < TEST_PC_WRITE_METHOD_COUNT; method++) {
        TestPcWriteData data = { .method = method };
        uc_engine *uc;
        uc_hook hook;
        uint64_t rax;
        uint64_t rip;

        uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_64, code,
                         sizeof(code) - 1);
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE,
                       test_uc_set_ip_callback, &data, 1, 0));
        OK(uc_emu_start(uc, code_start, code_start + 0xb, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
        OK(uc_reg_read(uc, UC_X86_REG_RIP, &rip));
        TEST_CHECK(rax == 1);
        TEST_CHECK(rip == code_start + 0xb);
        TEST_CHECK(data.count == 1);
        OK(uc_close(uc));
    }
}

typedef struct TestContextRestoreData {
    uc_context *context;
    uint32_t count;
} TestContextRestoreData;

static void test_context_nested_callback(uc_engine *uc, uint64_t address,
                                        uint32_t size, void *user_data)
{
    TestContextRestoreData *data = user_data;

    data->count++;
    if (data->count == 1) {
        OK(uc_context_save(uc, data->context));
        OK(uc_emu_start(uc, code_start + 2, code_start + 3, 0, 0));
        OK(uc_context_restore(uc, data->context));
    }
}

static void test_context_nested_restore(void)
{
    const char code[] = { 0x40, 0x90, 0x43 };
    TestContextRestoreData data = { 0 };
    uc_engine *uc;
    uc_hook hook;
    uint32_t eax;
    uint32_t ebx;

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_32, code, sizeof(code));
    OK(uc_context_alloc(uc, &data.context));
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, test_context_nested_callback,
                   &data, code_start, code_start));
    OK(uc_emu_start(uc, code_start, code_start + 1, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    OK(uc_reg_read(uc, UC_X86_REG_EBX, &ebx));
    TEST_CHECK(data.count == 1);
    TEST_CHECK(eax == 1);
    TEST_CHECK(ebx == 0);
    OK(uc_context_free(data.context));
    OK(uc_close(uc));
}

static bool test_tlb_clear_tlb(uc_engine *uc, uint64_t addr, uc_mem_type type,
                               uc_tlb_entry *result, void *user_data)
{
    size_t *tlbcount = (size_t *)user_data;
    *tlbcount += 1;
    result->paddr = addr;
    result->perms = UC_PROT_ALL;
    return true;
}

static void test_tlb_clear_syscall(uc_engine *uc, void *user_data)
{
    OK(uc_ctl_flush_tlb(uc));
}

static void test_tlb_clear(void)
{
    uc_engine *uc;
    uc_hook hook1, hook2;
    size_t tlbcount = 0;
    char code[] =
        "\xa3\x00\x00\x20\x00\x00\x00\x00\x00\x0f\x05\xa3\x00\x00\x20\x00\x00"
        "\x00\x00\x00"; // movabs  dword ptr [0x200000], eax; syscall; movabs
                        // dword ptr [0x200000], eax

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_64, code, sizeof(code) - 1);
    OK(uc_mem_map(uc, 0x200000, 0x1000, UC_PROT_ALL));

    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &hook1, UC_HOOK_TLB_FILL, test_tlb_clear_tlb, &tlbcount,
                   1, 0));
    OK(uc_hook_add(uc, &hook2, UC_HOOK_INSN, test_tlb_clear_syscall, NULL, 1, 0,
                   UC_X86_INS_SYSCALL));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    TEST_CHECK(tlbcount == 4);

    OK(uc_close(uc));
}

static void test_noexec(void)
{
    uc_engine *uc;
    /* mov al, byte ptr[rip]
     * nop
     */
    char code[] = "\x8a\x05\x00\x00\x00\x00\x90";

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_64, code, sizeof(code) - 1);
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_mem_protect(uc, code_start, code_start + 0x1000, UC_PROT_EXEC));

    uc_assert_err(
        UC_ERR_READ_PROT,
        uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_close(uc));
}

static void test_add_block_hook_syscall_cb(uc_engine *uc, void *userdata)
{
    OK(uc_emu_stop(uc));
}

static void test_add_block_hook_block_cb(uc_engine *uc, uint64_t address, uint32_t size, void *user_data)
{
    uint64_t *block_counter = user_data;
    *block_counter += 1;
}

static void test_add_block_hook(void)
{
    uc_engine *uc;
    uint64_t block_counter = 0;
    uc_hook syscall_hook;
    uc_hook block_hook;
    /* nop
     * syscall
     */
    char code[] = "\x90\x0F\x05";

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_64, code, sizeof(code) - 1);
    OK(uc_hook_add(uc, &syscall_hook, UC_HOOK_INSN, &test_add_block_hook_syscall_cb, NULL, 1, 0, UC_X86_INS_SYSCALL));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_hook_add(uc, &block_hook, UC_HOOK_BLOCK, &test_add_block_hook_block_cb, &block_counter, code_start, code_start+0x1000));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    TEST_CHECK(block_counter == 1);
    OK(uc_close(uc));
}

static void test_add_block_icount_hook_block_cb(uc_engine *uc, uint64_t address, uint32_t size, void *user_data)
{
    uint64_t *icount = user_data;
    *icount += size;
}

static void test_add_block_icount_hook(void)
{
    uc_engine *uc;
    uint64_t icount = 0;
    uc_hook syscall_hook;
    uc_hook block_hook;
    /* nop
     * syscall
     */
    char code[] = "\x90\x0F\x05";

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_64, code, sizeof(code) - 1);
    OK(uc_hook_add(uc, &syscall_hook, UC_HOOK_INSN, &test_add_block_hook_syscall_cb, NULL, 1, 0, UC_X86_INS_SYSCALL));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    OK(uc_hook_add(uc, &block_hook, UC_HOOK_BLOCK_ICOUNT, &test_add_block_icount_hook_block_cb, &icount, code_start, code_start+0x1000));
    OK(uc_emu_start(uc, code_start, 0, 0, 0));
    TEST_CHECK(icount == 2);
    TEST_CHECK(uc_hook_add(uc, &block_hook, UC_HOOK_BLOCK, &test_add_block_icount_hook_block_cb, &icount, 0, code_start+0x1000) == UC_ERR_HOOK_EXIST);
    TEST_CHECK(uc_hook_add(uc, &block_hook, UC_HOOK_BLOCK,
                           &test_add_block_icount_hook_block_cb, &icount,
                           code_start + 0x1000,
                           code_start + 0x2000) == UC_ERR_HOOK_EXIST);
    TEST_CHECK(uc_hook_add(uc, &block_hook,
                           UC_HOOK_BLOCK | UC_HOOK_BLOCK_ICOUNT,
                           &test_add_block_icount_hook_block_cb, &icount,
                           code_start, code_start) == UC_ERR_HOOK);
    OK(uc_hook_del(uc, block_hook));
    OK(uc_hook_add(uc, &block_hook, UC_HOOK_BLOCK_ICOUNT,
                   &test_add_block_icount_hook_block_cb, &icount, code_start,
                   code_start));
    TEST_CHECK(uc_hook_add(uc, &block_hook, UC_HOOK_BLOCK,
                           &test_add_block_icount_hook_block_cb, &icount,
                           code_start, code_start) == UC_ERR_HOOK_EXIST);
    OK(uc_close(uc));
}

static bool test_unmapped_end_tlb_fill_hook(uc_engine *uc, uint64_t addr,
                                            uc_mem_type type,
                                            uc_tlb_entry *result,
                                            void *user_data)
{
    return false;
}

static void test_unmapped_end(void)
{
    uc_engine *uc;
    uc_hook syscall_hook;
    uc_hook tlb_hook;
    /* nop
     * syscall
     */
    char code[] = "\x90\x0F\x05";

    uc_common_setup(&uc, UC_ARCH_X86, UC_MODE_64, code, sizeof(code) - 1);
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &tlb_hook, UC_HOOK_TLB_FILL,
                   test_unmapped_end_tlb_fill_hook, NULL, 0, code_start - 1));
    OK(uc_hook_add(uc, &syscall_hook, UC_HOOK_INSN,
                   &test_add_block_hook_syscall_cb, NULL, 1, 0,
                   UC_X86_INS_SYSCALL));
    OK(uc_emu_start(uc, code_start, 1, 0, 0));
    OK(uc_close(uc));
}
#endif

/* uc_ctl_flush_tb promises that the next run executes the code that memory
 * holds, whoever wrote it. It keeps the blocks whose code is unchanged and
 * the jumps between them, so what these tests change they change through
 * the host's own pointer, of which the engine learns nothing. */

enum { ChainBlocks = 100, ChainBase = 0x10000, ChainPages = 2 };

/* One block of a chain: an addition of IMM and a jump to the next block. */
typedef struct {
    uc_arch arch;
    uc_mode mode;
    int reg;
    unsigned size;      /* of a block */
    unsigned imm_at;    /* the byte of a block that changes */
    void (*emit)(uint8_t *out, uint8_t imm);
} chain_target;

static void put_le32(uint8_t *out, uint32_t word)
{
    for (unsigned i = 0; i < 4; ++i) {
        out[i] = (uint8_t)(word >> (8 * i));
    }
}

static void put_be32(uint8_t *out, uint32_t word)
{
    for (unsigned i = 0; i < 4; ++i) {
        out[i] = (uint8_t)(word >> (24 - 8 * i));
    }
}

/* cs add eax, imm; jmp: the prefix keeps the block out of the first pass,
 * which reads the code anew each time */
static void chain_x86(uint8_t *out, uint8_t imm)
{
    const uint8_t block[] = {0x2e, 0x83, 0xc0, imm, 0xeb, 0x00};
    memcpy(out, block, sizeof(block));
}

static void chain_arm(uint8_t *out, uint8_t imm)
{
    put_le32(out, 0xe2800000 | imm); /* add r0, r0, #imm */
    put_le32(out + 4, 0xeaffffff);   /* b, to the next instruction */
}

static void chain_arm64(uint8_t *out, uint8_t imm)
{
    put_le32(out, 0x11000000 | (uint32_t)imm << 10); /* add w0, w0, #imm */
    put_le32(out + 4, 0x14000001);
}

static void chain_mips(uint8_t *out, uint8_t imm)
{
    put_le32(out, 0x24420000 | imm); /* addiu $v0, $v0, imm */
    put_le32(out + 4, 0x10000001);   /* b, with a NOP behind it */
    put_le32(out + 8, 0);
}

static void chain_riscv(uint8_t *out, uint8_t imm)
{
    put_le32(out, (uint32_t)imm << 20 | 0x00050513); /* addi a0, a0, imm */
    put_le32(out + 4, 0x0040006f);                   /* jal x0, +4 */
}

static void chain_ppc(uint8_t *out, uint8_t imm)
{
    put_be32(out, 0x38630000 | imm); /* addi r3, r3, imm */
    put_be32(out + 4, 0x48000004);
}

static const chain_target chain_targets[] = {
    {UC_ARCH_X86, UC_MODE_32, UC_X86_REG_EAX, 6, 3, chain_x86},
    {UC_ARCH_X86, UC_MODE_64, UC_X86_REG_EAX, 6, 3, chain_x86},
    {UC_ARCH_ARM, UC_MODE_ARM, UC_ARM_REG_R0, 8, 0, chain_arm},
    {UC_ARCH_ARM64, UC_MODE_ARM, UC_ARM64_REG_W0, 8, 1, chain_arm64},
    {UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, UC_MIPS_REG_V0, 12,
     0, chain_mips},
    {UC_ARCH_RISCV, UC_MODE_RISCV64, UC_RISCV_REG_A0, 8, 3, chain_riscv},
    {UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, UC_PPC_REG_3, 8, 3,
     chain_ppc},
};

static uint32_t chain_run(uc_engine *uc, const chain_target *target,
                          uint64_t start, uint64_t end)
{
    /* Even in 64-bit mode the x86 and AArch64 chains use EAX and W0. */
    const bool wide =
        target->arch == UC_ARCH_RISCV && target->mode == UC_MODE_RISCV64;

    write_word(uc, target->reg, 0, wide);
    OK(uc_emu_start(uc, start, end, 0, 0));
    return (uint32_t)read_word(uc, target->reg);
}

/* A chain of a hundred blocks, each linked to the next. It lies on one page,
 * where all its links are direct ones, more than a flush follows from one
 * block, or across the end of a page, on x86 with one instruction across
 * it. One block after the other is changed, the first, the ones in the
 * middle and the last. */
static void test_uc_ctl_flush_tb_host_writes(void)
{
    static const uint8_t which[] = {0,  1,  2,  41, 42, 43, 44, 62,
                                    63, 64, 65, 66, 67, 98, 99, 0};

    for (unsigned t = 0; t < 2 * sizeof(chain_targets) / sizeof(chain_target);
         ++t) {
        const chain_target *target = &chain_targets[t / 2];
        const bool across = t & 1;
        uint8_t *storage;
        uint8_t imm[ChainBlocks];
        uint32_t sum = 0;
        /* on x86 the immediate of the 43rd block is the first byte of the
         * second page */
        const unsigned offset =
            across ? 0x1000 - 42 * target->size - (target->size == 6 ? 3 : 0)
                   : 0x100;
        const uint64_t start = ChainBase + offset;
        const uint64_t end = start + ChainBlocks * target->size;
        uc_engine *uc;

        if (!uc_arch_supported(target->arch)) {
            continue;
        }
        storage = calloc(1, ChainPages * 0x1000);
        TEST_ASSERT(storage != NULL);
        for (unsigned i = 0; i < ChainBlocks; ++i) {
            imm[i] = (uint8_t)(1 + i % 7);
            sum += imm[i];
            target->emit(storage + offset + i * target->size, imm[i]);
        }
        OK(uc_open(target->arch, target->mode, &uc));
        OK(uc_mem_map_ptr(uc, ChainBase, ChainPages * 0x1000, UC_PROT_ALL,
                          storage));
        TEST_CHECK(chain_run(uc, target, start, end) == sum);
        TEST_CHECK(chain_run(uc, target, start, end) == sum);
        for (unsigned i = 0; i < sizeof(which); ++i) {
            const unsigned k = which[i];
            uint32_t got;

            sum -= imm[k];
            imm[k] = (uint8_t)(20 + i);
            sum += imm[k];
            target->emit(storage + offset + k * target->size, imm[k]);
            OK(uc_ctl_flush_tb(uc));
            got = chain_run(uc, target, start, end);
            TEST_CHECK(got == sum);
            TEST_MSG("arch %d mode %d across %d: %u for %u with block %u "
                     "changed",
                     target->arch, target->mode, across, got, sum, k);
            /* nothing changed, from the start and from the middle */
            OK(uc_ctl_flush_tb(uc));
            TEST_CHECK(chain_run(uc, target, start, end) == sum);
            OK(uc_ctl_flush_tb(uc));
            got = chain_run(uc, target, start + 90 * target->size, end);
            for (unsigned b = 90; b < ChainBlocks; ++b) {
                got -= imm[b];
            }
            TEST_CHECK(got == 0);
        }
        /* two changes, the second in front of the first */
        sum += 2;
        target->emit(storage + offset + 80 * target->size, ++imm[80]);
        target->emit(storage + offset + 5 * target->size, ++imm[5]);
        OK(uc_ctl_flush_tb(uc));
        TEST_CHECK(chain_run(uc, target, start, end) == sum);
        OK(uc_close(uc));
        free(storage);
    }
}

#ifdef UNICORN_HAS_X86
/* x86 loops that run as host loops depend on more than their own bytes: a
 * loop entered behind its first instruction on the bytes in front of it,
 * and one that calls a leaf on the leaf's. */
static void test_uc_ctl_flush_tb_host_loops(void)
{
    /* L: add eax,[edi] / add ebx,1 / dec ecx / jnz L */
    static const uint8_t memory[] = {0x03, 0x07, 0x83, 0xc3, 0x01,
                                     0xff, 0xc9, 0x75, 0xf7};
    /* L: call leaf / dec ecx / jnz L / jmp over / leaf: add ebx,1 / ret */
    static const uint8_t called[] = {0xe8, 0x06, 0x00, 0x00, 0x00, 0xff,
                                     0xc9, 0x75, 0xf7, 0xeb, 0x04, 0x83,
                                     0xc3, 0x01, 0xc3};
    /* add ebx,1 / L: add ebx,1 / loop L */
    static const uint8_t looped[] = {0x83, 0xc3, 0x01, 0x83, 0xc3, 0x01,
                                     0xe2, 0xfb};
    static const struct {
        const uint8_t *code;
        unsigned size, imm_at, per_trip, extra;
    } loops[] = {
        {memory, sizeof(memory), 4, 1, 0},
        {called, sizeof(called), 13, 1, 0},
        {looped, sizeof(looped), 5, 1, 1},
    };

    for (unsigned mode = 0; mode < 2; ++mode) {
        for (unsigned l = 0; l < sizeof(loops) / sizeof(loops[0]); ++l) {
            uint8_t *storage = calloc(1, 0x1000);
            uc_engine *uc;

            TEST_ASSERT(storage != NULL);
            memcpy(storage + 0x100, loops[l].code, loops[l].size);
            OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32, &uc));
            OK(uc_mem_map_ptr(uc, ChainBase, 0x1000, UC_PROT_ALL, storage));
            OK(uc_mem_map(uc, 0x200000, 0x1000, UC_PROT_ALL));
            for (unsigned i = 0; i < 12; ++i) {
                const uint8_t imm = (uint8_t)(1 + i / 2);
                uint32_t ebx = 0, edi = 0x200000, esp = 0x200800;
                uint32_t ecx = 100 + i;
                const uint64_t end = ChainBase + 0x100 + loops[l].size;

                storage[0x100 + loops[l].imm_at] = imm;
                OK(uc_ctl_flush_tb(uc));
                OK(uc_reg_write(uc, UC_X86_REG_EBX, &ebx));
                OK(uc_reg_write(uc, UC_X86_REG_EDI, &edi));
                OK(uc_reg_write(uc, UC_X86_REG_ESP, &esp));
                OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
                OK(uc_emu_start(uc, ChainBase + 0x100, end, 0, 0));
                ebx = 0;
                OK(uc_reg_read(uc, UC_X86_REG_EBX, &ebx));
                TEST_CHECK(ebx == (100 + i) * imm * loops[l].per_trip +
                                      loops[l].extra);
                TEST_MSG("mode %u loop %u run %u: %u", mode, l, i, ebx);
            }
            OK(uc_close(uc));
            free(storage);
        }
    }
}

/* A rotated loop: the entry is behind the header, both ways round the loop
 * jump back to the header, and the host loop is made of both. The header
 * is changed. What a new engine leaves is what is expected. */
static void test_uc_ctl_flush_tb_rotated_loop(void)
{
    static const uint8_t code[] = {
        0x83, 0xc7, 0x02, 0x39, 0xfe, 0x74, 0x14, /* add edi,2; cmp esi,edi;
                                                   * je, out */
        0x39, 0xd8, 0x73, 0x04,                   /* cmp eax,ebx; jae */
        0xff, 0xc1, 0xff, 0xc3,                   /* inc ecx; inc ebx */
        0x83, 0xc0, 0x01, 0x39, 0xe8, 0x73, 0xea, /* add eax,1; cmp eax,ebp;
                                                   * jae, header */
        0x83, 0xc2, 0x01, 0xeb, 0xe5,             /* add edx,1; jmp header */
    };
    static const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_ECX,
                               UC_X86_REG_EDX, UC_X86_REG_EDI};
    static const uint8_t steps[] = {2, 4, 4, 8, 1, 2, 10, 5};

    for (unsigned mode = 0; mode < 2; ++mode) {
        uint8_t *storage = calloc(1, 0x1000);
        uc_engine *kept;

        TEST_ASSERT(storage != NULL);
        memcpy(storage + 0x40, code, sizeof(code));
        OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32, &kept));
        OK(uc_mem_map_ptr(kept, ChainBase, 0x1000, UC_PROT_ALL, storage));
        for (unsigned i = 0; i < 2 * sizeof(steps); ++i) {
            uint32_t result[2][5];

            storage[0x42] = steps[i % sizeof(steps)];
            for (unsigned r = 0; r < 2; ++r) {
                uc_engine *uc = kept;
                const uint32_t start[] = {0, 1, 0, 0, 0};
                const uint32_t limit = 240, threshold = 31;

                if (r) {
                    OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32,
                               &uc));
                    OK(uc_mem_map_ptr(uc, ChainBase, 0x1000, UC_PROT_ALL,
                                      storage));
                } else {
                    OK(uc_ctl_flush_tb(uc));
                }
                for (unsigned k = 0; k < 5; ++k) {
                    OK(uc_reg_write(uc, regs[k], &start[k]));
                }
                OK(uc_reg_write(uc, UC_X86_REG_ESI, &limit));
                OK(uc_reg_write(uc, UC_X86_REG_EBP, &threshold));
                OK(uc_emu_start(uc, ChainBase + 0x47,
                                ChainBase + 0x40 + sizeof(code), 0, 0));
                for (unsigned k = 0; k < 5; ++k) {
                    OK(uc_reg_read(uc, regs[k], &result[r][k]));
                }
                if (r) {
                    OK(uc_close(uc));
                }
            }
            TEST_CHECK(!memcmp(result[0], result[1], sizeof(result[0])));
            TEST_MSG("mode %u run %u: eax %u/%u ebx %u/%u ecx %u/%u edx %u/%u",
                     mode, i, result[0][0], result[1][0], result[0][1],
                     result[1][1], result[0][2], result[1][2], result[0][3],
                     result[1][3]);
        }
        OK(uc_close(kept));
        free(storage);
    }
}
#endif

/* Some blocks depend on more than their code: whether MFC0 from UserLocal
 * is one of the instructions of a MIPS CPU is a bit of Config3, which the
 * translator looks at. A caller that writes Config3 and flushes has the
 * code translated again, also when the bit goes back to what it was. */
static void test_uc_ctl_flush_tb_translator_state(void)
{
    /* mfc0 $v0, $4, 2; nop */
    static const uint8_t code[] = {0x02, 0x20, 0x02, 0x40, 0, 0, 0, 0};
    static const uint8_t allowed[] = {1, 0, 1, 1, 0, 0, 1, 0};
    const uint32_t ulri = 1u << 13, local = 0x12345678;
    uint32_t config3 = 0;
    uc_engine *uc;

    if (!uc_arch_supported(UC_ARCH_MIPS)) {
        return;
    }
    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_mem_map(uc, ChainBase, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, ChainBase, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_MIPS_REG_CP0_USERLOCAL, &local));
    OK(uc_reg_read(uc, UC_MIPS_REG_CP0_CONFIG3, &config3));
    for (unsigned i = 0; i < sizeof(allowed); ++i) {
        uint32_t v0 = 1;

        config3 = allowed[i] ? config3 | ulri : config3 & ~ulri;
        OK(uc_reg_write(uc, UC_MIPS_REG_CP0_CONFIG3, &config3));
        OK(uc_ctl_flush_tb(uc));
        OK(uc_reg_write(uc, UC_MIPS_REG_V0, &v0));
        OK(uc_emu_start(uc, ChainBase, ChainBase + sizeof(code), 0, 0));
        OK(uc_reg_read(uc, UC_MIPS_REG_V0, &v0));
        TEST_CHECK((v0 == local) == allowed[i]);
        TEST_MSG("run %u: %x with the bit %u", i, v0, allowed[i]);
    }
    OK(uc_close(uc));
}

static void count_edge(uc_engine *uc, uc_tb *cur, uc_tb *prev, void *data)
{
    ++*(unsigned *)data;
}

static void count_code(uc_engine *uc, uint64_t address, uint32_t size,
                       void *data)
{
    ++*(unsigned *)data;
}

static void flush_in_callback(uc_engine *uc, uint64_t address, uint32_t size,
                              void *data)
{
    ++*(unsigned *)data;
    OK(uc_ctl_flush_tb(uc));
}

/* What callers have come to rely on besides the code: a hook on new edges
 * is told of every edge again behind a flush, and a hook that was added
 * while the blocks were cached is called. */
static void test_uc_ctl_flush_tb_hooks(void)
{
    for (unsigned t = 0; t < sizeof(chain_targets) / sizeof(chain_target);
         ++t) {
        const chain_target *target = &chain_targets[t];
        uint8_t *storage;
        const uint64_t end = ChainBase + 10 * target->size;
        unsigned edges = 0, code = 0, flushed = 0, before;
        uc_engine *uc;
        uc_hook edge, all, one;

        if (!uc_arch_supported(target->arch)) {
            continue;
        }
        storage = calloc(1, 0x1000);
        TEST_ASSERT(storage != NULL);
        for (unsigned i = 0; i < 10; ++i) {
            target->emit(storage + i * target->size, 1);
        }
        OK(uc_open(target->arch, target->mode, &uc));
        OK(uc_mem_map_ptr(uc, ChainBase, 0x1000, UC_PROT_ALL, storage));
        TEST_CHECK(chain_run(uc, target, ChainBase, end) == 10);
        OK(uc_hook_add(uc, &edge, UC_HOOK_EDGE_GENERATED, count_edge, &edges,
                       1, 0));
        OK(uc_ctl_flush_tb(uc));
        TEST_CHECK(chain_run(uc, target, ChainBase, end) == 10);
        before = edges;
        TEST_CHECK(before >= 9);
        OK(uc_ctl_flush_tb(uc));
        TEST_CHECK(chain_run(uc, target, ChainBase, end) == 10);
        TEST_CHECK(edges == 2 * before);
        TEST_MSG("arch %d: %u edges, then %u in all", target->arch, before,
                 edges);
        OK(uc_hook_del(uc, edge));
        /* a code hook on everything, then one on the last block alone */
        OK(uc_hook_add(uc, &all, UC_HOOK_CODE, count_code, &code, 1, 0));
        OK(uc_ctl_flush_tb(uc));
        TEST_CHECK(chain_run(uc, target, ChainBase, end) == 10);
        before = code;
        TEST_CHECK(before >= 20);
        OK(uc_ctl_flush_tb(uc));
        TEST_CHECK(chain_run(uc, target, ChainBase, end) == 10);
        TEST_CHECK(code == 2 * before);
        OK(uc_hook_del(uc, all));
        OK(uc_ctl_flush_tb(uc));
        TEST_CHECK(chain_run(uc, target, ChainBase, end) == 10);
        TEST_CHECK(code == 2 * before);
        OK(uc_hook_add(uc, &one, UC_HOOK_CODE, flush_in_callback, &flushed,
                       ChainBase + 9 * target->size,
                       ChainBase + 9 * target->size));
        OK(uc_ctl_flush_tb(uc));
        TEST_CHECK(chain_run(uc, target, ChainBase, end) == 10);
        TEST_CHECK(chain_run(uc, target, ChainBase, end) == 10);
        TEST_CHECK(flushed == 2);
        TEST_MSG("arch %d: called %u times", target->arch, flushed);
        /* the flush inside the callback: the next run sees a change */
        target->emit(storage + 4 * target->size, 5);
        OK(uc_ctl_flush_tb(uc));
        TEST_CHECK(chain_run(uc, target, ChainBase, end) == 14);
        OK(uc_close(uc));
        free(storage);
    }
}

#ifdef UNICORN_HAS_X86
/* More code than a flush keeps, run in pieces, each piece twice with a flush
 * in front and a block of it changed: what is dropped and what is kept
 * makes no difference to the results. */
static void test_uc_ctl_flush_tb_much_code(void)
{
    enum { Pages = 256, Rounds = 3 };
    const chain_target *target = &chain_targets[1];
    const unsigned per_page = 0x1000 / target->size;
    uint8_t *storage = calloc(Pages, 0x1000);
    uint8_t *imm = calloc(Pages, per_page);
    uc_engine *uc;

    TEST_ASSERT(storage != NULL && imm != NULL);
    for (unsigned p = 0; p < Pages; ++p) {
        for (unsigned i = 0; i < per_page; ++i) {
            imm[p * per_page + i] = (uint8_t)(1 + (p + i) % 5);
            target->emit(storage + p * 0x1000 + i * target->size,
                         imm[p * per_page + i]);
        }
    }
    OK(uc_open(target->arch, target->mode, &uc));
    OK(uc_mem_map_ptr(uc, ChainBase, Pages * 0x1000, UC_PROT_ALL, storage));
    for (unsigned r = 0; r < Rounds; ++r) {
        for (unsigned run = 0; run < 2 * Pages; ++run) {
            const unsigned p = run / 2;
            const uint64_t start = ChainBase + p * 0x1000;
            const unsigned k = (run * 7 + r) % per_page;
            uint32_t sum = 0, got;

            imm[p * per_page + k] ^= 0x10;
            target->emit(storage + p * 0x1000 + k * target->size,
                         imm[p * per_page + k]);
            for (unsigned i = 0; i < per_page; ++i) {
                sum += imm[p * per_page + i];
            }
            OK(uc_ctl_flush_tb(uc));
            got = chain_run(uc, target, start,
                            start + per_page * target->size);
            TEST_CHECK(got == sum);
            TEST_MSG("round %u run %u: %u for %u", r, run, got, sum);
        }
    }
    OK(uc_close(uc));
    free(imm);
    free(storage);
}

typedef struct {
    uint8_t *first;  /* the page that is mapped */
    uint8_t *second; /* the one the callback maps */
    unsigned calls;
} late_page;

static bool map_late_page(uc_engine *uc, uc_mem_type type, uint64_t address,
                          int size, int64_t value, void *data)
{
    late_page *late = data;

    ++late->calls;
    OK(uc_mem_map_ptr(uc, ChainBase + 0x1000, 0x1000, UC_PROT_ALL,
                      late->second));
    /* the ModR/M byte, which the translator has read by now: SUB for ADD */
    late->first[0xffd] = 0xe8;
    return true;
}

/* Code that changes while its block is made. An instruction lies across the
 * end of a page, the next page is mapped by the callback for the fetch from
 * it, and the callback turns the ADD into a SUB. The block that is made is
 * the ADD. The next run subtracts, since the bytes the block was made from
 * are not the ones in memory. */
static void test_uc_ctl_flush_tb_changed_while_made(void)
{
    /* cs add eax, 0x10: its constant ends on the second page */
    static const uint8_t code[] = {0x2e, 0x81, 0xc0, 0x10, 0x00, 0x00, 0x00};

    for (unsigned mode = 0; mode < 2; ++mode) {
        uint8_t *storage = calloc(2, 0x1000);
        late_page late = {storage, storage + 0x1000, 0};
        const uint64_t start = ChainBase + 0xffb;
        uint32_t eax = 100;
        uc_engine *uc;
        uc_hook hook;

        TEST_ASSERT(storage != NULL);
        memcpy(storage + 0xffb, code, sizeof(code));
        OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_mem_map_ptr(uc, ChainBase, 0x1000, UC_PROT_ALL, storage));
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_UNMAPPED, map_late_page,
                       &late, 1, 0));
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
        OK(uc_emu_start(uc, start, start + sizeof(code), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
        TEST_CHECK(late.calls == 1 && eax == 100 + 0x10);
        for (unsigned run = 0; run < 2; ++run) {
            OK(uc_ctl_flush_tb(uc));
            eax = 100;
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
            OK(uc_emu_start(uc, start, start + sizeof(code), 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
            TEST_CHECK(eax == 100 - 0x10);
            TEST_MSG("mode %u run %u: %x", mode, run, eax);
        }
        OK(uc_close(uc));
        free(storage);
    }
}
#endif

/* Bytes that are no instruction are replaced by one. The block that raises
 * the exception depends on them as any other block does on its code. */
static void test_uc_ctl_flush_tb_illegal_code(void)
{
    static const uint8_t before[] = {0x00, 0xff};
    const unsigned targets = sizeof(chain_targets) / sizeof(chain_target);

    for (unsigned t = 0; t < targets * sizeof(before); ++t) {
        const chain_target *target = &chain_targets[t % targets];
        const uint8_t fill = before[t / targets];
        const uint64_t start = ChainBase + 0x100;
        uint8_t *storage;
        uint32_t got;
        uc_engine *uc;

        if (!uc_arch_supported(target->arch)) {
            continue;
        }
        storage = malloc(0x1000);
        TEST_ASSERT(storage != NULL);
        memset(storage, fill, 0x1000);
        OK(uc_open(target->arch, target->mode, &uc));
        OK(uc_mem_map_ptr(uc, ChainBase, 0x1000, UC_PROT_ALL, storage));
        for (unsigned run = 0; run < 2; ++run) {
            const uc_err err =
                uc_emu_start(uc, start, start + target->size, 0, 0);

            /* zeroes are a NOP of MIPS, and do nothing on ARM */
            TEST_CHECK(err != UC_ERR_OK ||
                       (!fill && (target->arch == UC_ARCH_MIPS ||
                                  target->arch == UC_ARCH_ARM)));
        }
        target->emit(storage + 0x100, 21);
        OK(uc_ctl_flush_tb(uc));
        got = chain_run(uc, target, start, start + target->size);
        TEST_CHECK(got == 21);
        TEST_MSG("arch %d mode %d, %02x before: %u for 21", target->arch,
                 target->mode, fill, got);
        OK(uc_close(uc));
        free(storage);
    }
}

TEST_LIST = {{"test_uc_ctl_flush_tb_host_writes", test_uc_ctl_flush_tb_host_writes},
             {"test_uc_ctl_flush_tb_illegal_code",
              test_uc_ctl_flush_tb_illegal_code},
#ifdef UNICORN_HAS_X86
             {"test_uc_ctl_flush_tb_host_loops", test_uc_ctl_flush_tb_host_loops},
             {"test_uc_ctl_flush_tb_rotated_loop",
              test_uc_ctl_flush_tb_rotated_loop},
#endif
             {"test_uc_ctl_flush_tb_translator_state",
              test_uc_ctl_flush_tb_translator_state},
             {"test_uc_ctl_flush_tb_hooks", test_uc_ctl_flush_tb_hooks},
#ifdef UNICORN_HAS_X86
             {"test_uc_ctl_flush_tb_much_code", test_uc_ctl_flush_tb_much_code},
             {"test_uc_ctl_flush_tb_changed_while_made",
              test_uc_ctl_flush_tb_changed_while_made},
             {"test_uc_ctl_parallel_translation", test_uc_ctl_parallel_translation},
    {"test_uc_ctl_mode", test_uc_ctl_mode},
    {"test_uc_ctl_page_size", test_uc_ctl_page_size},
    {"test_uc_ctl_arch", test_uc_ctl_arch},
    {"test_uc_ctl_time_out", test_uc_ctl_time_out},
    {"test_uc_ctl_exits", test_uc_ctl_exits},
    {"test_uc_ctl_exits_kept", test_uc_ctl_exits_kept},
    {"test_uc_ctl_exit_mode_change", test_uc_ctl_exit_mode_change},
    {"test_uc_ctl_tb_cache", test_uc_ctl_tb_cache},
    {"test_uc_ctl_first_translation", test_uc_ctl_first_translation},
    {"test_uc_ctl_tb_growth", test_uc_ctl_tb_growth},
    {"test_uc_ctl_tb_capacity", test_uc_ctl_tb_capacity},
    {"test_uc_ctl_tb_capacity_in_hook", test_uc_ctl_tb_capacity_in_hook},
    {"test_uc_ctl_sparse_pages", test_uc_ctl_sparse_pages},
    {"test_uc_ctl_close_translated_page", test_uc_ctl_close_translated_page},
    {"test_uc_invalid_hook_types", test_uc_invalid_hook_types},
    {"test_uc_ctl_exits_boundaries", test_uc_ctl_exits_boundaries},
    {"test_uc_ctl_tb_cache_at_zero", test_uc_ctl_tb_cache_at_zero},
#endif
#ifdef UNICORN_HAS_ARM
    {"test_uc_ctl_change_page_size", test_uc_ctl_change_page_size},
    {"test_uc_ctl_invalid_page_size", test_uc_ctl_invalid_page_size},
    {"test_uc_ctl_arm_cpu", test_uc_ctl_arm_cpu},
#endif
#ifdef UNICORN_HAS_ARM64
    {"test_uc_ctl_change_page_size_arm64", test_uc_ctl_change_page_size_arm64},
#endif
#ifdef UNICORN_HAS_X86
    {"test_uc_hook_cached_uaf", test_uc_hook_cached_uaf},
    {"test_uc_emu_stop_set_ip", test_uc_emu_stop_set_ip},
    {"test_uc_set_ip_write_apis", test_uc_set_ip_write_apis},
    {"test_context_nested_restore", test_context_nested_restore},
    {"test_tlb_clear", test_tlb_clear},
    {"test_noexec", test_noexec},
    {"test_add_block_hook", test_add_block_hook},
    {"test_add_block_icount_hook", test_add_block_icount_hook},
    {"test_unmapped_end", test_unmapped_end},
#endif
    {NULL, NULL}};
