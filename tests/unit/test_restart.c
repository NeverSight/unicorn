/* Original tests of instructions that are executed again, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

/* A run ends in front of an instruction whose access fails, or at one of whose
 * accesses a callback stops it. Executed again from there, the instruction has
 * to do what it does when nothing interrupts it: to registers, flags and
 * memory. Each row of restart_cases.def is one instruction, taken through all
 * of its accesses. */
enum {
    Region = 0x4000, /* a page of every target, or more */
    Code = 0x10000,
    Data = 0x40000, /* the middle one of three regions */
    MaxRegs = 24,
    MaxEvents = 64,
    Filler = 64,
};

/* A register value that points OFFSET bytes behind Data. */
#define AT(offset) (0x8000000000000000ull | (offset))

struct reg {
    int id;
    uint64_t value;
};

struct target {
    const char *name;
    uc_arch arch;
    int mode, model; /* or -1 */
    int pc;
    int isa_bit;
    const char *load; /* behind the instruction: an access that has hooks */
    int load_size;
    struct reg regs[MaxRegs]; /* set before the instruction, and compared */
};

#define V 0x0102030405060708ull
static const struct target x86_32 = {
    "x86-32", UC_ARCH_X86, UC_MODE_32, -1, UC_X86_REG_EIP, 0, "\x8b\x03", 2,
    {{UC_X86_REG_EAX, 0x91223344}, {UC_X86_REG_EBX, AT(0x1000)},
     {UC_X86_REG_ECX, 3}, {UC_X86_REG_EDX, 0x55667788},
     {UC_X86_REG_ESI, AT(0x1000)}, {UC_X86_REG_EDI, AT(0x1100)},
     {UC_X86_REG_EBP, AT(0x1040)}, {UC_X86_REG_ESP, AT(0x1100)},
     {UC_X86_REG_XMM0, V}, {UC_X86_REG_FPSW, 0}, {UC_X86_REG_ST0, V},
     {UC_X86_REG_ST1, V}, {UC_X86_REG_EFLAGS, 0x203}}};
static const struct target x86_64 = {
    "x86-64", UC_ARCH_X86, UC_MODE_64, -1, UC_X86_REG_RIP, 0, "\x8b\x03", 2,
    {{UC_X86_REG_RAX, 0x9122334455667788}, {UC_X86_REG_RBX, AT(0x1000)},
     {UC_X86_REG_RCX, 3}, {UC_X86_REG_RDX, V},
     {UC_X86_REG_RSI, AT(0x1000)}, {UC_X86_REG_RDI, AT(0x1100)},
     {UC_X86_REG_RBP, AT(0x1040)}, {UC_X86_REG_RSP, AT(0x1100)},
     {UC_X86_REG_XMM0, V}, {UC_X86_REG_XMM1, 0x8000ff00007f8080},
     {UC_X86_REG_FPSW, 0}, {UC_X86_REG_ST0, V}, {UC_X86_REG_EFLAGS, 0x203}}};
#define ARM_REGS(cpsr)                                                         \
    {{UC_ARM_REG_R0, AT(0x1000)}, {UC_ARM_REG_R1, 0x11223344},                 \
     {UC_ARM_REG_R2, 0x55667788}, {UC_ARM_REG_R3, 8},                          \
     {UC_ARM_REG_R4, 0x99aabbcc}, {UC_ARM_REG_R5, 5}, {UC_ARM_REG_R8, 8},      \
     {UC_ARM_REG_SP, AT(0x1100)}, {UC_ARM_REG_D0, V}, {UC_ARM_REG_D1, ~V},     \
     {UC_ARM_REG_D2, 2}, {UC_ARM_REG_D3, 3}, {UC_ARM_REG_CPSR, cpsr},          \
     {UC_ARM_REG_C1_C0_2, 0xf00000}, {UC_ARM_REG_FPEXC, 0x40000000}}
static const struct target arm = {
    "ARM", UC_ARCH_ARM, UC_MODE_ARM, -1, UC_ARM_REG_PC, 0, "\0\0\x90\xe5", 4,
    ARM_REGS(0xa00001d3)};
static const struct target thumb = {
    "Thumb", UC_ARCH_ARM, UC_MODE_THUMB, -1, UC_ARM_REG_PC, 1, "\0\x68", 2,
    ARM_REGS(0xa00001f3)};
static const struct target arm64 = {
    "ARM64", UC_ARCH_ARM64, UC_MODE_ARM, -1, UC_ARM64_REG_PC, 0,
    "\x00\x00\x40\xf9", 4,
    {{UC_ARM64_REG_X0, AT(0x1000)}, {UC_ARM64_REG_X1, V},
     {UC_ARM64_REG_X2, 8}, {UC_ARM64_REG_SP, AT(0x1100)},
     {UC_ARM64_REG_Q0, V}, {UC_ARM64_REG_Q1, ~V}, {UC_ARM64_REG_Q2, 2},
     {UC_ARM64_REG_Q3, 3}, {UC_ARM64_REG_NZCV, 0x60000000},
     {UC_ARM64_REG_CPACR_EL1, 0x300000}}};
#define MIPS_REGS                                                              \
    {{UC_MIPS_REG_2, AT(0x1000)}, {UC_MIPS_REG_3, 0x11223344},                 \
     {UC_MIPS_REG_5, 8}, {UC_MIPS_REG_16, 0x1616}, {UC_MIPS_REG_17, 0x1717},   \
     {UC_MIPS_REG_18, 0x1818}, {UC_MIPS_REG_29, AT(0x1100)},                   \
     {UC_MIPS_REG_31, 0x3131}, {UC_MIPS_REG_F2, 0x40490fdb}}
static const struct target mips = {
    "MIPS32", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, -1,
    UC_MIPS_REG_PC, 0, "\x8c\x42\0\0", 4, MIPS_REGS};
static const struct target micromips = {
    "microMIPS", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
    UC_CPU_MIPS32_M14K, UC_MIPS_REG_PC, 1, "\xfc\x42\0\0", 4, MIPS_REGS};
static const struct target mips64 = {
    "MIPS64", UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_BIG_ENDIAN, -1,
    UC_MIPS_REG_PC, 0, "\x8c\x42\0\0", 4, MIPS_REGS};
#define PPC_REGS(msr)                                                          \
    {{UC_PPC_REG_MSR, msr}, {UC_PPC_REG_3, AT(0x1000)},                        \
     {UC_PPC_REG_4, 0x11223344}, {UC_PPC_REG_5, AT(0x1100)},                   \
     {UC_PPC_REG_6, 8}, {UC_PPC_REG_7, 0x55667788}, {UC_PPC_REG_28, 28},       \
     {UC_PPC_REG_29, 29}, {UC_PPC_REG_30, 30}, {UC_PPC_REG_31, 31},            \
     {UC_PPC_REG_FPR1, 0x400921fb54442d18}, {UC_PPC_REG_CR, 0x42000000}}
static const struct target ppc32 = {
    "PPC32", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, -1,
    UC_PPC_REG_PC, 0, "\x80\x63\0\0", 4, PPC_REGS(0x2802000)};
static const struct target ppc64 = {
    "PPC64", UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN,
    UC_CPU_PPC64_POWER9_V2_0, UC_PPC_REG_PC, 0, "\x80\x63\0\0", 4,
    PPC_REGS(0x2802000)};
static const struct target ppc64le = {
    "PPC64, little-endian", UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN,
    UC_CPU_PPC64_POWER9_V2_0, UC_PPC_REG_PC, 0, "\0\0\x63\x80", 4,
    PPC_REGS(0x2802001)};
#define SPARC_REGS(flags, value)                                               \
    {{flags, value},                                                           \
     {UC_SPARC_REG_O0, AT(0x1000)}, {UC_SPARC_REG_O1, 0x11223344},             \
     {UC_SPARC_REG_O2, 0x55667788}, {UC_SPARC_REG_O3, 0x99aabbcc},             \
     {UC_SPARC_REG_G1, 1}, {UC_SPARC_REG_F2, 0x40490fdb}}
static const struct target sparc32 = {
    "SPARC32", UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, -1,
    UC_SPARC_REG_PC, 0, "\xc4\x02\0\0", 4,
    SPARC_REGS(UC_SPARC_REG_PSR, 0xa010c0)}; /* with the FPU */
static const struct target sparc64 = {
    "SPARC64", UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, -1,
    UC_SPARC_REG_PC, 0, "\xc4\x02\0\0", 4,
    SPARC_REGS(UC_SPARC_REG_ICC, 10)};
static const struct target s390x = {
    "s390x", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, UC_CPU_S390X_MAX,
    UC_S390X_REG_PC, 0, "\x58\x20\x20\0", 4,
    /* R0: a byte that is found at once, but not at the first one */
    {{UC_S390X_REG_R0, 0x71}, {UC_S390X_REG_R1, V},
     {UC_S390X_REG_R2, AT(0x1000)},
     {UC_S390X_REG_R3, AT(0x1101)}, {UC_S390X_REG_R4, 0x1234567812345678},
     {UC_S390X_REG_R5, ~V}, {UC_S390X_REG_R6, 6}, {UC_S390X_REG_R7, 7},
     {UC_S390X_REG_R8, AT(0x1200)},
     {UC_S390X_REG_A0, 10}, {UC_S390X_REG_A1, 11}, {UC_S390X_REG_A4, 14},
     {UC_S390X_REG_A7, 17}, {UC_S390X_REG_CR0, 0x60000},
     {UC_S390X_REG_PSWM, 0x0000200180000000}}};
static const struct target riscv64 = {
    "RISC-V", UC_ARCH_RISCV, UC_MODE_RISCV64, -1, UC_RISCV_REG_PC, 0,
    "\x03\x35\x05\0", 4,
    {{UC_RISCV_REG_A0, AT(0x1000)}, {UC_RISCV_REG_A1, V},
     {UC_RISCV_REG_A2, 2}, {UC_RISCV_REG_MSTATUS, 0x6000},
     {UC_RISCV_REG_FA0, 0x400921fb54442d18}}};
static const struct target m68k = {
    "m68k", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_CPU_M68K_M68020,
    UC_M68K_REG_PC, 0, "\x20\x10", 2,
    /* SR first: it chooses which stack pointer A7 is */
    {{UC_M68K_REG_SR, 0x2711}, {UC_M68K_REG_D0, 0x11223344},
     {UC_M68K_REG_D1, 5}, {UC_M68K_REG_D2, 0x55667788},
     {UC_M68K_REG_D3, 0x99aabbcc},
     /* what is at A0 and at A1, for CAS2 to store */
     {UC_M68K_REG_D4, 0x0070605c}, {UC_M68K_REG_D5, 0x0373635c},
     {UC_M68K_REG_D6, 0x0070}, {UC_M68K_REG_D7, 0x0373},
     {UC_M68K_REG_A0, AT(0x1000)},
     {UC_M68K_REG_A1, AT(0x1100)}, {UC_M68K_REG_A7, AT(0x1180)}}};
static const struct target tricore = {
    "TriCore", UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, -1, UC_TRICORE_REG_PC,
    0, "\x54\x20", 2,
    {{UC_TRICORE_REG_A2, AT(0x1000)}, {UC_TRICORE_REG_D4, 0x11223344},
     {UC_TRICORE_REG_D5, 0x55667788}, {UC_TRICORE_REG_D6, 0x99aabbcc},
     {UC_TRICORE_REG_D7, 0xffff}, {UC_TRICORE_REG_A10, AT(0x1100)},
     {UC_TRICORE_REG_A11, 11}, {UC_TRICORE_REG_A12, AT(0x1000)}}};
#undef V

struct insn {
    const struct target *target;
    const char *text;
    const char *code;
    size_t size;
};
#define RESTART(target, text, code) {&target, text, code, sizeof(code) - 1},
static const struct insn insns[] = {
#include "restart_cases.def"
};
#undef RESTART

struct event {
    uint64_t address;
    unsigned size;
    bool write;
};

static uint8_t memory[3][Region];

static struct {
    const struct insn *insn;
    uc_engine *uc;
    uc_context *start;
    uint64_t shift; /* of the pointers and of what they point to */
    struct event events[MaxEvents];
    unsigned calls;
    unsigned stop_at; /* 1 for the first call */
} run;

struct outcome {
    uint64_t regs[MaxRegs][2];
    uint8_t memory[3][Region];
};

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    if (run.calls < MaxEvents) {
        run.events[run.calls].address = address;
        run.events[run.calls].size = (unsigned)size;
        run.events[run.calls].write =
            type == UC_MEM_WRITE || type == UC_MEM_WRITE_AFTER;
    }
    if (++run.calls == run.stop_at) {
        OK(uc_emu_stop(uc));
    }
}

/* Digits, for decimal instructions, with a sign in the fourth byte of each
 * 256. */
static void begin(void)
{
    const struct target *t = run.insn->target;

    for (unsigned i = 0; i < sizeof(memory); i++) {
        const uint64_t at = i - run.shift;

        memory[i / Region][i % Region] =
            (at & 0xff) == 3 ? 0x5c
                             : (uint8_t)((at * 7 & 7) << 4 | (at / 5 & 7));
    }
    OK(uc_context_restore(run.uc, run.start));
    for (const struct reg *r = t->regs; r->id; r++) {
        uint64_t value[2] = {r->value, 0};

        if (r->value >> 32 == AT(0) >> 32) {
            value[0] = Data + run.shift + (uint32_t)r->value;
        }
        OK(uc_reg_write(run.uc, r->id, value));
    }
    run.calls = 0;
    run.stop_at = 0;
}

static void end(struct outcome *o)
{
    const struct target *t = run.insn->target;

    memset(o->regs, 0, sizeof(o->regs));
    for (int i = 0; t->regs[i].id; i++) {
        OK(uc_reg_read(run.uc, t->regs[i].id, o->regs[i]));
    }
    memcpy(o->memory, memory, sizeof(memory));
}

static bool check_same(const struct outcome *got, const struct outcome *want,
                       bool with_memory, const char *when, unsigned event)
{
    const struct target *t = run.insn->target;
    const bool same =
        !memcmp(got->regs, want->regs, sizeof(got->regs)) &&
        (!with_memory || !memcmp(got->memory, want->memory, sizeof(memory)));

    if (TEST_CHECK(same)) {
        return true;
    }
    TEST_MSG("%s, %s, %s access %u:", t->name, run.insn->text, when, event);
    for (int i = 0; t->regs[i].id; i++) {
        TEST_CHECK(!memcmp(got->regs[i], want->regs[i], 16));
        TEST_MSG("register %d is %llx, not %llx", t->regs[i].id,
                 (unsigned long long)got->regs[i][0],
                 (unsigned long long)want->regs[i][0]);
    }
    return false;
}

static uint64_t read_pc(void)
{
    uint64_t pc = 0;

    OK(uc_reg_read(run.uc, run.insn->target->pc, &pc));
    return pc;
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
}

static void open_target(const struct insn *insn, int hook_type)
{
    const struct target *t = insn->target;
    uint8_t code[16 + Filler] = {0};
    uc_hook hook;

    memset(&run, 0, sizeof(run));
    run.insn = insn;
    OK(uc_open(t->arch, t->mode, &run.uc));
    if (t->model >= 0) {
        OK(uc_ctl_set_cpu_model(run.uc, t->model));
    }
    memcpy(code, insn->code, insn->size);
    for (int i = 0; i + t->load_size <= Filler; i += t->load_size) {
        memcpy(code + insn->size + i, t->load, (size_t)t->load_size);
    }
    OK(uc_mem_map(run.uc, Code, Region, UC_PROT_ALL));
    OK(uc_mem_write(run.uc, Code, code, sizeof(code)));
    for (int i = 0; i < 3; i++) {
        OK(uc_mem_map_ptr(run.uc, Data + (uint64_t)(i - 1) * Region, Region,
                          UC_PROT_ALL, memory[i]));
    }
    OK(uc_context_alloc(run.uc, &run.start));
    OK(uc_context_save(run.uc, run.start));
    OK(uc_hook_add(run.uc, &hook, hook_type, on_access, NULL, 1, 0));
}

static void close_target(void)
{
    OK(uc_context_free(run.start));
    OK(uc_close(run.uc));
}

/* Whether an access, or a store, touches the region that begins at BEGIN. */
static bool reaches(uint64_t begin, bool store)
{
    for (unsigned i = 0; i < run.calls && i < MaxEvents; i++) {
        const struct event *e = &run.events[i];

        if (e->address + e->size > begin && e->address < begin + Region &&
            (e->write || !store)) {
            return true;
        }
    }
    return false;
}

/* An access fails: the first byte behind Data, or the last in front of it, is
 * where nothing is mapped, or where nothing may be written. Returns false if
 * the instruction aligns its address and stays inside, or does not take this
 * one. */
static bool one_fault(uint64_t shift, bool behind, bool read_only,
                      unsigned event)
{
    static struct outcome before, want, got;
    const uint64_t begin_at = Code | (uint64_t)run.insn->target->isa_bit;
    const uint64_t until = Code + run.insn->size;
    const uint64_t region = behind ? Data + Region : Data - Region;
    uint64_t pc;
    uc_err err;

    run.shift = shift;
    begin();
    end(&before);
    if (uc_emu_start(run.uc, begin_at, until, 0, 0) || read_pc() != until ||
        !reaches(region, read_only)) {
        return false;
    }
    end(&want);
    if (read_only) {
        OK(uc_mem_protect(run.uc, region, Region, UC_PROT_READ));
    } else {
        OK(uc_mem_unmap(run.uc, region, Region));
    }
    begin();
    err = uc_emu_start(run.uc, begin_at, until, 0, 0);
    pc = read_pc();
    TEST_CHECK(pc == Code &&
               (read_only ? err == UC_ERR_WRITE_PROT
                          : err == UC_ERR_READ_UNMAPPED ||
                                err == UC_ERR_WRITE_UNMAPPED));
    TEST_MSG("%s, %s, %s at access %u: %s, PC +%llx", run.insn->target->name,
             run.insn->text, read_only ? "read-only" : "no memory", event,
             uc_strerror(err), (unsigned long long)(pc - Code));
    if (!run.calls) {
        /* Not one access was made: no register is loaded yet. */
        end(&got);
        check_same(&got, &before, false, "fault at", event);
    }
    if (read_only) {
        OK(uc_mem_protect(run.uc, region, Region, UC_PROT_ALL));
    } else {
        OK(uc_mem_map_ptr(run.uc, region, Region, UC_PROT_ALL,
                          memory[behind ? 2 : 0]));
    }
    OK(uc_emu_start(run.uc, begin_at, until, 0, 0));
    end(&got);
    check_same(&got, &want, true,
               read_only ? "restart behind a refused"
                         : "restart behind a missing",
               event);
    return true;
}

static void test_restart_after_fault(void)
{
    for (size_t i = 0; i < sizeof(insns) / sizeof(insns[0]); i++) {
        struct event events[MaxEvents];
        unsigned count, faults = 0;

        if (!uc_arch_supported(insns[i].target->arch)) {
            continue;
        }
        open_target(&insns[i], UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE);
        begin();
        OK(uc_emu_start(run.uc, Code | (uint64_t)insns[i].target->isa_bit,
                        Code + insns[i].size, 0, 0));
        count = run.calls < MaxEvents ? run.calls : MaxEvents;
        memcpy(events, run.events, sizeof(events));
        for (unsigned e = 0; e < count; e++) {
            const uint64_t offset = events[e].address - Data;

            for (int k = 0; k < 2; k++) {
                faults += one_fault(Region - offset, true, k, e + 1);
                faults += one_fault(0 - (offset + events[e].size), false, k,
                                    e + 1);
            }
        }
        TEST_CHECK(faults > 0);
        TEST_MSG("%s, %s: no fault", insns[i].target->name, insns[i].text);
        close_target();
    }
}

/* A callback stops the run at an access. The run ends in front of the
 * instruction, or behind it if it could not start over, and never later. */
static void stop_at_each_access(const struct insn *insn, int hook_type,
                                bool code_hook)
{
    static struct outcome want, got;
    const uint64_t begin_at = Code | (uint64_t)insn->target->isa_bit;
    const uint64_t until = Code + insn->size;
    const char *when = hook_type & UC_HOOK_MEM_READ ? "stop at" : "stop behind";
    unsigned count;
    uint64_t pc;
    uc_hook hook;

    open_target(insn, hook_type);
    if (code_hook) {
        OK(uc_hook_add(run.uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    }
    begin();
    OK(uc_emu_start(run.uc, begin_at, until, 0, 0));
    end(&want);
    count = run.calls < MaxEvents ? run.calls : MaxEvents;
    TEST_CHECK(count > 0);
    for (unsigned i = 1; i <= count; i++) {
        begin();
        run.stop_at = i;
        OK(uc_emu_start(run.uc, begin_at, until + Filler / 2, 0, 0));
        run.stop_at = 0;
        pc = read_pc();
        TEST_CHECK(pc == Code || pc == until);
        TEST_MSG("%s, %s, %s access %u: PC +%llx", insn->target->name,
                 insn->text, when, i, (unsigned long long)(pc - Code));
        if (pc == Code) {
            OK(uc_emu_start(run.uc, begin_at, until, 0, 0));
        }
        end(&got);
        check_same(&got, &want, true, when, i);
    }
    close_target();
}

static void test_restart_after_stop(void)
{
    static const int types[] = {
        UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
        UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER,
    };

    for (size_t i = 0; i < sizeof(insns) / sizeof(insns[0]); i++) {
        for (int j = 0; j < 4 && uc_arch_supported(insns[i].target->arch);
             j++) {
            stop_at_each_access(&insns[i], types[j / 2], j % 2);
        }
    }
}

TEST_LIST = {
    {"test_restart_after_fault", test_restart_after_fault},
    {"test_restart_after_stop", test_restart_after_stop},
    {NULL, NULL},
};
