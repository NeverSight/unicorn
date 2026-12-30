/* Modified by NeverD contributors, 2026-12-30:
 * guest byte order and register widths. */
/* Loads and stores for tests of what the memory accesses of all targets have in
 * common, NeverD contributors, 2026-12-27. Licensed under the same terms as the
 * Unicorn unit tests. */
#ifndef UNICORN_ACCESS_TARGETS_H
#define UNICORN_ACCESS_TARGETS_H

#include "test_word.h"

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum {
    Code = 0x10000, /* the load, and the store 0x100 bytes behind it */
    Size = 0x4000,  /* what every target can map */
};

struct access {
    const char *name;
    uc_arch arch;
    int mode, cpu;
    int value, address; /* registers */
    unsigned size;
    bool big_endian;
    unsigned step; /* what its address is a multiple of */
    unsigned load_size, store_size;
    const char *load, *store;
};

#define X86_64 UC_ARCH_X86, UC_MODE_64, -1
#define X86_32 UC_ARCH_X86, UC_MODE_32, -1
#define ARM UC_ARCH_ARM, UC_MODE_ARM, -1, UC_ARM_REG_R0, UC_ARM_REG_R1
#define ARM64 UC_ARCH_ARM64, UC_MODE_ARM, -1
#define RV32                                                                   \
    UC_ARCH_RISCV, UC_MODE_RISCV32, -1, UC_RISCV_REG_A0, UC_RISCV_REG_A1
#define RV64                                                                   \
    UC_ARCH_RISCV, UC_MODE_RISCV64, -1, UC_RISCV_REG_A0, UC_RISCV_REG_A1
#define PPC32                                                                  \
    UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, -1, UC_PPC_REG_3,         \
        UC_PPC_REG_4
#define PPC64                                                                  \
    UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, -1, UC_PPC_REG_3,         \
        UC_PPC_REG_4
#define S390X                                                                  \
    UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1, UC_S390X_REG_R2, UC_S390X_REG_R3
#define M68020                                                                 \
    UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_CPU_M68K_M68020, UC_M68K_REG_D0,      \
        UC_M68K_REG_A0
#define MIPS32                                                                 \
    UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, -1, UC_MIPS_REG_2,      \
        UC_MIPS_REG_3
#define MIPS64EL                                                               \
    UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN, -1, UC_MIPS_REG_2,   \
        UC_MIPS_REG_3
#define SPARC32                                                                \
    UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, -1, UC_SPARC_REG_O0,  \
        UC_SPARC_REG_O1
#define SPARC64                                                                \
    UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, -1, UC_SPARC_REG_O0,  \
        UC_SPARC_REG_O1
#define TRICORE                                                                \
    UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, -1, UC_TRICORE_REG_D2,             \
        UC_TRICORE_REG_A4

static const struct access accesses[] = {
    {"mov ax, [rdi]", X86_64, UC_X86_REG_RAX, UC_X86_REG_RDI, 2, false, 1, 3, 3,
     "\x66\x8b\x07", "\x66\x89\x07"},
    {"movzx eax, word [rdi]", X86_64, UC_X86_REG_RAX, UC_X86_REG_RDI, 2, false,
     1, 3, 3, "\x0f\xb7\x07", "\x66\x89\x07"},
    {"mov eax, [rdi]", X86_64, UC_X86_REG_RAX, UC_X86_REG_RDI, 4, false, 1, 2,
     2, "\x8b\x07", "\x89\x07"},
    {"mov rax, [rdi]", X86_64, UC_X86_REG_RAX, UC_X86_REG_RDI, 8, false, 1, 3,
     3, "\x48\x8b\x07", "\x48\x89\x07"},
    {"movbe rax, [rdi]", X86_64, UC_X86_REG_RAX, UC_X86_REG_RDI, 8, true, 1, 5,
     5, "\x48\x0f\x38\xf0\x07", "\x48\x0f\x38\xf1\x07"},
    {"movbe eax, [rdi]", X86_64, UC_X86_REG_RAX, UC_X86_REG_RDI, 4, true, 1, 4,
     4, "\x0f\x38\xf0\x07", "\x0f\x38\xf1\x07"},
    {"movups xmm0, [rdi]", X86_64, UC_X86_REG_XMM0, UC_X86_REG_RDI, 16, false,
     1, 3, 3, "\x0f\x10\x07", "\x0f\x11\x07"},
    {"movaps xmm0, [rdi]", X86_64, UC_X86_REG_XMM0, UC_X86_REG_RDI, 16, false,
     16, 3, 3, "\x0f\x28\x07", "\x0f\x29\x07"},
    {"mov eax, [edi]", X86_32, UC_X86_REG_EAX, UC_X86_REG_EDI, 4, false, 1, 2,
     2, "\x8b\x07", "\x89\x07"},
    {"ldrh r0, [r1]", ARM, 2, false, 1, 4, 4, "\xb0\x00\xd1\xe1",
     "\xb0\x00\xc1\xe1"},
    {"ldr r0, [r1]", ARM, 4, false, 1, 4, 4, "\x00\x00\x91\xe5",
     "\x00\x00\x81\xe5"},
    {"ldrh w0, [x1]", ARM64, UC_ARM64_REG_X0, UC_ARM64_REG_X1, 2, false, 1, 4,
     4, "\x20\x00\x40\x79", "\x20\x00\x00\x79"},
    {"ldr w0, [x1]", ARM64, UC_ARM64_REG_X0, UC_ARM64_REG_X1, 4, false, 1, 4, 4,
     "\x20\x00\x40\xb9", "\x20\x00\x00\xb9"},
    {"ldr x0, [x1]", ARM64, UC_ARM64_REG_X0, UC_ARM64_REG_X1, 8, false, 1, 4, 4,
     "\x20\x00\x40\xf9", "\x20\x00\x00\xf9"},
    {"ldr q0, [x1]", ARM64, UC_ARM64_REG_Q0, UC_ARM64_REG_X1, 16, false, 1, 4,
     4, "\x20\x00\xc0\x3d", "\x20\x00\x80\x3d"},
    {"RV32 lhu a0, (a1)", RV32, 2, false, 1, 4, 4, "\x03\xd5\x05\x00",
     "\x23\x90\xa5\x00"},
    {"RV32 lw a0, (a1)", RV32, 4, false, 1, 4, 4, "\x03\xa5\x05\x00",
     "\x23\xa0\xa5\x00"},
    {"RV64 lhu a0, (a1)", RV64, 2, false, 1, 4, 4, "\x03\xd5\x05\x00",
     "\x23\x90\xa5\x00"},
    {"RV64 lwu a0, (a1)", RV64, 4, false, 1, 4, 4, "\x03\xe5\x05\x00",
     "\x23\xa0\xa5\x00"},
    {"RV64 ld a0, (a1)", RV64, 8, false, 1, 4, 4, "\x03\xb5\x05\x00",
     "\x23\xb0\xa5\x00"},
    {"PPC32 lhz 3, 0(4)", PPC32, 2, true, 1, 4, 4, "\xa0\x64\x00\x00",
     "\xb0\x64\x00\x00"},
    {"PPC32 lwz 3, 0(4)", PPC32, 4, true, 1, 4, 4, "\x80\x64\x00\x00",
     "\x90\x64\x00\x00"},
    {"PPC32 lwbrx 3, 0, 4", PPC32, 4, false, 1, 4, 4, "\x7c\x60\x24\x2c",
     "\x7c\x60\x25\x2c"},
    {"PPC64 ld 3, 0(4)", PPC64, 8, true, 1, 4, 4, "\xe8\x64\x00\x00",
     "\xf8\x64\x00\x00"},
    {"llgh %r2, 0(%r3)", S390X, 2, true, 1, 6, 4, "\xe3\x20\x30\x00\x00\x91",
     "\x40\x20\x30\x00"},
    {"llgf %r2, 0(%r3)", S390X, 4, true, 1, 6, 4, "\xe3\x20\x30\x00\x00\x16",
     "\x50\x20\x30\x00"},
    {"lg %r2, 0(%r3)", S390X, 8, true, 1, 6, 6, "\xe3\x20\x30\x00\x00\x04",
     "\xe3\x20\x30\x00\x00\x24"},
    {"lrvg %r2, 0(%r3)", S390X, 8, false, 1, 6, 6, "\xe3\x20\x30\x00\x00\x0f",
     "\xe3\x20\x30\x00\x00\x2f"},
    {"move.w (a0), d0", M68020, 2, true, 1, 2, 2, "\x30\x10", "\x30\x80"},
    {"move.l (a0), d0", M68020, 4, true, 1, 2, 2, "\x20\x10", "\x20\x80"},
    {"ld.w %d2, [%a4]", TRICORE, 4, false, 2, 2, 2, "\x54\x42", "\x74\x42"},
    /* These take aligned addresses only. */
    {"lw $2, 0($3)", MIPS32, 4, true, 4, 4, 4, "\x8c\x62\x00\x00",
     "\xac\x62\x00\x00"},
    {"ld $2, 0($3)", MIPS64EL, 8, false, 8, 4, 4, "\x00\x00\x62\xdc",
     "\x00\x00\x62\xfc"},
    {"ld [%o1], %o0", SPARC32, 4, true, 4, 4, 4, "\xd0\x02\x40\x00",
     "\xd0\x22\x40\x00"},
    {"ldx [%o1], %o0", SPARC64, 8, true, 8, 4, 4, "\xd0\x5a\x40\x00",
     "\xd0\x72\x40\x00"},
};

#define FOREACH_ACCESS(a)                                                      \
    for (const struct access *a = accesses; a < accesses + LENGTH(accesses);   \
         a++)                                                                  \
        if (!uc_arch_supported(a->arch)) {                                     \
            continue;                                                          \
        } else

static uint32_t seed;

static inline uint8_t random_byte(void)
{
    seed = seed * 1664525 + 1013904223;
    return seed >> 24;
}

static inline void fill(uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        bytes[i] = random_byte();
    }
}

static inline uc_engine *open_engine(const struct access *a)
{
    uc_engine *uc;

    OK(uc_open(a->arch, a->mode, &uc));
    if (a->cpu >= 0) {
        OK(uc_ctl_set_cpu_model(uc, a->cpu));
    }
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, a->load, a->load_size));
    OK(uc_mem_write(uc, Code + 0x100, a->store, a->store_size));
    return uc;
}

/* The register for a value whose bytes in memory are BYTES. */
static inline void put_value(uc_engine *uc, const struct access *a,
                             const uint8_t *bytes)
{
    uint64_t value = 0;

    if (a->size == 16) {
        uint64_t whole[2]; /* aligned */

        memcpy(whole, bytes, 16);
        whole[0] = LEINT64(whole[0]);
        whole[1] = LEINT64(whole[1]);
        OK(uc_reg_write(uc, a->value, whole));
        return;
    }
    for (unsigned i = 0; i < a->size; i++) {
        value |= (uint64_t)bytes[i]
                 << 8 * (a->big_endian ? a->size - 1 - i : i);
    }
    write_word(uc, a->value, value, wide_words(a->arch, a->mode));
}

static inline void get_value(uc_engine *uc, const struct access *a,
                             uint8_t *bytes)
{
    uint64_t value = 0;

    if (a->size == 16) {
        uint64_t whole[2];

        OK(uc_reg_read(uc, a->value, whole));
        whole[0] = LEINT64(whole[0]);
        whole[1] = LEINT64(whole[1]);
        memcpy(bytes, whole, 16);
        return;
    }
    value = read_word(uc, a->value);
    for (unsigned i = 0; i < a->size; i++) {
        bytes[i] = value >> 8 * (a->big_endian ? a->size - 1 - i : i);
    }
}

static inline uc_err run(uc_engine *uc, const struct access *a, bool store,
                         uint64_t address)
{
    const uint64_t begin = Code + (store ? 0x100 : 0);

    write_word(uc, a->address, address, wide_words(a->arch, a->mode));
    return uc_emu_start(uc, begin,
                        begin + (store ? a->store_size : a->load_size), 0, 0);
}

#endif
