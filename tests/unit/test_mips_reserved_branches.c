/* Original tests of MIPS encodings the translators have no meaning for,
 * NeverD contributors, 2026-12-26. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Cu1 = 1 << 29, ReservedInstruction = 20 };

typedef struct Taken {
    unsigned calls;
    uint32_t number;
    uint32_t pc;
} Taken;

static void on_interrupt(uc_engine *uc, uint32_t number, void *user_data)
{
    Taken *taken = user_data;

    taken->calls++;
    taken->number = number;
    OK(uc_reg_read(uc, UC_MIPS_REG_PC, &taken->pc));
    OK(uc_emu_stop(uc));
}

/* Runs `size` bytes of code of a big-endian 32-bit CPU with its FPU on;
 * `isa` is the bit of an address that selects the compressed encodings. */
static uc_err run_code(int model, unsigned isa, const uint8_t *code,
                       size_t size, uint32_t *a0, uint32_t *ra, Taken *taken)
{
    uint32_t status = 0;
    uc_engine *uc;
    uc_hook hook;
    uc_err err;

    memset(taken, 0, sizeof(*taken));
    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, Code, 0x2000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, size));
    OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
    status |= Cu1;
    OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
    OK(uc_reg_write(uc, UC_MIPS_REG_A0, a0));
    OK(uc_reg_write(uc, UC_MIPS_REG_RA, ra));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, taken, 1, 0));
    err = uc_emu_start(uc, Code | isa, Code + size, 0, 0);
    OK(uc_reg_read(uc, UC_MIPS_REG_A0, a0));
    OK(uc_reg_read(uc, UC_MIPS_REG_RA, ra));
    OK(uc_close(uc));
    return err;
}

/* cmp.cond.fmt has 22 conditions in a field of five bits. */
static void test_mips_r6_reserved_conditions(void)
{
    const uint32_t conditions = 0x0e0effff;

    for (uint32_t i = 0; i < 128; i++) {
        const uint32_t cond = i & 31, wide = i >> 5 & 1, micro = i >> 6;
        const bool reserved = !(conditions >> cond & 1);
        /* cmp.cond.s $f0, $f2, $f4 or cmp.cond.d */
        const uint32_t insn =
            micro ? 0x54000000 | 4 << 21 | 2 << 16 | cond << 6 | wide << 4 | 5
                  : 0x46800000 | wide << 21 | 4 << 16 | 2 << 11 | cond;
        const uint8_t code[] = {insn >> 24, insn >> 16, insn >> 8, insn};
        uint32_t a0 = 0, ra = 0;
        Taken taken;
        uc_err err;

        err = run_code(UC_CPU_MIPS32_MIPS32R6_GENERIC, micro, code,
                       sizeof(code), &a0, &ra, &taken);
        TEST_CHECK(err == UC_ERR_OK && taken.calls == (reserved ? 1 : 0) &&
                   (!reserved || (taken.number == ReservedInstruction &&
                                  taken.pc == Code)));
        TEST_MSG("%s cmp.cond.%s, condition %u: %s, %u exceptions, the last "
                 "%u at %x",
                 micro ? "microMIPS" : "MIPS", wide ? "d" : "s", cond,
                 uc_strerror(err), taken.calls, taken.number, taken.pc);
    }
}

/* A branch on an FPU condition in a delay slot is as reserved there as one
 * on registers. */
static void test_mips_branch_in_slot(void)
{
    static const struct {
        const char *name;
        int model;
        unsigned isa;
        const char *code[2]; /* with a branch on registers, and on the FPU */
        size_t size;
    } rows[] = {
        /* jr $ra; beq $4, $5, 8 or bc1f 8 */
        {"behind jr", UC_CPU_MIPS32_74KF, 0,
         {"\x03\xe0\x00\x08\x10\x85\x00\x01",
          "\x03\xe0\x00\x08\x45\x00\x00\x01"},
         8},
        /* b 8; beq $4, $5, 8 or bc1t 8 */
        {"behind b", UC_CPU_MIPS32_74KF, 0,
         {"\x10\x00\x00\x01\x10\x85\x00\x01",
          "\x10\x00\x00\x01\x45\x01\x00\x01"},
         8},
        /* beq $4, $5, 8; bne $4, $5, 8 or bc1tl 8 */
        {"behind beq", UC_CPU_MIPS32_74KF, 0,
         {"\x10\x85\x00\x01\x14\x85\x00\x01",
          "\x10\x85\x00\x01\x45\x03\x00\x01"},
         8},
        /* jalr $6; beq $4, $5, 8 or bc1f 8 */
        {"behind jalr16", UC_CPU_MIPS32_MICROMIPS32R2_GENERIC, 1,
         {"\x45\xc6\x94\xa4\x00\x02", "\x45\xc6\x43\x80\x00\x02"}, 6},
    };

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        Taken taken[2];
        uc_err err[2];

        for (int fpu = 0; fpu < 2; fpu++) {
            uint32_t a0 = 0, ra = Code + 0x100;

            err[fpu] = run_code(rows[i].model, rows[i].isa,
                                (const uint8_t *)rows[i].code[fpu],
                                rows[i].size, &a0, &ra, &taken[fpu]);
        }
        TEST_CHECK(taken[0].calls == 1 &&
                   taken[0].number == ReservedInstruction && err[1] == err[0] &&
                   taken[1].calls == 1 && taken[1].number == taken[0].number &&
                   taken[1].pc == taken[0].pc);
        TEST_MSG("%s: %s, exception %u at %x, and %s, exception %u at %x",
                 rows[i].name, uc_strerror(err[0]), taken[0].number,
                 taken[0].pc, uc_strerror(err[1]), taken[1].number,
                 taken[1].pc);
    }
}

TEST_LIST = {
    {"test_mips_r6_reserved_conditions", test_mips_r6_reserved_conditions},
    {"test_mips_branch_in_slot", test_mips_branch_in_slot},
    {NULL, NULL}};
