/* Original tests of the registers of SPARC V9 block transfers, NeverD
 * contributors, 2026-12-26. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Data = 0x20000, Doubles = 8 };

/* A block load or store moves eight double registers, the first of which is
 * a multiple of eight of them; with any other it is an illegal instruction,
 * and moves nothing. */
static void test_sparc64_block_registers(void)
{
    static const struct {
        const char *name;
        uint32_t insn; /* with [%o0] and ASI_BLK_P */
        bool stores;
    } rows[] = {
        {"ldda [%o0] #ASI_BLK_P", 0xc19a1e00, false},
        {"stda [%o0] #ASI_BLK_P", 0xc1ba1e00, true},
    };

    for (uint32_t i = 0; i < 2 * 32; i++) {
        const uint32_t rd = i / 2, insn = rows[i % 2].insn | rd << 25;
        const uint32_t first = (rd & 1) << 5 | (rd & 0x1e); /* of 64 */
        const bool legal = !(first & 15);
        const uint8_t code[] = {insn >> 24, insn >> 16, insn >> 8, insn};
        uint64_t value = 0, pattern[Doubles], is[Doubles];
        uc_engine *uc;
        uc_err err;
        int wrong = 0;

        OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_mem_map(uc, Code, 0x2000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, 0x2000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_read(uc, UC_SPARC_REG_PSTATE, &value));
        value |= 1 << 4;
        OK(uc_reg_write(uc, UC_SPARC_REG_PSTATE, &value));
        value = 4;
        OK(uc_reg_write(uc, UC_SPARC_REG_FPRS, &value));
        value = Data;
        OK(uc_reg_write(uc, UC_SPARC_REG_O0, &value));
        memset(pattern, 0xa5, sizeof(pattern));
        if (!rows[i % 2].stores) {
            OK(uc_mem_write(uc, Data, pattern, sizeof(pattern)));
        }

        err = uc_emu_start(uc, Code, Code + sizeof(code), 0, 0);
        OK(uc_mem_read(uc, Data, is, sizeof(is)));
        /* The registers of a new engine are zero. */
        for (int n = 0; n < Doubles; n++) {
            wrong += is[n] != (rows[i % 2].stores ? 0 : pattern[n]);
        }
        TEST_CHECK(err == (legal ? UC_ERR_OK : UC_ERR_INSN_INVALID) && !wrong);
        TEST_MSG("%s, %%f%u: %s, %d wrong doubles in memory", rows[i % 2].name,
                 first, uc_strerror(err), wrong);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_sparc64_block_registers", test_sparc64_block_registers},
             {NULL, NULL}};
