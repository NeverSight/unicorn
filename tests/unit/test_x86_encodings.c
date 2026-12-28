/* What x86 processors make of prefixes, of the mode that code runs in, and of
 * the encodings that Intel's and AMD's read differently. NeverD contributors,
 * 2026-12-28. Licensed under the same terms as the Unicorn unit tests.
 *
 * An Intel Core i9-13900H has answered the cases of Intel's models in a
 * virtual machine; those of AMD's follow its manual. Each case runs twice: as
 * the first run of its engine, which can interpret instructions, and with an
 * exit address that the code does not reach, which has every instruction
 * translated. */
#include "unicorn_test.h"
#include <string.h>

#define GDT 0x500
#define TABLE_SIZE 0x40
#define DATA 0x3000
#define SAVED 0x3100
#define CODE 0x5000  /* where a run starts */
#define INNER 0x6000 /* where code starts that a far jump leads to */
#define STACK 0x8000
#define SIZE 0x10000

#define CODE_64 0x08
#define FLAT_DATA 0x10
#define CODE_32 0x18
#define CODE_16 0x20

#define INTEL UC_CPU_X86_ICELAKE_SERVER
#define AMD UC_CPU_X86_EPYC_ROME
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

#define UNDEFINED 6
#define PROTECTION 13

/* where code runs */
enum { LONG_MODE, COMPAT, PROTECTED, PROTECTED16, REAL_MODE, PLACES };

static const char *const place_names[] = {
    "64-bit code", "32-bit code of a 64-bit system", "32-bit code",
    "16-bit code", "real mode"};

static void put_descriptor(uc_engine *uc, int selector, uint8_t access,
                           uint8_t flags)
{
    const uint8_t d[8] = {0xff, 0xff, 0, 0, 0, access, flags << 4 | 15, 0};

    OK(uc_mem_write(uc, GDT + selector, d, sizeof(d)));
}

static void set(uc_engine *uc, int id, uint64_t value)
{
    OK(uc_reg_write(uc, id, &value));
}

static uint64_t get(uc_engine *uc, int id)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, id, &value));
    return value;
}

static uc_engine *setup(int place, int model)
{
    static const int data[] = {UC_X86_REG_SS, UC_X86_REG_DS, UC_X86_REG_ES};
    const bool long_mode = place <= COMPAT;
    uint8_t halts[0x1000];
    uc_x86_mmr table;
    uc_engine *uc;
    size_t i;

    memset(halts, 0xf4, sizeof(halts));
    OK(uc_open(UC_ARCH_X86,
               long_mode            ? UC_MODE_64
               : place == REAL_MODE ? UC_MODE_16
                                    : UC_MODE_32,
               &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, 0, SIZE, UC_PROT_ALL));
    for (i = 0; i < SIZE / sizeof(halts); i++) {
        OK(uc_mem_write(uc, i * sizeof(halts), halts, sizeof(halts)));
    }
    set(uc, long_mode ? UC_X86_REG_RSP : UC_X86_REG_ESP, STACK);
    if (place == REAL_MODE) {
        return uc;
    }
    put_descriptor(uc, 0, 0, 0);
    put_descriptor(uc, CODE_64, 0x9b, 0xa);
    put_descriptor(uc, FLAT_DATA, 0x93, 0xc);
    put_descriptor(uc, CODE_32, 0x9b, 0xc);
    put_descriptor(uc, CODE_16, 0x9b, 8);
    memset(&table, 0, sizeof(table));
    table.base = GDT;
    table.limit = TABLE_SIZE - 1;
    OK(uc_reg_write(uc, UC_X86_REG_GDTR, &table));
    set(uc, UC_X86_REG_CS, long_mode ? CODE_64 : CODE_32);
    for (i = 0; i < COUNT(data); i++) {
        set(uc, data[i], FLAT_DATA);
    }
    return uc;
}

static void on_interrupt(uc_engine *uc, uint32_t number, void *data)
{
    *(int *)data = (int)number;
    OK(uc_emu_stop(uc));
}

/* Runs the code of a place up to a HLT. Returns the exception that it raises,
 * or -1, and the offset at which the run ends. */
static int run(uc_engine *uc, int place, bool translated, const uint8_t *code,
               size_t length, uint64_t *offset)
{
    /* push CODE_32; push INNER; retfq */
    static const uint8_t to_compat[] = {0x6a, CODE_32, 0x68, 0,   0x60,
                                        0,    0,       0x48, 0xcb};
    /* jmp CODE_16:INNER */
    static const uint8_t to_16bit[] = {0xea, 0, 0x60, 0, 0, CODE_16, 0};
    uint64_t start = CODE, exits = 0x7ffffff0;
    int number = -1;
    uc_hook hook;
    uc_err err;

    if (place == COMPAT) {
        OK(uc_mem_write(uc, CODE, to_compat, sizeof(to_compat)));
        start = INNER;
    } else if (place == PROTECTED16) {
        OK(uc_mem_write(uc, CODE, to_16bit, sizeof(to_16bit)));
        start = INNER;
    }
    OK(uc_mem_write(uc, start, code, length));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &number, 1, 0));
    if (translated) {
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, &exits, 1));
    }
    err = uc_emu_start(uc, CODE, exits, 0, 0);
    OK(uc_hook_del(uc, hook));
    if (err == UC_ERR_INSN_INVALID) {
        number = UNDEFINED;
    } else {
        OK(err);
    }
    *offset =
        get(uc, place <= COMPAT ? UC_X86_REG_RIP : UC_X86_REG_EIP) - start;
    return number;
}

typedef struct {
    const char *name;
    uint8_t size;
    uint8_t code[12];
} Encoding;

/* The manual gives these as "NP": with any of the prefixes that can select an
 * instruction they are undefined, and so with LOCK. */
static void test_x86_refused_prefixes(void)
{
    static const Encoding encodings[] = {
        {"clac", 3, {0x0f, 0x01, 0xca}},
        {"stac", 3, {0x0f, 0x01, 0xcb}},
        {"rdpkru", 3, {0x0f, 0x01, 0xee}},
        {"wrpkru", 3, {0x0f, 0x01, 0xef}},
        {"lfence", 3, {0x0f, 0xae, 0xe8}},
        {"lfence, rm 7", 3, {0x0f, 0xae, 0xef}},
        {"mfence", 3, {0x0f, 0xae, 0xf0}},
        {"mfence, rm 7", 3, {0x0f, 0xae, 0xf7}},
        {"sfence", 3, {0x0f, 0xae, 0xf8}},
        {"sfence, rm 7", 3, {0x0f, 0xae, 0xff}},
        /* 66 selects CLWB, and F2 and F3 go before it */
        {"clwb", 4, {0x66, 0x0f, 0xae, 0x37}},
    };
    static const uint8_t prefixes[] = {0, 0xf0, 0x66, 0xf2, 0xf3};
    size_t i, j;
    int place, translated;

    for (i = 0; i < COUNT(encodings); i++) {
        const Encoding *e = &encodings[i];

        for (j = 0; j < COUNT(prefixes); j++) {
            for (place = LONG_MODE; place <= PROTECTED; place++) {
                for (translated = 0; translated < 2; translated++) {
                    const bool refused =
                        prefixes[j] && prefixes[j] != e->code[0];
                    uc_engine *uc = setup(place, INTEL);
                    uint8_t code[12];
                    uint64_t offset;
                    int vector;

                    code[0] = prefixes[j];
                    memcpy(code + (j > 0), e->code, e->size);
                    set(uc, UC_X86_REG_CR4, get(uc, UC_X86_REG_CR4) | 0x400000);
                    set(uc, UC_X86_REG_EAX, 0);
                    set(uc, UC_X86_REG_ECX, 0);
                    set(uc, UC_X86_REG_EDX, 0);
                    set(uc, UC_X86_REG_EDI, DATA);
                    vector = run(uc, place, translated, code, e->size + (j > 0),
                                 &offset);
                    TEST_CHECK(vector == (refused ? UNDEFINED : -1) &&
                               (offset == 0) == refused);
                    TEST_MSG("%s behind %02x in %s (%d): exception %d at %d",
                             e->name, prefixes[j], place_names[place],
                             translated, vector, (int)offset);
                    OK(uc_close(uc));
                }
            }
        }
    }
}

/* C4, C5 and 62 begin LES, LDS and BOUND in real mode alone when a register
 * would follow; 16-bit code of protected mode has VEX and EVEX. */
static void test_x86_vex_in_16bit_code(void)
{
    static const Encoding encodings[] = {
        {"vzeroupper", 3, {0xc5, 0xf8, 0x77}},
        {"vxorps ymm0, ymm0, ymm0", 4, {0xc5, 0xfc, 0x57, 0xc0}},
        {"vpxor xmm0, xmm0, xmm0", 5, {0xc4, 0xe1, 0x79, 0xef, 0xc0}},
        {"vrcp14ps zmm0, zmm0", 6, {0x62, 0xf2, 0x7d, 0x48, 0x4c, 0xc0}},
    };
    size_t i;
    int place, translated;

    for (i = 0; i < COUNT(encodings); i++) {
        for (place = PROTECTED; place <= REAL_MODE; place++) {
            for (translated = 0; translated < 2; translated++) {
                const bool refused = place == REAL_MODE;
                uint64_t ymm[4] = {1, 2, 3, 4}, offset;
                uc_engine *uc = setup(place, INTEL);
                int vector;

                set(uc, UC_X86_REG_XCR0, 0xe7);
                OK(uc_reg_write(uc, UC_X86_REG_YMM0, ymm));
                vector = run(uc, place, translated, encodings[i].code,
                             encodings[i].size, &offset);
                OK(uc_reg_read(uc, UC_X86_REG_YMM0, ymm));
                TEST_CHECK(vector == (refused ? UNDEFINED : -1) &&
                           (ymm[3] == 4) == refused);
                TEST_MSG("%s in %s (%d): exception %d, %d in the register",
                         encodings[i].name, place_names[place], translated,
                         vector, (int)ymm[3]);
                OK(uc_close(uc));
            }
        }
    }
}

static void on_call(uc_engine *uc, void *data)
{
    *(int *)data += 1;
    OK(uc_emu_stop(uc));
}

/* AMD's processors have SYSENTER and SYSEXIT in legacy mode only; the 32-bit
 * code of a 64-bit system is not there. */
static void test_x86_sysenter_of_long_mode(void)
{
    static const int models[] = {INTEL, AMD};
    static const uint8_t enter[] = {0x0f, 0x34}, leave[] = {0x0f, 0x35};
    size_t i;
    int place, translated;

    for (i = 0; i < COUNT(models); i++) {
        for (place = LONG_MODE; place <= PROTECTED; place++) {
            for (translated = 0; translated < 2; translated++) {
                const bool refused = models[i] == AMD && place != PROTECTED;
                uc_engine *uc = setup(place, models[i]);
                uint64_t offset;
                int calls = 0, vector;
                uc_hook hook;

                OK(uc_hook_add(uc, &hook, UC_HOOK_INSN, on_call, &calls, 1, 0,
                               UC_X86_INS_SYSENTER));
                vector =
                    run(uc, place, translated, enter, sizeof(enter), &offset);
                TEST_CHECK(calls == !refused &&
                           vector == (refused ? UNDEFINED : -1));
                TEST_MSG("sysenter, model %d, %s (%d): %d calls, exception %d",
                         models[i], place_names[place], translated, calls,
                         vector);
                OK(uc_hook_del(uc, hook));
                OK(uc_close(uc));

                /* without a selector in its MSR it is #GP(0) */
                uc = setup(place, models[i]);
                vector =
                    run(uc, place, translated, leave, sizeof(leave), &offset);
                TEST_CHECK(vector == (refused ? UNDEFINED : PROTECTION));
                TEST_MSG("sysexit, model %d, %s (%d): exception %d", models[i],
                         place_names[place], translated, vector);
                OK(uc_close(uc));
            }
        }
    }
}

/* One of GDTR and IDTR loaded from an image, and stored behind it. LGDT and
 * LIDT take 24 bits of the base when their operand has 16 bits, which it
 * never has in 64-bit code; SGDT and SIDT store all of it. A base that is no
 * canonical address is #GP(0) and leaves the register as it was. */
static void test_x86_table_registers(void)
{
#define GOOD 0xffff800012345678
#define BAD_BASE 0x0000900012345678
    static const struct {
        int place;
        uint8_t load, store; /* a prefix in front of it, or 0 */
        uint64_t base, result;
        bool refused;
    } cases[] = {
        {LONG_MODE, 0, 0, GOOD, GOOD, false},
        {LONG_MODE, 0x66, 0, GOOD, GOOD, false},
        {LONG_MODE, 0, 0x66, GOOD, GOOD, false},
        {LONG_MODE, 0, 0, 0x0100000000000000, 0, true},
        {LONG_MODE, 0x66, 0, 0x0100000000000000, 0, true},
        {COMPAT, 0, 0, 0x12345678, 0x12345678, false},
        {COMPAT, 0x66, 0, 0x12345678, 0x00345678, false},
        {COMPAT, 0, 0x66, 0x12345678, 0x12345678, false},
        {PROTECTED, 0, 0, 0x12345678, 0x12345678, false},
        {PROTECTED, 0x66, 0, 0x12345678, 0x00345678, false},
        {PROTECTED, 0, 0x66, 0x12345678, 0x12345678, false},
    };
    static const int models[] = {INTEL, AMD};
    size_t i, j;
    int idt, translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (j = 0; j < COUNT(models) * 4; j++) {
            const int model = models[j / 4];
            uc_engine *uc = setup(cases[i].place, model);
            uint8_t code[32], image[10] = {0x34, 0x12}, stored[10];
            uint64_t base = 0, offset;
            uc_x86_mmr before, after;
            size_t length = 0;
            int vector, id;

            idt = j & 1;
            translated = j >> 1 & 1;
            id = idt ? UC_X86_REG_IDTR : UC_X86_REG_GDTR;
            memcpy(image + 2, &cases[i].base, 8);
            OK(uc_mem_write(uc, DATA, image, sizeof(image)));
            set(uc, UC_X86_REG_EDI, DATA);
            set(uc, UC_X86_REG_ESI, SAVED);
            if (cases[i].load) {
                code[length++] = cases[i].load;
            }
            code[length++] = 0x0f;
            code[length++] = 0x01;
            code[length++] = 0x17 + 8 * idt; /* [edi] */
            if (cases[i].store) {
                code[length++] = cases[i].store;
            }
            code[length++] = 0x0f;
            code[length++] = 0x01;
            code[length++] = 0x06 + 8 * idt; /* [esi] */
            OK(uc_reg_read(uc, id, &before));
            vector = run(uc, cases[i].place, translated, code, length, &offset);
            OK(uc_reg_read(uc, id, &after));
            if (cases[i].refused) {
                TEST_CHECK(vector == PROTECTION && offset == 0 &&
                           before.base == after.base &&
                           before.limit == after.limit);
            } else {
                OK(uc_mem_read(uc, SAVED, stored, sizeof(stored)));
                memcpy(&base, stored + 2, cases[i].place == LONG_MODE ? 8 : 4);
                TEST_CHECK(vector == -1 && base == cases[i].result &&
                           after.base == base && after.limit == 0x1234 &&
                           !memcmp(stored, image, 2));
            }
            TEST_MSG("%s, case %d, model %d (%d): exception %d, base %llx, "
                     "stored %llx",
                     idt ? "idt" : "gdt", (int)i, model, translated, vector,
                     (unsigned long long)after.base, (unsigned long long)base);
            OK(uc_close(uc));
        }
    }
}

/* Without REX.W the instructions for the bases of FS and GS move 32 bits, and
 * 66 makes no 16 of them. */
static void test_x86_fs_gs_base_sizes(void)
{
    static const struct {
        Encoding e;
        uint64_t rax, base; /* before */
        uint64_t rbx, after;
    } cases[] = {
        {{"wrfsbase eax", 4, {0xf3, 0x0f, 0xae, 0xd0}},
         0x1234567887654321,
         0x1000,
         7,
         0x87654321},
        {{"66 wrfsbase eax", 5, {0x66, 0xf3, 0x0f, 0xae, 0xd0}},
         0x1234567887654321,
         0x1000,
         7,
         0x87654321},
        {{"66 wrfsbase rax", 6, {0x66, 0xf3, 0x48, 0x0f, 0xae, 0xd0}},
         0x567887654321,
         0x1000,
         7,
         0x567887654321},
        {{"rdfsbase ebx", 4, {0xf3, 0x0f, 0xae, 0xc3}},
         0,
         0x567887654321,
         0x87654321,
         0x567887654321},
        {{"66 rdfsbase ebx", 5, {0x66, 0xf3, 0x0f, 0xae, 0xc3}},
         0,
         0x567887654321,
         0x87654321,
         0x567887654321},
        {{"66 rdfsbase rbx", 6, {0x66, 0xf3, 0x48, 0x0f, 0xae, 0xc3}},
         0,
         0x567887654321,
         0x567887654321,
         0x567887654321},
    };
    size_t i;
    int gs, translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (gs = 0; gs < 2; gs++) {
            for (translated = 0; translated < 2; translated++) {
                const int id = gs ? UC_X86_REG_GS_BASE : UC_X86_REG_FS_BASE;
                uc_engine *uc = setup(LONG_MODE, INTEL);
                uint64_t rbx, base, offset;
                uint8_t code[12];
                int vector;

                memcpy(code, cases[i].e.code, sizeof(code));
                code[cases[i].e.size - 1] += 8 * gs;
                set(uc, UC_X86_REG_CR4, get(uc, UC_X86_REG_CR4) | 0x10000);
                set(uc, UC_X86_REG_RAX, cases[i].rax);
                set(uc, UC_X86_REG_RBX, 7);
                set(uc, id, cases[i].base);
                vector = run(uc, LONG_MODE, translated, code, cases[i].e.size,
                             &offset);
                rbx = get(uc, UC_X86_REG_RBX);
                base = get(uc, id);
                TEST_CHECK(vector == -1 && rbx == cases[i].rbx &&
                           base == cases[i].after);
                TEST_MSG("%s, gs %d (%d): exception %d, rbx %llx, base %llx",
                         cases[i].e.name, gs, translated, vector,
                         (unsigned long long)rbx, (unsigned long long)base);
                OK(uc_close(uc));
            }
        }
    }
}

/* A far pointer behind REX.W has an offset of 64 bits on Intel's processors;
 * on AMD's it has 32, with the selector right behind them. */
static void test_x86_far_pointer_sizes(void)
{
    static const Encoding encodings[] = {
        {"lss rbx, [rdi]", 4, {0x48, 0x0f, 0xb2, 0x1f}},
        {"lfs rbx, [rdi]", 4, {0x48, 0x0f, 0xb4, 0x1f}},
        {"lgs rbx, [rdi]", 4, {0x48, 0x0f, 0xb5, 0x1f}},
        {"jmp far [rdi]", 3, {0x48, 0xff, 0x2f}},
        {"call far [rdi]", 3, {0x48, 0xff, 0x1f}},
    };
    static const int models[] = {INTEL, AMD};
    size_t i, j;
    int translated;

    for (i = 0; i < COUNT(encodings); i++) {
        for (j = 0; j < COUNT(models); j++) {
            for (translated = 0; translated < 2; translated++) {
                /* two pointers in one: the offset 6000 with the selector at
                 * 4, and an offset of 64 bits with the selector at 8 */
                const uint16_t selector = i < 3 ? FLAT_DATA : CODE_64;
                const uint64_t wide = (uint64_t)selector << 32 | INNER;
                const uint64_t expected = models[j] == INTEL ? wide : INNER;
                uc_engine *uc = setup(LONG_MODE, models[j]);
                uint64_t offset, value;
                int vector;

                OK(uc_mem_write(uc, DATA, &wide, sizeof(wide)));
                OK(uc_mem_write(uc, DATA + 8, &selector, sizeof(selector)));
                if (i >= 3) {
                    OK(uc_mem_map(uc, wide & ~0xfffULL, 0x1000, UC_PROT_ALL));
                    OK(uc_mem_write(uc, wide, "\xf4", 1));
                }
                set(uc, UC_X86_REG_RDI, DATA);
                vector = run(uc, LONG_MODE, translated, encodings[i].code,
                             encodings[i].size, &offset);
                value = i < 3 ? get(uc, UC_X86_REG_RBX) : offset + CODE - 1;
                TEST_CHECK(vector == -1 && value == expected);
                TEST_MSG("%s, model %d (%d): exception %d, offset %llx",
                         encodings[i].name, models[j], translated, vector,
                         (unsigned long long)value);
                OK(uc_close(uc));
            }
        }
    }
}

TEST_LIST = {
    {"test_x86_refused_prefixes", test_x86_refused_prefixes},
    {"test_x86_vex_in_16bit_code", test_x86_vex_in_16bit_code},
    {"test_x86_sysenter_of_long_mode", test_x86_sysenter_of_long_mode},
    {"test_x86_table_registers", test_x86_table_registers},
    {"test_x86_fs_gs_base_sizes", test_x86_fs_gs_base_sizes},
    {"test_x86_far_pointer_sizes", test_x86_far_pointer_sizes},
    {NULL, NULL}};
