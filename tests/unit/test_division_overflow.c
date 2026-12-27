/* Original tests of signed divisions whose quotient has no representation,
 * NeverD contributors, 2026-12-25. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Size = 0x4000 }; /* a page of any target */

#define CODE(bytes) bytes, sizeof(bytes) - 1
#define Min32 UINT64_C(0x80000000)
#define Min64 UINT64_C(0x8000000000000000)
#define Ones32 UINT64_C(0xffffffff)
#define Ones64 UINT64_MAX

struct value {
    int reg; /* 0 ends a list */
    uint64_t value;
};

static const struct row {
    const char *name;
    uc_arch arch;
    int mode, model; /* a model of -1 is the default one */
    const char *code;
    size_t size;
    struct value in[5];
    uc_err err;
    struct value out[4]; /* none if the architecture leaves it open */
} rows[] = {
    {"x86 idiv ecx", UC_ARCH_X86, UC_MODE_32, -1, CODE("\xf7\xf9"),
     {{UC_X86_REG_EDX, Min32}, {UC_X86_REG_EAX, 0}, {UC_X86_REG_ECX, Ones32}},
     UC_ERR_EXCEPTION, {{UC_X86_REG_EDX, Min32}, {UC_X86_REG_EAX, 0}}},
    {"x86 idiv cx", UC_ARCH_X86, UC_MODE_32, -1, CODE("\x66\xf7\xf9"),
     {{UC_X86_REG_EDX, 0x8000}, {UC_X86_REG_EAX, 0}, {UC_X86_REG_ECX, 0xffff}},
     UC_ERR_EXCEPTION, {{UC_X86_REG_EDX, 0x8000}, {UC_X86_REG_EAX, 0}}},
    {"x86-64 idiv ecx", UC_ARCH_X86, UC_MODE_64, -1, CODE("\xf7\xf9"),
     {{UC_X86_REG_RDX, Min32}, {UC_X86_REG_RAX, 0}, {UC_X86_REG_RCX, Ones32}},
     UC_ERR_EXCEPTION, {{UC_X86_REG_RDX, Min32}, {UC_X86_REG_RAX, 0}}},
    {"x86-64 idiv rcx", UC_ARCH_X86, UC_MODE_64, -1, CODE("\x48\xf7\xf9"),
     {{UC_X86_REG_RDX, Min64}, {UC_X86_REG_RAX, 0}, {UC_X86_REG_RCX, Ones64}},
     UC_ERR_EXCEPTION, {{UC_X86_REG_RDX, Min64}, {UC_X86_REG_RAX, 0}}},
    {"s390x dr %r2, %r1", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1,
     CODE("\x1d\x21"),
     {{UC_S390X_REG_R2, Min32}, {UC_S390X_REG_R3, 0},
      {UC_S390X_REG_R1, Ones32}},
     UC_ERR_EXCEPTION, {{UC_S390X_REG_R2, Min32}, {UC_S390X_REG_R3, 0}}},
    {"s390x dsgr %r2, %r1", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1,
     CODE("\xb9\x0d\x00\x21"),
     {{UC_S390X_REG_R2, 1}, {UC_S390X_REG_R3, Min64},
      {UC_S390X_REG_R1, Ones64}},
     UC_ERR_EXCEPTION, {{UC_S390X_REG_R2, 1}, {UC_S390X_REG_R3, Min64}}},
    /* An overflow changes no operand. It sets V and clears C, and the 68040
     * leaves N and Z as they were. */
    {"m68k divs.w d1, d0", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN,
     UC_CPU_M68K_M68040, CODE("\x81\xc1"),
     {{UC_M68K_REG_D0, Min32}, {UC_M68K_REG_D1, 0xffff},
      {UC_M68K_REG_SR, 0x2715}},
     UC_ERR_OK, {{UC_M68K_REG_D0, Min32}, {UC_M68K_REG_SR, 0x2716}}},
    {"m68k divs.l d1, d0", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN,
     UC_CPU_M68K_M68040, CODE("\x4c\x41\x08\x00"),
     {{UC_M68K_REG_D0, Min32}, {UC_M68K_REG_D1, Ones32},
      {UC_M68K_REG_SR, 0x2715}},
     UC_ERR_OK, {{UC_M68K_REG_D0, Min32}, {UC_M68K_REG_SR, 0x2716}}},
    {"m68k divs.l d1, d2:d0", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN,
     UC_CPU_M68K_M68040, CODE("\x4c\x41\x0c\x02"),
     {{UC_M68K_REG_D0, 0}, {UC_M68K_REG_D2, Min32}, {UC_M68K_REG_D1, Ones32},
      {UC_M68K_REG_SR, 0x2715}},
     UC_ERR_OK,
     {{UC_M68K_REG_D0, 0}, {UC_M68K_REG_D2, Min32}, {UC_M68K_REG_SR, 0x2716}}},
    {"ColdFire rems.l d1, d2:d0", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN,
     UC_CPU_M68K_CFV4E, CODE("\x4c\x41\x08\x02"),
     {{UC_M68K_REG_D0, Min32}, {UC_M68K_REG_D2, 5}, {UC_M68K_REG_D1, Ones32},
      {UC_M68K_REG_SR, 0x2715}},
     UC_ERR_OK,
     {{UC_M68K_REG_D0, Min32}, {UC_M68K_REG_D2, 5}, {UC_M68K_REG_SR, 0x2712}}},
    {"arm sdiv r0, r1, r2", UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A15,
     CODE("\x11\xf2\x10\xe7"),
     {{UC_ARM_REG_R1, Min32}, {UC_ARM_REG_R2, Ones32}},
     UC_ERR_OK, {{UC_ARM_REG_R0, Min32}}},
    {"arm64 sdiv w0, w1, w2", UC_ARCH_ARM64, UC_MODE_ARM, -1,
     CODE("\x20\x0c\xc2\x1a"),
     {{UC_ARM64_REG_X1, Min32}, {UC_ARM64_REG_X2, Ones32}},
     UC_ERR_OK, {{UC_ARM64_REG_X0, Min32}}},
    {"arm64 sdiv x0, x1, x2", UC_ARCH_ARM64, UC_MODE_ARM, -1,
     CODE("\x20\x0c\xc2\x9a"),
     {{UC_ARM64_REG_X1, Min64}, {UC_ARM64_REG_X2, Ones64}},
     UC_ERR_OK, {{UC_ARM64_REG_X0, Min64}}},
    {"riscv32 div a0, a1, a2", UC_ARCH_RISCV, UC_MODE_RISCV32, -1,
     CODE("\x33\xc5\xc5\x02"),
     {{UC_RISCV_REG_A1, Min32}, {UC_RISCV_REG_A2, Ones32}},
     UC_ERR_OK, {{UC_RISCV_REG_A0, Min32}}},
    {"riscv64 div a0, a1, a2", UC_ARCH_RISCV, UC_MODE_RISCV64, -1,
     CODE("\x33\xc5\xc5\x02"),
     {{UC_RISCV_REG_A1, Min64}, {UC_RISCV_REG_A2, Ones64}},
     UC_ERR_OK, {{UC_RISCV_REG_A0, Min64}}},
    {"riscv64 rem a0, a1, a2", UC_ARCH_RISCV, UC_MODE_RISCV64, -1,
     CODE("\x33\xe5\xc5\x02"),
     {{UC_RISCV_REG_A0, 5}, {UC_RISCV_REG_A1, Min64},
      {UC_RISCV_REG_A2, Ones64}},
     UC_ERR_OK, {{UC_RISCV_REG_A0, 0}}},
    /* wr %o3, %y; nop; nop; nop; sdiv %o1, %o2, %o0 */
    {"sparc sdiv %o1, %o2, %o0", UC_ARCH_SPARC,
     UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, -1,
     CODE("\x81\x80\x00\x0b\x01\x00\x00\x00\x01\x00\x00\x00\x01\x00\x00\x00"
          "\x90\x7a\x40\x0a"),
     {{UC_SPARC_REG_O3, Min32}, {UC_SPARC_REG_O1, 0},
      {UC_SPARC_REG_O2, Ones32}},
     UC_ERR_OK, {{UC_SPARC_REG_O0, 0x7fffffff}}},
    {"sparc64 sdivx %o1, %o2, %o0", UC_ARCH_SPARC,
     UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, -1, CODE("\x91\x6a\x40\x0a"),
     {{UC_SPARC_REG_O1, Min64}, {UC_SPARC_REG_O2, Ones64}},
     UC_ERR_OK, {{UC_SPARC_REG_O0, Min64}}},
    {"tricore div e2, d4, d5", UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN,
     UC_CPU_TRICORE_TC27X, CODE("\x4b\x54\x01\x22"),
     {{UC_TRICORE_REG_D3, 5}, {UC_TRICORE_REG_D4, Min32},
      {UC_TRICORE_REG_D5, Ones32}},
     UC_ERR_OK, {{UC_TRICORE_REG_D2, 0x7fffffff}, {UC_TRICORE_REG_D3, 0}}},
    {"mips div $4, $5", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, -1,
     CODE("\x00\x85\x00\x1a"),
     {{UC_MIPS_REG_4, Min32}, {UC_MIPS_REG_5, Ones32}}, UC_ERR_OK, {{0, 0}}},
    {"mips64 ddiv $4, $5", UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_BIG_ENDIAN,
     -1, CODE("\x00\x85\x00\x1e"),
     {{UC_MIPS_REG_4, Min64}, {UC_MIPS_REG_5, Ones64}}, UC_ERR_OK, {{0, 0}}},
    {"ppc divw 3, 4, 5", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, -1,
     CODE("\x7c\x64\x2b\xd6"),
     {{UC_PPC_REG_4, Min32}, {UC_PPC_REG_5, Ones32}}, UC_ERR_OK, {{0, 0}}},
    {"ppc64 divd 3, 4, 5", UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, -1,
     CODE("\x7c\x64\x2b\xd2"),
     {{UC_PPC_REG_4, Min64}, {UC_PPC_REG_5, Ones64}}, UC_ERR_OK, {{0, 0}}},
};

/* The least number divided by -1. The host's division instruction may trap
 * then, which must not reach the program that emulates. */
static void test_division_overflow(void)
{
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const struct row *row = &rows[i];
        uc_engine *uc;
        uc_err err;

        if (!uc_arch_supported(row->arch)) {
            continue;
        }
        TEST_CASE(row->name);
        OK(uc_open(row->arch, row->mode, &uc));
        if (row->model >= 0) {
            OK(uc_ctl_set_cpu_model(uc, row->model));
        }
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, row->code, row->size));
        for (const struct value *v = row->in; v->reg; v++) {
            OK(uc_reg_write(uc, v->reg, &v->value));
        }

        err = uc_emu_start(uc, Code, Code + row->size, 0, 0);
        TEST_CHECK(err == row->err);
        TEST_MSG("%s", uc_strerror(err));
        for (const struct value *v = row->out; v->reg; v++) {
            uint64_t value = 0;

            OK(uc_reg_read(uc, v->reg, &value));
            TEST_CHECK(value == v->value);
            TEST_MSG("register %d is %llx, not %llx", v->reg,
                     (unsigned long long)value, (unsigned long long)v->value);
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_division_overflow", test_division_overflow}, {NULL, NULL}};
