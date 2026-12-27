/* Original tests of the SPE's word shifts, NeverD contributors, 2026-12-26.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, SpeAvailable = 1 << 25 };

#define EV(op, d, a, b)                                                        \
    (4u << 26 | (uint32_t)(d) << 21 | (a) << 16 | (b) << 11 | (op))
enum { EVMERGEHI = 0x22c, EVMERGELO = 0x22d };
enum { EVSRWU = 0x220, EVSRWS = 0x221, EVSLW = 0x224 };

static uint32_t shifted(uint32_t op, uint32_t word, uint32_t count)
{
    const uint32_t sign = word >> 31 ? 0xffffffff : 0;

    count &= 63;
    switch (op) {
    case EVSLW:
        return count > 31 ? 0 : word << count;
    case EVSRWU:
        return count > 31 ? 0 : word >> count;
    default:
        return count > 31 ? sign
               : count    ? word >> count | sign << (32 - count)
                          : word;
    }
}

/* Each word is shifted by its own count of six bits: 32 to 63 leave nothing
 * of it but, behind an arithmetic shift, its sign. */
static void test_ppc_spe_word_shifts(void)
{
    static const struct {
        const char *name;
        uint32_t op;
    } shifts[] = {{"evslw", EVSLW}, {"evsrwu", EVSRWU}, {"evsrws", EVSRWS}};
    static const uint32_t counts[] = {0, 1, 7, 31, 32, 33, 63, 64, 0xffffffc1};
    static const uint32_t words[] = {0x80000001, 0x7fffffff, 0xa5c3960f};
    enum { Counts = sizeof(counts) / sizeof(counts[0]) };
    enum { Words = sizeof(words) / sizeof(words[0]) };

    for (size_t i = 0; i < sizeof(shifts) / sizeof(shifts[0]); i++) {
        for (size_t k = 0; k < Counts * Words; k++) {
            /* the high words in r3 and r5, the low ones in r4 and r6 */
            uint32_t r3 = words[k % Words], r4 = words[(k + 1) % Words];
            uint32_t r5 = counts[k / Words], r6 = counts[(k + 1) % Counts];
            const uint32_t code[] = {
                EV(EVMERGELO, 7, 3, 4),
                EV(EVMERGELO, 8, 5, 6),
                EV(shifts[i].op, 9, 7, 8),
                EV(EVMERGEHI, 10, 9, 9),
            };
            uint32_t high = 0, low = 0, msr = 0;
            uc_engine *uc;
            uc_err err;

            OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, &uc));
            OK(uc_ctl_set_cpu_model(uc, UC_CPU_PPC32_E500_V20));
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
            for (size_t n = 0; n < sizeof(code) / sizeof(code[0]); n++) {
                const uint8_t bytes[] = {code[n] >> 24, code[n] >> 16,
                                         code[n] >> 8, code[n]};

                OK(uc_mem_write(uc, Code + 4 * n, bytes, sizeof(bytes)));
            }
            OK(uc_reg_read(uc, UC_PPC_REG_MSR, &msr));
            msr |= SpeAvailable;
            OK(uc_reg_write(uc, UC_PPC_REG_MSR, &msr));
            OK(uc_reg_write(uc, UC_PPC_REG_3, &r3));
            OK(uc_reg_write(uc, UC_PPC_REG_4, &r4));
            OK(uc_reg_write(uc, UC_PPC_REG_5, &r5));
            OK(uc_reg_write(uc, UC_PPC_REG_6, &r6));

            err = uc_emu_start(uc, Code, Code + sizeof(code), 0, 0);
            OK(uc_reg_read(uc, UC_PPC_REG_9, &low));
            OK(uc_reg_read(uc, UC_PPC_REG_10, &high));
            TEST_CHECK(err == UC_ERR_OK &&
                       high == shifted(shifts[i].op, r3, r5) &&
                       low == shifted(shifts[i].op, r4, r6));
            TEST_MSG("%s: %s, %08x and %08x by %u and %u give %08x and %08x",
                     shifts[i].name, uc_strerror(err), r3, r4, r5 & 63,
                     r6 & 63, high, low);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_ppc_spe_word_shifts", test_ppc_spe_word_shifts},
             {NULL, NULL}};
