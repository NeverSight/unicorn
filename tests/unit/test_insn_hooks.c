/* Original tests of the hooks of instructions, NeverD contributors,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* What a UC_HOOK_INSN callback asks for holds whatever the other hooks of the
 * instruction are: each of them is called, the instruction is not executed if
 * one of them has taken its place, a stop ends the run behind it, and a new PC
 * is where the run goes on. The value of an IN is that of its first hook. */
enum { Code = 0x10000, Hooks = 2, Kept = 0x5a5a };

enum kind { Plain, Port, PortWrite, System, Random, SystemCall };

struct row {
    const char *name;
    uc_arch arch;
    int mode, model; /* or -1 */
    int isa_bit;     /* of the address that a run begins at */
    int insn;        /* the hook's argument */
    int result;      /* what the instruction writes, or 0 */
    enum kind kind;
    unsigned size;
    const char *code;
};

#define X86(name, insn, result, kind, code)                                    \
    {name,                                                                     \
     UC_ARCH_X86,                                                              \
     UC_MODE_64,                                                               \
     UC_CPU_X86_HASWELL,                                                       \
     0,                                                                        \
     UC_X86_INS_##insn,                                                        \
     result,                                                                   \
     kind,                                                                     \
     sizeof(code) - 1,                                                         \
     code}
#define ARM64(name, insn, result, kind, code)                                  \
    {name,   UC_ARCH_ARM64, UC_MODE_ARM, -1,  0, UC_ARM64_INS_##insn,          \
     result, kind,          4,           code}
static const struct row rows[] = {
    X86("cpuid", CPUID, UC_X86_REG_RAX, Plain, "\x0f\xa2"),
    X86("rdtsc", RDTSC, UC_X86_REG_RAX, Plain, "\x0f\x31"),
    X86("rdtscp", RDTSCP, UC_X86_REG_RAX, Plain, "\x0f\1\xf9"),
    X86("rdmsr", RDMSR, UC_X86_REG_RAX, Plain, "\x0f\x32"),
    X86("wrmsr", WRMSR, 0, Plain, "\x0f\x30"),
    X86("rdrand", RDRAND, 0, Random, "\x0f\xc7\xf1"),
    X86("syscall", SYSCALL, 0, SystemCall, "\x0f\5"),
    X86("sysenter", SYSENTER, 0, SystemCall, "\x0f\x34"),
    X86("in", IN, 0, Port, "\xec"),
    X86("out", OUT, 0, PortWrite, "\xee"),
    ARM64("arm64 wfi", WFI, 0, Plain, "\x7f\x20\3\xd5"),
    ARM64("mrs x2, tpidrro_el0", MRS, UC_ARM64_REG_X2, System,
          "\x62\xd0\x3b\xd5"),
    ARM64("msr tpidr_el0, x2", MSR, 0, System, "\x42\xd0\x1b\xd5"),
    ARM64("dc cvac, x2", SYS, 0, System, "\x22\x7a\x0b\xd5"),
    {"arm wfi", UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A15, 0,
     UC_ARM_INS_WFI, 0, Plain, 4, "\3\xf0\x20\xe3"},
    {"thumb wfi", UC_ARCH_ARM, UC_MODE_THUMB, UC_CPU_ARM_CORTEX_A15, 1,
     UC_ARM_INS_WFI, 0, Plain, 2, "\x30\xbf"},
};

/* What the targets have in common: the PC, a counter, and the instruction
 * that adds one to it. */
struct common {
    int pc, counter;
    unsigned size;
    const char *add;
};

static const struct common *common(const struct row *row)
{
    static const struct common x86 = {UC_X86_REG_RIP, UC_X86_REG_RSI, 3,
                                      "\x48\xff\xc6"};
    static const struct common arm64 = {UC_ARM64_REG_PC, UC_ARM64_REG_X0, 4,
                                        "\0\4\0\x91"};
    static const struct common arm = {UC_ARM_REG_PC, UC_ARM_REG_R0, 4,
                                      "\1\0\x80\xe2"};
    static const struct common thumb = {UC_ARM_REG_PC, UC_ARM_REG_R0, 2,
                                        "\1\x30"};

    return row->arch == UC_ARCH_X86     ? &x86
           : row->arch == UC_ARCH_ARM64 ? &arm64
           : row->isa_bit               ? &thumb
                                        : &arm;
}

static struct {
    const struct row *row;
    enum { Nothing, Stop, NewPC, Actions } action;
    int actor;
    unsigned calls[Hooks];
    uint64_t new_pc;
} hooked;

static int insn_callback(uc_engine *uc, void *user_data)
{
    const int self = *(const int *)user_data;

    if (++hooked.calls[self] == 5) {
        OK(uc_emu_stop(uc)); /* a failure does not hang the test */
    }
    if (self == hooked.actor) {
        switch (hooked.action) {
        case Stop:
            OK(uc_emu_stop(uc));
            break;
        case NewPC:
            OK(uc_reg_write(uc, common(hooked.row)->pc, &hooked.new_pc));
            break;
        default:
            break;
        }
    }
    /* It takes the place of the instruction, and the other one does not. */
    return self == hooked.actor;
}

static void call_callback(uc_engine *uc, void *user_data)
{
    insn_callback(uc, user_data);
}

static uint32_t port_callback(uc_engine *uc, uint32_t port, int size,
                              void *user_data)
{
    return insn_callback(uc, user_data);
}

static void port_write_callback(uc_engine *uc, uint32_t port, int size,
                                uint32_t value, void *user_data)
{
    insn_callback(uc, user_data);
}

static void random_callback(uc_engine *uc, uint64_t *value, bool *success,
                            void *user_data)
{
    insn_callback(uc, user_data);
}

static uint32_t system_callback(uc_engine *uc, uc_arm64_reg reg,
                                const uc_arm64_cp_reg *cp_reg, void *user_data)
{
    return insn_callback(uc, user_data);
}

static uc_hook add_hook(uc_engine *uc, const struct row *row, int number,
                        bool bounded)
{
    static int numbers[Hooks] = {0, 1};
    static void *const callbacks[] = {
        (void *)insn_callback,       (void *)port_callback,
        (void *)port_write_callback, (void *)system_callback,
        (void *)random_callback,     (void *)call_callback};
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_INSN, callbacks[row->kind],
                   &numbers[number], bounded ? Code : 1, bounded ? Code : 0,
                   row->insn));
    return hook;
}

/* The instruction, and two that count. */
static uc_engine *machine(const struct row *row)
{
    const struct common *c = common(row);
    const uint64_t zero = 0, kept = Kept;
    uc_engine *uc;

    OK(uc_open(row->arch, row->mode, &uc));
    if (row->model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, row->model));
    }
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    OK(uc_reg_write(uc, c->counter, &zero));
    if (row->result) {
        OK(uc_reg_write(uc, row->result, &kept));
    }
    OK(uc_mem_write(uc, Code, row->code, row->size));
    OK(uc_mem_write(uc, Code + row->size, c->add, c->size));
    OK(uc_mem_write(uc, Code + row->size + c->size, c->add, c->size));
    return uc;
}

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void check(const struct row *row, bool bounded)
{
    const struct common *c = common(row);
    const uint64_t behind = Code + row->size;
    const uint64_t end = behind + 2 * c->size;
    const unsigned calls = row->kind == Port ? 0 : 1; /* of the second one */
    uc_engine *uc = machine(row);
    uint64_t pc, count;

    for (int i = 0; i < Hooks; i++) {
        add_hook(uc, row, i, bounded);
    }
    memset(hooked.calls, 0, sizeof(hooked.calls));
    hooked.row = row;
    hooked.new_pc = (behind + c->size) | (uint64_t)row->isa_bit;
    OK(uc_emu_start(uc, Code | (uint64_t)row->isa_bit, end, 0, 0));
    pc = read_reg(uc, c->pc);
    count = read_reg(uc, c->counter);
    TEST_CHECK(hooked.calls[0] == 1 && hooked.calls[1] == calls &&
               pc == (hooked.action == Stop ? behind : end) &&
               count == (hooked.action == Stop    ? 0
                         : hooked.action == NewPC ? 1
                                                  : 2));
    TEST_MSG("%s, %shook %d %s: %u and %u calls, PC +%llx, %llu "
             "instructions behind it",
             row->name, bounded ? "bounded " : "", hooked.actor,
             hooked.action == Stop    ? "stops"
             : hooked.action == NewPC ? "writes the PC"
                                      : "does nothing",
             hooked.calls[0], hooked.calls[1], (unsigned long long)(pc - Code),
             (unsigned long long)count);
    if (row->result) {
        TEST_CHECK(read_reg(uc, row->result) == Kept);
        TEST_MSG("%s, %shook %d takes its place: it wrote its result",
                 row->name, bounded ? "bounded " : "", hooked.actor);
    }
    if (hooked.action == Stop) {
        OK(uc_emu_start(uc, pc | (uint64_t)row->isa_bit, end, 0, 0));
        TEST_CHECK(read_reg(uc, c->counter) == 2);
        TEST_CHECK(hooked.calls[0] == 1 && hooked.calls[1] == calls);
    }
    OK(uc_close(uc));
}

static void test_insn_hook_actions(void)
{
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        if (!uc_arch_supported(rows[i].arch)) {
            continue;
        }
        for (int variant = 0; variant < 2 * Hooks * Actions; variant++) {
            hooked.action = variant / 2 / Hooks;
            hooked.actor = variant / 2 % Hooks;
            if (rows[i].kind != Port || hooked.actor == 0) {
                check(&rows[i], variant & 1);
            }
        }
    }
}

/* A hook that is added when the instruction has been executed is called the
 * next time, and one that is removed is not. */
static void test_insn_hook_added_late(void)
{
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const struct row *row = &rows[i];
        const uint64_t begin = Code | (uint64_t)row->isa_bit;
        const uint64_t end = Code + row->size;
        unsigned added, removed;
        uc_engine *uc;
        uc_hook hook;

        if (!uc_arch_supported(row->arch)) {
            continue;
        }
        uc = machine(row);
        memset(&hooked, 0, sizeof(hooked));
        hooked.row = row;
        /* Some raise an exception without a hook. */
        uc_emu_start(uc, begin, end, 0, 0);
        hook = add_hook(uc, row, 0, false);
        OK(uc_emu_start(uc, begin, end, 0, 0));
        added = hooked.calls[0];
        OK(uc_hook_del(uc, hook));
        uc_emu_start(uc, begin, end, 0, 0);
        removed = hooked.calls[0] - added;
        TEST_CHECK(added == 1 && removed == 0);
        TEST_MSG("%s: %u calls, and %u when the hook is removed", row->name,
                 added, removed);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_insn_hook_actions", test_insn_hook_actions},
             {"test_insn_hook_added_late", test_insn_hook_added_late},
             {NULL, NULL}};
