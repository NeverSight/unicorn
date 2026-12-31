/* Modified by NeverD contributors, 2026-12-30: native register widths. */
/* Original tests of the address spaces of SPARC V8, NeverD contributors,
 * 2026-12-26. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Data = 0x20000, Supervisor = 1 << 7 };

/* Whatever the number of its address space, an instruction does its access
 * or fails in the emulated CPU, not in the host. */
static void test_sparc32_every_asi(void)
{
    static const struct {
        const char *name;
        uint32_t op3;
    } insns[] = {{"lda", 0x10},   {"lduba", 0x11}, {"lduha", 0x12},
                 {"ldda", 0x13},  {"sta", 0x14},   {"stba", 0x15},
                 {"stha", 0x16},  {"stda", 0x17},  {"ldsba", 0x19},
                 {"ldsha", 0x1a}, {"swapa", 0x1f}, {"ldstuba", 0x1d}};
    static const int models[] = {UC_CPU_SPARC32_LEON3,
                                 UC_CPU_SPARC32_TI_SUPERSPARC_II};
    enum { Insns = sizeof(insns) / sizeof(insns[0]) };
    enum { Models = sizeof(models) / sizeof(models[0]) };

    for (uint32_t i = 0; i < 256 * Insns * Models; i++) {
        const uint32_t asi = i % 256, kind = i / 256 % Insns;
        /* with %l0 and [%o0] */
        const uint32_t insn = 0xe0020000 | insns[kind].op3 << 19 | asi << 5;
        const uint8_t code[] = {insn >> 24, insn >> 16, insn >> 8, insn};
        uint32_t psr = 0, address = Data, from = Data + 0x100;
        uc_engine *uc;
        uc_err err;

        OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, models[i / 256 / Insns]));
        OK(uc_mem_map(uc, Code, 0x2000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, 0x2000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_read(uc, UC_SPARC_REG_PSR, &psr));
        psr |= Supervisor;
        OK(uc_reg_write(uc, UC_SPARC_REG_PSR, &psr));
        OK(uc_reg_write(uc, UC_SPARC_REG_O0, &address));
        /* what a block copy stores is an address */
        OK(uc_reg_write(uc, UC_SPARC_REG_L0, &from));
        err = uc_emu_start(uc, Code, Code + sizeof(code), 0, 0);
        TEST_CHECK(err == UC_ERR_OK || err == UC_ERR_EXCEPTION);
        TEST_MSG("model %d, %s [%%o0] %#x: %s", models[i / 256 / Insns],
                 insns[kind].name, asi, uc_strerror(err));
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_sparc32_every_asi", test_sparc32_every_asi}, {NULL, NULL}};
