/* Modified by NeverD contributors, 2026-12-30: packed register buffers. */
/* Modified by NeverD contributors, 2026-12-30: native register widths. */
/* Modified by NeverD contributors, 2026-12-24: a context restored from a
 * memory callback into a branch delay slot, and from a code callback in
 * one; the branch state code callbacks in a delay slot see and write;
 * MIPS-3D branch condition codes. */
#include "test_register_buffer.h"
#include "test_word.h"

const uint64_t code_start = 0x10000000;
const uint64_t code_len = 0x4000;

static void uc_common_setup(uc_engine **uc, uc_arch arch, uc_mode mode,
                            const char *code, uint64_t size)
{
    OK(uc_open(arch, mode, uc));
    OK(uc_mem_map(*uc, code_start, code_len, UC_PROT_ALL));
    OK(uc_mem_write(*uc, code_start, code, size));
}

static void test_mips_el_ori(void)
{
    uc_engine *uc;
    char code[] = "\x56\x34\x21\x34"; // ori $at, $at, 0x3456;
    int r_r1 = 0x6789;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN,
                    code, sizeof(code) - 1);
    OK(uc_reg_write(uc, UC_MIPS_REG_1, &r_r1));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_MIPS_REG_1, &r_r1));

    TEST_CHECK(r_r1 == 0x77df);

    OK(uc_close(uc));
}

static void test_mips_eb_ori(void)
{
    uc_engine *uc;
    char code[] = "\x34\x21\x34\x56"; // ori $at, $at, 0x3456;
    int r_r1 = 0x6789;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
                    code, sizeof(code) - 1);
    OK(uc_reg_write(uc, UC_MIPS_REG_1, &r_r1));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_MIPS_REG_1, &r_r1));

    TEST_CHECK(r_r1 == 0x77df);

    OK(uc_close(uc));
}

static void test_mips_stop_at_branch(void)
{
    uc_engine *uc;
    char code[] =
        "\x02\x00\x00\x08\x21\x10\x62\x00"; // j 0x8; addu $v0, $v1, $v0;
    int r_pc = 0x0;
    uint32_t v1 = 5;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN,
                    code, sizeof(code) - 1);

    OK(uc_reg_write(uc, UC_MIPS_REG_V1, &v1));
    // Execute one instruction with branch delay slot.
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 1));

    OK(uc_reg_read(uc, UC_MIPS_REG_PC, &r_pc));
    OK(uc_reg_read(uc, UC_MIPS_REG_V0, &v1));

    // Even if we just execute one instruction, the instruction in the
    // delay slot would also be executed.
    TEST_CHECK(r_pc == code_start + 0x8);
    TEST_CHECK(v1 == 0x5);

    OK(uc_close(uc));
}

static bool observe_data_tlb_fill(uc_engine *uc, uint64_t address,
                                  uc_mem_type type, uc_tlb_entry *entry,
                                  void *user_data)
{
    uint32_t *observed_pc = user_data;
    TEST_CHECK(type == UC_MEM_WRITE);
    OK(uc_reg_read(uc, UC_MIPS_REG_PC, observed_pc));
    entry->paddr = address;
    entry->perms = UC_PROT_READ | UC_PROT_WRITE;
    return true;
}

static void test_mips_store_in_delay_slot(void)
{
    const char code[] =
        "\x14\x80\x00\x04" // bnez  $a0, taken
        "\xac\xa6\x00\x00" // sw    $a2, 0($a1)
        "\x10\x00\x00\x05" // b     finish
        "\x24\x02\x00\x29" // addiu $v0, $zero, 41
        "\x00\x00\x00\x00" // nop
        "\x10\x00\x00\x02" // taken: b finish
        "\x24\x02\x00\x49" // addiu $v0, $zero, 73
        "\x00\x00\x00\x00"; // nop
    const uint32_t data = 0x20000000, value = 0x55555555;

    for (uint32_t taken = 0; taken < 2; ++taken) {
        uc_engine *uc;
        uc_hook hook;
        uint32_t result = 0, stored = 0, observed_pc = 0;
        uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
                        code, sizeof(code) - 1);
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_mem_map(uc, data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &taken));
        OK(uc_reg_write(uc, UC_MIPS_REG_A1, &data));
        OK(uc_reg_write(uc, UC_MIPS_REG_A2, &value));
        if (taken) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, observe_data_tlb_fill,
                           &observed_pc, data + 0x1000, data + 0x1fff));
        }

        // The first access to the data page fills the TLB in the delay slot.
        OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 16));
        OK(uc_reg_read(uc, UC_MIPS_REG_V0, &result));
        OK(uc_mem_read(uc, data, &stored, sizeof(stored)));
        TEST_CHECK(result == (taken ? 73u : 41u));
        TEST_CHECK(stored == value);
        TEST_CHECK(observed_pc == 0);
        OK(uc_close(uc));
    }
}

static void test_mips_tlb_callback_sees_store_pc(void)
{
    const char code[] =
        "\x24\x02\x00\x07"  // addiu $v0, $zero, 7
        "\xac\xa2\x00\x00"; // sw    $v0, 0($a1)
    const uint32_t data = 0x20000000;
    uint32_t observed_pc = 0;
    uc_hook hook;
    uc_engine *uc;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
                    code, sizeof(code) - 1);
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_mem_map(uc, data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_reg_write(uc, UC_MIPS_REG_A1, &data));
    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, observe_data_tlb_fill,
                   &observed_pc, data, data + 0xfff));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
    TEST_CHECK(observed_pc == code_start + 4);
    OK(uc_close(uc));
}

static void test_mips_stop_at_delay_slot(void)
{
    uc_engine *uc;
    char code[] =
        "\x02\x00\x00\x08\x00\x00\x00\x00\x00\x00\x00\x00"; // j 0x8; nop;
    int r_pc = 0x0;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN,
                    code, sizeof(code) - 1);

    // Stop at the delay slot by design.
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));

    OK(uc_reg_read(uc, UC_MIPS_REG_PC, &r_pc));

    // The branch instruction isn't committed and the PC is not updated.
    // Users is responsible to restart emulation at the branch instruction.
    TEST_CHECK(r_pc == code_start);

    OK(uc_close(uc));
}

static void test_mips_stop_delay_slot_from_qiling(void)
{
    uc_engine *uc;
    // 24 06 00 03          addiu                $a2, $zero, 3
    // 10 a6 00 79          beq                  $a1, $a2, 0x1e8
    // 30 42 00 fc          andi                 $v0, $v0, 0xfc
    // 10 40 00 32          beqz                 $v0, 0x47c8c90
    // 24 ab ff da          addiu                $t3, $a1, -0x26
    // 2d 62 00 02          sltiu                $v0, $t3, 2
    // 10 40 00 32          beqz                 $v0, 0x47c8c9c
    // 00 00 00 00          nop
    char code[] =
        "\x24\x06\x00\x03\x10\xa6\x00\x79\x30\x42\x00\xfc\x10\x40\x00\x32\x24"
        "\xab\xff\xda\x2d\x62\x00\x02\x10\x40\x00\x32\x00\x00\x00\x00";
    uint32_t r_pc = 0x0;
    uint32_t r_v0 = 0xff;
    uint32_t r_a1 = 0x3;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
                    code, sizeof(code) - 1);
    OK(uc_reg_write(uc, UC_MIPS_REG_V0, &r_v0));
    OK(uc_reg_write(uc, UC_MIPS_REG_A1, &r_a1));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) + 16, 0, 2));

    OK(uc_reg_read(uc, UC_MIPS_REG_PC, &r_pc));
    OK(uc_reg_read(uc, UC_MIPS_REG_V0, &r_v0));
    TEST_CHECK(r_pc == code_start + 4 + 0x1e8);
    TEST_CHECK(r_v0 == 0xfc);

    OK(uc_close(uc));
}

static void test_mips_lwx_exception_issue_1314(void)
{
    uc_engine *uc;
    char code[] = "\x0a\xc8\x79\x7e"; // lwx $t9, $t9($s3)
    int reg;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN,
                    code, sizeof(code) - 1);
    OK(uc_mem_map(uc, 0x10000, 0x4000, UC_PROT_ALL));

    // Enable DSP
    // https://s3-eu-west-1.amazonaws.com/downloads-mips/documents/MD00090-2B-MIPS32PRA-AFP-06.02.pdf
    OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &reg));
    reg |= (1 << 24);
    OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &reg));

    reg = 0;
    OK(uc_reg_write(uc, UC_MIPS_REG_1, &reg));
    OK(uc_reg_write(uc, UC_MIPS_REG_T9, &reg));
    reg = LEINT32(0xdeadbeef);
    OK(uc_mem_write(uc, 0x10000, &reg, 4));
    reg = 0x10000;
    OK(uc_reg_write(uc, UC_MIPS_REG_S3, &reg));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_MIPS_REG_T9, &reg));

    TEST_CHECK(reg == 0xdeadbeef);

    OK(uc_close(uc));
}

static void test_mips_mips16(void)
{
    uc_engine *uc;
    char code[] = "\xC4\x6B\x49\xE3"; // li $v1, 0xC4;  addu $v0, $v1, $v0
    int r_v0 = 0x6789;
    int mips16_lowbit = 1;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN,
                    code, sizeof(code) - 1);
    OK(uc_reg_write(uc, UC_MIPS_REG_V0, &r_v0));

    OK(uc_emu_start(uc, code_start | mips16_lowbit,
                    code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_MIPS_REG_V0, &r_v0));

    TEST_CHECK(r_v0 == 0x684D);

    OK(uc_close(uc));
}

static void test_mips_mips_fpr(void)
{
    uc_engine *uc;
    uint64_t r_f1;
    // ks.asm("li $t1, 0x42f6e979;mtc1 $t1, $f1")
    const char code[] = "\xf6\x42\x09\x3c\x79\xe9\x29\x35\x00\x08\x89\x44";
    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32, code, sizeof(code) - 1);

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_MIPS_REG_F1, (void *)&r_f1));

    TEST_CHECK(r_f1 = 0x42f6e979);

    OK(uc_close(uc));
}

static void test_mips_simple_coredump_2134(void)
{
    uc_engine *uc;
    const char code[] = "\x25\xc8\x80\x03\x25\x78\xe0\x03\x09\xf8\x20\x03\x10\x00\x18\x24";
    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32, code, sizeof(code) - 1);

    uc_assert_err(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0), UC_ERR_FETCH_UNMAPPED);

    OK(uc_close(uc));
}

static void test_mips_simple_coredump_2137(void)
{
    uc_engine *uc;
    const char code[] = "\x1c\x00\x40\x54\xe8\x00\xc4\xaf";
    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32, code, sizeof(code) - 1);

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_close(uc));
}

static void test_mips_dsp_maq_full_accumulator(void)
{
    static const struct {
        uint32_t hi, lo, a, b, result_hi, result_lo, flag;
    } cases[] = {
        {0x80000000, 0x80000000, 0x80008000, 0x80008000, UINT32_MAX, 0x80000000,
         1},
        {0x40000000, 0x00000000, 0, 0, 0, 0x7fffffff, 1},
        {0xc0000000, 0x00000000, 0, 0, UINT32_MAX, 0x80000000, 1},
        {0, 0x7fffffff, 0, 0, 0, 0x7fffffff, 0},
        {UINT32_MAX, 0x80000000, 0, 0, UINT32_MAX, 0x80000000, 0},
        {UINT32_MAX, 0xffffffff, 0x00010001, 0x00010001, 0, 1, 0},
        {0x7fffffff, 0xffffffff, 0x00010001, 0x00010001, UINT32_MAX, 0x80000000,
         1},
    };
    for (unsigned big = 0; big < 2; ++big) {
        for (unsigned right = 0; right < 2; ++right) {
            uc_engine *uc;
            OK(uc_open(UC_ARCH_MIPS,
                       UC_MODE_MIPS32 |
                           (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN),
                       &uc));
            OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_74KF));
            OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
            // Enable DSP, clear DSPControl, write AC2, execute MAQ_SA and read
            // AC2/OUTFLAG.
            const uint32_t ops[] = {
                0x40086000, 0x3c090100, 0x01094025,
                0x40886000, 0xc0,       0x7c01fcf8,
                0x00801011, 0x00a01013, 0x7cc71430 | (right << 7),
                0x00401010, 0x00401812, 0x7c3f44b8};
            uint8_t code[sizeof(ops)];
            for (unsigned j = 0; j < sizeof(ops) / sizeof(ops[0]); ++j)
                for (unsigned k = 0; k < 4; ++k)
                    code[4 * j + k] = ops[j] >> (8 * (big ? 3 - k : k));
            OK(uc_mem_write(uc, code_start, code, sizeof(code)));
            for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k) {
                uint32_t hi = 0, lo = 0, flags = 0;
                OK(uc_reg_write(uc, UC_MIPS_REG_A0, &cases[k].hi));
                OK(uc_reg_write(uc, UC_MIPS_REG_A1, &cases[k].lo));
                OK(uc_reg_write(uc, UC_MIPS_REG_A2, &cases[k].a));
                OK(uc_reg_write(uc, UC_MIPS_REG_A3, &cases[k].b));
                OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0,
                                0));
                OK(uc_reg_read(uc, UC_MIPS_REG_V0, &hi));
                OK(uc_reg_read(uc, UC_MIPS_REG_V1, &lo));
                OK(uc_reg_read(uc, UC_MIPS_REG_T0, &flags));
                TEST_CHECK(hi == cases[k].result_hi);
                TEST_CHECK(lo == cases[k].result_lo);
                TEST_CHECK(flags == (cases[k].flag << 18));
            }
            OK(uc_close(uc));
        }
    }
}

static void test_micromips_r6_lsa_align_encodings(void)
{
    static const struct {
        int mode, cpu;
        bool r6;
    } profiles[] = {
        {UC_MODE_MIPS32, UC_CPU_MIPS32_MIPS32R6_GENERIC, true},
        {UC_MODE_MIPS64, UC_CPU_MIPS64_MICROMIPS64R6_GENERIC, true},
        {UC_MODE_MIPS32, UC_CPU_MIPS32_M14KC, false},
        {UC_MODE_MIPS64, UC_CPU_MIPS64_MICROMIPS64R2_GENERIC, false},
    };
    // Both forms read and write v0, with a shift field of 1.
    static const struct {
        uint32_t word, result;
    } forms[] = {
        {0x0042120f, 0x050a0f14}, // LSA shifts by two, then adds.
        {0x0042121f, 0x02030401}, // ALIGN selects a one-byte offset.
    };
    const uint32_t initial = 0x01020304;

    for (unsigned p = 0; p < sizeof(profiles) / sizeof(profiles[0]); ++p) {
        bool wide = profiles[p].mode == UC_MODE_MIPS64;
        for (unsigned big = 0; big < 2; ++big) {
            uc_engine *uc;
            OK(uc_open(UC_ARCH_MIPS, profiles[p].mode |
                       (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
            OK(uc_ctl_set_cpu_model(uc, profiles[p].cpu));
            OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
            for (unsigned i = 0; i < sizeof(forms) / sizeof(forms[0]); ++i) {
                for (unsigned reserved = 0; reserved < 8; ++reserved) {
                    uint64_t pc = code_start + 4 * (8 * i + reserved);
                    uint32_t word = forms[i].word | (reserved << 6);
                    uint32_t code = big ? BEINT32(word) :
                        LEINT32((word << 16) | (word >> 16));
                    uint32_t v32 = initial;
                    uint64_t v64 = initial;
                    void *v0 = wide ? (void *)&v64 : (void *)&v32;
                    bool valid = profiles[p].r6 && reserved == 0;
                    OK(uc_mem_write(uc, pc, &code, sizeof(code)));
                    OK(uc_reg_write(uc, UC_MIPS_REG_V0, v0));
                    uc_err err = uc_emu_start(uc, pc | 1, pc + 4, 0, 1);
                    TEST_CHECK(err == (valid ? UC_ERR_OK : UC_ERR_EXCEPTION));
                    OK(uc_reg_read(uc, UC_MIPS_REG_V0, v0));
                    TEST_CHECK((wide ? v64 : v32) ==
                               (valid ? forms[i].result : initial));
                }
            }
            OK(uc_close(uc));
        }
    }
}

static void test_micromips64r6_generic(void)
{
    // Physical halfword order is independent of host and target byte order.
    // These execute directly in the microMIPS translator, without conversion
    // into classic opcodes by the caller.
    const uint32_t words[] = {0x54c41130, 0xbc440000, 0xb8440008, 0x41020003};
    for (unsigned big = 0; big < 2; ++big) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 |
                       (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS64_MICROMIPS64R6_GENERIC));
        OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
        uint64_t status = 0;
        OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
        status |= 0x24000000; // CU1 and FR
        OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
        uint8_t code[sizeof(words)];
        for (unsigned j = 0; j < sizeof(words) / sizeof(words[0]); ++j)
            for (unsigned k = 0; k < 4; ++k) {
                unsigned half = words[j] >> (k < 2 ? 16 : 0);
                code[j * 4 + k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
        OK(uc_mem_write(uc, code_start, code, sizeof(code)));
        uint64_t a = 0x3ff4000000000000ull, b = 0xbff8000000000000ull;
        uint64_t actual = 0;
        uint32_t csr = 0xc0000;
        OK(uc_reg_write(uc, UC_MIPS_REG_F4, &a));
        OK(uc_reg_write(uc, UC_MIPS_REG_F6, &b));
        OK(uc_reg_write(uc, UC_MIPS_REG_FCSR, &csr));
        OK(uc_emu_start(uc, code_start | 1, code_start + 4, 0, 1));
        OK(uc_reg_read(uc, UC_MIPS_REG_F2, &actual));
        TEST_CHECK(actual == 0xbfd0000000000000ull); // 1.25 - 1.5
        OK(uc_reg_read(uc, UC_MIPS_REG_FCSR, &csr));
        TEST_CHECK(csr == 0xc0000);

        uint64_t address = code_start + 256;
        const uint8_t data[] = {0x81, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
        uint8_t copied[8] = {0};
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &address));
        OK(uc_mem_write(uc, address, data, sizeof(data)));
        OK(uc_emu_start(uc, (code_start + 4) | 1, code_start + 12, 0, 2));
        OK(uc_mem_read(uc, address + 8, copied, sizeof(copied)));
        TEST_CHECK(memcmp(copied, data, sizeof(data)) == 0);
        for (unsigned odd = 0; odd < 2; ++odd) {
            uint64_t fp = odd, pc = 0;
            OK(uc_reg_write(uc, UC_MIPS_REG_F2, &fp));
            OK(uc_emu_start(uc, (code_start + 12) | 1, code_start + 64, 0, 1));
            OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
            TEST_CHECK((pc & ~1ull) == code_start + (odd ? 16 : 22));
        }
        OK(uc_close(uc));
    }
}

static void test_micromips64r6_doublewords(void)
{
    const struct {
        uint32_t word;
        uint64_t a, b, expected;
        int result;
    } cases[] = {
        {0x58a41110, 0x100000001ull, 3, 0x100000004ull, UC_MIPS_REG_V0}, // dadd
        {0x58a41190, 0x100000001ull, 3, 0xfffffffeull, UC_MIPS_REG_V0},  // dsub
        {0x58a41018, 0x100000001ull, 3, 0x300000003ull, UC_MIPS_REG_V0},
        {0x58a41058, (uint64_t)-3, 3, UINT64_MAX, UC_MIPS_REG_V0},
        {0x58a410d8, UINT64_MAX, 2, 1, UC_MIPS_REG_V0},
        {0x58a41118, (uint64_t)-55, 3, (uint64_t)-18, UC_MIPS_REG_V0},
        {0x58a41158, (uint64_t)-55, 3, UINT64_MAX, UC_MIPS_REG_V0},
        {0x584449ec, 0x81fedcba98765432ull, 0, 0xa8, UC_MIPS_REG_V0}, // dext 7,10
        {0x58441924, 0x81fedcba98765432ull, 0, 0xba9876543ull, UC_MIPS_REG_V0}, // dextm 4,36
        {0x584460d4, 0x81fedcba98765432ull, 0, 0x1b97, UC_MIPS_REG_V0}, // dextu 35,13
        {0x58445b3c, 0x100000001ull, 3, 31, UC_MIPS_REG_V0},
        {0x58447b3c, 0x0123456789abcdefull, 3, 0x23016745ab89efcdull, UC_MIPS_REG_V0},
        {0x5844fb3c, 0x0123456789abcdefull, 3, 0xcdef89ab45670123ull, UC_MIPS_REG_V0},
        {0x58448000, 0x81fedcba98765432ull, 16, 0xdcba987654320000ull, UC_MIPS_REG_V0}, // dsll
        {0x58440840, 0x81fedcba98765432ull, 1, 0x40ff6e5d4c3b2a19ull, UC_MIPS_REG_V0}, // dsrl
        {0x58447880, 0x81fedcba98765432ull, 15, 0xffff03fdb97530ecull, UC_MIPS_REG_V0}, // dsra
        {0x584448c0, 0x81fedcba98765432ull, 9, 0x1940ff6e5d4c3b2aull, UC_MIPS_REG_V0}, // drotr
        {0x58444008, 0x81fedcba98765432ull, 8, 0x7654320000000000ull, UC_MIPS_REG_V0}, // dsll32
        {0x58447848, 0x81fedcba98765432ull, 15, 0x00000000000103fdull, UC_MIPS_REG_V0}, // dsrl32
        {0x5844b8c8, 0x81fedcba98765432ull, 23, 0xfdb97530eca86503ull, UC_MIPS_REG_V0}, // drotr32
        {0x58851010, 0x81fedcba98765432ull, 67, 0x0ff6e5d4c3b2a190ull, UC_MIPS_REG_V0}, // dsllv
        {0x58851050, 0x81fedcba98765432ull, 35, 0x00000000103fdb97ull, UC_MIPS_REG_V0}, // dsrlv
        {0x58851090, 0x81fedcba98765432ull, 47, 0xffffffffffff03fdull, UC_MIPS_REG_V0}, // dsrav
        {0x588510d0, 0x81fedcba98765432ull, 63, 0x03fdb97530eca865ull, UC_MIPS_REG_V0}, // drotrv
        {0x4224fffc, 0x123456789abcdef0ull, 3, 0x123456749abcdef0ull, UC_MIPS_REG_A0},
        {0x4204fffc, 0x123456789abcdef0ull, 3, 0x123056789abcdef0ull, UC_MIPS_REG_A0},
        {0x5c44fff8, 0x100000001ull, 3, 0xfffffff9ull, UC_MIPS_REG_V0},
    };
    for (unsigned big = 0; big < 2; ++big) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 |
                       (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS64_MICROMIPS64R6_GENERIC));
        OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
        for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            uint8_t code[4];
            for (unsigned k = 0; k < 4; ++k) {
                unsigned half = cases[i].word >> (k < 2 ? 16 : 0);
                code[k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
            OK(uc_mem_write(uc, code_start + 4 * i, code, 4));
        }
        for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            uint64_t actual = 0, pc = 0;
            OK(uc_reg_write(uc, UC_MIPS_REG_A0, &cases[i].a));
            OK(uc_reg_write(uc, UC_MIPS_REG_A1, &cases[i].b));
            OK(uc_emu_start(uc, (code_start + 4 * i) | 1,
                            code_start + 4096, 0, 1));
            OK(uc_reg_read(uc, cases[i].result, &actual));
            TEST_CHECK(actual == cases[i].expected);
            OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
            TEST_CHECK(pc == code_start + 4 * (i + 1));
        }
        // LD/SD consume raw target-order memory, with no host integer cast.
        const uint32_t memory_words[] = {0xdc440010, 0xd8440018, 0x5800003f};
        uint8_t code[sizeof(memory_words)];
        for (unsigned j = 0; j < 3; ++j)
            for (unsigned k = 0; k < 4; ++k) {
                unsigned half = memory_words[j] >> (k < 2 ? 16 : 0);
                code[j * 4 + k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
        const uint8_t data[] = {0x81, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
        uint8_t actual[8] = {0};
        uint64_t address = code_start + 512;
        OK(uc_mem_write(uc, code_start + 128, code, sizeof(code)));
        OK(uc_mem_write(uc, address + 16, data, sizeof(data)));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &address));
        OK(uc_emu_start(uc, (code_start + 128) | 1, code_start + 136, 0, 2));
        OK(uc_mem_read(uc, address + 24, actual, sizeof(actual)));
        TEST_CHECK(memcmp(data, actual, sizeof(data)) == 0);
        TEST_CHECK(uc_emu_start(uc, (code_start + 136) | 1,
                               code_start + 140, 0, 1) == UC_ERR_EXCEPTION);
        OK(uc_close(uc));
    }
}

static void test_micromips64r6_bitfield_insert(void)
{
    const struct {
        uint32_t word;
        uint64_t value;
    } cases[] = {
        {0x5844b9cc, 0x55aa55aa55e6f7aaull}, // dins 7,17
        {0x584471c4, 0x55aa33c4d5e6f7aaull}, // dinsm 7,40
        {0x5844b9f4, 0x55e6f7aa55aa55aaull}, // dinsu 39,17
        {0x5844f804, 0x8123456789abcdefull},  // dinsm 0,64
        {0x5844fff4, 0xd5aa55aa55aa55aaull}, // dinsu 63,1
        {0x584407c4, 0x55aa55abd5aa55aaull}, // dinsm 31,2
    };
    const uint32_t ambiguous[] = {
        0x58444084, 0x58443904, 0x58440304, 0x58442d04, 0x58443704,
    };
    unsigned valid = sizeof(cases) / sizeof(cases[0]);
    for (unsigned big = 0; big < 2; ++big) {
        uc_engine *uc;
        uint64_t source = 0x8123456789abcdefull;
        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 |
                       (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS64_MICROMIPS64R6_GENERIC));
        OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &source));
        for (unsigned i = 0; i < valid + sizeof(ambiguous) / sizeof(ambiguous[0]); ++i) {
            uint64_t pc = code_start + 4 * i;
            uint64_t dest = 0x55aa55aa55aa55aaull;
            uint32_t word = i < valid ? cases[i].word : ambiguous[i - valid];
            uint8_t code[4];
            for (unsigned k = 0; k < 4; ++k) {
                unsigned half = word >> (k < 2 ? 16 : 0);
                code[k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
            OK(uc_mem_write(uc, pc, code, sizeof(code)));
            OK(uc_reg_write(uc, UC_MIPS_REG_V0, &dest));
            uc_err err = uc_emu_start(uc, pc | 1, pc + 4, 0, 1);
            TEST_CHECK(err == (i < valid ? UC_ERR_OK : UC_ERR_EXCEPTION));
            OK(uc_reg_read(uc, UC_MIPS_REG_V0, &dest));
            TEST_CHECK(dest == (i < valid ? cases[i].value : 0x55aa55aa55aa55aaull));
        }
        OK(uc_close(uc));
    }
}

// Both R6 encodings share the PCREL minor, including the 64-bit loads.
static void test_mips64r6_pcrel(void)
{
    const uint64_t base = UINT64_C(0x100200000), data = base + 0x200;
    const uint64_t value = UINT64_C(0x8765432187654321);
    const unsigned minors[] = {0, 8, 16, 24, 30, 31, 28, 29};
    for (unsigned micro = 0; micro < 2; ++micro) {
        for (unsigned big = 0; big < 2; ++big) {
            uc_engine *uc;
            uint64_t status = 0;
            uint8_t bytes[8];
            OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 |
                       (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
            OK(uc_ctl_set_cpu_model(uc, micro ? UC_CPU_MIPS64_MICROMIPS64R6_GENERIC
                                              : UC_CPU_MIPS64_I6400));
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
            status |= 0x80; // KX enables 64-bit virtual addresses.
            OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
            OK(uc_mem_map(uc, base, 4096, UC_PROT_ALL));
            for (unsigned k = 0; k < 8; ++k)
                bytes[k] = value >> (8 * (big ? 7 - k : k));
            OK(uc_mem_write(uc, data, bytes, 8));
            for (unsigned i = 0; i < sizeof(minors) / sizeof(minors[0]); ++i) {
                uint64_t pc = base + 0x400 + 8 * i + 2 * micro;
                uint64_t expected = 0, observed = 0;
                uint32_t word = (micro ? 0x78400000u : 0xec400000u) |
                                (minors[i] << 16);
                switch (minors[i]) {
                case 0: // ADDIUPC
                    word |= 0x7ffff;
                    expected = (pc & ~UINT64_C(3)) - 4;
                    break;
                case 8: // LWPC
                case 16: // LWUPC
                    word |= ((data - (pc & ~UINT64_C(3))) >> 2) & 0x7ffff;
                    expected = minors[i] == 8 ? UINT64_C(0xffffffff87654321)
                                              : UINT64_C(0x87654321);
                    break;
                case 24: // LDPC
                    word |= ((data - (pc & ~UINT64_C(7))) >> 3) & 0x3ffff;
                    expected = value;
                    break;
                case 30: // AUIPC
                case 31: // ALUIPC
                    word |= 0xffff;
                    expected = pc - 65536;
                    if (minors[i] == 31)
                        expected &= ~UINT64_C(0xffff);
                    break;
                }
                for (unsigned k = 0; k < 4; ++k) {
                    unsigned byte = big ? 3 - k : k;
                    if (micro && !big)
                        byte ^= 2; // first halfword contains the major opcode
                    bytes[k] = word >> (8 * byte);
                }
                OK(uc_mem_write(uc, pc, bytes, 4));
                uc_err error = uc_emu_start(uc, pc | micro, pc + 4, 0, 1);
                if (minors[i] == 28 || minors[i] == 29) {
                    TEST_CHECK(error == UC_ERR_EXCEPTION);
                } else {
                    OK(error);
                    OK(uc_reg_read(uc, UC_MIPS_REG_V0, &observed));
                    TEST_CHECK(observed == expected);
                    TEST_MSG("micro=%u big=%u minor=%u", micro, big, minors[i]);
                }
            }
            OK(uc_close(uc));
        }
    }
}

// R6 shortens LLD/SCD to nine displacement bits. LWU keeps twelve.
static void test_micromips64r6_pool32c_offsets(void)
{
    const uint32_t words[] = {
        0x6044e400, // lwu $v0,1024($a0)
        0x6044ef00, // lwu $v0,-256($a0)
        0x604471f8, // lld $v0,-8($a0)
        0x6064f1f8, // scd $v1,-8($a0)
        0x60447200, // reserved LLD bits 11:9
        0x6064f200, // reserved SCD bits 11:9
        0x58440088, // unresolved R6 DSRA32
        0x58a41110, // trapping DADD $v0,$a0,$a1
        0x58a40190, // trapping DSUB $zero,$a0,$a1
    };
    for (unsigned big = 0; big < 2; ++big) {
        uc_engine *uc;
        uint8_t code[sizeof(words)];
        uint64_t base = code_start + 2048, value = 0;
        const uint64_t replacement = 0x0123456789abcdefull;
        uint8_t data[8];
        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 |
                       (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS64_MICROMIPS64R6_GENERIC));
        OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
        for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
            for (unsigned k = 0; k < 4; ++k) {
                unsigned half = words[i] >> (k < 2 ? 16 : 0);
                code[i * 4 + k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
        }
        OK(uc_mem_write(uc, code_start, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &base));
        memset(data, 0x81, 4);
        OK(uc_mem_write(uc, base + 1024, data, 4));
        memset(data, 0xce, 4);
        OK(uc_mem_write(uc, base - 256, data, 4));
        for (unsigned i = 0; i < 2; ++i) {
            uint64_t pc = code_start + 4 * i;
            OK(uc_emu_start(uc, pc | 1, pc + 4, 0, 1));
            OK(uc_reg_read(uc, UC_MIPS_REG_V0, &value));
            TEST_CHECK(value == (i ? 0xcecececeull : 0x81818181ull));
        }
        memset(data, 0x91, 8);
        OK(uc_mem_write(uc, base - 8, data, sizeof(data)));
        OK(uc_reg_write(uc, UC_MIPS_REG_V1, &replacement));
        OK(uc_emu_start(uc, (code_start + 8) | 1, code_start + 16, 0, 2));
        OK(uc_reg_read(uc, UC_MIPS_REG_V0, &value));
        TEST_CHECK(value == 0x9191919191919191ull);
        OK(uc_reg_read(uc, UC_MIPS_REG_V1, &value));
        TEST_CHECK(value == 1);
        OK(uc_mem_read(uc, base - 8, data, sizeof(data)));
        for (unsigned k = 0; k < sizeof(data); ++k)
            TEST_CHECK(data[k] == (uint8_t)(replacement >> (8 * (big ? 7-k : k))));
        for (unsigned i = 4; i < sizeof(words) / sizeof(words[0]); ++i) {
            uint64_t pc = code_start + 4 * i;
            if (i >= 7) {
                uint64_t a = i == 7 ? INT64_MAX : (uint64_t)INT64_MIN;
                uint64_t b = 1;
                OK(uc_reg_write(uc, UC_MIPS_REG_A0, &a));
                OK(uc_reg_write(uc, UC_MIPS_REG_A1, &b));
            }
            TEST_CHECK(uc_emu_start(uc, pc | 1, pc + 4, 0, 1) == UC_ERR_EXCEPTION);
        }
        OK(uc_close(uc));
    }
}

static bool map_mips_linked_page(uc_engine *uc, uint64_t addr,
                                 uc_mem_type type, uc_tlb_entry *entry,
                                 void *user_data)
{
    entry->paddr = *(const uint64_t *)user_data;
    entry->perms = UC_PROT_READ | UC_PROT_WRITE;
    return true;
}

// A linked load must reserve the physical address from the selected TLB.
static void test_mips64_linked_virtual_mapping(void)
{
    const uint64_t vaddr = 0x100090018ull;
    uint64_t phys_page = 0x230012000ull;
    const uint8_t be[] = {0x60, 0x44, 0x70, 0x00, // lld $v0,0($a0)
                          0x60, 0x64, 0xf0, 0x00, // scd $v1,0($a0)
                          0x40, 0x26, 0x88, 0x00}; // classic dmfc0 $a2,$17
    const uint8_t le[] = {0x44, 0x60, 0x00, 0x70,
                          0x64, 0x60, 0x00, 0xf0,
                          0x00, 0x88, 0x26, 0x40};
    for (unsigned big = 0; big < 2; ++big) {
        uc_engine *uc;
        uc_hook hook;
        uint64_t pc = code_start, status, actual = 0;
        const uint64_t value = 0xababababababababull;
        const uint64_t replacement = 0x8181818181818181ull;
        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 |
                   (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS64_MICROMIPS64R6_GENERIC));
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
        status |= 1u << 7; // KX, for 64-bit kernel virtual addresses
        OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
        OK(uc_mem_map(uc, pc, 4096, UC_PROT_ALL));
        OK(uc_mem_write(uc, pc, big ? be : le, sizeof(be)));
        OK(uc_mem_map(uc, phys_page, 4096, UC_PROT_ALL));
        OK(uc_mem_write(uc, phys_page + 0x18, &value, sizeof(value)));
        OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, map_mips_linked_page,
                       &phys_page, vaddr - 0x18, vaddr - 0x18 + 4095));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &vaddr));
        OK(uc_reg_write(uc, UC_MIPS_REG_V1, &replacement));
        OK(uc_emu_start(uc, pc | 1, pc + 8, 0, 2));
        OK(uc_reg_read(uc, UC_MIPS_REG_V0, &actual));
        TEST_CHECK(actual == value);
        OK(uc_reg_read(uc, UC_MIPS_REG_V1, &actual));
        TEST_CHECK(actual == 1);
        OK(uc_mem_read(uc, phys_page + 0x18, &actual, sizeof(actual)));
        TEST_CHECK(actual == replacement);
        OK(uc_emu_start(uc, pc + 8, pc + 12, 0, 1));
        OK(uc_reg_read(uc, UC_MIPS_REG_A2, &actual));
        TEST_CHECK(actual == phys_page + 0x18);
        OK(uc_close(uc));
    }
}

static void test_micromips_multiple_words(void)
{
    // microMIPS32 Vol. II r5.03 LWM/SWM: each element occupies four bytes;
    // loads sign-extend words on a 64-bit CPU. Test bytes independently of
    // the reciprocal load/store so a shared width defect cannot cancel out.
    const unsigned registers[] = {16, 17, 18, 19, 20, 21, 22, 23, 30, 31};
    for (unsigned wide = 0; wide < 2; ++wide) {
        for (unsigned big = 0; big < 2; ++big) {
            uc_engine *uc;
            OK(uc_open(UC_ARCH_MIPS, (wide ? UC_MODE_MIPS64 : UC_MODE_MIPS32) |
                           (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
            OK(uc_ctl_set_cpu_model(uc, wide ? UC_CPU_MIPS64_MICROMIPS64R2_GENERIC
                                            : UC_CPU_MIPS32_MICROMIPS32R2_GENERIC));
            OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
            OK(uc_mem_map(uc, 0x20000, 4096, UC_PROT_ALL));
            uint64_t sp = 0x20000;
            write_word(uc, UC_MIPS_REG_SP, sp, wide);
            unsigned site = 0;
            for (unsigned compact = 0; compact < 2; ++compact) {
                for (unsigned count = 0; count <= (compact ? 4 : 9); ++count) {
                    for (unsigned ra = 0; ra < 2; ++ra) {
                        if ((!count && !ra) || (compact && (!ra || !count)))
                            continue;
                        const unsigned offset = compact ? 60 : 144;
                        const unsigned size = compact ? 2 : 4;
                        const uint32_t store = compact ? 0x454f | ((count - 1) << 4)
                            : 0x201dd000 | ((count | (ra << 4)) << 21) | offset;
                        const uint32_t load = compact ? store - 0x40 : store - 0x8000;
                        uint8_t code[8];
                        for (unsigned inst = 0; inst < 2; ++inst) {
                            const uint32_t word = inst ? load : store;
                            for (unsigned k = 0; k < size; ++k) {
                                const unsigned half = word >> (size == 4 && k < 2 ? 16 : 0);
                                code[inst * size + k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
                            }
                        }
                        const uint64_t pc = code_start + site;
                        site += sizeof(code);
                        OK(uc_mem_write(uc, pc, code, size * 2));
                        uint64_t values[10];
                        uint8_t expected[256], actual[256];
                        memset(expected, 0xa5, sizeof(expected));
                        OK(uc_mem_write(uc, sp, expected, sizeof(expected)));
                        for (unsigned i = 0; i < 10; ++i) {
                            const uint32_t word = 0x87654321u ^ (0x12345678u * i);
                            values[i] = 0xabcdef1200000000ull | word;
                            write_word(uc, UC_MIPS_REG_0 + registers[i],
                                       values[i], wide);
                            if (i < count || (i == 9 && ra)) {
                                const unsigned pos = offset + 4 * (i == 9 ? count : i);
                                for (unsigned k = 0; k < 4; ++k)
                                    expected[pos + k] = word >> (8 * (big ? 3 - k : k));
                            }
                        }
                        OK(uc_emu_start(uc, pc | 1, pc + size, 0, 1));
                        OK(uc_mem_read(uc, sp, actual, sizeof(actual)));
                        TEST_CHECK(memcmp(actual, expected, sizeof(actual)) == 0);
                        for (unsigned i = 0; i < 10; ++i) {
                            write_word(uc, UC_MIPS_REG_0 + registers[i],
                                       0, wide);
                        }
                        OK(uc_emu_start(uc, (pc + size) | 1, pc + 2 * size, 0, 1));
                        for (unsigned i = 0; i < 10; ++i) {
                            uint64_t value =
                                read_word(uc, UC_MIPS_REG_0 + registers[i]);
                            uint64_t wanted = i < count || (i == 9 && ra)
                                ? (uint64_t)(int64_t)(int32_t)values[i] : 0;
                            if (!wide)
                                wanted = (uint32_t)wanted;
                            TEST_CHECK(value == wanted);
                        }
                    }
                }
            }
            OK(uc_close(uc));
        }
    }
}

static void test_micromips_legacy_fpu(void)
{
    // Literal microMIPS instructions, in fetch-halfword order, run directly
    // through the micro decoder. No caller translates them to classic COP1.
    const struct {
        uint32_t word;
        uint64_t a, b, c, expected;
        bool full_register;
    } cases[] = {
        {0x54c41030, 0x3fa00000, 0xbfc00000, 0, 0xbe800000, false}, // add.s
        {0x54c41130, 0x3ff4000000000000ull, 0xbff8000000000000ull,
         0, 0xbfd0000000000000ull, true}, // add.d
        {0x54c41230, 0x3f8000003fa00000ull, 0x40000000bfc00000ull,
         0, 0x40400000be800000ull, true}, // add.ps
        {0x54c41201, 0x3fa00000, 0xbfc00000, 0x40800000,
         0x40080000, false}, // madd.s f2,f8,f4,f6: 4 + 1.25 * -1.5
    };
    for (unsigned wide = 0; wide < 2; ++wide) {
        for (unsigned big = 0; big < 2; ++big) {
            uc_engine *uc;
            OK(uc_open(UC_ARCH_MIPS, (wide ? UC_MODE_MIPS64 : UC_MODE_MIPS32) |
                           (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN),
                       &uc));
            OK(uc_ctl_set_cpu_model(uc, wide ? UC_CPU_MIPS64_MICROMIPS64R2_GENERIC
                                            : UC_CPU_MIPS32_MICROMIPS32R2_GENERIC));
            OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
            uint64_t status;
            status = read_word(uc, UC_MIPS_REG_CP0_STATUS);
            status |= 0x24000000; // CU1 and FR=1, legacy NAN/ABS mode
            write_word(uc, UC_MIPS_REG_CP0_STATUS, status, wide);
            for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
                uint8_t bytes[4];
                for (unsigned k = 0; k < 4; ++k) {
                    unsigned half = cases[i].word >> (k < 2 ? 16 : 0);
                    bytes[k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
                }
                OK(uc_mem_write(uc, code_start + 4 * i, bytes, sizeof(bytes)));
                uint64_t actual = 0;
                uint32_t csr = 0;
                OK(uc_reg_write(uc, UC_MIPS_REG_F4, &cases[i].a));
                OK(uc_reg_write(uc, UC_MIPS_REG_F6, &cases[i].b));
                OK(uc_reg_write(uc, UC_MIPS_REG_F8, &cases[i].c));
                OK(uc_reg_write(uc, UC_MIPS_REG_FCSR, &csr));
                OK(uc_emu_start(uc, (code_start + 4 * i) | 1,
                                code_start + 4 * (i + 1), 0, 1));
                OK(uc_reg_read(uc, UC_MIPS_REG_F2, &actual));
                TEST_CHECK((cases[i].full_register ? actual : (uint32_t)actual) ==
                           cases[i].expected);
                OK(uc_reg_read(uc, UC_MIPS_REG_FCSR, &csr));
                TEST_CHECK(csr == 0);
            }
            // FR=0 doubles span two architectural FPR words in either byte
            // order. The byte order affects fetch, not the register pairing.
            status &= ~0x04000000ull;
            write_word(uc, UC_MIPS_REG_CP0_STATUS, status, wide);
            uint64_t zero = 0, a_hi = 0x3ff40000, b_hi = 0xbff80000;
            uint64_t lo = 0, hi = 0;
            OK(uc_reg_write(uc, UC_MIPS_REG_F4, &zero));
            OK(uc_reg_write(uc, UC_MIPS_REG_F5, &a_hi));
            OK(uc_reg_write(uc, UC_MIPS_REG_F6, &zero));
            OK(uc_reg_write(uc, UC_MIPS_REG_F7, &b_hi));
            OK(uc_emu_start(uc, (code_start + 4) | 1, code_start + 8, 0, 1));
            OK(uc_reg_read(uc, UC_MIPS_REG_F2, &lo));
            OK(uc_reg_read(uc, UC_MIPS_REG_F3, &hi));
            TEST_CHECK((uint32_t)lo == 0);
            TEST_CHECK((uint32_t)hi == 0xbfd00000);

            // Legacy ABS signals Invalid for a signaling NaN and suppresses
            // the destination write when the exception is enabled.
            const uint32_t abs_word = 0x5444037b; // abs.s f2,f4
            uint8_t abs_bytes[4];
            for (unsigned k = 0; k < 4; ++k) {
                unsigned half = abs_word >> (k < 2 ? 16 : 0);
                abs_bytes[k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
            OK(uc_mem_write(uc, code_start + 32, abs_bytes, sizeof(abs_bytes)));
            uint64_t snan = 0x7fc00000, sentinel = 0x12345678, result = 0;
            uint32_t csr = 0x800;
            OK(uc_reg_write(uc, UC_MIPS_REG_F4, &snan));
            OK(uc_reg_write(uc, UC_MIPS_REG_F2, &sentinel));
            OK(uc_reg_write(uc, UC_MIPS_REG_FCSR, &csr));
            TEST_CHECK(uc_emu_start(uc, (code_start + 32) | 1,
                                   code_start + 36, 0, 1) == UC_ERR_EXCEPTION);
            OK(uc_reg_read(uc, UC_MIPS_REG_F2, &result));
            OK(uc_reg_read(uc, UC_MIPS_REG_FCSR, &csr));
            TEST_CHECK((uint32_t)result == sentinel);
            TEST_CHECK(csr & 0x10000);
            // Exposing a FPU does not bypass the guest coprocessor enable.
            csr = 0;
            OK(uc_reg_write(uc, UC_MIPS_REG_FCSR, &csr));
            OK(uc_reg_write(uc, UC_MIPS_REG_F4, &cases[0].a));
            OK(uc_reg_write(uc, UC_MIPS_REG_F6, &cases[0].b));
            status &= ~0x20000000ull;
            write_word(uc, UC_MIPS_REG_CP0_STATUS, status, wide);
            TEST_CHECK(uc_emu_start(uc, code_start | 1, code_start + 4, 0, 1) ==
                       UC_ERR_EXCEPTION);
            OK(uc_reg_read(uc, UC_MIPS_REG_F2, &result));
            TEST_CHECK((uint32_t)result == sentinel);
            OK(uc_close(uc));
        }
    }
}

static void test_micromips64_legacy_hilo(void)
{
    // GNU as 2.42, microMIPS64r2. Every instruction reads a0, a1.
    const struct {
        uint32_t word;
        uint64_t a, b, hi, lo;
    } cases[] = {
        {0x58a48b3c, (uint64_t)-3, 2, UINT64_MAX, (uint64_t)-6}, // dmult
        {0x58a49b3c, (uint64_t)-3, 2, 1, (uint64_t)-6},          // dmultu
        {0x58a4ab3c, 0xfffffffeffffffffull, 3, (uint64_t)-2,
         (uint64_t)-1431655765},                                  // ddiv
        {0x58a4bb3c, 0xfffffffeffffffffull, 3, 2,
         0x55555554ffffffffull},                                  // ddivu
    };
    const struct {
        uc_mode width;
        int model;
    } profiles[] = {
        {UC_MODE_MIPS64, UC_CPU_MIPS64_MICROMIPS64R2_GENERIC},
        {UC_MODE_MIPS64, UC_CPU_MIPS64_MICROMIPS64R6_GENERIC},
        {UC_MODE_MIPS32, UC_CPU_MIPS32_MICROMIPS32R2_GENERIC},
    };
    for (unsigned big = 0; big < 2; ++big) {
        for (unsigned j = 0; j < sizeof(profiles) / sizeof(profiles[0]); ++j) {
            uc_engine *uc;
            OK(uc_open(UC_ARCH_MIPS, profiles[j].width |
                       (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
            OK(uc_ctl_set_cpu_model(uc, profiles[j].model));
            OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
            for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
                const uint32_t word = cases[i].word;
                const uint8_t bytes[] = {
                    (uint8_t)(word >> (big ? 24 : 16)),
                    (uint8_t)(word >> (big ? 16 : 24)),
                    (uint8_t)(word >> (big ? 8 : 0)),
                    (uint8_t)(word >> (big ? 0 : 8)),
                };
                uint64_t site = code_start + 4 * i;
                OK(uc_mem_write(uc, site, bytes, sizeof(bytes)));
                if (profiles[j].width != UC_MODE_MIPS64 ||
                    profiles[j].model != UC_CPU_MIPS64_MICROMIPS64R2_GENERIC) {
                    TEST_CHECK(uc_emu_start(uc, site | 1, site + 4, 0, 1) ==
                               UC_ERR_EXCEPTION);
                    continue;
                }
                uint64_t hi = 0, lo = 0;
                OK(uc_reg_write(uc, UC_MIPS_REG_A0, &cases[i].a));
                OK(uc_reg_write(uc, UC_MIPS_REG_A1, &cases[i].b));
                OK(uc_emu_start(uc, site | 1, site + 4, 0, 1));
                OK(uc_reg_read(uc, UC_MIPS_REG_HI, &hi));
                OK(uc_reg_read(uc, UC_MIPS_REG_LO, &lo));
                TEST_CHECK(hi == cases[i].hi);
                TEST_CHECK(lo == cases[i].lo);
                TEST_MSG("word %08x HI %016llx LO %016llx", word,
                         (unsigned long long)hi, (unsigned long long)lo);
            }
            OK(uc_close(uc));
        }
    }
}

static void test_micromips64_legacy_arguments_and_frame(void)
{
    // GNU as 2.47, microMIPS64r2, independently checked in both byte orders.
    const struct {
        uint32_t word;
        uint64_t expected;
    } forms[] = {
        {0x5c44ffef, 0x8123456789abcddeull}, // daddiu $2,$4,-17
        {0x58a41150, 0x8123456789abcdf6ull}, // daddu $2,$4,$5
        {0x58a411d0, 0x8123456789abcde8ull}, // dsubu $2,$4,$5
        {0x58443800, 0x91a2b3c4d5e6f780ull}, // dsll $2,$4,7
        {0x58443840, 0x0102468acf13579bull}, // dsrl $2,$4,7
        {0x58443880, 0xff02468acf13579bull}, // dsra $2,$4,7
        {0x584438c0, 0xdf02468acf13579bull}, // drotr $2,$4,7
        {0x58443808, 0xd5e6f78000000000ull}, // dsll32 $2,$4,7
        {0x58443848, 0x000000000102468aull}, // dsrl32 $2,$4,7
        {0x58443888, 0xffffffffff02468aull}, // dsra32 $2,$4,7
        {0x584438c8, 0xcf13579bdf02468aull}, // drotr32 $2,$4,7
        {0x58851010, 0x91a2b3c4d5e6f780ull}, // dsllv $2,$4,$5
        {0x58851050, 0x0102468acf13579bull}, // dsrlv $2,$4,$5
        {0x58851090, 0xff02468acf13579bull}, // dsrav $2,$4,$5
        {0x588510d0, 0xdf02468acf13579bull}, // drotrv $2,$4,$5
        {0x584481ec, 0x000000000001579bull}, // dext $2,$4,7,17
        {0x584439e4, 0x0000008acf13579bull}, // dextm $2,$4,7,40
        {0x584481d4, 0x000000000000468aull}, // dextu $2,$4,39,17
        {0x5844b9cc, 0x55aa55aa55e6f7aaull}, // dins $2,$4,7,17
        {0x584471c4, 0x55aa33c4d5e6f7aaull}, // dinsm $2,$4,7,40
        {0x5844b9f4, 0x55e6f7aa55aa55aaull}, // dinsu $2,$4,39,17
        {0x5844f824, 0x8123456789abcdefull}, // dextm $2,$4,0,64
        {0x58445b3c, 0},                      // dclz $2,$4
        {0x58444b3c, 1},                      // dclo $2,$4
        {0x58447b3c, 0x23816745ab89efcdull}, // dsbh $2,$4
        {0x5844fb3c, 0xcdef89ab45678123ull}, // dshd $2,$4
    };
    const uint32_t transfers[] = {0x54802c3b, 0x5440243b}; // DMTC1 / DMFC1
    const uint32_t frame[] = {0x5fbdffe0, 0xd89d0010, 0xdc5d0010, 0x5fbd0020};
    for (unsigned big = 0; big < 2; ++big) {
        uc_engine *uc;
        OK(uc_open(UC_ARCH_MIPS,
                   UC_MODE_MIPS64 |
                       (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN),
                   &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS64_MICROMIPS64R2_GENERIC));
        OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
        uint64_t a = 0x8123456789abcdefull, b = 7, result = 0, status = 0;
        OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
        status |= 0x24000000;
        OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &a));
        OK(uc_reg_write(uc, UC_MIPS_REG_A1, &b));
        for (unsigned i = 0; i < sizeof(forms) / sizeof(forms[0]); ++i) {
            uint8_t bytes[4];
            for (unsigned k = 0; k < 4; ++k) {
                unsigned half = forms[i].word >> (k < 2 ? 16 : 0);
                bytes[k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
            uint64_t destination = 0x55aa55aa55aa55aaull;
            OK(uc_reg_write(uc, UC_MIPS_REG_V0, &destination));
            OK(uc_mem_write(uc, code_start + 4 * i, bytes, sizeof(bytes)));
            OK(uc_emu_start(uc, (code_start + 4 * i) | 1,
                            code_start + 4 * (i + 1), 0, 1));
            OK(uc_reg_read(uc, UC_MIPS_REG_V0, &result));
            TEST_CHECK(result == forms[i].expected);
            TEST_MSG("word %08x got %016llx expected %016llx", forms[i].word,
                     (unsigned long long)result,
                     (unsigned long long)forms[i].expected);
        }
        // Invalid bit fields, R6 DBITSWAP and a reserved POOL32Sxf minor
        // must fault even when rt is zero.
        const uint32_t invalid[] = {
            0x5844ffe4, 0x584407cc, 0x584407f4, 0x58440b3c, 0x5844cb3c,
        };
        for (unsigned i = 0; i < 2 * sizeof(invalid) / sizeof(invalid[0]); ++i) {
            uint32_t word = invalid[i / 2] & ~(i % 2 ? 31u << 21 : 0);
            uint8_t bytes[4];
            for (unsigned k = 0; k < 4; ++k) {
                unsigned half = word >> (k < 2 ? 16 : 0);
                bytes[k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
            uint64_t sentinel = 0x55aa55aa55aa55aaull;
            OK(uc_reg_write(uc, UC_MIPS_REG_V0, &sentinel));
            OK(uc_mem_write(uc, code_start + 256 + i * 4, bytes, 4));
            TEST_CHECK(uc_emu_start(uc, (code_start + 256 + i * 4) | 1,
                                    code_start + 260 + i * 4, 0,
                                    1) == UC_ERR_EXCEPTION);
            OK(uc_reg_read(uc, UC_MIPS_REG_V0, &result));
            TEST_CHECK(result == sentinel);
        }
        for (unsigned group = 0; group < 2; ++group) {
            const uint32_t *words = group ? frame : transfers;
            unsigned count = group ? 4 : 2;
            uint8_t bytes[16];
            for (unsigned k = 0; k < count * 4; ++k) {
                unsigned half = words[k / 4] >> (k % 4 < 2 ? 16 : 0);
                bytes[k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
            uint64_t pc = code_start + 128 + group * 32, sp = code_start + 2048;
            OK(uc_mem_write(uc, pc, bytes, count * 4));
            OK(uc_reg_write(uc, UC_MIPS_REG_SP, &sp));
            OK(uc_emu_start(uc, pc | 1, pc + count * 4, 0, count));
            OK(uc_reg_read(uc, UC_MIPS_REG_V0, &result));
            TEST_CHECK(result == a);
            OK(uc_reg_read(uc, UC_MIPS_REG_SP, &result));
            TEST_CHECK(result == sp);
            if (group) {
                uint8_t memory[8];
                OK(uc_mem_read(uc, sp - 16, memory, 8));
                for (unsigned k = 0; k < 8; ++k)
                    TEST_CHECK(memory[k] ==
                               (uint8_t)(a >> (8 * (big ? 7 - k : k))));
            }
        }
        OK(uc_close(uc));
        // A 32-bit generic micro FPU must not acquire doubleword GPR transfers.
        OK(uc_open(UC_ARCH_MIPS,
                   UC_MODE_MIPS32 |
                       (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN),
                   &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_MICROMIPS32R2_GENERIC));
        OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
        OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
        status |= 0x24000000;
        OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
        for (unsigned i = 0; i < 2; ++i) {
            uint8_t bytes[4];
            for (unsigned k = 0; k < 4; ++k) {
                unsigned half = transfers[i] >> (k < 2 ? 16 : 0);
                bytes[k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
            }
            OK(uc_mem_write(uc, code_start + i * 4, bytes, 4));
            TEST_CHECK(uc_emu_start(uc, (code_start + i * 4) | 1,
                                    code_start + i * 4 + 4, 0,
                                    1) == UC_ERR_EXCEPTION);
        }
        OK(uc_close(uc));
    }
}

static void check_mips_fp_memory_alignment(bool r6)
{
    // MIPS64 Volume II rev 2.50: COP1X aligned memory forms require the
    // natural alignment. LUXC1/SUXC1 instead ignore the low three bits.
    // R6's ordinary COP1 loads/stores permit unaligned addresses.
    static const struct {
        uint32_t word;
        unsigned bytes;
        bool store;
        bool ignore_low;
    } forms[] = {
        {0xc4820000, 4, false, false}, // lwc1 f2,0(a0)
        {0xd4820000, 8, false, false}, // ldc1 f2,0(a0)
        {0xe4820000, 4, true, false},  // swc1 f2,0(a0)
        {0xf4820000, 8, true, false},  // sdc1 f2,0(a0)
        {0x4c850080, 4, false, false}, // lwxc1 f2,a1(a0)
        {0x4c850081, 8, false, false}, // ldxc1 f2,a1(a0)
        {0x4c851008, 4, true, false},  // swxc1 f2,a1(a0)
        {0x4c851009, 8, true, false},  // sdxc1 f2,a1(a0)
        {0x4c850085, 8, false, true},  // luxc1 f2,a1(a0)
        {0x4c85100d, 8, true, true},   // suxc1 f2,a1(a0)
    };
    const uint64_t data = code_start + 0x2000;
    const uint64_t initial = 0xfedcba9876543210ull;
    for (unsigned wide = 0; wide < 2; ++wide) {
        for (unsigned big = 0; big < 2; ++big) {
            for (unsigned fr = 0; fr < 2; ++fr) {
                if ((wide || r6) && !fr)
                    continue;
                uc_engine *uc;
                uint64_t status;
                OK(uc_open(UC_ARCH_MIPS,
                           (wide ? UC_MODE_MIPS64 : UC_MODE_MIPS32) |
                               (big ? UC_MODE_BIG_ENDIAN : 0),
                           &uc));
                OK(uc_ctl_set_cpu_model(
                    uc, wide ? (r6 ? UC_CPU_MIPS64_I6400
                                   : UC_CPU_MIPS64_MIPS64R2_GENERIC)
                             : (r6 ? UC_CPU_MIPS32_MIPS32R6_GENERIC
                                   : UC_CPU_MIPS32_74KF)));
                status = read_word(uc, UC_MIPS_REG_CP0_STATUS);
                status = (status & ~0x04000000ull) | 0x20000000 |
                         (fr ? 0x04000000 : 0);
                write_word(uc, UC_MIPS_REG_CP0_STATUS, status, wide);
                OK(uc_mem_map(uc, code_start, code_len, UC_PROT_ALL));
                for (unsigned form = 0; form < (r6 ? 4 : 10); ++form) {
                    if (!fr && forms[form].ignore_low)
                        continue;
                    uint8_t code[4];
                    for (unsigned k = 0; k < 4; ++k)
                        code[k] = forms[form].word >> (8 * (big ? 3 - k : k));
                    const uint64_t pc = code_start + 4 * form;
                    OK(uc_mem_write(uc, pc, code, sizeof(code)));
                    for (unsigned offset = 0; offset < 8; ++offset) {
                        uint8_t before[16], expected[16], actual[16];
                        for (unsigned k = 0; k < sizeof(before); ++k)
                            before[k] = expected[k] = 0x91 + k;
                        uint64_t base = data + (form < 4 ? offset : 0);
                        uint64_t index = form < 4 ? 0 : offset;
                        uint64_t low = fr ? initial : (uint32_t)initial;
                        uint64_t high = initial >> 32;
                        uint64_t fcsr = 0x00800004;
                        OK(uc_mem_write(uc, data, before, sizeof(before)));
                        write_word(uc, UC_MIPS_REG_A0, base, wide);
                        write_word(uc, UC_MIPS_REG_A1, index, wide);
                        OK(uc_reg_write(uc, UC_MIPS_REG_F2, &low));
                        if (!fr)
                            OK(uc_reg_write(uc, UC_MIPS_REG_F3, &high));
                        OK(uc_reg_write(uc, UC_MIPS_REG_FCSR, &fcsr));
                        // R6 masks legacy FCC bits and retains its NaN mode.
                        OK(uc_reg_read(uc, UC_MIPS_REG_FCSR, &fcsr));
                        const uint64_t initial_fcsr = fcsr;
                        const unsigned size = forms[form].bytes;
                        const bool valid = r6 || forms[form].ignore_low ||
                                           offset % size == 0;
                        const unsigned start = forms[form].ignore_low ? 0 : offset;
                        const uc_err result = uc_emu_start(uc, pc, pc + 4, 0, 1);
                        TEST_CHECK((result == UC_ERR_OK) == valid);
                        TEST_MSG("r6=%u wide=%u big=%u fr=%u form=%u offset=%u: %s",
                                 r6, wide, big, fr, form, offset,
                                 uc_strerror(result));
                        uint64_t value = initial;
                        if (valid && forms[form].store) {
                            for (unsigned k = 0; k < size; ++k)
                                expected[start + k] =
                                    initial >> (8 * (big ? size - 1 - k : k));
                        } else if (valid) {
                            value = 0;
                            for (unsigned k = 0; k < size; ++k)
                                value |= (uint64_t)before[start + k]
                                         << (8 * (big ? size - 1 - k : k));
                        }
                        OK(uc_mem_read(uc, data, actual, sizeof(actual)));
                        TEST_CHECK(memcmp(actual, expected, sizeof(actual)) == 0);
                        OK(uc_reg_read(uc, UC_MIPS_REG_F2, &low));
                        // A valid word load defines only the low word in FR=1.
                        if (!fr || (valid && !forms[form].store && size == 4))
                            TEST_CHECK((uint32_t)low == (uint32_t)value);
                        else
                            TEST_CHECK(low == value);
                        if (!fr) {
                            OK(uc_reg_read(uc, UC_MIPS_REG_F3, &high));
                            TEST_CHECK(high == (valid && !forms[form].store &&
                                                        size == 8
                                                    ? value >> 32
                                                    : initial >> 32));
                        }
                        OK(uc_reg_read(uc, UC_MIPS_REG_FCSR, &fcsr));
                        TEST_CHECK(fcsr == initial_fcsr);
                    }
                }
                OK(uc_close(uc));
            }
        }
    }
}

static void test_mips_fp_memory_alignment(void)
{
    check_mips_fp_memory_alignment(false);
}

static void test_mips_r6_fp_unaligned_memory(void)
{
    check_mips_fp_memory_alignment(true);
}

static uc_context *mips_slot_ctx;
static int mips_slot_reads;

static void mips_slot_mem_cb(uc_engine *uc, uc_mem_type type, uint64_t address,
                             int size, int64_t value, void *user_data)
{
    switch (mips_slot_reads++) {
    case 0:
        /* lw in the delay slot */
        OK(uc_context_save(uc, mips_slot_ctx));
        break;
    case 1:
        /* lw at the branch target */
        OK(uc_context_restore(uc, mips_slot_ctx));
        break;
    }
}

/* A memory callback that restores a context saved in a branch delay slot
 * goes on from the delay slot and then to the branch target: the access
 * does not go on, so its block's own branch state does not replace the
 * context's. */
static void test_mips_context_restore_delay_slot(void)
{
    static const char code[] = "\x3c\x04\x10\x00"  /* lui $a0, 0x1000 */
                               "\x34\x84\x20\x00"  /* ori $a0, $a0, 0x2000 */
                               "\x10\x00\x00\x03"  /* b +0x18 */
                               "\x8c\x88\x00\x00"  /* lw $t0, 0($a0) */
                               "\x25\x29\x00\x01"  /* addiu $t1, $t1, 1 */
                               "\x00\x00\x00\x00"  /* nop */
                               "\x8c\x8a\x00\x00"  /* lw $t2, 0($a0) */
                               "\x25\x6b\x00\x01"  /* addiu $t3, $t3, 1 */
                               "\x00\x00\x00\x00"; /* nop */
    uc_engine *uc;
    uc_hook hook;
    uint32_t t1 = 0, t3 = 0;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
                    code, sizeof(code) - 1);
    OK(uc_context_alloc(uc, &mips_slot_ctx));
    mips_slot_reads = 0;
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, mips_slot_mem_cb, NULL, 1, 0));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_MIPS_REG_T1, &t1));
    OK(uc_reg_read(uc, UC_MIPS_REG_T3, &t3));
    /* The skipped addiu stays skipped */
    TEST_CHECK(mips_slot_reads == 4 && t1 == 0 && t3 == 1);
    TEST_MSG("reads %d t1 %u t3 %u", mips_slot_reads, t1, t3);
    OK(uc_context_free(mips_slot_ctx));
    OK(uc_close(uc));
}

typedef struct MipsSlotHookData {
    uc_context *context;
    int calls[5];
} MipsSlotHookData;

static void mips_slot_hook_cb(uc_engine *uc, uint64_t address, uint32_t size,
                              void *user_data)
{
    MipsSlotHookData *data = user_data;
    const int index = (int)((address - code_start) / 4);

    if (index >= 0 && index < 5 && data->calls[index]++ == 0 && index == 2) {
        /* The delay slot */
        OK(uc_context_restore(uc, data->context));
    }
}

/* A code callback in a delay slot that restores a context goes on from its
 * PC at once, not after the branch, by when the PC had moved on. */
static void test_mips_restore_in_delay_slot(void)
{
    static const char code[] = "\x25\x08\x00\x01"  /* addiu $t0, $t0, 1 */
                               "\x10\x00\x00\x02"  /* b +0x10 */
                               "\x25\x29\x00\x01"  /* addiu $t1, $t1, 1 */
                               "\x25\x4a\x00\x01"  /* addiu $t2, $t2, 1 */
                               "\x00\x00\x00\x00"; /* nop */
    MipsSlotHookData data = {0};
    uc_engine *uc;
    uc_hook hook;
    uint32_t pc = code_start, t0 = 0, t1 = 0, t2 = 0;

    uc_common_setup(&uc, UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
                    code, sizeof(code) - 1);
    OK(uc_reg_write(uc, UC_MIPS_REG_PC, &pc));
    OK(uc_context_alloc(uc, &data.context));
    OK(uc_context_save(uc, data.context));
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, mips_slot_hook_cb, &data, 1, 0));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_MIPS_REG_T0, &t0));
    OK(uc_reg_read(uc, UC_MIPS_REG_T1, &t1));
    OK(uc_reg_read(uc, UC_MIPS_REG_T2, &t2));
    TEST_CHECK(data.calls[0] == 2 && t0 == 1 && t1 == 1 && t2 == 0);
    TEST_MSG("first calls %d t0 %u t1 %u t2 %u", data.calls[0], t0, t1, t2);
    OK(uc_context_free(data.context));
    OK(uc_close(uc));
}

typedef struct MipsSlotStateData {
    uc_context *context;
    int calls[7];
    int mode;
} MipsSlotStateData;

static void mips_slot_state_cb(uc_engine *uc, uint64_t address, uint32_t size,
                               void *user_data)
{
    MipsSlotStateData *data = user_data;
    const int index = (int)((address - code_start) / 4);

    if (index < 0 || index >= 7 || data->calls[index]++) {
        return;
    }
    if (data->mode == 0 && index == 1) {
        /* The delay slot */
        OK(uc_context_save(uc, data->context));
    } else if (data->mode == 0 && index == 5) {
        /* The branch target */
        OK(uc_context_restore(uc, data->context));
    } else if (data->mode == 1 && index == 1) {
        uint32_t pc = code_start + 0xc;
        OK(uc_reg_write(uc, UC_MIPS_REG_PC, &pc));
    }
}

/* A code callback in a delay slot sees the pending branch, which the block
 * keeps to itself: a context saved there and restored later goes on in
 * the delay slot and then to the branch target. A PC that such a callback
 * writes starts a new instruction stream, with no branch pending. */
static void test_mips_delay_slot_state_in_code_callback(void)
{
    static const char code[] = "\x10\x00\x00\x04"  /* b +0x14 */
                               "\x25\x08\x00\x01"  /* addiu $t0, $t0, 1 */
                               "\x25\x29\x00\x01"  /* addiu $t1, $t1, 1 */
                               "\x25\x6b\x00\x01"  /* addiu $t3, $t3, 1 */
                               "\x25\x8c\x00\x01"  /* addiu $t4, $t4, 1 */
                               "\x25\x4a\x00\x01"  /* addiu $t2, $t2, 1 */
                               "\x00\x00\x00\x00"; /* nop */
    int mode;

    for (mode = 0; mode < 2; mode++) {
        MipsSlotStateData data = {.mode = mode};
        uc_engine *uc;
        uc_hook hook;
        uint32_t t[5];
        const int regs[5] = {UC_MIPS_REG_T0, UC_MIPS_REG_T1, UC_MIPS_REG_T2,
                             UC_MIPS_REG_T3, UC_MIPS_REG_T4};
        int i;

        uc_common_setup(&uc, UC_ARCH_MIPS,
                        UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, code,
                        sizeof(code) - 1);
        OK(uc_context_alloc(uc, &data.context));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, mips_slot_state_cb, &data, 1,
                       0));
        OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));
        for (i = 0; i < 5; i++) {
            OK(uc_reg_read(uc, regs[i], &t[i]));
        }
        if (mode == 0) {
            /* The delay slot twice, the branch target twice, nothing between */
            TEST_CHECK(data.calls[1] == 2 && t[0] == 1 && t[1] == 0 &&
                       t[2] == 1 && t[3] == 0 && t[4] == 0);
        } else {
            /* From the written PC on, without the branch */
            TEST_CHECK(t[0] == 0 && t[1] == 0 && t[2] == 1 && t[3] == 1 &&
                       t[4] == 1);
        }
        TEST_MSG("mode %d: slot calls %d t0 %u t1 %u t2 %u t3 %u t4 %u", mode,
                 data.calls[1], t[0], t[1], t[2], t[3], t[4]);
        OK(uc_context_free(data.context));
        OK(uc_close(uc));
    }
}

/* The MIPS-3D branches BC1ANY2 and BC1ANY4 test two or four condition codes
 * from an even one, or from code 0 or 4. From others they named a code past
 * the eighth and tested a bit past the end of FCSR: they are reserved. */
static void test_mips_3d_branch_condition_codes(void)
{
    static const struct {
        uint32_t insn;
        bool valid;
    } cases[] = {
        {0x45380001, true},  /* bc1any2f $fcc6, +4 */
        {0x453c0001, false}, /* bc1any2f $fcc7 */
        {0x453d0001, false}, /* bc1any2t $fcc7 */
        {0x45500001, true},  /* bc1any4f $fcc4 */
        {0x45540001, false}, /* bc1any4f $fcc5 */
        {0x455d0001, false}, /* bc1any4t $fcc7 */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc;
        char code[12] = {0};
        uc_err err;

        code[0] = (char)(cases[i].insn >> 24);
        code[1] = (char)(cases[i].insn >> 16);
        code[2] = (char)(cases[i].insn >> 8);
        code[3] = (char)cases[i].insn;
        /* a model with MIPS-3D */
        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS64_MIPS64R2_GENERIC));
        OK(uc_mem_map(uc, code_start, code_len, UC_PROT_ALL));
        OK(uc_mem_write(uc, code_start, code, sizeof(code)));
        err = uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0);
        TEST_CHECK((err == UC_ERR_OK) == cases[i].valid);
        TEST_MSG("case %zu: %s", i, uc_strerror(err));
        OK(uc_close(uc));
    }
}

/* LWM, SWM, LDM and SDM raise an address error for a base that is not
 * aligned to their element, and load and store nothing. They are done by
 * C helpers, so each runs once with an aligned base on the same page
 * first: the page is then known, and the address alone decides. */
static void test_micromips_multiple_words_alignment(void)
{
    enum { Data = 0x20000 };
    /* LWM32, SWM32, LDM and SDM of $s0 alone, with $a0 as the base */
    static const uint32_t words[] = {0x20245000, 0x2024d000, 0x20247000,
                                     0x2024f000};

    for (unsigned wide = 0; wide < 2; ++wide) {
        for (unsigned big = 0; big < 2; ++big) {
            for (unsigned op = 0; op < (wide ? 4 : 2); ++op) {
                const bool store = op & 1;
                const unsigned size = op >= 2 ? 8 : 4;

                for (unsigned off = 0; off < size; ++off) {
                    const uint64_t aligned = Data + 0x100;
                    const uint64_t base = Data + 0x200 + off;
                    const uint64_t first = 0x1122334455667788ull;
                    uint8_t code[4], before[16], after[16];
                    uint64_t value;
                    uc_engine *uc;
                    uc_err err;

                    OK(uc_open(UC_ARCH_MIPS,
                               (wide ? UC_MODE_MIPS64 : UC_MODE_MIPS32) |
                                   (big ? UC_MODE_BIG_ENDIAN
                                        : UC_MODE_LITTLE_ENDIAN),
                               &uc));
                    OK(uc_ctl_set_cpu_model(
                        uc, wide ? UC_CPU_MIPS64_MICROMIPS64R2_GENERIC
                                 : UC_CPU_MIPS32_MICROMIPS32R2_GENERIC));
                    OK(uc_mem_map(uc, code_start, 4096, UC_PROT_ALL));
                    OK(uc_mem_map(uc, Data, 4096, UC_PROT_ALL));
                    for (unsigned k = 0; k < 4; ++k) {
                        const unsigned half = words[op] >> (k < 2 ? 16 : 0);
                        code[k] = half >> (8 * (big ? 1 - k % 2 : k % 2));
                    }
                    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
                    memset(before, 0x5a, sizeof(before));
                    OK(uc_mem_write(uc, Data + 0x200, before, sizeof(before)));
                    write_word(uc, UC_MIPS_REG_S0, first, wide);
                    write_word(uc, UC_MIPS_REG_A0, aligned, wide);
                    OK(uc_emu_start(uc, code_start | 1, code_start + 4, 0, 1));
                    write_word(uc, UC_MIPS_REG_S0, first, wide);
                    write_word(uc, UC_MIPS_REG_A0, base, wide);
                    err = uc_emu_start(uc, code_start | 1, code_start + 4, 0,
                                       1);
                    TEST_CHECK(err == (!off    ? UC_ERR_OK
                                       : store ? UC_ERR_WRITE_UNALIGNED
                                               : UC_ERR_READ_UNALIGNED));
                    TEST_MSG("wide %u big %u op %u offset %u: %s", wide, big,
                             op, off, uc_strerror(err));
                    value = read_word(uc, UC_MIPS_REG_S0);
                    OK(uc_mem_read(uc, Data + 0x200, after, sizeof(after)));
                    if (off) {
                        TEST_CHECK(value == (wide ? first : (uint32_t)first));
                        TEST_CHECK(!memcmp(before, after, sizeof(after)));
                    } else {
                        TEST_CHECK(store
                                       ? memcmp(before, after, size) != 0
                                       : value != (wide ? first
                                                        : (uint32_t)first));
                    }
                    TEST_MSG("wide %u big %u op %u offset %u: $s0 %" PRIx64,
                             wide, big, op, off, value);
                    OK(uc_close(uc));
                }
            }
        }
    }
}

/* A branch in the last word of a page, with its delay slot in the first of
 * the next. The branch is changed to lead elsewhere, by uc_mem_write or by
 * the guest's own store. The page of the delay slot is not written, so what
 * was translated there stays, and has to lead to the new target. */
static void test_mips_branch_changed_at_page_end(void)
{
    enum { Base = 0x10000, Branch = Base + 0xffc, Slot = Base + 0x1000,
           First = Base + 0x1010, Second = Base + 0x1020,
           End = Base + 0x1030, Store = Base + 0x40 };
    /* taken each: beq $0,$0; bne $a0,$0; beql $0,$0; bnel $a0,$0;
     * bgezal $0; bltz $a1 */
    static const uint32_t branches[] = {0x10000000, 0x14800000, 0x50000000,
                                        0x54800000, 0x04110000, 0x04a00000};
    /* the kinds above, then j and jal */
    enum { Kinds = sizeof(branches) / sizeof(branches[0]) + 2 };

    for (unsigned big = 0; big < 2; ++big) {
        for (unsigned kind = 0; kind < Kinds; ++kind) {
            uint32_t page[16] = {0}, store[2];
            uc_engine *uc;

            page[0] = 0x24420001;                    /* addiu $v0,$v0,1 */
            page[4] = 0x24030001;                    /* addiu $v1,$0,1 */
            page[5] = 0x10000006;                    /* b End; nop */
            page[8] = 0x24030002;                    /* addiu $v1,$0,2 */
            page[9] = 0x10000002;                    /* b End; nop */
            store[0] = 0xad070000;                   /* sw $a3,0($t0) */
            store[1] = 0;
            OK(uc_open(UC_ARCH_MIPS,
                       UC_MODE_MIPS32 |
                           (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN),
                       &uc));
            OK(uc_mem_map(uc, Base, 0x2000, UC_PROT_ALL));
            for (unsigned i = 0; i < 16; ++i) {
                page[i] = big ? BEINT32(page[i]) : LEINT32(page[i]);
            }
            for (unsigned i = 0; i < 2; ++i) {
                store[i] = big ? BEINT32(store[i]) : LEINT32(store[i]);
            }
            OK(uc_mem_write(uc, Slot, page, sizeof(page)));
            OK(uc_mem_write(uc, Store, store, sizeof(store)));
            for (unsigned run = 0; run < 8; ++run) {
                const unsigned second = run & 1;
                const uint32_t to = second ? Second : First;
                const uint32_t zero = 0, one = 1, minus = UINT32_MAX;
                const uint32_t at = Branch;
                uint32_t word, v0 = 0, v1 = 0;

                if (kind < Kinds - 2) {
                    word = branches[kind] | (((to - Slot) >> 2) & 0xffff);
                } else {
                    word = (kind == Kinds - 2 ? 0x08000000 : 0x0c000000) |
                           ((to >> 2) & 0x3ffffff);
                }
                if (run < 4) {
                    const uint32_t bytes = big ? BEINT32(word) : LEINT32(word);
                    OK(uc_mem_write(uc, Branch, &bytes, sizeof(bytes)));
                } else {
                    OK(uc_reg_write(uc, UC_MIPS_REG_A3, &word));
                    OK(uc_reg_write(uc, UC_MIPS_REG_T0, &at));
                    OK(uc_emu_start(uc, Store, Store + 8, 0, 0));
                }
                OK(uc_reg_write(uc, UC_MIPS_REG_V0, &zero));
                OK(uc_reg_write(uc, UC_MIPS_REG_V1, &zero));
                OK(uc_reg_write(uc, UC_MIPS_REG_A0, &one));
                OK(uc_reg_write(uc, UC_MIPS_REG_A1, &minus));
                OK(uc_emu_start(uc, Branch, End, 0, 0));
                OK(uc_reg_read(uc, UC_MIPS_REG_V0, &v0));
                OK(uc_reg_read(uc, UC_MIPS_REG_V1, &v1));
                TEST_CHECK(v0 == 1 && v1 == 1 + second);
                TEST_MSG("big %u kind %u run %u: the delay slot ran %u times, "
                         "target %u for %u",
                         big, kind, run, v0, v1, 1 + second);
            }
            OK(uc_close(uc));
        }
    }
}

static void test_mips_register_buffers(void)
{
    const uint64_t vector[2] = {0x0102030405060708ULL, 0x8192a3b4c5d6e7f8ULL};
    const uint32_t pair[2] = {0x31415926, 0x87654321};
    const uint32_t pos = 19;

    for (unsigned i = 0; i < 4; i++) {
        const int mode = (i & 1 ? UC_MODE_MIPS64 : UC_MODE_MIPS32) |
                         (i & 2 ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN);
        uc_engine *uc;

        OK(uc_open(UC_ARCH_MIPS, mode, &uc));
        check_register_buffer(uc, UC_MIPS_REG_W1, vector, sizeof(vector));
        check_register_buffer(uc, UC_MIPS_REG_F3, vector, sizeof(vector[0]));
        check_register_buffer(uc, UC_MIPS_REG_DSPPOS, &pos, sizeof(pos));
        if (mode & UC_MODE_MIPS64) {
            check_register_buffer(uc, UC_MIPS_REG_AC2, vector, sizeof(vector));
        } else {
            check_register_buffer(uc, UC_MIPS_REG_AC2, pair, sizeof(pair));
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_mips_register_buffers", test_mips_register_buffers},
    {"test_mips_store_in_delay_slot", test_mips_store_in_delay_slot},
    {"test_mips_context_restore_delay_slot",
     test_mips_context_restore_delay_slot},
    {"test_mips_restore_in_delay_slot", test_mips_restore_in_delay_slot},
    {"test_mips_delay_slot_state_in_code_callback",
     test_mips_delay_slot_state_in_code_callback},
    {"test_mips_3d_branch_condition_codes",
     test_mips_3d_branch_condition_codes},
    {"test_mips_tlb_callback_sees_store_pc", test_mips_tlb_callback_sees_store_pc},
    {"test_mips_fp_memory_alignment", test_mips_fp_memory_alignment},
    {"test_mips_r6_fp_unaligned_memory", test_mips_r6_fp_unaligned_memory},
    {"test_micromips_multiple_words", test_micromips_multiple_words},
    {"test_micromips_multiple_words_alignment",
     test_micromips_multiple_words_alignment},
    {"test_micromips64_legacy_hilo", test_micromips64_legacy_hilo},
    {"test_micromips64_legacy_arguments_and_frame",
     test_micromips64_legacy_arguments_and_frame},
    {"test_micromips_legacy_fpu", test_micromips_legacy_fpu},
    {"test_mips64_linked_virtual_mapping", test_mips64_linked_virtual_mapping},
    {"test_mips64r6_pcrel", test_mips64r6_pcrel},
    {"test_micromips64r6_pool32c_offsets", test_micromips64r6_pool32c_offsets},
    {"test_micromips64r6_doublewords", test_micromips64r6_doublewords},
    {"test_micromips64r6_bitfield_insert", test_micromips64r6_bitfield_insert},
    {"test_micromips64r6_generic", test_micromips64r6_generic},
    {"test_micromips_r6_lsa_align_encodings", test_micromips_r6_lsa_align_encodings},
    {"test_mips_dsp_maq_full_accumulator", test_mips_dsp_maq_full_accumulator},
    {"test_mips_branch_changed_at_page_end",
     test_mips_branch_changed_at_page_end},
    {"test_mips_stop_at_branch", test_mips_stop_at_branch},
    {"test_mips_stop_at_delay_slot", test_mips_stop_at_delay_slot},
    {"test_mips_el_ori", test_mips_el_ori},
    {"test_mips_eb_ori", test_mips_eb_ori},
    {"test_mips_lwx_exception_issue_1314", test_mips_lwx_exception_issue_1314},
    {"test_mips_mips16", test_mips_mips16},
    {"test_mips_mips_fpr", test_mips_mips_fpr},
    {"test_mips_stop_delay_slot_from_qiling",
     test_mips_stop_delay_slot_from_qiling},
    {"test_mips_simple_coredump_2134", test_mips_simple_coredump_2134},
    {"test_mips_simple_coredump_2137", test_mips_simple_coredump_2137},
    {NULL, NULL}};
