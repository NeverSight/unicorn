#include "unicorn_test.h"

static const struct {
    uint32_t instruction, a, b, result;
    unsigned overflow;
} cases[] = {
#define DSP_ZERO(word, a, b, result, overflow) {word, a, b, result, overflow},
#include "mips_dsp_zero_cases.def"
};

static void test_mips_dsp_zero_effects(void)
{
    for (unsigned little = 0; little != 2; ++little) {
        for (unsigned c = 0; c != sizeof(cases) / sizeof(cases[0]); ++c) {
            for (unsigned destination = 0; destination != 3; ++destination) {
                for (unsigned sticky = 0; sticky != 2; ++sticky) {
                    uc_engine *uc;
                    OK(uc_open(UC_ARCH_MIPS,
                               UC_MODE_MIPS32 | (little ? UC_MODE_LITTLE_ENDIAN
                                                        : UC_MODE_BIG_ENDIAN),
                               &uc));
                    OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_74KF));
                    OK(uc_mem_map(uc, 0x10000, 4096, UC_PROT_ALL));
                    const unsigned rd = destination == 0   ? 0
                                        : destination == 1 ? 2
                                                           : 4;
                    uint32_t control = sticky ? 0x0fff7fbf : 0;
                    uint32_t program[] = {0x40086000,
                                          0x3c090100,
                                          0x01094025,
                                          0x40886000,
                                          0xc0,
                                          0x7cc1fcf8,
                                          cases[c].instruction | (rd << 11),
                                          0x7c3f4cb8,
                                          0x00001825};
                    uint8_t code[sizeof(program)];
                    for (unsigned i = 0;
                         i != sizeof(program) / sizeof(program[0]); ++i)
                        for (unsigned b = 0; b != 4; ++b)
                            code[4 * i + b] =
                                program[i] >> (8 * (little ? b : 3 - b));
                    OK(uc_mem_write(uc, 0x10000, code, sizeof(code)));
                    OK(uc_reg_write(uc, UC_MIPS_REG_A0, &cases[c].a));
                    OK(uc_reg_write(uc, UC_MIPS_REG_A1, &cases[c].b));
                    OK(uc_reg_write(uc, UC_MIPS_REG_A2, &control));
                    OK(uc_emu_start(uc, 0x10000, 0x10000 + sizeof(code), 0,
                                    sizeof(program) / sizeof(program[0])));
                    uint32_t result = 0, state = 0, zero = 1;
                    OK(uc_reg_read(uc, UC_MIPS_REG_0 + rd, &result));
                    OK(uc_reg_read(uc, UC_MIPS_REG_T1, &state));
                    OK(uc_reg_read(uc, UC_MIPS_REG_V1, &zero));
                    TEST_CHECK(result == (rd ? cases[c].result : 0));
                    TEST_CHECK(
                        state ==
                        (control |
                         (cases[c].overflow ? 1u << cases[c].overflow : 0)));
                    TEST_MSG("case=%u rd=%u little=%u state=%x", c, rd, little,
                             state);
                    TEST_CHECK(zero == 0);
                    OK(uc_close(uc));
                }
            }
        }
    }
}
static void test_mips_dsp_zero_still_requires_enabled_dsp(void)
{
    for (unsigned little = 0; little != 2; ++little) {
        const uint32_t instructions[] = {0x7c850010, 0x7ce40013, 0x7c850190, 0x7c8501d0, 0x7c8507d0, 0x7c850710, 0x7c850750, 0x7c850551, 0x7c8503d1};
        for (unsigned i = 0; i != sizeof(instructions)/sizeof(instructions[0]); ++i) {
            uc_engine *uc;
            OK(uc_open(UC_ARCH_MIPS,
                       UC_MODE_MIPS32 | (little ? UC_MODE_LITTLE_ENDIAN
                                                : UC_MODE_BIG_ENDIAN),
                       &uc));
            OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_74KF));
            OK(uc_mem_map(uc, 0x10000, 4096, UC_PROT_ALL));
            uint8_t code[4];
            for (unsigned b = 0; b != 4; ++b)
                code[b] = instructions[i] >> (8 * (little ? b : 3 - b));
            OK(uc_mem_write(uc, 0x10000, code, sizeof(code)));
            uc_assert_err(UC_ERR_EXCEPTION,
                          uc_emu_start(uc, 0x10000, 0x10004, 0, 1));
            OK(uc_close(uc));
        }
    }
}
static void test_mips_dsp_discarded_extraction(void)
{
    static const uint32_t encodings[] = {
        0x7c001038, 0x7c001138, 0x7c0011b8, 0x7c0013b8, // EXTR.*
        0x7c801078, 0x7c801178, 0x7c8011f8, 0x7c8013f8, // EXTRV.*
        0x7ce010b8, 0x7c8010f8, 0x7ce012b8, 0x7c8012f8, // EXTP[V], EXTPDP[V]
    };
    for (unsigned little = 0; little < 2; ++little) {
        for (unsigned i = 0; i < sizeof(encodings) / sizeof(encodings[0]);
             ++i) {
            uc_engine *uc;
            OK(uc_open(UC_ARCH_MIPS,
                       UC_MODE_MIPS32 | (little ? UC_MODE_LITTLE_ENDIAN
                                                : UC_MODE_BIG_ENDIAN),
                       &uc));
            OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_74KF));
            OK(uc_mem_map(uc, 0x10000, 4096, UC_PROT_ALL));
            const uint32_t program[] = {
                0x40086000, 0x3c090100, 0x01094025, 0x40886000,   0xc0,
                0x00a01011, 0x00001013, 0x7cc1fcf8, encodings[i], 0x7c3f44b8};
            uint8_t code[sizeof(program)];
            for (unsigned j = 0; j < sizeof(program) / sizeof(program[0]); ++j)
                for (unsigned k = 0; k < 4; ++k)
                    code[4 * j + k] = program[j] >> (8 * (little ? k : 3 - k));
            OK(uc_mem_write(uc, 0x10000, code, sizeof(code)));
            uc_assert_err(UC_ERR_EXCEPTION,
                          uc_emu_start(uc, 0x10020, 0x10024, 0, 1));
            for (unsigned success = 0; success < 2; ++success) {
                uint32_t count = i < 8 ? 0 : 7, hi = 1,
                         state = success ? 0x400f : 0, got = 0;
                OK(uc_reg_write(uc, UC_MIPS_REG_A0, &count));
                OK(uc_reg_write(uc, UC_MIPS_REG_A1, &hi));
                OK(uc_reg_write(uc, UC_MIPS_REG_A2, &state));
                OK(uc_emu_start(uc, 0x10000, 0x10000 + sizeof(code), 0, 0));
                OK(uc_reg_read(uc, UC_MIPS_REG_T0, &got));
                uint32_t expected = i < 8      ? state | (1u << 23)
                                    : !success ? 0x4000
                                    : i < 10   ? 15
                                               : 7;
                TEST_CHECK(got == expected);
            }
            OK(uc_close(uc));
        }
    }
}

static void test_mips_dspr2_compare_control(void)
{
    const uint32_t encodings[] = {0x7c850611, 0x7c850651, 0x7c850691};
    const uint32_t predicates[] = {8, 1, 9};
    const unsigned destinations[] = {0, 2, 4};
    for (unsigned little = 0; little < 2; ++little) {
        for (unsigned i = 0; i < 3; ++i) {
            for (unsigned d = 0; d < 3; ++d) {
                unsigned rd = destinations[d];
                uc_engine *uc;
                OK(uc_open(UC_ARCH_MIPS,
                           UC_MODE_MIPS32 | (little ? UC_MODE_LITTLE_ENDIAN
                                                    : UC_MODE_BIG_ENDIAN),
                           &uc));
                OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_74KF));
                OK(uc_mem_map(uc, 0x10000, 4096, UC_PROT_ALL));
                const uint32_t program[] = {0x40086000,
                                            0x3c090100,
                                            0x01094025,
                                            0x40886000,
                                            0xc0,
                                            0x7cc1fcf8,
                                            encodings[i] | (rd << 11),
                                            0x7c3f44b8};
                uint8_t code[sizeof(program)];
                for (unsigned j = 0; j < sizeof(program) / sizeof(program[0]);
                     ++j)
                    for (unsigned b = 0; b < 4; ++b)
                        code[4 * j + b] =
                            program[j] >> (8 * (little ? b : 3 - b));
                OK(uc_mem_write(uc, 0x10000, code, sizeof(code)));
                uc_assert_err(UC_ERR_EXCEPTION,
                              uc_emu_start(uc, 0x10018, 0x1001c, 0, 1));
                uint32_t a = 0x00ff8001, b = 0x00017f02, state = 0x05204005;
                OK(uc_reg_write(uc, UC_MIPS_REG_A0, &a));
                OK(uc_reg_write(uc, UC_MIPS_REG_A1, &b));
                OK(uc_reg_write(uc, UC_MIPS_REG_A2, &state));
                OK(uc_emu_start(uc, 0x10000, 0x10000 + sizeof(code), 0, 0));
                uint32_t result = 0;
                OK(uc_reg_read(uc, UC_MIPS_REG_T0, &result));
                TEST_CHECK(result ==
                           ((state & 0xf0ffffff) | (predicates[i] << 24)));
                OK(uc_reg_read(uc, UC_MIPS_REG_0 + rd, &result));
                TEST_CHECK(result == (rd ? predicates[i] : 0));
                OK(uc_close(uc));
            }
        }
    }
}

/* These read their destination, too. With $zero they change nothing, as long
 * as the DSP is enabled. */
static void test_nanomips_dsp_zero_destination(void)
{
    static const struct {
        const char *name;
        uint32_t insn; /* rt is in bit 21, rs in bit 16 and sa in bit 11 */
        unsigned sa;
        uint32_t result; /* in rt = 0x12345678, from rs = 0x9abcdef0 */
    } rows[] = {
        {"precr_sra.ph.w", 0x200003cd, 4, 0x4567cdef},
        {"precr_sra_r.ph.w", 0x200007cd, 4, 0x4568cdef},
        {"append", 0x20000215, 8, 0x345678f0},
        {"append", 0x20000215, 0, 0x12345678},
    };
    const uint32_t address = 0x10000, a0 = 0x9abcdef0, a1 = 0x12345678;

    for (size_t i = 0; i < 4 * sizeof(rows) / sizeof(rows[0]); i++) {
        const bool enabled = i & 1;
        const unsigned rt = i & 2 ? 5 : 0;
        const uint32_t word =
            rows[i / 4].insn | rt << 21 | 4 << 16 | rows[i / 4].sa << 11;
        const uint8_t code[] = {word >> 16, word >> 24, word, word >> 8};
        const uint32_t expected = enabled && rt ? rows[i / 4].result : a1;
        uint32_t status, source, result, zero = 1, pc;
        uc_engine *uc;
        uc_err err;

        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_I7200));
        OK(uc_mem_map(uc, address, 4096, UC_PROT_ALL));
        OK(uc_mem_write(uc, address, code, sizeof(code)));
        OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
        status = (status & ~(1u << 24)) | (uint32_t)enabled << 24;
        OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &a0));
        OK(uc_reg_write(uc, UC_MIPS_REG_A1, &a1));
        err = uc_emu_start(uc, address, address + sizeof(code), 0, 0);
        OK(uc_reg_read(uc, UC_MIPS_REG_ZERO, &zero));
        OK(uc_reg_read(uc, UC_MIPS_REG_A0, &source));
        OK(uc_reg_read(uc, UC_MIPS_REG_A1, &result));
        OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
        TEST_CHECK(err == (enabled ? UC_ERR_OK : UC_ERR_EXCEPTION) &&
                   pc == address + (enabled ? 4 : 0) && zero == 0 &&
                   source == a0 && result == expected);
        TEST_MSG("%s, rt = $%u, DSP %s: %s at %+d, $zero %x, $a0 %x, $a1 %x, "
                 "not %x",
                 rows[i / 4].name, rt, enabled ? "on" : "off", uc_strerror(err),
                 (int)(pc - address), zero, source, result, expected);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_nanomips_dsp_zero_destination", test_nanomips_dsp_zero_destination},
    {"test_mips_dspr2_compare_control", test_mips_dspr2_compare_control},
    {"test_mips_dsp_discarded_extraction", test_mips_dsp_discarded_extraction},
    {"test_mips_dsp_zero_effects", test_mips_dsp_zero_effects},
    {"test_mips_dsp_zero_still_requires_enabled_dsp",
     test_mips_dsp_zero_still_requires_enabled_dsp},
    {NULL, NULL}};
