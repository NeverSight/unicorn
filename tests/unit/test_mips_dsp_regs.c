/* Modified by NeverD contributors, 2026-12-30: code and register widths. */
/* Original MIPS DSP register regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"
#include "test_word.h"

/* The register API names the DSP accumulators AC0 to AC3 and the fields
 * of DSPControl, but reading or writing them did nothing, with a
 * deprecation warning. An accumulator is now its LO and then its HI, and
 * each field reads and writes its bits of DSPControl. */

static const uint64_t code_start = 0x10000;

static uc_engine *open_dsp(const uint32_t *code, size_t n)
{
    uc_engine *uc;
    uint32_t status;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_74KF));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le_words(uc, code_start, code, n);
    /* Status.MX enables the DSP ASE. */
    OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
    status |= 1u << 24;
    OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
    return uc;
}

static void test_mips_dsp_accumulators(void)
{
    /* mfhi $2, $ac1; mflo $3, $ac1; mthi $4, $ac2; mtlo $5, $ac2 */
    static const uint32_t code[] = {0x00201010, 0x00201812, 0x00801011,
                                    0x00a01013};
    uint32_t ac1[2] = {0x11112222, 0x33334444}, ac2[2] = {0, 0};
    uint32_t r2 = 0, r3 = 0, r4 = 0x55556666, r5 = 0x77778888;
    uc_engine *uc = open_dsp(code, 4);

    OK(uc_reg_write(uc, UC_MIPS_REG_AC1, ac1));
    OK(uc_reg_write(uc, UC_MIPS_REG_4, &r4));
    OK(uc_reg_write(uc, UC_MIPS_REG_5, &r5));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_MIPS_REG_2, &r2));
    OK(uc_reg_read(uc, UC_MIPS_REG_3, &r3));
    OK(uc_reg_read(uc, UC_MIPS_REG_AC2, ac2));
    TEST_CHECK(r2 == 0x33334444 && r3 == 0x11112222);
    TEST_MSG("hi 0x%08x lo 0x%08x", r2, r3);
    TEST_CHECK(ac2[0] == 0x77778888 && ac2[1] == 0x55556666);
    TEST_MSG("ac2 lo 0x%08x hi 0x%08x", ac2[0], ac2[1]);
    OK(uc_close(uc));
}

static void test_mips_dsp_control_fields(void)
{
    /* rddsp $6, 63; wrdsp $7, 63 */
    static const uint32_t code[] = {0x7c3f34b8, 0x7ce1fcf8};
    uint32_t pos = 0x25, scount = 0x13, carry = 1, ccond = 0xa, ouflag = 0;
    uint32_t r6 = 0, r7 = 0x05ff3fff, v;
    uc_engine *uc = open_dsp(code, 2);

    OK(uc_reg_write(uc, UC_MIPS_REG_DSPPOS, &pos));
    OK(uc_reg_write(uc, UC_MIPS_REG_DSPSCOUNT, &scount));
    OK(uc_reg_write(uc, UC_MIPS_REG_DSPCARRY, &carry));
    OK(uc_reg_write(uc, UC_MIPS_REG_DSPCCOND, &ccond));
    OK(uc_reg_write(uc, UC_MIPS_REG_DSPOUTFLAG, &ouflag));
    OK(uc_reg_write(uc, UC_MIPS_REG_7, &r7));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_MIPS_REG_6, &r6));
    /* pos | scount << 7 | carry << 13 | ccond << 24 */
    TEST_CHECK(r6 == 0x0a0029a5);
    TEST_MSG("rddsp 0x%08x", r6);
    /* wrdsp $7 = 0x05ff3fff wrote every field */
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPPOS, &v));
    TEST_CHECK(v == 0x3f);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPSCOUNT, &v));
    TEST_CHECK(v == 0x3f);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPCARRY, &v));
    TEST_CHECK(v == 1);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPEFI, &v));
    TEST_CHECK(v == 0);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPOUTFLAG, &v));
    TEST_CHECK(v == 0xff);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPOUTFLAG16_19, &v));
    TEST_CHECK(v == 0xf);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPOUTFLAG23, &v));
    TEST_CHECK(v == 1);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPCCOND, &v));
    TEST_CHECK(v == 0x5);
    OK(uc_close(uc));
}

static void on_reserved(uc_engine *uc, uint32_t number, void *user_data)
{
    enum { Reserved = 20 };

    if (number == Reserved) {
        ++*(unsigned *)user_data;
    }
    OK(uc_emu_stop(uc));
}

/* One instruction on a CPU with the DSP module: how often it was reserved, and
 * whether an accumulator has another value than before. */
static unsigned run_dsp(int cpu, int mode, uint32_t word, bool *changed)
{
    static const int accumulators[] = {UC_MIPS_REG_AC0, UC_MIPS_REG_AC1,
                                       UC_MIPS_REG_AC2, UC_MIPS_REG_AC3};
    union accumulator {
        uint64_t d[2];
        uint32_t w[4];
    } initial[4] = {0};
    bool wide = mode & UC_MODE_MIPS64;
    uint64_t status, value = 0x1234567;
    unsigned reserved = 0;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_MIPS, mode | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, cpu));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le32(uc, code_start, word);
    status = read_word(uc, UC_MIPS_REG_CP0_STATUS);
    status |= 1u << 24;
    write_word(uc, UC_MIPS_REG_CP0_STATUS, status, wide);
    write_word(uc, UC_MIPS_REG_4, value, wide);
    write_word(uc, UC_MIPS_REG_5, value, wide);
    for (unsigned i = 0; i < 4; i++) {
        uint64_t seed = 0x0102030405060708ULL * (i + 1);

        if (wide) {
            initial[i].d[0] = seed;
            initial[i].d[1] = 0x1112131415161718ULL;
        } else {
            initial[i].w[0] = (uint32_t)seed;
            initial[i].w[1] = (uint32_t)(seed >> 32);
        }
        OK(uc_reg_write(uc, accumulators[i], &initial[i]));
    }
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_reserved, &reserved, 1, 0));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    *changed = false;
    for (unsigned i = 0; i < 4; i++) {
        union accumulator now = {0};

        OK(uc_reg_read(uc, accumulators[i], &now));
        *changed |= memcmp(&now, &initial[i], sizeof(now)) != 0;
    }
    OK(uc_close(uc));
    return reserved;
}

/* The number of an accumulator has two bits in a field of five. With another of
 * the bits set the instruction is reserved; it used to take what lies behind
 * the four accumulators for one, and change that. */
static void test_mips_dsp_reserved_accumulators(void)
{
    enum { RdDsp = 0x12, WrDsp = 0x13 };
    /* DPA.W.PH, EXTR.W, DPAQ.W.QH and DEXTR.W */
    static const uint32_t groups[] = {0x30, 0x38, 0x34, 0x3c};
    static const struct {
        int cpu, mode;
        unsigned groups, instructions;
    } cpus[] = {{UC_CPU_MIPS32_74KF, UC_MODE_MIPS32, 2, 37},
                {UC_CPU_MIPS64_MIPS64DSPR2, UC_MODE_MIPS64, 4, 84}};

    for (unsigned c = 0; c < 2; c++) {
        unsigned instructions = 0;

        for (unsigned g = 0; g < cpus[c].groups; g++) {
            for (uint32_t op = 0; op < 32; op++) {
                /* op $ac1, $4, $5, or op $5, $ac1, 4 */
                uint32_t word = 0x7c850800 | op << 6 | groups[g];
                bool changed;

                if (groups[g] == 0x38 && (op == RdDsp || op == WrDsp)) {
                    continue;
                }
                if (run_dsp(cpus[c].cpu, cpus[c].mode, word, &changed)) {
                    continue;
                }
                instructions++;
                for (unsigned bit = 13; bit < 16; bit++) {
                    unsigned reserved = run_dsp(cpus[c].cpu, cpus[c].mode,
                                                word | 1u << bit, &changed);

                    TEST_CHECK(reserved == 1 && !changed);
                    TEST_MSG("%08x: reserved %u times, an accumulator %s",
                             word | 1u << bit, reserved,
                             changed ? "changed" : "is as before");
                }
            }
        }
        TEST_CHECK(instructions == cpus[c].instructions);
        TEST_MSG("CPU %u: %u instructions", c, instructions);
    }
}

/* MTHLIP of nanoMIPS took the whole field for the number, so that only AC0 was
 * right. */
static void test_nanomips_dsp_mthlip(void)
{
    static const int accumulators[] = {UC_MIPS_REG_AC0, UC_MIPS_REG_AC1,
                                       UC_MIPS_REG_AC2, UC_MIPS_REG_AC3};

    for (uint32_t ac = 0; ac < 4; ac++) {
        /* mthlip $a0, $ac: the halfword with the opcode comes first */
        uint16_t code[] = {0x2004, (uint16_t)(ac << 14 | 0x27f)};
        uint32_t status = 0, a0 = 0x55667788, pos = 3;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_I7200));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        guest_write_le_halfwords(uc, code_start, code, 2);
        OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
        status |= 1u << 24;
        OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
        OK(uc_reg_write(uc, UC_MIPS_REG_4, &a0));
        OK(uc_reg_write(uc, UC_MIPS_REG_DSPPOS, &pos));
        for (uint32_t i = 0; i < 4; i++) {
            uint32_t pair[2] = {0x1000 + i, 0x2000 + i};

            OK(uc_reg_write(uc, accumulators[i], pair));
        }
        OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
        for (uint32_t i = 0; i < 4; i++) {
            /* LO goes to HI, and the register to LO. */
            uint32_t lo = i == ac ? a0 : 0x1000 + i;
            uint32_t hi = i == ac ? 0x1000 + i : 0x2000 + i;
            uint32_t pair[2] = {0, 0};

            OK(uc_reg_read(uc, accumulators[i], pair));
            TEST_CHECK(pair[0] == lo && pair[1] == hi);
            TEST_MSG("mthlip $a0, $ac%u: ac%u is %x %x", ac, i, pair[1],
                     pair[0]);
        }
        OK(uc_reg_read(uc, UC_MIPS_REG_DSPPOS, &pos));
        TEST_CHECK(pos == 35);
        TEST_MSG("mthlip $a0, $ac%u: pos %u", ac, pos);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_mips_dsp_accumulators", test_mips_dsp_accumulators},
             {"test_mips_dsp_control_fields", test_mips_dsp_control_fields},
             {"test_mips_dsp_reserved_accumulators",
              test_mips_dsp_reserved_accumulators},
             {"test_nanomips_dsp_mthlip", test_nanomips_dsp_mthlip},
             {NULL, NULL}};
