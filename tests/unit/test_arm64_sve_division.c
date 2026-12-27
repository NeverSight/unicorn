/* An original test of the SVE shift that divides, NeverD contributors,
 * 2026-12-27. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Size = 0x1000, Bytes = 16 };

static uc_engine *open_with_sve(void)
{
    uc_arm64_cp_reg cptr_el3 = {
        .crn = 1, .crm = 1, .op0 = 3, .op1 = 6, .op2 = 2, .val = 0x100};
    const uint32_t cpacr = 0x330000;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &cptr_el3)); /* no trap to EL3 */
    OK(uc_reg_write(uc, UC_ARM64_REG_CPACR_EL1, &cpacr));
    return uc;
}

/* The element of WIDTH bits at the bottom of VALUE, divided by 2 to the power
 * of SHIFT and rounded toward zero */
static uint64_t divided(uint64_t value, unsigned width, unsigned shift)
{
    const uint64_t mask = UINT64_MAX >> (64 - width);
    const bool negative = value >> (width - 1) & 1;
    uint64_t size = (negative ? 0 - value : value) & mask;

    size = shift < width ? size >> shift : 0;
    return (negative ? 0 - size : size) & mask;
}

/* ASRD <Zdn>.<T>, <Pg>/M, <Zdn>.<T>, #<const> */
static void test_asrd(void)
{
    static const uint64_t values[][2] = {
        {0x8000000000000000, 0x7fffffffffffffff},
        {0xffffffffffffffff, 0x0000000000000001},
        {0x8001ff80fffe8181, 0xfedcba9876543210},
        {0xc123456789abcdef, 0x80000000ffffffff},
    };
    uc_engine *uc;

    if (!uc_arch_supported(UC_ARCH_ARM64)) {
        return;
    }
    uc = open_with_sve();
    for (unsigned width = 8; width <= 64; width *= 2) {
        for (unsigned shift = 1; shift <= width; shift++) {
            const unsigned size = 2 * width - shift;
            const uint32_t code[] = {
                LEINT32(0x2518e3e0), /* ptrue p0.b */
                LEINT32(0x04048000 | (size >> 5) << 22 | (size >> 3 & 3) << 8 |
                        (size & 7) << 5),
            };

            OK(uc_mem_write(uc, Code, code, sizeof(code)));
            OK(uc_ctl_remove_cache(uc, Code, Code + sizeof(code)));
            for (size_t i = 0; i < sizeof(values) / sizeof(*values); i++) {
                uint64_t z0[2] = {values[i][0], values[i][1]};
                uint64_t expected[2] = {0, 0};

                for (unsigned bit = 0; bit < 8 * Bytes; bit += width) {
                    expected[bit / 64] |=
                        divided(z0[bit / 64] >> bit % 64, width, shift)
                        << bit % 64;
                }
                OK(uc_reg_write(uc, UC_ARM64_REG_Q0, z0));
                OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
                OK(uc_reg_read(uc, UC_ARM64_REG_Q0, z0));
                TEST_CHECK(z0[0] == expected[0] && z0[1] == expected[1]);
                TEST_MSG("elements of %u bits, shift %u: %016" PRIx64
                         "%016" PRIx64 ", not %016" PRIx64 "%016" PRIx64,
                         width, shift, z0[1], z0[0], expected[1], expected[0]);
            }
        }
    }
    OK(uc_close(uc));
}

TEST_LIST = {{"test_asrd", test_asrd}, {NULL, NULL}};
