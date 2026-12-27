/* Original tests of what a run that a callback starts leaves to the run around
 * it, NeverD contributors, 2026-12-25. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

/* No register of the API shows all that the code around a callback goes on
 * with: the instruction set, the IT state, the branch whose delay slot is
 * next and its condition, the target of an EXECUTE. A run that the callback
 * starts has its own, and the one around it goes on with what it had. */
enum { Code = 0x10000, Nested = 0x10100, Size = 0x1000 };

struct program {
    const char *name;
    uc_arch arch;
    int mode;
    int result; /* counts the instructions of the outer run */
    unsigned expected;
    int isa_bit;
    unsigned at; /* the instruction or block whose hook starts a run */
    unsigned size;
    const char *code;
    int nested_isa_bit;
    unsigned nested_end; /* before the end of its code: inside of something */
    unsigned nested_size;
    const char *nested;
};

#define CODE(bytes) sizeof(bytes) - 1, bytes
#define ARM UC_ARCH_ARM, UC_MODE_ARM, UC_ARM_REG_R0
#define MIPS UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, UC_MIPS_REG_2
#define SPARC                                                                  \
    UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, UC_SPARC_REG_O0
#define S390X UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, UC_S390X_REG_R2

/* movs r0, #0; adds r0, #1; b +2; nop; adds r0, #2; adds r0, #4 */
#define THUMB_CODE CODE("\0\x20\1\x30\0\xe0\0\xbf\2\x30\4\x30")
/* mov r5, #1; mov r6, #1 */
#define ARM_NESTED 8, CODE("\1\x50\xa0\xe3\1\x60\xa0\xe3")
/* mov r0, #0; add r0, r0, #1; b +4; nop; add r0, r0, #2; add r0, r0, #4 */
#define ARM_CODE                                                               \
    CODE("\0\0\xa0\xe3\1\0\x80\xe2\0\0\0\xea\0\0\xa0\xe1\2\0\x80\xe2"          \
         "\4\0\x80\xe2")
/* movs r5, #1; movs r6, #1 */
#define THUMB_NESTED 4, CODE("\1\x25\1\x26")
/* lghi %r2, 0; lghi %r1, 0; larl %r3, +18; ex %r1, 0(%r3); aghi %r2, 4;
 * j +8; aghi %r2, 1, which the EX executes */
#define EXECUTE_CODE                                                           \
    CODE("\xa7\x29\0\0\xa7\x19\0\0\xc0\x30\0\0\0\x09\x44\x10\x30\0\xa7\x2b"    \
         "\0\4\xa7\xf4\0\4\xa7\x2b\0\1")

static const struct program programs[] = {
    {"Thumb, an ARM run", ARM, 7, 1, 2, THUMB_CODE, 0, ARM_NESTED},
    {"Thumb, an ARM run from the first block", ARM, 7, 1, 0, THUMB_CODE, 0,
     ARM_NESTED},
    {"ARM, a Thumb run", ARM, 7, 0, 4, ARM_CODE, 1, THUMB_NESTED},
    {"ARM, a Thumb run from the first block", ARM, 7, 0, 0, ARM_CODE, 1,
     THUMB_NESTED},
    /* movs r5, #0; cmp r5, #1; it eq; addeq r6, #1; nop */
    {"Thumb, a run that ends in an IT block", ARM, 7, 1, 2, THUMB_CODE, 1, 6,
     CODE("\0\x25\1\x2d\x08\xbf\1\x36\0\xbf")},
    /* li $2, 0; li $3, 1; bnez $3, +12; addiu $2, $2, 1 (slot);
     * addiu $2, $2, 2 (skipped); addiu $2, $2, 4; the nested run:
     * li $4, 0; bnez $4, +12; nop; nop */
    {"MIPS, a branch in a delay slot", MIPS, 5, 0, 12,
     CODE("\x24\2\0\0\x24\3\0\1\x14\x60\0\2\x24\x42\0\1\x24\x42\0\2\x24\x42"
          "\0\4"),
     0, 16, CODE("\x24\4\0\0\x14\x80\0\2\0\0\0\0\0\0\0\0")},
    /* li $2, 0; lui $3, 1; ori $3, $3, 0x18; jr $3; addiu $2, $2, 1 (slot);
     * addiu $2, $2, 2 (skipped); addiu $2, $2, 4; the nested run:
     * lui $4, 1; ori $4, $4, 0x114; jr $4; nop; nop; nop */
    {"MIPS, a jump in a delay slot", MIPS, 5, 0, 16,
     CODE("\x24\2\0\0\x3c\3\0\1\x34\x63\0\x18\0\x60\0\x08\x24\x42\0\1\x24\x42"
          "\0\2\x24\x42\0\4"),
     0, 24,
     CODE("\x3c\4\0\1\x34\x84\1\x14\0\x80\0\x08\0\0\0\0\0\0\0\0\0\0\0\0")},
    /* mov 0, %o0; cmp %g0, %g0; be +12; add %o0, 1, %o0 (slot);
     * add %o0, 2, %o0 (skipped); add %o0, 4, %o0; the nested run:
     * cmp %g0, 1; be +16; nop; nop; nop */
    {"SPARC, a branch in a delay slot", SPARC, 5, 0, 12,
     CODE("\x90\x10\x20\0\x80\xa0\0\0\2\x80\0\3\x90\2\x20\1\x90\2\x20\2\x90\2"
          "\x20\4"),
     0, 20, CODE("\x80\xa0\x20\1\2\x80\0\4\1\0\0\0\1\0\0\0\1\0\0\0")},
    /* mov 0, %o0; sethi %hi(0x10000), %g3; or %g3, 0x18, %g3; jmp %g3;
     * add %o0, 1, %o0 (slot); add %o0, 2, %o0 (skipped); add %o0, 4, %o0 */
    {"SPARC, a run in the delay slot of a jump", SPARC, 5, 0, 16,
     CODE("\x90\x10\x20\0\7\0\0\x40\x86\x10\xe0\x18\x81\xc0\xc0\0\x90\2\x20\1"
          "\x90\2\x20\2\x90\2\x20\4"),
     0, 16, CODE("\x80\xa0\x20\1\1\0\0\0\1\0\0\0\1\0\0\0")},
    /* lghi %r5, 1; lghi %r6, 1 */
    {"s390x, a run from an EX", S390X, 5, 0, 14, EXECUTE_CODE, 0, 8,
     CODE("\xa7\x59\0\1\xa7\x69\0\1")},
};

static struct {
    uint64_t at;
    uint64_t begin, end;
    unsigned runs;
} n;

static void start_run(uc_engine *uc, uint64_t at)
{
    if (at == n.at && n.runs++ == 0) {
        OK(uc_emu_start(uc, n.begin, n.end, 0, 0));
    }
}

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    start_run(uc, at);
}

static void check(const struct program *p, int type, bool stops)
{
    const uint64_t end = Code + p->size;
    uint64_t result = 0;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(p->arch, p->mode, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, p->code, p->size));
    OK(uc_mem_write(uc, Nested, p->nested, p->nested_size));
    n.at = Code + p->at;
    n.begin = Nested | p->nested_isa_bit;
    n.end = Nested + p->nested_end;
    n.runs = 0;
    OK(uc_hook_add(uc, &hook, type, on_code, NULL, 1, 0));
    OK(uc_emu_start(uc, Code | p->isa_bit, end, 0, stops ? 100 : 0));
    OK(uc_reg_read(uc, p->result, &result));
    TEST_CHECK(n.runs == 1 && result == p->expected);
    TEST_MSG("%s, %s hook%s: %u runs, the result is %u, not %u", p->name,
             type == UC_HOOK_CODE ? "code" : "block",
             stops ? ", limited run" : "", n.runs, (unsigned)result,
             p->expected);
    OK(uc_close(uc));
}

static void test_nested_run_keeps_outer_state(void)
{
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        if (!uc_arch_supported(programs[i].arch)) {
            continue;
        }
        for (int limited = 0; limited < 2; limited++) {
            check(&programs[i], UC_HOOK_CODE, limited);
            if (programs[i].at == 0) {
                check(&programs[i], UC_HOOK_BLOCK, limited);
            }
        }
    }
}

TEST_LIST = {
    {"test_nested_run_keeps_outer_state", test_nested_run_keeps_outer_state},
    {NULL, NULL}};
