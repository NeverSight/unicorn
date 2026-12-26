/* Original tests of runs that go on behind a system call, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

/* The hook of a system call finds the PC behind it, where the run goes on when
 * the hook returns or, if the hook stops it, where the next run begins. Behind
 * a call in the delay slot of a branch the program goes on where the branch
 * goes. */
enum {
    Base = 0x10000,
    Page = 0x4000, /* of every target, or more */
    Pointer = 16,  /* what the pointer register gets: the target of a jump */
    Target = 0x80, /* of an EXECUTE */
};

struct row {
    const char *name;
    uc_arch arch;
    int mode, model; /* or -1 */
    int isa_bit;     /* of the address that a run begins at */
    int pc, counter, pointer;
    unsigned size;
    const char *code;
    unsigned next;  /* where the run goes on */
    unsigned count; /* what the instructions add to the counter */
};

#define X86(name, mode, size, code, next)                                      \
    {name, UC_ARCH_X86, mode, -1, 0, UC_X86_REG_EIP, UC_X86_REG_EAX,           \
     UC_X86_REG_EBX, size, code, next, 2}
#define ARM(name, mode, isa_bit, size, code, next)                             \
    {name, UC_ARCH_ARM, mode, -1, isa_bit, UC_ARM_REG_PC, UC_ARM_REG_R0,       \
     UC_ARM_REG_R1, size, code, next, 2}
#define MIPS(name, mode, model, isa_bit, size, code, next, count)              \
    {name, UC_ARCH_MIPS, mode, model, isa_bit, UC_MIPS_REG_PC,                 \
     UC_MIPS_REG_4, UC_MIPS_REG_8, size, code, next, count}
#define SPARC(name, mode, code, next, count)                                   \
    {name, UC_ARCH_SPARC, mode | UC_MODE_BIG_ENDIAN, -1, 0, UC_SPARC_REG_PC,   \
     UC_SPARC_REG_O0, UC_SPARC_REG_O1, sizeof(code) - 1, code, next, count}
#define S390X(name, size, code, next)                                          \
    {name, UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1, 0, UC_S390X_REG_PC,          \
     UC_S390X_REG_R2, UC_S390X_REG_R3, size, code, next, 2}

/* mips32: addiu $4, $4, 1; BRANCH to behind the next but one; syscall;
 * addiu $4, $4, 16; addiu $4, $4, 1 */
#define MIPS_SLOT(branch)                                                      \
    "\x24\x84\0\1" branch "\0\0\0\x0c\x24\x84\0\x10\x24\x84\0\1"
/* add %o0, 1, %o0; BRANCH; ta; add %o0, 16, %o0; add %o0, 1, %o0 */
#define SPARC_SLOT(branch, ta)                                                 \
    "\x90\x02\x20\1" branch ta "\x90\x02\x20\x10\x90\x02\x20\1"
#define BIG32 (UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN)
#define BIG64 (UC_MODE_MIPS64 | UC_MODE_BIG_ENDIAN)

static const struct row rows[] = {
    X86("x86 int 0x80", UC_MODE_32, 4, "\x40\xcd\x80\x40", 3),
    X86("x86-64 int 0x80", UC_MODE_64, 6, "\xff\xc0\xcd\x80\xff\xc0", 4),
    ARM("arm svc", UC_MODE_ARM, 0, 12,
        "\x01\0\x80\xe2\0\0\0\xef\x01\0\x80\xe2", 8),
    ARM("thumb svc", UC_MODE_THUMB, 1, 6, "\x01\x30\0\xdf\x01\x30", 4),
    {"arm64 svc", UC_ARCH_ARM64, UC_MODE_ARM, -1, 0, UC_ARM64_REG_PC,
     UC_ARM64_REG_X0, UC_ARM64_REG_X1, 12, "\0\4\0\x91\1\0\0\xd4\0\4\0\x91", 8,
     2},
    {"riscv64 ecall", UC_ARCH_RISCV, UC_MODE_RISCV64, -1, 0, UC_RISCV_REG_PC,
     UC_RISCV_REG_A0, UC_RISCV_REG_A1, 12,
     "\x13\x05\x15\0\x73\0\0\0\x13\x05\x15\0", 8, 2},
    {"ppc32 sc", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, -1, 0,
     UC_PPC_REG_PC, UC_PPC_REG_3, UC_PPC_REG_4, 12,
     "\x38\x63\0\1\x44\0\0\2\x38\x63\0\1", 8, 2},
    {"m68k trap", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, -1, 0, UC_M68K_REG_PC,
     UC_M68K_REG_D0, UC_M68K_REG_A0, 6, "\x52\x80\x4e\x40\x52\x80", 4, 2},
    S390X("s390x svc", 10, "\xa7\x2a\0\1\x0a\0\xa7\x2a\0\1", 6),
    /* ex %r0, 0(%r3) of an svc */
    S390X("s390x svc, executed", 12, "\xa7\x2a\0\1\x44\0\x30\0\xa7\x2a\0\1",
          8),
    SPARC("sparc32 ta", UC_MODE_SPARC32,
          "\x90\x02\x20\1\x91\xd0\x20\x10\x90\x02\x20\1", 8, 2),
    SPARC("sparc32 ta behind ba", UC_MODE_SPARC32,
          SPARC_SLOT("\x10\x80\0\3", "\x91\xd0\x20\x10"), 16, 2),
    SPARC("sparc32 ta behind bne", UC_MODE_SPARC32,
          SPARC_SLOT("\x12\x80\0\3", "\x91\xd0\x20\x10"), 16, 2),
    SPARC("sparc32 ta behind be, not taken", UC_MODE_SPARC32,
          SPARC_SLOT("\2\x80\0\3", "\x91\xd0\x20\x10"), 12, 18),
    SPARC("sparc32 ta behind jmp", UC_MODE_SPARC32,
          SPARC_SLOT("\x81\xc2\x40\0", "\x91\xd0\x20\x10"), 16, 2),
    SPARC("sparc64 ta behind ba", UC_MODE_SPARC64,
          SPARC_SLOT("\x10\x80\0\3", "\x91\xd0\x20\x6d"), 16, 2),
    SPARC("sparc64 ta behind jmp", UC_MODE_SPARC64,
          SPARC_SLOT("\x81\xc2\x40\0", "\x91\xd0\x20\x6d"), 16, 2),
    MIPS("mips32 syscall", BIG32, -1, 0, 12,
         "\x24\x84\0\1\0\0\0\x0c\x24\x84\0\1", 8, 2),
    MIPS("mips32 syscall behind b", BIG32, -1, 0, 20,
         MIPS_SLOT("\x10\0\0\2"), 16, 2),
    MIPS("mips32 syscall behind bne", BIG32, -1, 0, 20,
         MIPS_SLOT("\x14\x80\0\2"), 16, 2),
    MIPS("mips32 syscall behind beq, not taken", BIG32, -1, 0, 20,
         MIPS_SLOT("\x10\x80\0\2"), 12, 18),
    MIPS("mips32 syscall behind bnel", BIG32, -1, 0, 20,
         MIPS_SLOT("\x54\x80\0\2"), 16, 2),
    MIPS("mips32 syscall behind jr", BIG32, -1, 0, 20,
         MIPS_SLOT("\1\0\0\x08"), 16, 2),
    MIPS("mips64 syscall behind jr", BIG64, -1, 0, 20,
         MIPS_SLOT("\1\0\0\x08"), 16, 2),
    /* addiu32 $4, $4, 1; syscall; and behind beq32 $0, $0 */
    MIPS("microMIPS syscall", BIG32, UC_CPU_MIPS32_M14K, 1, 12,
         "\x30\x84\0\1\0\0\x8b\x7c\x30\x84\0\1", 8, 2),
    MIPS("microMIPS syscall behind b", BIG32, UC_CPU_MIPS32_M14K, 1, 20,
         "\x30\x84\0\1\x94\0\0\4\0\0\x8b\x7c\x30\x84\0\x10\x30\x84\0\1", 16,
         2),
    /* addiu $4, $4, 1; syscall[16] or syscall[32]; addiu $4, $4, 1 */
    MIPS("nanoMIPS syscall[16]", UC_MODE_MIPS32, UC_CPU_MIPS32_I7200, 0, 6,
         "\x89\x90\x08\x10\x89\x90", 4, 2),
    MIPS("nanoMIPS syscall[32]", UC_MODE_MIPS32, UC_CPU_MIPS32_I7200, 0, 8,
         "\x89\x90\x08\0\0\0\x89\x90", 6, 2),
};

static struct {
    const struct row *row;
    bool stop;
    uint64_t new_pc; /* that the hook writes, or 0 */
    unsigned calls;
    uint64_t pc;
} call;

static void on_interrupt(uc_engine *uc, uint32_t number, void *user_data)
{
    call.calls++;
    call.pc = 0;
    OK(uc_reg_read(uc, call.row->pc, &call.pc));
    if (call.new_pc) {
        OK(uc_reg_write(uc, call.row->pc, &call.new_pc));
    }
    if (call.stop || call.calls == 5) {
        OK(uc_emu_stop(uc));
    }
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
}

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void check(const struct row *row, uint64_t base, bool hooked)
{
    const uint64_t end = base + row->size, zero = 0;
    const uint64_t pointer =
        base + (row->arch == UC_ARCH_S390X ? Target : Pointer);
    uint64_t pc, count;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(row->arch, row->mode, &uc));
    if (row->model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, row->model));
    }
    OK(uc_mem_map(uc, Base, 2 * Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, base, row->code, row->size));
    OK(uc_mem_write(uc, base + Target, "\x0a\5", 2));
    OK(uc_reg_write(uc, row->counter, &zero));
    OK(uc_reg_write(uc, row->pointer, &pointer));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    if (hooked) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    }
    call.row = row;
    call.calls = 0;
    OK(uc_emu_start(uc, base | (uint64_t)row->isa_bit, end, 0, 0));
    pc = read_reg(uc, row->pc);
    if (call.stop) {
        TEST_CHECK(pc == base + row->next);
        TEST_MSG("%s: stopped at +%llx, not +%x", row->name,
                 (unsigned long long)(pc - base), row->next);
        OK(uc_emu_start(uc, pc | (uint64_t)row->isa_bit, end, 0, 0));
        pc = read_reg(uc, row->pc);
    }
    count = read_reg(uc, row->counter);
    TEST_CHECK(call.calls == 1 && call.pc == base + row->next &&
               count == row->count && pc == end);
    TEST_MSG("%s%s%s, at %llx: %u calls, the PC at +%llx in the hook and at "
             "+%llx behind the run, not +%x and +%x; counted %llu, not %u",
             row->name, hooked ? ", with a code hook" : "",
             call.stop ? ", stopped" : "", (unsigned long long)base,
             call.calls, (unsigned long long)(call.pc - base),
             (unsigned long long)(pc - base), row->next, row->size,
             (unsigned long long)count, row->count);
    OK(uc_close(uc));
}

static void test_syscall_resume(void)
{
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        if (!uc_arch_supported(rows[i].arch)) {
            continue;
        }
        for (int variant = 0; variant < 8; variant++) {
            /* also with a branch that ends its page */
            call.stop = variant & 2;
            check(&rows[i], Base + (variant & 4 ? Page - 8 : 0x100),
                  variant & 1);
        }
    }
}

/* A PC that the hook writes is where the run goes on instead: at its end
 * here, with what is behind the call left out. */
static void test_syscall_new_pc(void)
{
    call.stop = false;
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        struct row row = rows[i];

        if (!uc_arch_supported(row.arch)) {
            continue;
        }
        row.count = 1;
        for (int variant = 0; variant < 4; variant++) {
            const uint64_t base = Base + (variant & 2 ? Page - 8 : 0x100);

            call.new_pc = (base + row.size) | (uint64_t)row.isa_bit;
            check(&row, base, variant & 1);
        }
    }
    call.new_pc = 0;
}

TEST_LIST = {{"test_syscall_resume", test_syscall_resume},
             {"test_syscall_new_pc", test_syscall_new_pc},
             {NULL, NULL}};
