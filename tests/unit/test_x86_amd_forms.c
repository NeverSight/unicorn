/* Original tests of what AMD's processors have or do on their own, NeverD
 * contributors, 2026-12-28. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

enum { Code = 0x1000, Data = 0x2000, Size = 0x10000 };

static uc_engine *open_code(uc_mode mode, int model, const char *code,
                            size_t size)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, 0, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, size));
    return uc;
}

/* EXTRQ takes a field out of a register, INSERTQ writes one into a register
 * and leaves the other bits of its low quadword. Length and place of the field
 * are numbers of six bits; a length of 0 is 64. The upper quadword is
 * undefined behind both. */
static void test_x86_bit_fields(void)
{
    static const struct {
        const char *name, *code;
        size_t size;
        uint64_t first, second, high; /* of XMM1; the high one of XMM2 */
        int result;                   /* XMM1, or XMM9 */
        uint64_t expected;
    } cases[] = {
        {"extrq xmm1, 8, 8", "\x66\x0f\x78\xc1\x08\x08", 6, 0x123456, 0, 0, 1,
         0x34},
        {"extrq xmm1, 0, 0", "\x66\x0f\x78\xc1\x00\x00", 6, 0x8123456789abcdef,
         0, 0, 1, 0x8123456789abcdef},
        {"extrq xmm1, 0x48, 0x84", "\x66\x0f\x78\xc1\x48\x84", 6, 0x123456, 0,
         0, 1, 0x45},
        {"extrq xmm1, xmm2", "\x66\x0f\x79\xca", 4, 0x123456, 0x0408, 0, 1,
         0x45},
        {"extrq xmm1, xmm2 of 64 bits", "\x66\x0f\x79\xca", 4,
         0x8123456789abcdef, 0, 0, 1, 0x8123456789abcdef},
        {"extrq xmm1, xmm2 with other bits", "\x66\x0f\x79\xca", 4, 0x123456,
         0xffff8448, 0, 1, 0x45},
        {"insertq xmm1, xmm2, 8, 8", "\xf2\x0f\x78\xca\x08\x08", 6, ~0ULL,
         0x3412, 0, 1, 0xffffffffffff12ff},
        {"insertq xmm1, xmm2, 0, 0", "\xf2\x0f\x78\xca\x00\x00", 6, ~0ULL,
         0x3412, 0, 1, 0x3412},
        {"insertq xmm1, xmm2", "\xf2\x0f\x79\xca", 4, ~0ULL, 0x3412, 0x0808, 1,
         0xffffffffffff12ff},
        {"insertq xmm1, xmm2 with other bits", "\xf2\x0f\x79\xca", 4, 0, 0x3412,
         0xffff8c44, 1, 0x2000},
        /* the registers above 7, and REX.R, which EXTRQ has no use for */
        {"extrq xmm9, 8, 8", "\x66\x45\x0f\x78\xc1\x08\x08", 7, 0x123456, 0, 0,
         9, 0x34},
        {"insertq xmm9, xmm10, 8, 8", "\xf2\x45\x0f\x78\xca\x08\x08", 7, ~0ULL,
         0x3412, 0, 9, 0xffffffffffff12ff},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint64_t first[2] = {cases[i].first, 0x1122334455667788};
        uint64_t second[2] = {cases[i].second, cases[i].high}, other[2];
        uc_engine *uc = open_code(UC_MODE_64, UC_CPU_X86_EPYC, cases[i].code,
                                  cases[i].size);

        OK(uc_reg_write(uc, UC_X86_REG_XMM1, first));
        OK(uc_reg_write(uc, UC_X86_REG_XMM9, first));
        OK(uc_reg_write(uc, UC_X86_REG_XMM2, second));
        OK(uc_reg_write(uc, UC_X86_REG_XMM10, second));
        OK(uc_emu_start(uc, Code, Code + cases[i].size, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_XMM0 + cases[i].result, first));
        TEST_CHECK(first[0] == cases[i].expected);
        TEST_MSG("%s: %llx, not %llx", cases[i].name,
                 (unsigned long long)first[0],
                 (unsigned long long)cases[i].expected);
        /* and nothing else is written */
        OK(uc_reg_read(uc, UC_X86_REG_XMM0, other));
        TEST_CHECK(!other[0] && !other[1]);
        TEST_MSG("%s writes XMM0", cases[i].name);
        OK(uc_reg_read(uc, UC_X86_REG_XMM2, other));
        TEST_CHECK(other[0] == cases[i].second && other[1] == cases[i].high);
        TEST_MSG("%s writes XMM2", cases[i].name);
        OK(uc_close(uc));
    }
}

static void test_x86_bit_fields_undefined(void)
{
    static const struct {
        const char *name, *code;
        size_t size;
    } cases[] = {
        {"extrq [rax], 8, 8", "\x66\x0f\x78\x00\x08\x08", 6},
        {"insertq xmm0, [rax], 8, 8", "\xf2\x0f\x78\x00\x08\x08", 6},
        {"extrq xmm0, [rax]", "\x66\x0f\x79\x00", 4},
        {"insertq xmm0, [rax]", "\xf2\x0f\x79\x00", 4},
        {"extrq with another opcode extension", "\x66\x0f\x78\xc9\x08\x08", 6},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const uint64_t rax = Data;
        uc_engine *uc = open_code(UC_MODE_64, UC_CPU_X86_EPYC, cases[i].code,
                                  cases[i].size);
        uc_err err;

        OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
        err = uc_emu_start(uc, Code, Code + cases[i].size, 0, 0);
        TEST_CHECK(err == UC_ERR_INSN_INVALID);
        TEST_MSG("%s: %s", cases[i].name, uc_strerror(err));
        OK(uc_close(uc));
    }
}

static void on_read(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                    int64_t value, void *data)
{
    *(uint64_t *)data = address;
}

/* An address relative to RIP counts from the end of the instruction, behind
 * the byte that names a 3DNow! operation and behind the immediate operand of
 * TEST, which has two encodings. */
static void test_x86_rip_relative_ends(void)
{
    static const struct {
        const char *name, *code;
        size_t size;
    } cases[] = {
        {"pfadd mm0, [rip + 0xff8]", "\x0f\x0f\x05\xf8\x0f\0\0\x9e", 8},
        {"test byte [rip + 0xff9], 0x80", "\xf6\x05\xf9\x0f\0\0\x80", 7},
        {"test byte [rip + 0xff9], 0x80, second form",
         "\xf6\x0d\xf9\x0f\0\0\x80", 7},
        {"test word [rip + 0xff7], 0x80, second form",
         "\x66\xf7\x0d\xf7\x0f\0\0\x80\0", 9},
        {"test dword [rip + 0xff6], 0x80, second form",
         "\xf7\x0d\xf6\x0f\0\0\x80\0\0\0", 10},
        {"test qword [rip + 0xff5], 0x80, second form",
         "\x48\xf7\x0d\xf5\x0f\0\0\x80\0\0\0", 11},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const uint64_t value = 0x80;
        uint64_t seen = 0;
        uint32_t flags = 0;
        uc_engine *uc = open_code(UC_MODE_64, UC_CPU_X86_PHENOM, cases[i].code,
                                  cases[i].size);
        uc_hook hook;

        OK(uc_mem_write(uc, Data, &value, sizeof(value)));
        OK(uc_emu_start(uc, Code, Code + cases[i].size, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
        TEST_CHECK(i == 0 || !(flags & 0x40));
        TEST_MSG("%s: not the value at 0x2000", cases[i].name);
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, on_read, &seen, 1, 0));
        OK(uc_emu_start(uc, Code, Code + cases[i].size, 0, 0));
        TEST_CHECK(seen == Data);
        TEST_MSG("%s: reads %llx", cases[i].name, (unsigned long long)seen);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_x86_bit_fields", test_x86_bit_fields},
             {"test_x86_bit_fields_undefined", test_x86_bit_fields_undefined},
             {"test_x86_rip_relative_ends", test_x86_rip_relative_ends},
             {NULL, NULL}};
