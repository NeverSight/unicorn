/* Original null selector regression, NeverD contributors, 2026-12-26.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* A 32-bit engine begins with flat segments under the null selector and has
 * no descriptor for them. Code that copied a segment register, or saved one
 * and loaded it again, got a register without a segment, and its next access
 * raised #GP; so did a script that wrote back the selectors it had read. The
 * null selector names the flat segment for as long as a register holds it. */
enum { Table = 0x100, Code = 0x4000, Data = 0x3000, Value = 0x5a };

static const int segments[] = {UC_X86_REG_CS, UC_X86_REG_DS, UC_X86_REG_ES,
                               UC_X86_REG_SS, UC_X86_REG_FS, UC_X86_REG_GS};
enum { Segments = sizeof(segments) / sizeof(segments[0]) };

static uc_engine *open_at(uc_mode mode, const char *code, size_t size)
{
    static const int regs[] = {UC_X86_REG_ESI, UC_X86_REG_EDI, UC_X86_REG_ESP};
    uint8_t value = Value;
    uint32_t data = Data;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, size));
    OK(uc_mem_write(uc, Data, &value, 1));
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        OK(uc_reg_write(uc, regs[i], &data));
    }
    return uc;
}

static uint32_t get(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

/* Each ends in an access through the register that was loaded. */
static const struct {
    const char *name;
    const char *code;
    size_t size;
} programs[] = {
    {"push ds; pop es; stosb", "\x1e\x07\xaa", 3},
    {"push cs; pop ds; lodsb", "\x0e\x1f\xac", 3},
    {"mov eax, ds; mov es, eax; stosb", "\x8c\xd8\x8e\xc0\xaa", 5},
    {"push ss; pop ds; lodsb", "\x16\x1f\xac", 3},
    {"push es; push ds; pop es; pop es; stosb", "\x06\x1e\x07\x07\xaa", 5},
    {"push fs; pop fs; fs lodsb", "\x0f\xa0\x0f\xa1\x64\xac", 6},
    {"xor eax, eax; mov gs, eax; gs lodsb", "\x31\xc0\x8e\xe8\x65\xac", 6},
};

static void test_code_that_copies(void)
{
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        uc_engine *uc =
            open_at(UC_MODE_32, programs[i].code, programs[i].size);
        uint64_t until = Code + programs[i].size;
        uc_err err = uc_emu_start(uc, Code, until, 0, 0);
        uint32_t eip = get(uc, UC_X86_REG_EIP);

        TEST_CHECK(err == UC_ERR_OK && eip == until);
        TEST_MSG("%s: error %d at %x", programs[i].name, err, eip);
        OK(uc_close(uc));
    }
}

/* push ss / pop ss / push eax */
static void test_stack_segment(void)
{
    uc_engine *uc = open_at(UC_MODE_32, "\x16\x17\x50", 3);
    uc_err err = uc_emu_start(uc, Code, Code + 3, 0, 0);
    uint32_t esp = get(uc, UC_X86_REG_ESP), eip = get(uc, UC_X86_REG_EIP);

    TEST_CHECK(err == UC_ERR_OK && esp == Data - 4);
    TEST_MSG("error %d at %x, esp %x", err, eip, esp);
    OK(uc_close(uc));
}

/* Every selector read and written back, and then one access through each. */
static void test_write_back(void)
{
    /* lodsb / stosb / push eax / fs lodsb / gs lodsb */
    static const char code[] = "\xac\xaa\x50\x64\xac\x65\xac";
    uc_engine *uc = open_at(UC_MODE_32, code, sizeof(code) - 1);
    uint32_t eip;
    uc_err err;

    for (int i = 0; i < Segments; i++) {
        uint16_t selector = 0xffff;

        OK(uc_reg_read(uc, segments[i], &selector));
        TEST_CHECK(selector == 0);
        if (segments[i] != UC_X86_REG_CS) {
            OK(uc_reg_write(uc, segments[i], &selector));
        }
    }
    err = uc_emu_start(uc, Code, Code + sizeof(code) - 1, 0, 0);
    eip = get(uc, UC_X86_REG_EIP);
    TEST_CHECK(err == UC_ERR_OK && eip == Code + sizeof(code) - 1);
    TEST_MSG("error %d at %x", err, eip);
    OK(uc_close(uc));
}

/* With a descriptor in every register no segment is left that the null
 * selector could name: it takes the segment away, and SS refuses it. */
static void test_null_is_null(void)
{
    static const uint8_t descriptors[] = {
        0,    0,    0, 0, 0, 0,    0,    0,
        0xff, 0xff, 0, 0, 0, 0x9b, 0xcf, 0, /* 08: code */
        0xff, 0xff, 0, 0, 0, 0x93, 0xcf, 0, /* 10: data */
    };
    static const struct {
        const char *code;
        size_t size;
        uint32_t at;
    } cases[] = {
        /* xor eax, eax / mov es, eax / stosb */
        {"\x31\xc0\x8e\xc0\xaa", 5, 4},
        /* xor eax, eax / mov ds, eax / lodsb */
        {"\x31\xc0\x8e\xd8\xac", 5, 4},
        /* xor eax, eax / mov fs, eax / fs lodsb */
        {"\x31\xc0\x8e\xe0\x64\xac", 6, 4},
        /* xor eax, eax / mov ss, eax */
        {"\x31\xc0\x8e\xd0", 4, 2},
    };
    uc_x86_mmr gdtr = {0, Table, sizeof(descriptors) - 1, 0};

    /* one register keeps the segment the engine began with, or none does */
    for (int flat = 0; flat < 2; flat++) {
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            uc_engine *uc = open_at(UC_MODE_32, cases[i].code, cases[i].size);
            uint64_t until = Code + cases[i].size;
            uint32_t eip;
            uc_err err;

            OK(uc_mem_write(uc, Table, descriptors, sizeof(descriptors)));
            OK(uc_reg_write(uc, UC_X86_REG_GDTR, &gdtr));
            for (int k = 0; k < Segments - flat; k++) {
                uint16_t selector = segments[k] == UC_X86_REG_CS ? 0x08 : 0x10;
                OK(uc_reg_write(uc, segments[k], &selector));
            }
            err = uc_emu_start(uc, Code, until, 0, 0);
            eip = get(uc, UC_X86_REG_EIP);
            if (flat) {
                TEST_CHECK(err == UC_ERR_OK && eip == until);
            } else {
                TEST_CHECK(err == UC_ERR_EXCEPTION &&
                           eip == Code + cases[i].at);
            }
            TEST_MSG("case %d, %s: error %d at %x", (int)i,
                     flat ? "GS as it was" : "all loaded", err, eip);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_code_that_copies", test_code_that_copies},
             {"test_stack_segment", test_stack_segment},
             {"test_write_back", test_write_back},
             {"test_null_is_null", test_null_is_null},
             {NULL, NULL}};
