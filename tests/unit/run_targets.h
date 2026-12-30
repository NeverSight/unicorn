/* Modified by NeverD contributors, 2026-12-30: use host register widths. */
/* Targets for tests of what the runs of all of them have in common, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
#ifndef UNICORN_RUN_TARGETS_H
#define UNICORN_RUN_TARGETS_H

#include "test_word.h"

struct run_target {
    const char *name;
    uc_arch arch;
    int mode;
    int reg, pc;
    int isa_bit;       /* of the address that a run begins at */
    unsigned size;     /* of the instruction, which adds one to reg */
    const char *add;
    unsigned loop_size;
    const char *loop;  /* branches to itself, with its delay slot */
};

static const struct run_target run_targets[] = {
    {"x86-16", UC_ARCH_X86, UC_MODE_16, UC_X86_REG_EAX, UC_X86_REG_EIP, 0, 1,
     "\x40", 2, "\xeb\xfe"},
    {"x86-32", UC_ARCH_X86, UC_MODE_32, UC_X86_REG_EAX, UC_X86_REG_EIP, 0, 1,
     "\x40", 2, "\xeb\xfe"},
    {"x86-64", UC_ARCH_X86, UC_MODE_64, UC_X86_REG_RAX, UC_X86_REG_RIP, 0, 4,
     "\x48\x83\xc0\x01", 2, "\xeb\xfe"},
    {"arm64", UC_ARCH_ARM64, UC_MODE_ARM, UC_ARM64_REG_X0, UC_ARM64_REG_PC, 0,
     4, "\x00\x04\x00\x91", 4, "\x00\x00\x00\x14"},
    {"arm", UC_ARCH_ARM, UC_MODE_ARM, UC_ARM_REG_R0, UC_ARM_REG_PC, 0, 4,
     "\x01\x00\x80\xe2", 4, "\xfe\xff\xff\xea"},
    {"thumb", UC_ARCH_ARM, UC_MODE_THUMB, UC_ARM_REG_R0, UC_ARM_REG_PC, 1, 2,
     "\x01\x30", 2, "\xfe\xe7"},
    {"mips32", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
     UC_MIPS_REG_2, UC_MIPS_REG_PC, 0, 4, "\x24\x42\x00\x01", 8,
     "\x10\x00\xff\xff\x00\x00\x00\x00"},
    {"mips64el", UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN,
     UC_MIPS_REG_2, UC_MIPS_REG_PC, 0, 4, "\x01\x00\x42\x24", 8,
     "\xff\xff\x00\x10\x00\x00\x00\x00"},
    {"riscv32", UC_ARCH_RISCV, UC_MODE_RISCV32, UC_RISCV_REG_A0,
     UC_RISCV_REG_PC, 0, 4, "\x13\x05\x15\x00", 4, "\x6f\x00\x00\x00"},
    {"riscv64", UC_ARCH_RISCV, UC_MODE_RISCV64, UC_RISCV_REG_A0,
     UC_RISCV_REG_PC, 0, 4, "\x13\x05\x15\x00", 4, "\x6f\x00\x00\x00"},
    {"ppc32", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, UC_PPC_REG_3,
     UC_PPC_REG_PC, 0, 4, "\x38\x63\x00\x01", 4, "\x48\x00\x00\x00"},
    {"ppc64", UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, UC_PPC_REG_3,
     UC_PPC_REG_PC, 0, 4, "\x38\x63\x00\x01", 4, "\x48\x00\x00\x00"},
    {"sparc32", UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN,
     UC_SPARC_REG_O0, UC_SPARC_REG_PC, 0, 4, "\x90\x02\x20\x01", 8,
     "\x10\x80\x00\x00\x01\x00\x00\x00"},
    {"sparc64", UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN,
     UC_SPARC_REG_O0, UC_SPARC_REG_PC, 0, 4, "\x90\x02\x20\x01", 8,
     "\x10\x80\x00\x00\x01\x00\x00\x00"},
    {"s390x", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, UC_S390X_REG_R2,
     UC_S390X_REG_PC, 0, 4, "\xa7\x2b\x00\x01", 4, "\xa7\xf4\x00\x00"},
    {"m68k", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_M68K_REG_D0,
     UC_M68K_REG_PC, 0, 2, "\x52\x80", 2, "\x60\xfe"},
    {"tricore", UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, UC_TRICORE_REG_D2,
     UC_TRICORE_REG_PC, 0, 2, "\xc2\x12", 2, "\x3c\x00"},
};

/* The targets that the library has. */
#define FOREACH_RUN_TARGET(t)                                                  \
    for (const struct run_target *t = run_targets;                             \
         t < run_targets + sizeof(run_targets) / sizeof(run_targets[0]); t++)  \
        if (!uc_arch_supported(t->arch)) {                                     \
            continue;                                                          \
        } else

static inline uint64_t run_target_read(uc_engine *uc, int reg)
{
    return read_word(uc, reg);
}

static inline void run_target_write(uc_engine *uc, int reg, uint64_t value)
{
    size_t arch, mode;

    OK(uc_query(uc, UC_QUERY_ARCH, &arch));
    OK(uc_query(uc, UC_QUERY_MODE, &mode));
    write_word(uc, reg, value, wide_words((uc_arch)arch, (int)mode));
}

/* COUNT of the instructions at ADDRESS. */
static inline void run_target_fill(const struct run_target *t, uc_engine *uc,
                                   uint64_t address, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        OK(uc_mem_write(uc, address + i * t->size, t->add, t->size));
    }
}

#endif
