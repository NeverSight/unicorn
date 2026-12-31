/* Original tests of registers that memory callbacks write, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
/* Modified by NeverD contributors, 2026-12-30: partially written batches
 * and native register widths in memory callbacks, zero registers. */
#include "run_targets.h"

/* A register that a memory callback writes holds for the code behind the
 * access, also when the access is made by a helper and the translator has the
 * register in a host one. Each program adds 1 to a register, accesses memory
 * and copies the register. */
enum { Code = 0x10000, Data = 0x20000, Size = 0x4000, Written = 0x1234 };

struct program {
    const char *name;
    uc_arch arch;
    int mode, cpu;
    int written, copy;
    int base[2]; /* point to memory */
    unsigned size;
    const char *code;
};

#define X86 UC_ARCH_X86, UC_MODE_64, -1
#define ARM64 UC_ARCH_ARM64, UC_MODE_ARM
#define ARM UC_ARCH_ARM, UC_MODE_ARM, -1
#define S390X UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1
#define PPC32 UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, -1
#define M68K UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_CPU_M68K_M68040
#define SPARC32 UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, -1
#define SPARC64 UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, -1
#define MIPS32 UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, -1
#define RISCV64 UC_ARCH_RISCV, UC_MODE_RISCV64, -1
#define CODE(bytes) sizeof(bytes) - 1, bytes

/* add rbx, 1; the access; mov rdx, rbx */
#define X86_CODE(bytes) CODE("\x48\x83\xc3\1" bytes "\x48\x89\xda")
#define X86_REGS UC_X86_REG_RBX, UC_X86_REG_RDX, {UC_X86_REG_RDI}
/* add x3, x3, #1; the access; mov x4, x3 */
#define ARM64_CODE(bytes) CODE("\x63\4\0\x91" bytes "\xe4\3\3\xaa")
#define ARM64_REGS UC_ARM64_REG_X3, UC_ARM64_REG_X4, {UC_ARM64_REG_X1}
/* add r3, r3, #1; the access; mov r4, r3 */
#define ARM_CODE(bytes) CODE("\1\x30\x83\xe2" bytes "\3\x40\xa0\xe1")
#define ARM_REGS UC_ARM_REG_R3, UC_ARM_REG_R4, {UC_ARM_REG_R1}
/* ahi %r3, 1; the access; lgr %r5, %r3 */
#define S390X_CODE(bytes) CODE("\xa7\x3a\0\1" bytes "\xb9\4\0\x53")
#define S390X_REGS                                                             \
    UC_S390X_REG_R3, UC_S390X_REG_R5, {UC_S390X_REG_R2, UC_S390X_REG_R4}
/* addi 3, 3, 1; the access; mr 5, 3 */
#define PPC_CODE(bytes) CODE("\x38\x63\0\1" bytes "\x7c\x65\x1b\x78")
#define PPC_REGS UC_PPC_REG_3, UC_PPC_REG_5, {UC_PPC_REG_4}
/* addq.l #1, %d3; the access; move.l %d3, %d5 */
#define M68K_CODE(bytes) CODE("\x52\x83" bytes "\x2a\3")
#define M68K_REGS UC_M68K_REG_D3, UC_M68K_REG_D5, {UC_M68K_REG_A0}
/* add %g3, 1, %g3; the access; mov %g3, %g4 */
#define SPARC_CODE(bytes) CODE("\x86\0\xe0\1" bytes "\x88\x10\0\3")
#define SPARC_REGS UC_SPARC_REG_G3, UC_SPARC_REG_G4, {UC_SPARC_REG_G2}
/* addiu $3, $3, 1; the access; move $4, $3 */
#define MIPS_CODE(bytes) CODE("\1\0\x63\x24" bytes "\x25\x20\x60\0")
#define MIPS_REGS UC_MIPS_REG_3, UC_MIPS_REG_4, {UC_MIPS_REG_5}
/* addi x3, x3, 1; the access; mv x4, x3 */
#define RISCV_CODE(bytes) CODE("\x93\x81\x11\0" bytes "\x13\x82\1\0")
#define RISCV_REGS UC_RISCV_REG_X3, UC_RISCV_REG_X4, {UC_RISCV_REG_X5}

static const struct program programs[] = {
    {"x86 mov", X86, X86_REGS, X86_CODE("\x48\x89\7")},
    {"x86 fxsave", X86, X86_REGS, X86_CODE("\x0f\xae\7")},
    {"x86 fxrstor", X86, X86_REGS, X86_CODE("\x0f\xae\x0f")},
    {"x86 fstp m80", X86, X86_REGS, X86_CODE("\xdb\x3f")},
    {"arm64 dc zva", ARM64, -1, ARM64_REGS, ARM64_CODE("\x21\x74\x0b\xd5")},
    {"arm64 str", ARM64, -1, ARM64_REGS, ARM64_CODE("\x20\0\0\xf9")},
    {"arm64 casp", ARM64, UC_CPU_ARM64_MAX, ARM64_REGS,
     ARM64_CODE("\x26\x7c\x28\x48")},
    {"arm64 ldxp; stxp", ARM64, -1, ARM64_REGS,
     ARM64_CODE("\x26\x7c\x7f\xc8\x26\x1c\x25\xc8")},
    {"arm strd", ARM, ARM_REGS, ARM_CODE("\xf0\x60\xc1\xe1")},
    {"arm ldr", ARM, ARM_REGS, ARM_CODE("\0\0\x91\xe5")},
    {"arm strb", ARM, ARM_REGS, ARM_CODE("\0\0\xc1\xe5")},
    {"s390x mvc", S390X, S390X_REGS, S390X_CODE("\xd2\7\x20\0\x40\0")},
    {"s390x clc", S390X, S390X_REGS, S390X_CODE("\xd5\x0a\x20\0\x40\0")},
    {"s390x xc", S390X, S390X_REGS, S390X_CODE("\xd7\x0a\x20\0\x40\0")},
    {"s390x stg", S390X, S390X_REGS, S390X_CODE("\xe3\0\x20\0\0\x24")},
    {"ppc dcbz", PPC32, PPC_REGS, PPC_CODE("\x7c\0\x27\xec")},
    {"ppc stmw", PPC32, PPC_REGS, PPC_CODE("\xbf\xa4\0\0")},
    {"ppc stw", PPC32, PPC_REGS, PPC_CODE("\x90\4\0\0")},
    {"m68k move", M68K, M68K_REGS, M68K_CODE("\x20\x80")},
    {"m68k bfset", M68K, M68K_REGS, M68K_CODE("\xee\xd0\0\x08")},
    {"m68k movem", M68K, M68K_REGS, M68K_CODE("\x48\xd0\0\xc3")},
    {"sparc32 st", SPARC32, SPARC_REGS, SPARC_CODE("\xc2\x20\x80\0")},
    {"sparc32 std", SPARC32, SPARC_REGS, SPARC_CODE("\xd0\x38\x80\0")},
    {"sparc64 lduba, no fault", SPARC64, SPARC_REGS,
     SPARC_CODE("\xc2\x88\x90\x40")},
    {"mips swl", MIPS32, MIPS_REGS, MIPS_CODE("\3\0\xa2\xa8")},
    {"mips ll; sc", MIPS32, MIPS_REGS, MIPS_CODE("\0\0\xa2\xc0\0\0\xa2\xe0")},
    {"riscv sd", RISCV64, RISCV_REGS, RISCV_CODE("\x23\xb0\x12\0")},
    {"riscv amoadd.d", RISCV64, RISCV_REGS, RISCV_CODE("\x2f\xb3\x12\0")},
};

static struct {
    int written;
    bool wide;
    unsigned calls;
} c;

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                      int64_t value, void *user_data)
{
    const uint64_t wide = Written;
    const uint32_t low = Written;

    if (c.calls++ == 0) {
        OK(uc_reg_write(uc, c.written, c.wide ? (const void *)&wide
                                              : (const void *)&low));
    }
}

static uc_engine *open_program(const struct program *p)
{
    const bool wide = wide_words(p->arch, p->mode);
    uc_engine *uc;

    OK(uc_open(p->arch, p->mode, &uc));
    if (p->cpu >= 0) {
        OK(uc_ctl_set_cpu_model(uc, p->cpu));
    }
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, p->code, p->size));
    for (unsigned i = 0; i < 2 && p->base[i]; i++) {
        const uint64_t data = Data + 0x800 + 0x1000 * i;

        write_word(uc, p->base[i], data, wide);
    }
    write_word(uc, p->written, 5, wide);
    return uc;
}

static void check(const struct program *p, int type)
{
    uint64_t written, copy;
    uc_engine *uc = open_program(p);
    uc_hook hook;

    c.written = p->written;
    c.wide = wide_words(p->arch, p->mode);
    c.calls = 0;
    OK(uc_hook_add(uc, &hook, type, on_access, NULL, 1, 0));
    OK(uc_emu_start(uc, Code, Code + p->size, 0, 0));
    written = read_word(uc, p->written);
    copy = read_word(uc, p->copy);
    OK(uc_close(uc));
    if (c.calls) {
        TEST_CHECK(written == Written && copy == Written);
        TEST_MSG("%s, the callback of a %s: the register is %llx, its copy "
                 "%llx",
                 p->name, type == UC_HOOK_MEM_READ ? "read" : "write",
                 (unsigned long long)written, (unsigned long long)copy);
    }
}

static void test_callback_register_writes(void)
{
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        if (uc_arch_supported(programs[i].arch)) {
            unsigned calls;

            check(&programs[i], UC_HOOK_MEM_WRITE);
            calls = c.calls;
            check(&programs[i], UC_HOOK_MEM_READ);
            TEST_CHECK(calls + c.calls);
            TEST_MSG("%s accesses no memory", programs[i].name);
        }
    }
}

enum { Registers = 512, Width = 64 };

static void on_nothing(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                       int64_t value, void *user_data)
{
}

static void read_registers(const struct program *p, bool hooked,
                           uint8_t values[Registers][Width])
{
    uc_engine *uc = open_program(p);
    uc_hook hook;

    if (hooked) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       on_nothing, NULL, 1, 0));
    }
    OK(uc_emu_start(uc, Code, Code + p->size, 0, 0));
    memset(values, 0, Registers * Width);
    for (int i = 1; i < Registers; i++) {
        /* Not every number is that of a register. */
        uc_reg_read(uc, i, values[i]);
    }
    OK(uc_close(uc));
}

/* A callback that does nothing leaves every register as it is without one,
 * also those that tell of the last exception. */
static void test_idle_callback(void)
{
    static uint8_t plain[Registers][Width], again[Registers][Width],
        hooked[Registers][Width];

    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        const struct program *p = &programs[i];

        if (!uc_arch_supported(p->arch)) {
            continue;
        }
        read_registers(p, false, plain);
        read_registers(p, false, again);
        read_registers(p, true, hooked);
        for (int j = 1; j < Registers; j++) {
            /* A clock differs from run to run. */
            const bool same = !memcmp(plain[j], again[j], Width);

            TEST_CHECK(!same || !memcmp(plain[j], hooked[j], Width));
            TEST_MSG("%s: register %d differs", p->name, j);
        }
    }
}

/* A register batch commits its successful prefix. A callback that writes
 * the PC there must leave the current instruction even when a later write
 * fails. A failure on the PC itself must let the instruction run. */
enum batch_failure { SmallPC, SmallNext, InvalidNext };
struct redirect {
    const struct run_target *t;
    enum batch_failure failure;
};

static void redirect_before_error(uc_engine *uc, uint64_t address,
                                  uint32_t size, void *opaque)
{
    const struct redirect *r = opaque;
    const struct run_target *t = r->t;
    const bool wide = wide_words(t->arch, t->mode);
    uint64_t pc = (address + 2 * t->size) | t->isa_bit;
    uint32_t low = pc;
    void *target = wide ? (void *)&pc : (void *)&low;
    uint64_t invalid = UINT64_MAX;
    uint32_t invalid_low = UINT32_MAX;
    int regs[] = {t->pc, t->reg, t->reg};

    if (r->failure == InvalidNext) {
        /* CR8 is four bits. A RISC-V PC cannot be odd. */
        regs[1] = t->arch == UC_ARCH_X86 ? UC_X86_REG_CR8 : t->pc;
        void *values[] = {target, wide ? (void *)&invalid : (void *)&invalid_low,
                          target};
        uc_assert_err(UC_ERR_ARG, uc_reg_write_batch(uc, regs, values, 3));
    } else {
        const void *values[] = {target, target, target};
        size_t width = wide ? sizeof(pc) : sizeof(low);
        size_t sizes[] = {width, width, width};
        sizes[r->failure == SmallPC ? 0 : 1] = 0;
        uc_assert_err(UC_ERR_OVERFLOW,
                      uc_reg_write_batch2(uc, regs, values, sizes, 3));
    }
}

static void test_partial_batch_redirect(void)
{
    enum { Begin = 0x4000, Instructions = 5 };
    FOREACH_RUN_TARGET(t)
    {
        for (unsigned i = SmallPC; i <= InvalidNext; i++) {
            struct redirect r = {t, (enum batch_failure)i};
            uc_engine *uc;
            uc_hook hook;

            if (i == InvalidNext && t->arch != UC_ARCH_RISCV &&
                !(t->arch == UC_ARCH_X86 && t->mode == UC_MODE_64)) {
                continue;
            }
            TEST_CASE(t->name);
            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Begin, Size, UC_PROT_ALL));
            run_target_fill(t, uc, Begin, Instructions);
            run_target_write(uc, t->reg, Written);
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, redirect_before_error, &r,
                           Begin, Begin));
            OK(uc_emu_start(uc, Begin | t->isa_bit,
                            Begin + Instructions * t->size, 0, 0));
            TEST_CHECK(run_target_read(uc, t->reg) ==
                       Written + Instructions - (i == SmallPC ? 0 : 2));
            TEST_MSG("batch failure %u", i);
            OK(uc_close(uc));
        }
    }
}

struct zero_write {
    int reg;
    unsigned calls;
};

static void write_zero_register(uc_engine *uc, uint64_t pc, uint32_t size,
                                void *data)
{
    struct zero_write *w = data;
    w->calls++;
    run_target_write(uc, w->reg, UINT64_MAX);
    TEST_CHECK(run_target_read(uc, w->reg) == 0);
}

/* Write the zero register in a saved context and again just before an
 * instruction adds one to it. The API and the instruction must agree. */
static void test_zero_registers(void)
{
    FOREACH_RUN_TARGET(t)
    {
        struct zero_write w = {0};
        const char *add;
        uc_engine *uc;
        uc_context *ctx;
        uc_hook hook;
        uint64_t ones = UINT64_MAX, got = 0;
        size_t width = wide_words(t->arch, t->mode) ? 8 : 4;
        size_t size = width - 1;

        switch (t->arch) {
        case UC_ARCH_MIPS:
            w.reg = UC_MIPS_REG_ZERO;
            add = t->mode & UC_MODE_BIG_ENDIAN ? "\x24\x02\0\1" : "\1\0\2\x24";
            break;
        case UC_ARCH_RISCV:
            w.reg = UC_RISCV_REG_ZERO;
            add = "\x13\x05\x10\0";
            break;
        case UC_ARCH_SPARC:
            w.reg = UC_SPARC_REG_G0;
            add = "\x90\0\x20\1";
            break;
        default:
            continue;
        }

        TEST_CASE(t->name);
        OK(uc_open(t->arch, t->mode, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, add, t->size));
        run_target_write(uc, t->reg, Written);
        uc_assert_err(UC_ERR_OVERFLOW, uc_reg_write2(uc, w.reg, &ones, &size));
        OK(uc_context_alloc(uc, &ctx));
        OK(uc_context_save(uc, ctx));
        size = sizeof(ones);
        OK(uc_context_reg_write2(ctx, w.reg, &ones, &size));
        TEST_CHECK(size == width);
        memset(&got, 0xa5, width);
        OK(uc_context_reg_read2(ctx, w.reg, &got, &size));
        TEST_CHECK(size == width && got == 0);
        OK(uc_context_restore(uc, ctx));
        OK(uc_context_free(ctx));
        TEST_CHECK(run_target_read(uc, t->reg) == Written);
        TEST_CHECK(run_target_read(uc, w.reg) == 0);

        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, write_zero_register, &w,
                       Code, Code));
        OK(uc_emu_start(uc, Code, Code + t->size, 0, 0));
        TEST_CHECK(w.calls == 1);
        TEST_CHECK(run_target_read(uc, w.reg) == 0);
        TEST_CHECK(run_target_read(uc, t->reg) == 1);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_zero_registers", test_zero_registers},
             {"test_partial_batch_redirect", test_partial_batch_redirect},
             {"test_callback_register_writes", test_callback_register_writes},
             {"test_idle_callback", test_idle_callback},
             {NULL, NULL}};
