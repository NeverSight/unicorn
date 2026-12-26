/* Original segment limit regression, NeverD contributors, 2026-12-26.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* 32-bit code is interpreted while it is cold, in single steps and in short
 * runs, and some of its loops run as host loops. All of them checked the
 * bases of the segments and no limit, so that an access past the end of a
 * segment, or through one that holds no segment, was made there and raised
 * the exception only in translated code. */
enum {
    Table = 0x100,
    Code = 0x4000,
    Inside = 0xf00,
    Past = 0x3000,
    Flat = 0x10,
    Short = 0x18, /* a data segment whose limit is 0xfff */
    Fill = 0x55aa1234
};

static const uint8_t descriptors[] = {
    0,    0,    0, 0, 0, 0,    0,    0,
    0xff, 0xff, 0, 0, 0, 0x9b, 0xcf, 0, /* 08: code */
    0xff, 0xff, 0, 0, 0, 0x93, 0xcf, 0, /* 10: data */
    0xff, 0x0f, 0, 0, 0, 0x93, 0x40, 0, /* 18: data, limit 0xfff */
};

static const int data_segments[] = {UC_X86_REG_DS, UC_X86_REG_ES,
                                    UC_X86_REG_SS, UC_X86_REG_FS,
                                    UC_X86_REG_GS};

static uc_engine *open_flat(const char *code, size_t size)
{
    uc_x86_mmr gdtr = {0, Table, sizeof(descriptors) - 1, 0};
    uint16_t cs = 0x08, flat = Flat;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Table, descriptors, sizeof(descriptors)));
    OK(uc_mem_write(uc, Code, code, size));
    OK(uc_reg_write(uc, UC_X86_REG_GDTR, &gdtr));
    OK(uc_reg_write(uc, UC_X86_REG_CS, &cs));
    for (size_t i = 0; i < sizeof(data_segments) / sizeof(int); i++) {
        OK(uc_reg_write(uc, data_segments[i], &flat));
    }
    return uc;
}

static uint32_t get(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void set(uc_engine *uc, int reg, uint32_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *data)
{
    (*(int *)data)++;
}

typedef struct {
    const char *name;
    const char *code; /* and a NOP */
    size_t size;
    int segment;
} access_case;

static const access_case accesses[] = {
    {"mov [ecx], ebx", "\x89\x19\x90", 2, UC_X86_REG_DS},
    {"mov ebx, [ecx]", "\x8b\x19\x90", 2, UC_X86_REG_DS},
    {"mov [ecx], bl", "\x88\x19\x90", 2, UC_X86_REG_DS},
    {"movzx ebx, word [ecx]", "\x0f\xb7\x19\x90", 3, UC_X86_REG_DS},
    {"add [ecx], ebx", "\x01\x19\x90", 2, UC_X86_REG_DS},
    {"cmp ebx, [ecx]", "\x3b\x19\x90", 2, UC_X86_REG_DS},
    {"mov [ebp + 0], ebx", "\x89\x5d\x00\x90", 3, UC_X86_REG_SS},
    {"push ebx", "\x53\x90", 1, UC_X86_REG_SS},
    {"pop ebx", "\x5b\x90", 1, UC_X86_REG_SS},
    {"stosd", "\xab\x90", 1, UC_X86_REG_ES},
    {"lodsd", "\xad\x90", 1, UC_X86_REG_DS},
};

static void set_addresses(uc_engine *uc, uint32_t address)
{
    static const int regs[] = {UC_X86_REG_ECX, UC_X86_REG_EBP, UC_X86_REG_ESP,
                               UC_X86_REG_ESI, UC_X86_REG_EDI};

    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        set(uc, regs[i], address);
    }
    set(uc, UC_X86_REG_EAX, Fill);
    set(uc, UC_X86_REG_EBX, Fill);
}

enum { WholeRun, Step, CountOfTwo, Runs };

/* Every kind of run, with and without a hook for the accesses, in a new
 * engine and in one that has run the instruction often. */
static void check_access(const access_case *a, uint16_t selector, int run,
                         bool hooked, int warm)
{
    static const char *const names[Runs] = {"a run", "a step", "two of a run"};
    uc_engine *uc = open_flat(a->code, a->size + 1);
    const size_t count = run == Step ? 1 : run == CountOfTwo ? 2 : 0;
    const uint64_t until = run == CountOfTwo ? 0 : Code + a->size;
    uint8_t before[16], after[16];
    uint32_t eip;
    bool kept;
    int seen = 0;
    uc_hook hook;
    uc_err err;

    if (hooked) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       on_access, &seen, 1, 0));
    }
    if (selector) {
        /* and through the same segment within its limit */
        OK(uc_reg_write(uc, a->segment, &selector));
        for (int i = 0; i < 1 + warm; i++) {
            set_addresses(uc, Inside);
            OK(uc_emu_start(uc, Code, until, 0, count));
        }
    } else {
        for (int i = 0; i < warm; i++) {
            set_addresses(uc, Inside);
            OK(uc_emu_start(uc, Code, until, 0, count));
        }
        OK(uc_reg_write(uc, a->segment, &selector));
    }
    set_addresses(uc, Past);
    OK(uc_mem_read(uc, Past - 8, before, sizeof(before)));
    seen = 0;
    err = uc_emu_start(uc, Code, until, 0, count);
    OK(uc_mem_read(uc, Past - 8, after, sizeof(after)));
    eip = get(uc, UC_X86_REG_EIP);
    kept = get(uc, UC_X86_REG_EBX) == Fill && get(uc, UC_X86_REG_ESP) == Past &&
           get(uc, UC_X86_REG_EDI) == Past &&
           !memcmp(before, after, sizeof(before));
    TEST_CHECK(err == UC_ERR_EXCEPTION && eip == Code && seen == 0 && kept);
    TEST_MSG("%s, selector %x, %s%s, %d before it: error %d at %x, %d seen%s",
             a->name, selector, names[run], hooked ? " with a hook" : "", warm,
             err, eip, seen, kept ? "" : ", registers or memory changed");
    OK(uc_close(uc));
}

static void test_each_run(void)
{
    for (size_t i = 0; i < sizeof(accesses) / sizeof(accesses[0]); i++) {
        for (int run = 0; run < Runs; run++) {
            for (int hooked = 0; hooked < 2; hooked++) {
                for (int warm = 0; warm <= 200; warm += 200) {
                    check_access(&accesses[i], Short, run, hooked, warm);
                    if (accesses[i].segment != UC_X86_REG_SS) {
                        /* null: a selector SS cannot hold */
                        check_access(&accesses[i], 0, run, hooked, warm);
                    }
                }
            }
        }
    }
}

/* A loop that walks past the limit makes every access within it, and stops
 * at the first one beyond with its registers as they are there. The same loop
 * goes on through the flat segment, which is what makes the memory behind the
 * limit known to the loop. */
static void test_loops(void)
{
    static const struct {
        const char *name;
        const char *code;
        size_t size;
        int segment;
        uint32_t last; /* what the word at the limit holds behind it */
    } loops[] = {
        /* start: mov [edi], eax / add edi, 4 / dec ecx / jnz start */
        {"store", "\x89\x07\x83\xc7\x04\x49\x75\xf8", 8, UC_X86_REG_DS, Fill},
        /* start: add [edi], eax / add edi, 4 / dec ecx / jnz start */
        {"add", "\x01\x07\x83\xc7\x04\x49\x75\xf8", 8, UC_X86_REG_DS, Fill},
        /* start: mov edx, [edi] / add edi, 4 / dec ecx / jnz start */
        {"load", "\x8b\x17\x83\xc7\x04\x49\x75\xf8", 8, UC_X86_REG_DS, 0},
        {"rep stosd", "\xf3\xab", 2, UC_X86_REG_ES, Fill},
    };
    enum { Start = 0x800, Trips = 2000, Made = (0x1000 - Start) / 4 };

    for (size_t i = 0; i < sizeof(loops) / sizeof(loops[0]); i++) {
        for (int counted = 0; counted < 2; counted++) {
            uc_engine *uc = open_flat(loops[i].code, loops[i].size);

            for (int round = 0; round < 6; round++) {
                const bool flat = round % 2 == 0;
                const uint16_t selector = flat ? Flat : Short;
                const uint32_t trips = flat ? Trips : Made;
                uint32_t last = 0, past = 0, eip, edi, ecx;
                uc_err err;

                OK(uc_mem_write(uc, 0x1000, &past, sizeof(past)));
                OK(uc_mem_write(uc, 0xffc, &past, sizeof(past)));
                OK(uc_reg_write(uc, loops[i].segment, &selector));
                set(uc, UC_X86_REG_EDI, Start);
                set(uc, UC_X86_REG_ECX, Trips);
                set(uc, UC_X86_REG_EAX, Fill);
                err = uc_emu_start(uc, Code, Code + loops[i].size, 0,
                                   counted ? 100000 : 0);
                OK(uc_mem_read(uc, 0xffc, &last, sizeof(last)));
                OK(uc_mem_read(uc, 0x1000, &past, sizeof(past)));
                eip = get(uc, UC_X86_REG_EIP);
                edi = get(uc, UC_X86_REG_EDI);
                ecx = get(uc, UC_X86_REG_ECX);
                TEST_CHECK(err == (flat ? UC_ERR_OK : UC_ERR_EXCEPTION) &&
                           eip == Code + (flat ? loops[i].size : 0));
                TEST_MSG("%s%s, round %d: error %d at %x", loops[i].name,
                         counted ? ", counted" : "", round, err, eip);
                TEST_CHECK(edi == Start + 4 * trips && ecx == Trips - trips &&
                           last == loops[i].last &&
                           past == (flat ? loops[i].last : 0));
                TEST_MSG("%s%s, round %d: edi %x, ecx %d, last %x, past %x",
                         loops[i].name, counted ? ", counted" : "", round, edi,
                         ecx, last, past);
            }
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_each_run", test_each_run},
             {"test_loops", test_loops},
             {NULL, NULL}};
