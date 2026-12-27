/* Original m68k packed decimal tests, NeverD contributors, 2026-12-26.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x1000, C = 1, V = 2, Z = 4, N = 8, X = 16 };

static uint32_t read_reg(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_reg(uc_engine *uc, int reg, uint32_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

typedef struct {
    uint8_t result;
    uint8_t ccr;
} Decimal;

/* D0 = D0 op D1, or the bytes in front of A0 and A1, or NBCD of either */
static Decimal run(int model, uint16_t word, uint8_t dest, uint8_t src,
                   uint32_t ccr)
{
    const bool memory = word >> 8 == 0x48 ? word & 0x20 : word & 8;
    const uint8_t code[2] = {word >> 8, word & 0xff};
    const uint32_t a0 = Code + 0x801, a1 = Code + 0x901;
    Decimal out = {0, 0};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, 2));
    OK(uc_mem_write(uc, a0 - 1, &dest, 1));
    OK(uc_mem_write(uc, a1 - 1, &src, 1));
    write_reg(uc, UC_M68K_REG_SR, ccr);
    write_reg(uc, UC_M68K_REG_D0, 0x55667700 | dest);
    write_reg(uc, UC_M68K_REG_D1, 0x11223300 | src);
    write_reg(uc, UC_M68K_REG_A0, a0);
    write_reg(uc, UC_M68K_REG_A1, a1);
    OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
    if (memory) {
        OK(uc_mem_read(uc, a0 - 1, &out.result, 1));
        TEST_CHECK(read_reg(uc, UC_M68K_REG_D0) == (0x55667700 | dest));
        TEST_CHECK(read_reg(uc, UC_M68K_REG_A0) == a0 - 1);
    } else {
        out.result = read_reg(uc, UC_M68K_REG_D0) & 0xff;
        TEST_CHECK(read_reg(uc, UC_M68K_REG_D0) == (0x55667700 | out.result));
    }
    out.ccr = read_reg(uc, UC_M68K_REG_SR) & 0x1f;
    OK(uc_close(uc));
    return out;
}

enum { ABCD, SBCD, NBCD };
static const uint16_t words[3][2] = {
    {0xc101, 0xc109}, /* abcd d1,d0 and abcd -(a1),-(a0) */
    {0x8101, 0x8109}, /* sbcd */
    {0x4800, 0x4820}, /* nbcd d0 and nbcd -(a0) */
};

/* Bytes that are no packed decimal digits, and N and V, which the manual
 * leaves open: each digit that has carried, or in a sum is above 9, is
 * corrected by 6. */
static void test_m68k_bcd_of_any_byte(void)
{
    static const struct {
        int op;
        uint8_t dest, src, x;
        uint8_t result, carry; /* X and C */
        uint8_t nv;            /* of the 68000 */
    } cases[] = {
        /* packed decimal digits */
        {ABCD, 0x19, 0x28, 0, 0x47, 0, 0},
        {ABCD, 0x79, 0x00, 1, 0x80, 0, N | V},
        {ABCD, 0x99, 0x01, 0, 0x00, X | C, 0},
        {SBCD, 0x42, 0x17, 0, 0x25, 0, 0},
        {SBCD, 0x00, 0x79, 0, 0x21, X | C, V},
        {SBCD, 0x00, 0x00, 1, 0x99, X | C, N},
        {NBCD, 0x21, 0, 0, 0x79, X | C, V},
        /* others */
        {ABCD, 0x00, 0x0a, 0, 0x10, 0, 0},
        {ABCD, 0x0f, 0x0f, 0, 0x24, 0, 0},
        {ABCD, 0xf0, 0x00, 0, 0x50, X | C, 0},
        {ABCD, 0xff, 0xff, 1, 0x65, X | C, 0},
        {ABCD, 0x3a, 0x40, 0, 0x80, 0, N | V},
        {SBCD, 0x00, 0x9a, 1, 0xff, X | C, N},
        {SBCD, 0x02, 0x0f, 0, 0x8d, X | C, N},
        {SBCD, 0xff, 0x00, 0, 0xff, 0, N},
        {NBCD, 0x9b, 0, 0, 0xff, X | C, N},
        {NBCD, 0xff, 0, 1, 0x9a, X | C, N},
    };
    static const int models[] = {UC_CPU_M68K_M68000, UC_CPU_M68K_M68020,
                                 UC_CPU_M68K_M68030, UC_CPU_M68K_M68040,
                                 UC_CPU_M68K_M68060};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int j = 0; j < 5; j++) {
            for (uint32_t in = 0; in < 32; in++) {
                /* Z is cleared, but not set. */
                const uint32_t z = cases[i].result ? 0 : in & Z;
                /* The 68020 clears V, and the 68040 keeps both. */
                const uint32_t nv = j == 0   ? cases[i].nv
                                    : j < 3 ? cases[i].nv & N
                                            : in & (N | V);
                const uint32_t want = cases[i].carry | z | nv;

                if ((in >> 4) != cases[i].x) {
                    continue;
                }
                for (int memory = 0; memory < 2; memory++) {
                    Decimal out = run(models[j], words[cases[i].op][memory],
                                      cases[i].dest, cases[i].src, in);

                    TEST_CHECK(out.result == cases[i].result &&
                               out.ccr == want);
                    TEST_MSG("case %d, model %d, memory %d, ccr %02x: %02x "
                             "with %02x, not %02x with %02x",
                             (int)i, models[j], memory, in, out.result,
                             out.ccr, cases[i].result, want);
                }
            }
        }
    }
}

TEST_LIST = {
    {"test_m68k_bcd_of_any_byte", test_m68k_bcd_of_any_byte},
    {NULL, NULL},
};
