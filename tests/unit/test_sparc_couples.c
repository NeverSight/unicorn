/* Original tests of SPARC branches in delay slots, NeverD contributors,
 * 2026-12-26. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* subcc %i0, 1, %g0; the couple; an instruction per register that counts how
 * often it is executed, from %g1 on. */
enum { Code = 0x10000, First = 3, Slots = 14, End = 4 * (First + Slots) };
enum { FirstTarget = 4 * (First + 4), SecondTarget = 4 * (First + 9) };

typedef struct Branch {
    const char *name;
    uint32_t insn; /* without its displacement */
    bool annuls;
    enum { Never, Always, IfEqual, IfNotEqual } when;
} Branch;

static const Branch branches[] = {
    {"ba", 0x10800000, false, Always},
    {"ba,a", 0x30800000, true, Always},
    {"bn", 0x00800000, false, Never},
    {"bn,a", 0x20800000, true, Never},
    {"be", 0x02800000, false, IfEqual},
    {"be,a", 0x22800000, true, IfEqual},
    {"bne", 0x12800000, false, IfNotEqual},
    {"bne,a", 0x32800000, true, IfNotEqual},
    {"fba", 0x11800000, false, Always},
    {"fba,a", 0x31800000, true, Always},
    {"fbn", 0x01800000, false, Never},
    {"fbn,a", 0x21800000, true, Never},
};
enum { Branches = sizeof(branches) / sizeof(branches[0]) };

static const int counters[Slots] = {
    UC_SPARC_REG_G1, UC_SPARC_REG_G2, UC_SPARC_REG_G3, UC_SPARC_REG_G4,
    UC_SPARC_REG_G5, UC_SPARC_REG_G6, UC_SPARC_REG_G7, UC_SPARC_REG_O0,
    UC_SPARC_REG_O1, UC_SPARC_REG_O2, UC_SPARC_REG_O3, UC_SPARC_REG_O4,
    UC_SPARC_REG_O5, UC_SPARC_REG_O6,
};

/* What the architecture does with PC and nPC. */
static void follow(const Branch *branch, uint32_t target, bool equal,
                   uint32_t *pc, uint32_t *npc)
{
    const bool taken = branch->when == Always ||
                       (branch->when == IfEqual && equal) ||
                       (branch->when == IfNotEqual && !equal);
    const uint32_t slot = *npc;

    if (taken && branch->when == Always && branch->annuls) {
        *pc = target;
        *npc = target + 4;
    } else if (taken) {
        *pc = slot;
        *npc = target;
    } else {
        *pc = slot + (branch->annuls ? 4 : 0);
        *npc = *pc + 4;
    }
}

static void write_insn(uc_engine *uc, uint32_t at, uint32_t insn)
{
    const uint8_t bytes[] = {insn >> 24, insn >> 16, insn >> 8, insn};

    OK(uc_mem_write(uc, Code + at, bytes, sizeof(bytes)));
}

static void enable_fpu(uc_engine *uc, int mode)
{
    const int reg =
        mode == UC_MODE_SPARC64 ? UC_SPARC_REG_PSTATE : UC_SPARC_REG_PSR;
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    value |= mode == UC_MODE_SPARC64 ? 1 << 4 : 1 << 12;
    OK(uc_reg_write(uc, reg, &value));
    if (mode == UC_MODE_SPARC64) {
        value = 4;
        OK(uc_reg_write(uc, UC_SPARC_REG_FPRS, &value));
    }
}

static void check_couple(int mode, const Branch *first, const Branch *second,
                         bool equal)
{
    uint8_t want[Slots] = {0};
    uint32_t pc = 4, npc = 8;
    uint64_t value = equal;
    uc_engine *uc;
    uc_err err;
    int wrong = -1;

    while (pc < End) {
        if (pc == 4) {
            follow(first, FirstTarget, equal, &pc, &npc);
        } else if (pc == 8) {
            follow(second, SecondTarget, equal, &pc, &npc);
        } else {
            want[pc / 4 - First]++;
            pc = npc;
            npc += 4;
        }
    }

    OK(uc_open(UC_ARCH_SPARC, mode | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, Code, 0x2000, UC_PROT_ALL));
    write_insn(uc, 0, 0x80a62001); /* subcc %i0, 1, %g0 */
    write_insn(uc, 4, first->insn | (FirstTarget - 4) / 4);
    write_insn(uc, 8, second->insn | (SecondTarget - 8) / 4);
    for (uint32_t i = 0; i < Slots; i++) {
        /* add %r, 1, %r; %g1 is the register 1 */
        write_insn(uc, 4 * (First + i),
                   0x80002001 | (i + 1) << 25 | (i + 1) << 14);
    }
    enable_fpu(uc, mode);
    OK(uc_reg_write(uc, UC_SPARC_REG_I0, &value));
    value = 0;
    for (int i = 0; i < Slots; i++) {
        OK(uc_reg_write(uc, counters[i], &value));
    }

    err = uc_emu_start(uc, Code, Code + End, 0, 100);
    for (int i = Slots - 1; i >= 0; i--) {
        value = 0;
        OK(uc_reg_read(uc, counters[i], &value));
        if (value != want[i]) {
            wrong = i;
        }
    }
    TEST_CHECK(err == UC_ERR_OK && wrong < 0);
    TEST_MSG("SPARC%d %s; %s, %s: %s, the first instruction executed a wrong "
             "number of times is number %d",
             mode == UC_MODE_SPARC64 ? 64 : 32, first->name, second->name,
             equal ? "equal" : "not equal", uc_strerror(err), wrong);
    OK(uc_close(uc));
}

/* The second branch of a couple is the delay slot of the first, and what it
 * does to PC and nPC does not depend on that. */
static void test_sparc_branch_couples(void)
{
    static const int modes[] = {UC_MODE_SPARC32, UC_MODE_SPARC64};

    for (int i = 0; i < 2 * 2 * Branches * Branches; i++) {
        check_couple(modes[i / 2 % 2], &branches[i / 4 % Branches],
                     &branches[i / 4 / Branches], i % 2);
    }
}

TEST_LIST = {{"test_sparc_branch_couples", test_sparc_branch_couples},
             {NULL, NULL}};
