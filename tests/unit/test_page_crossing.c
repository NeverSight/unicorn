/* Original tests of instructions that cross into another page, NeverD
 * contributors, 2026-12-26. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

/* Two instructions that add 1, and one that adds 16 and goes on in the next
 * page. If that page is absent, or not executable, the run ends in front of
 * the last instruction, behind the two. */
enum { First = 0x4000, Second = 0x8000, Size = 0x4000 };

struct crossing {
    const char *name;
    uc_arch arch;
    int mode, cpu;
    int isa_bit;
    int pc, reg;
    unsigned ones;     /* added by FRONT */
    unsigned front_size;
    const char *front;
    unsigned head;     /* bytes of INSN in the first page */
    unsigned size;
    const char *insn;
    unsigned skipped;  /* bytes behind it up to the end of the run */
    const char *skip;
};

#define NO_SKIP 0, ""

static const struct crossing crossings[] = {
    /* inc eax, twice; add eax, 16 */
    {"x86-32", UC_ARCH_X86, UC_MODE_32, -1, 0, UC_X86_REG_EIP, UC_X86_REG_EAX,
     2, 2, "\x40\x40", 1, 3, "\x83\xc0\x10", NO_SKIP},
    {"x86-64", UC_ARCH_X86, UC_MODE_64, -1, 0, UC_X86_REG_RIP, UC_X86_REG_RAX,
     2, 4, "\xff\xc0\xff\xc0", 5, 6, "\x81\xc0\x10\x00\x00\x00", NO_SKIP},
    /* adds r0, #1, twice; add.w r0, r0, #16 */
    {"Thumb", UC_ARCH_ARM, UC_MODE_THUMB, -1, 1, UC_ARM_REG_PC, UC_ARM_REG_R0,
     2, 4, "\x01\x30\x01\x30", 2, 4, "\x00\xf1\x10\x00", NO_SKIP},
    /* c.addi a0, 1, twice; addi a0, a0, 16 */
    {"RISC-V 32", UC_ARCH_RISCV, UC_MODE_RISCV32, -1, 0, UC_RISCV_REG_PC,
     UC_RISCV_REG_A0, 2, 4, "\x05\x05\x05\x05", 2, 4, "\x13\x05\x05\x01",
     NO_SKIP},
    {"RISC-V 64", UC_ARCH_RISCV, UC_MODE_RISCV64, -1, 0, UC_RISCV_REG_PC,
     UC_RISCV_REG_A0, 2, 4, "\x05\x05\x05\x05", 2, 4, "\x13\x05\x05\x01",
     NO_SKIP},
    /* ahi %r2, 1, twice; lay %r2, 16(%r2) */
    {"s390x, 2 of 6 bytes", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1, 0,
     UC_S390X_REG_PC, UC_S390X_REG_R2, 2, 8,
     "\xa7\x2a\x00\x01\xa7\x2a\x00\x01", 2, 6, "\xe3\x20\x20\x10\x00\x71",
     NO_SKIP},
    {"s390x, 4 of 6 bytes", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1, 0,
     UC_S390X_REG_PC, UC_S390X_REG_R2, 2, 8,
     "\xa7\x2a\x00\x01\xa7\x2a\x00\x01", 4, 6, "\xe3\x20\x20\x10\x00\x71",
     NO_SKIP},
    /* the same two; ahi %r2, 16 */
    {"s390x, 2 of 4 bytes", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1, 0,
     UC_S390X_REG_PC, UC_S390X_REG_R2, 2, 8,
     "\xa7\x2a\x00\x01\xa7\x2a\x00\x01", 2, 4, "\xa7\x2a\x00\x10", NO_SKIP},
    /* addq.l #1, %d0, twice; addi.l #16, %d0 */
    {"m68k", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, -1, 0, UC_M68K_REG_PC,
     UC_M68K_REG_D0, 2, 4, "\x52\x80\x52\x80", 2, 6,
     "\x06\x80\x00\x00\x00\x10", NO_SKIP},
    /* add %d2, 1, twice; addi %d2, %d2, 16 */
    {"TriCore", UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, -1, 0,
     UC_TRICORE_REG_PC, UC_TRICORE_REG_D2, 2, 4, "\xc2\x12\xc2\x12", 2, 4,
     "\x1b\x02\x01\x20", NO_SKIP},
    /* addius5 $2, 1, twice; addiu $2, $2, 16 */
    {"microMIPS", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
     UC_CPU_MIPS32_M14K, 1, UC_MIPS_REG_PC, UC_MIPS_REG_2, 2, 4,
     "\x4c\x42\x4c\x42", 2, 4, "\x30\x42\x00\x10", NO_SKIP},
    /* addius5 $2, 1; b .+12; addiu $2, $2, 16 in its slot; two more */
    {"microMIPS, delay slot", UC_ARCH_MIPS,
     UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, UC_CPU_MIPS32_M14K, 1,
     UC_MIPS_REG_PC, UC_MIPS_REG_2, 1, 6, "\x4c\x42\x94\x00\x00\x04", 2, 4,
     "\x30\x42\x00\x10", 4, "\x4c\x42\x4c\x42"},
    /* addiu $2, 1, twice; an extended addiu $2, 16 */
    {"MIPS16", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
     UC_CPU_MIPS32_74KF, 1, UC_MIPS_REG_PC, UC_MIPS_REG_2, 2, 4,
     "\x4a\x01\x4a\x01", 2, 4, "\xf0\x00\x4a\x10", NO_SKIP},
    /* addiu $4, $4, 1, twice; the same with 16, in 32 and in 48 bits */
    {"nanoMIPS, 2 of 4 bytes", UC_ARCH_MIPS, UC_MODE_MIPS32,
     UC_CPU_MIPS32_I7200, 0, UC_MIPS_REG_PC, UC_MIPS_REG_4, 2, 4,
     "\x89\x90\x89\x90", 2, 4, "\x84\x00\x10\x00", NO_SKIP},
    {"nanoMIPS, 2 of 6 bytes", UC_ARCH_MIPS, UC_MODE_MIPS32,
     UC_CPU_MIPS32_I7200, 0, UC_MIPS_REG_PC, UC_MIPS_REG_4, 2, 4,
     "\x89\x90\x89\x90", 2, 6, "\x81\x60\x10\x00\x00\x00", NO_SKIP},
    {"nanoMIPS, 4 of 6 bytes", UC_ARCH_MIPS, UC_MODE_MIPS32,
     UC_CPU_MIPS32_I7200, 0, UC_MIPS_REG_PC, UC_MIPS_REG_4, 2, 4,
     "\x89\x90\x89\x90", 4, 6, "\x81\x60\x10\x00\x00\x00", NO_SKIP},
};

#define FOREACH_CROSSING(c)                                                    \
    for (const struct crossing *c = crossings;                                 \
         c < crossings + sizeof(crossings) / sizeof(crossings[0]); c++)        \
        if (!uc_arch_supported(c->arch)) {                                     \
            continue;                                                          \
        } else

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_reg(uc_engine *uc, int reg, uint64_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static bool on_fetch(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    unsigned *calls = user_data;

    TEST_CHECK(address == Second);
    TEST_MSG("a fetch at %llx", (unsigned long long)address);
    ++*calls;
    return false;
}

/* WARM runs with the second page in front of the one that misses it. */
static void check(const struct crossing *c, bool absent, bool counted,
                  int warm)
{
    const uint64_t at = Second - c->head;
    const uint64_t begin = (at - c->front_size) | (uint64_t)c->isa_bit;
    const uint64_t end = at + c->size + c->skipped;
    const size_t count = counted ? 100 : 0;
    const uc_err expected = absent ? UC_ERR_FETCH_UNMAPPED : UC_ERR_FETCH_PROT;
    unsigned calls = 0;
    uint64_t value, pc;
    uc_engine *uc;
    uc_hook hook;
    uc_err err;

    OK(uc_open(c->arch, c->mode, &uc));
    if (c->cpu >= 0) {
        OK(uc_ctl_set_cpu_model(uc, c->cpu));
    }
    OK(uc_mem_map(uc, First, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, at - c->front_size, c->front, c->front_size));
    OK(uc_mem_write(uc, at, c->insn, c->head));
    OK(uc_hook_add(uc, &hook,
                   UC_HOOK_MEM_FETCH_UNMAPPED | UC_HOOK_MEM_FETCH_PROT,
                   on_fetch, &calls, 1, 0));
    for (int i = 0; i <= warm; i++) {
        const bool misses = i == warm;

        if (misses && absent) {
            if (i) {
                OK(uc_mem_unmap(uc, Second, Size));
            }
        } else {
            if (!i) {
                OK(uc_mem_map(uc, Second, Size, UC_PROT_ALL));
                OK(uc_mem_write(uc, Second, c->insn + c->head,
                                c->size - c->head));
                OK(uc_mem_write(uc, at + c->size, c->skip, c->skipped));
            }
            if (misses) {
                OK(uc_mem_protect(uc, Second, Size, UC_PROT_READ));
            }
        }
        write_reg(uc, c->reg, 0);
        err = uc_emu_start(uc, begin, end, 0, count);
        TEST_CHECK(err == (misses ? expected : UC_ERR_OK));
        TEST_MSG("%s, run %d of %d, page %s: %s", c->name, i, warm,
                 absent ? "absent" : "not executable", uc_strerror(err));
        value = read_reg(uc, c->reg);
        pc = read_reg(uc, c->pc);
        TEST_CHECK(value == c->ones + (misses ? 0 : 16) &&
                   pc == (misses ? at : end) && calls == (misses ? 1 : 0));
        TEST_MSG("%s, run %d of %d, page %s: register %llu, PC %+lld, "
                 "%u fetches told",
                 c->name, i, warm, absent ? "absent" : "not executable",
                 (unsigned long long)value, (long long)(pc - at), calls);
    }

    /* With the page there the run goes on where it ended. */
    if (absent) {
        OK(uc_mem_map(uc, Second, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Second, c->insn + c->head, c->size - c->head));
        OK(uc_mem_write(uc, at + c->size, c->skip, c->skipped));
    } else {
        OK(uc_mem_protect(uc, Second, Size, UC_PROT_ALL));
    }
    OK(uc_emu_start(uc, at | (uint64_t)c->isa_bit, end, 0, count));
    value = read_reg(uc, c->reg);
    pc = read_reg(uc, c->pc);
    TEST_CHECK(value == c->ones + 16 && pc == end);
    TEST_MSG("%s, taken up, page %s: register %llu, PC %+lld", c->name,
             absent ? "absent" : "not executable", (unsigned long long)value,
             (long long)(pc - at));
    OK(uc_close(uc));
}

static void test_next_page_missing(void)
{
    FOREACH_CROSSING(c)
    {
        for (int variant = 0; variant < 4; variant++) {
            check(c, variant & 1, variant & 2, 0);
            check(c, variant & 1, variant & 2, 100);
        }
    }
}

/* The hook of the instruction takes the second page away. */
static void on_crossing(uc_engine *uc, uint64_t address, uint32_t size,
                        void *user_data)
{
    const bool *armed = user_data;

    if (*armed) {
        OK(uc_mem_protect(uc, Second, Size, UC_PROT_READ));
    }
}

static void test_next_page_taken(void)
{
    FOREACH_CROSSING(c)
    {
        const uint64_t at = Second - c->head;
        const uint64_t begin = (at - c->front_size) | (uint64_t)c->isa_bit;
        const uint64_t end = at + c->size + c->skipped;

        for (int variant = 0; variant < 4; variant++) {
            const size_t count = variant & 1 ? 100 : 0;
            const int warm = variant & 2 ? 100 : 0;
            bool armed = false;
            unsigned calls = 0;
            uint64_t value, pc;
            uc_engine *uc;
            uc_hook hook;
            uc_err err;

            OK(uc_open(c->arch, c->mode, &uc));
            if (c->cpu >= 0) {
                OK(uc_ctl_set_cpu_model(uc, c->cpu));
            }
            OK(uc_mem_map(uc, First, Size, UC_PROT_ALL));
            OK(uc_mem_map(uc, Second, Size, UC_PROT_ALL));
            OK(uc_mem_write(uc, at - c->front_size, c->front, c->front_size));
            OK(uc_mem_write(uc, at, c->insn, c->size));
            OK(uc_mem_write(uc, at + c->size, c->skip, c->skipped));
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_crossing, &armed, at,
                           at));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_fetch, &calls,
                           1, 0));
            for (int i = 0; i < warm; i++) {
                OK(uc_emu_start(uc, begin, end, 0, count));
            }
            armed = true;
            write_reg(uc, c->reg, 0);
            err = uc_emu_start(uc, begin, end, 0, count);
            value = read_reg(uc, c->reg);
            pc = read_reg(uc, c->pc);
            if (c->skipped) {
                /* In its delay slot the instruction is executed. */
                TEST_CHECK(err == UC_ERR_OK && !calls &&
                           value == c->ones + 16 && pc == end);
            } else {
                TEST_CHECK(err == UC_ERR_FETCH_PROT && calls == 1 &&
                           value == c->ones && pc == at);
            }
            TEST_MSG("%s, count %u, %d runs before: %s, %u fetches told, "
                     "register %llu, PC %+lld",
                     c->name, (unsigned)count, warm, uc_strerror(err), calls,
                     (unsigned long long)value, (long long)(pc - at));
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {
    {"test_next_page_missing", test_next_page_missing},
    {"test_next_page_taken", test_next_page_taken},
    {NULL, NULL},
};
