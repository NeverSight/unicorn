/* Modified by NeverD contributors, 2026-12-30: use host register widths. */
/* Original tests of the condition codes that callbacks see and write, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
/* Modified by NeverD contributors, 2026-12-29: refused memory accesses and
 * flags written by devices and hooks installed during an access. */
#include "test_word.h"

/* The condition codes of one instruction are in use behind another one, which
 * calls a callback and leaves them alone. The callback sees them, and what it
 * writes is what the code behind it uses. A translator that knows how they are
 * kept must neither hide them from the callback nor go on with the old ones. */
enum {
    Code = 0x10000,
    Nest = Code + 0x1000,
    Data = 0x20000,
    Device = 0x30000,
    Hole = 0x40000,
    ReadOnly = 0x50000,
    Virtual = 0x60000, /* of Data */
    Size = 0x2000,     /* a page of SPARC64 */
};

/* The callback may also take the right to execute the code away, which the hook
 * of the fetch gives back. A run with a count does as many instructions. */
enum variant { TakesCode = 1, Counted = 2, Variants = 4 };

static const char *const variants[] = {"", ", takes the code away",
                                       ", in a run with a count",
                                       ", takes the code away in a run with a "
                                       "count"};

enum action { Nothing, WriteBack, NestedRun, WriteOther, SkipsInsn, Actions };

static const char *const actions[] = {
    "does nothing", "writes them back", "runs code and writes them back",
    "writes others", "writes others and the PC of the next instruction"};

struct code {
    const char *name;
    unsigned size;
    const char *bytes;
};

#define CODE(name, bytes) {name, sizeof(bytes) - 1, bytes}

struct row {
    const char *name;
    uc_arch arch;
    int mode;
    int flags, base, result, pc;
    uint64_t others; /* the codes to change */
    struct code set, access;
    struct code use;    /* turns them into the result, by a branch that is
                         * taken with the others */
    unsigned count;     /* of its instructions, when it is not */
    struct code nested; /* sets others */
};

static struct {
    enum action action;
    int flags, result;
    uint64_t others, seen;
    unsigned calls, fetches;
    bool takes_code, stop, wide, wide_flags;
    int pc;
    uint64_t at, next; /* the instruction with the callback, and its end */
    uint64_t nested_end;
} c;

static void act(uc_engine *uc)
{
    uint64_t flags, result;

    if (c.calls++) {
        return;
    }
    flags = read_word(uc, c.flags);
    result = read_word(uc, c.result);
    c.seen = flags;
    if (c.action == NestedRun) {
        OK(uc_emu_start(uc, Nest, c.nested_end, 0, 0));
        write_word(uc, c.result, result, c.wide);
    }
    if (c.action >= WriteOther) {
        flags ^= c.others;
    }
    if (c.action != Nothing) {
        write_word(uc, c.flags, flags, c.wide_flags);
    }
    if (c.stop) {
        OK(uc_emu_stop(uc));
    }
    if (c.takes_code) {
        OK(uc_mem_protect(uc, Code, 2 * Size, UC_PROT_READ));
    }
    if (c.action == SkipsInsn) {
        write_word(uc, c.pc, c.next, c.wide);
    }
}

static bool on_fetch(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                     int64_t value, void *user_data)
{
    c.fetches++;
    OK(uc_mem_protect(uc, Code, 2 * Size, UC_PROT_ALL));
    return true;
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                      int64_t value, void *user_data)
{
    act(uc);
}

/* The codes behind the instruction are used by the same block: the programs
 * have no other branch than their last. */
static const struct row rows[] = {
    /* cmp %g0, 0; ld or st; bne +12; nop; mov 1, %o3 */
    {"sparc32 ld", UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN,
     UC_SPARC_REG_ICC, UC_SPARC_REG_O1, UC_SPARC_REG_O3, UC_SPARC_REG_PC, 4,
     CODE("cmp", "\x80\xa0\x20\x00"), CODE("ld", "\xd4\x02\x40\x00"),
     CODE("bne", "\x12\x80\x00\x03\1\0\0\0\x96\x10\x20\1"), 3,
     CODE("cmp %g0, 1", "\x80\xa0\x20\1")},
    {"sparc32 st", UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN,
     UC_SPARC_REG_ICC, UC_SPARC_REG_O1, UC_SPARC_REG_O3, UC_SPARC_REG_PC, 4,
     CODE("cmp", "\x80\xa0\x20\x00"), CODE("st", "\xd4\x22\x40\x00"),
     CODE("bne", "\x12\x80\x00\x03\1\0\0\0\x96\x10\x20\1"), 3,
     CODE("cmp %g0, 1", "\x80\xa0\x20\1")},
    {"sparc64 ld", UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN,
     UC_SPARC_REG_ICC, UC_SPARC_REG_O1, UC_SPARC_REG_O3, UC_SPARC_REG_PC, 4,
     CODE("cmp", "\x80\xa0\x20\x00"), CODE("ld", "\xd4\x02\x40\x00"),
     CODE("bne", "\x12\x80\x00\x03\1\0\0\0\x96\x10\x20\1"), 3,
     CODE("cmp %g0, 1", "\x80\xa0\x20\1")},
    /* ltr %r1, %r1; l or st %r2, 0(%r4); jne +8; lhi %r3, 1 */
    {"s390x l", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, UC_S390X_REG_PSWM,
     UC_S390X_REG_R4, UC_S390X_REG_R3, UC_S390X_REG_PC, 1ull << 44,
     CODE("ltr", "\x12\x11"), CODE("l", "\x58\x20\x40\x00"),
     CODE("jne", "\xa7\x74\0\4\xa7\x38\0\1"), 2,
     CODE("ltr %r4, %r4", "\x12\x44")},
    {"s390x st", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, UC_S390X_REG_PSWM,
     UC_S390X_REG_R4, UC_S390X_REG_R3, UC_S390X_REG_PC, 1ull << 44,
     CODE("ltr", "\x12\x11"), CODE("st", "\x50\x20\x40\x00"),
     CODE("jne", "\xa7\x74\0\4\xa7\x38\0\1"), 2,
     CODE("ltr %r4, %r4", "\x12\x44")},
    /* tst.l %d1; movea.l (%a0), %a1 or movem.l %d0, (%a0); bne +4;
     * moveq #1, %d3 */
    {"m68k movea", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_M68K_REG_SR,
     UC_M68K_REG_A0, UC_M68K_REG_D3, UC_M68K_REG_PC, 4, CODE("tst", "\x4a\x81"),
     CODE("movea.l", "\x22\x50"), CODE("bne", "\x66\2\x76\1"), 2,
     CODE("move.l %a0, %d4", "\x28\x08")},
    {"m68k movem", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_M68K_REG_SR,
     UC_M68K_REG_A0, UC_M68K_REG_D3, UC_M68K_REG_PC, 4, CODE("tst", "\x4a\x81"),
     CODE("movem.l", "\x48\xd0\0\1"), CODE("bne", "\x66\2\x76\1"), 2,
     CODE("move.l %a0, %d4", "\x28\x08")},
};

static bool on_failure(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                       int64_t value, void *user_data)
{
    if (type == UC_MEM_WRITE_PROT) {
        OK(uc_mem_protect(uc, ReadOnly, Size, UC_PROT_ALL));
    } else {
        OK(uc_mem_map(uc, Hole, Size, UC_PROT_ALL));
    }
    act(uc);
    return true;
}

static uint64_t device_read(uc_engine *uc, uint64_t at, unsigned size,
                            void *user_data)
{
    act(uc);
    return 1;
}

static void device_write(uc_engine *uc, uint64_t at, unsigned size,
                         uint64_t value, void *user_data)
{
    act(uc);
}

/* Installing the first device can happen inside the very access that
 * will call it. Its callback must see and replace flags on that attempt. */
static bool map_device(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                       int64_t value, void *user_data)
{
    OK(uc_mmio_map(uc, Hole, Size, device_read, NULL, device_write, NULL));
    return true;
}

static bool map_on_fill(uc_engine *uc, uint64_t at, uc_mem_type type,
                        uc_tlb_entry *result, void *user_data)
{
    result->paddr = at;
    result->perms = UC_PROT_ALL;
    if (at == Hole) {
        OK(uc_mmio_map(uc, Hole, Size, device_read, NULL, device_write, NULL));
    }
    return true;
}

static void map_at_start(uc_engine *uc, uint64_t pc, uint32_t size,
                         void *user_data)
{
    OK(uc_mmio_map(uc, Hole, Size, device_read, NULL, device_write, NULL));
}

static uint32_t on_in(uc_engine *uc, uint32_t port, int size, void *user_data)
{
    act(uc);
    return 7;
}

static void on_out(uc_engine *uc, uint32_t port, int size, uint32_t value,
                   void *user_data)
{
    act(uc);
}

static int on_cpuid(uc_engine *uc, void *user_data)
{
    act(uc);
    return 1;
}

static void on_syscall(uc_engine *uc, void *user_data)
{
    act(uc);
}

static void on_interrupt(uc_engine *uc, uint32_t number, void *user_data)
{
    act(uc);
}

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    if (at == c.at) {
        act(uc);
    }
}

static bool on_tlb(uc_engine *uc, uint64_t at, uc_mem_type type,
                   uc_tlb_entry *result, void *user_data)
{
    result->paddr = at >= Virtual ? at - Virtual + Data : at;
    result->perms = UC_PROT_ALL;
    if (at >= Virtual) {
        act(uc);
    }
    return true;
}

/* The callbacks of an access. */
enum { Accessed, Unmapped, Filled, Mmio, OnFault, OnFill, Kinds };

static const struct {
    const char *name;
    uint64_t data;
    int type;
    void *callback;
} kinds[] = {
    {"accesses", Data, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, (void *)on_access},
    {"failed accesses", Hole,
     UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED,
     (void *)on_failure},
    {"TLB fills", Virtual, UC_HOOK_TLB_FILL, (void *)on_tlb},
    {"device accesses", Device, 0, NULL},
    {"device mapped on a fault", Hole,
     UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED,
     (void *)map_device},
    {"device mapped on a TLB fill", Hole, UC_HOOK_TLB_FILL,
     (void *)map_on_fill},
};

static void check_row(const struct row *row, unsigned kind, enum action action,
                      unsigned variant)
{
    const uint64_t zero = 0;
    const uint64_t access = Code + row->set.size;
    const uint64_t use = access + row->access.size;
    const uint64_t end = use + row->use.size;
    const uint64_t expected = action < WriteOther;
    const size_t count = 2 + row->count - (action >= WriteOther);
    uint64_t result, pc;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(row->arch, row->mode, &uc));
    OK(uc_mem_map(uc, Code, 2 * Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, row->set.bytes, row->set.size));
    OK(uc_mem_write(uc, access, row->access.bytes, row->access.size));
    OK(uc_mem_write(uc, use, row->use.bytes, row->use.size));
    /* Behind the end is an instruction that the count keeps a run from. */
    OK(uc_mem_write(uc, end, row->set.bytes, row->set.size));
    OK(uc_mem_write(uc, Nest, row->nested.bytes, row->nested.size));
    memset(&c, 0, sizeof(c));
    c.wide = wide_words(row->arch, row->mode);
    c.wide_flags = row->arch == UC_ARCH_S390X;
    write_word(uc, row->base, kinds[kind].data, c.wide);
    write_word(uc, row->result, zero, c.wide);
    c.flags = row->flags;
    c.result = row->result;
    c.others = row->others;
    c.action = action;
    c.takes_code = variant & TakesCode;
    c.pc = row->pc;
    c.next = use;
    c.nested_end = Nest + row->nested.size;
    if (kind == Filled || kind == OnFill) {
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    }
    if (kind == Mmio) {
        OK(uc_mmio_map(uc, Device, Size, device_read, NULL, device_write, NULL));
    } else {
        OK(uc_hook_add(uc, &hook, kinds[kind].type, kinds[kind].callback, NULL,
                       1, 0));
    }
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_fetch, NULL, 1, 0));
    OK(uc_emu_start(uc, Code, variant & Counted ? end + row->set.size : end, 0,
                    variant & Counted ? count : 0));
    result = read_word(uc, row->result);
    pc = read_word(uc, row->pc);
    TEST_CHECK(c.calls == 1 && result == expected && pc == end &&
               c.fetches == c.takes_code);
    TEST_MSG("%s, the callback of %s %s%s: %u calls, %u fetches, result %u, "
             "not %u, PC %llx",
             row->name, kinds[kind].name, actions[action], variants[variant],
             c.calls, c.fetches, (unsigned)result, (unsigned)expected,
             (unsigned long long)pc);
    OK(uc_close(uc));
}

static void test_callback_condition_codes(void)
{
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        if (!uc_arch_supported(rows[i].arch)) {
            continue;
        }
        for (unsigned j = 0; j < Kinds * Actions * Variants; j++) {
            check_row(&rows[i], j / (Actions * Variants),
                      j / Variants % Actions, j % Variants);
        }
    }
}

struct x86_row {
    struct code code;
    uint64_t rdi;
    int type, insn;
    void *callback;
    unsigned rounds; /* besides the first, that count */
};

static const struct x86_row x86_rows[] = {
    {CODE("device read", "\x8b\x37"), Device, 0, 0, NULL},
    {CODE("device write", "\x89\x37"), Device, 0, 0, NULL},
    {CODE("fxsave to a device", "\x0f\xae\7"), Device, 0, 0, NULL},
    {CODE("device read on a fault", "\x8b\x37"), Hole,
     UC_HOOK_MEM_READ_UNMAPPED, 0, (void *)map_device},
    {CODE("device write on a fault", "\x89\x37"), Hole,
     UC_HOOK_MEM_WRITE_UNMAPPED, 0, (void *)map_device},
    {CODE("device read on a TLB fill", "\x8b\x37"), Hole, UC_HOOK_TLB_FILL, 0,
     (void *)map_on_fill},
    {CODE("device write on a TLB fill", "\x89\x37"), Hole, UC_HOOK_TLB_FILL, 0,
     (void *)map_on_fill},
    {CODE("device read after a block hook", "\x8b\x37"), Hole, UC_HOOK_BLOCK, 0,
     (void *)map_at_start},
    {CODE("device write after a code hook", "\x89\x37"), Hole, UC_HOOK_CODE, 0,
     (void *)map_at_start},
    {CODE("unmapped read", "\x8b\x37"), Hole, UC_HOOK_MEM_READ_UNMAPPED, 0,
     (void *)on_failure},
    {CODE("unmapped write", "\x89\x37"), Hole, UC_HOOK_MEM_WRITE_UNMAPPED, 0,
     (void *)on_failure},
    {CODE("protected write", "\x89\x37"), ReadOnly, UC_HOOK_MEM_WRITE_PROT, 0,
     (void *)on_failure},
    {CODE("TLB fill of a read", "\x8b\x37"), Virtual, UC_HOOK_TLB_FILL, 0,
     (void *)on_tlb},
    {CODE("TLB fill of a write", "\x89\x37"), Virtual, UC_HOOK_TLB_FILL, 0,
     (void *)on_tlb},
    {CODE("read", "\x8b\x37"), Data, UC_HOOK_MEM_READ, 0, (void *)on_access},
    {CODE("read, told behind it", "\x8b\x37"), Data, UC_HOOK_MEM_READ_AFTER, 0,
     (void *)on_access},
    {CODE("write", "\x89\x37"), Data, UC_HOOK_MEM_WRITE, 0, (void *)on_access},
    {CODE("movsb", "\xa4"), Data, UC_HOOK_MEM_READ, 0, (void *)on_access},
    {CODE("push", "\x56"), Data, UC_HOOK_MEM_WRITE, 0, (void *)on_access},
    {CODE("fxsave", "\x0f\xae\7"), Data, UC_HOOK_MEM_WRITE, 0,
     (void *)on_access},
    {CODE("in", "\xe4\x10"), Data, UC_HOOK_INSN, UC_X86_INS_IN, (void *)on_in},
    {CODE("in dx", "\xed"), Data, UC_HOOK_INSN, UC_X86_INS_IN, (void *)on_in},
    {CODE("insb", "\x6c"), Data, UC_HOOK_INSN, UC_X86_INS_IN, (void *)on_in},
    {CODE("rep insb", "\xf3\x6c"), Data, UC_HOOK_INSN, UC_X86_INS_IN,
     (void *)on_in, 1},
    {CODE("out", "\xe6\x10"), Data, UC_HOOK_INSN, UC_X86_INS_OUT,
     (void *)on_out},
    {CODE("outsb", "\x6e"), Data, UC_HOOK_INSN, UC_X86_INS_OUT, (void *)on_out},
    {CODE("cpuid", "\x0f\xa2"), Data, UC_HOOK_INSN, UC_X86_INS_CPUID,
     (void *)on_cpuid},
    {CODE("syscall", "\x0f\5"), Data, UC_HOOK_INSN, UC_X86_INS_SYSCALL,
     (void *)on_syscall},
    {CODE("int 0x80", "\xcd\x80"), Data, UC_HOOK_INTR, 0, (void *)on_interrupt},
    {CODE("code hook", "\x8b\x37"), Data, UC_HOOK_CODE, 0, (void *)on_code},
};

/* The translator keeps the flags of each of these in another way. */
static const struct code x86_sets[] = {
    CODE("cmp", "\x39\xd8"),   CODE("add", "\1\xd8"),
    CODE("and", "\x21\xd8"),   CODE("inc", "\xff\xc0"),
    CODE("shl", "\xc1\xe0\3"), CODE("imul", "\x0f\xaf\xc3"),
    CODE("stc", "\xf9"),       CODE("sbb", "\x19\xd8"),
};

/* The result is in RDX, which is 0x10. */
static const struct code x86_uses[] = {
    CODE("pushfq; pop rdx", "\x9c\x5a"),
    CODE("setc dl; setz dh", "\x0f\x92\xc2\x0f\x94\xc6"),
    CODE("adc edx, edx", "\x11\xd2"),
};

static const unsigned x86_use_counts[] = {2, 2, 1};

enum { Carry = 1, Zero = 0x40, Status = 0x8d5, Stack = Data + 0x800 };

static uint64_t x86_result(unsigned use, uint64_t flags)
{
    return use == 0   ? flags & Status
           : use == 1 ? (flags & Carry) | (flags & Zero ? 0x100 : 0)
                      : 0x20 + (flags & Carry);
}

/* Runs the instruction that sets the flags, then the row's one if there is
 * one, then what uses them. */
static uint64_t x86_run(const struct x86_row *row, unsigned set, unsigned use,
                        bool counted)
{
    static const struct {
        int reg;
        uint64_t value;
    } regs[] = {
        {UC_X86_REG_RAX, 0x80000001}, {UC_X86_REG_RBX, 0x80000003},
        {UC_X86_REG_RCX, 1},          {UC_X86_REG_RDX, 0x10},
        {UC_X86_REG_RSI, Data},       {UC_X86_REG_RSP, Stack},
        {UC_X86_REG_EFLAGS, 0x202},
    };
    const uint64_t rdi = row ? row->rdi : Data;
    /* A PC that the callback writes ends the rounds. */
    const size_t count = counted ? 2 + x86_use_counts[use] +
                                       (c.action == SkipsInsn ? 0 : row->rounds)
                                 : 0;
    uint64_t end = Code, result;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, 2 * Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, ReadOnly, Size, UC_PROT_READ));
    if (row && row->rdi == Device) {
        OK(uc_mmio_map(uc, Device, Size, device_read, NULL, device_write, NULL));
    }
    OK(uc_mem_write(uc, end, x86_sets[set].bytes, x86_sets[set].size));
    end += x86_sets[set].size;
    if (row) {
        c.at = end;
        c.next = end + row->code.size;
        OK(uc_mem_write(uc, end, row->code.bytes, row->code.size));
        end += row->code.size;
        if (row->type == UC_HOOK_TLB_FILL) {
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        }
        if (row->callback == (void *)map_at_start) {
            OK(uc_hook_add(uc, &hook, row->type, row->callback, NULL, Code,
                           Code));
        } else if (row->type) {
            OK(uc_hook_add(uc, &hook, row->type, row->callback, NULL, 1, 0,
                           row->insn));
        }
    }
    OK(uc_mem_write(uc, end, x86_uses[use].bytes, x86_uses[use].size));
    end += x86_uses[use].size;
    /* A nop, that the count keeps a run from. */
    OK(uc_mem_write(uc, end, "\x90", 1));
    /* xor eax, eax; sub eax, 1 */
    OK(uc_mem_write(uc, Nest, "\x31\xc0\x83\xe8\1", 5));
    c.nested_end = Nest + 5;
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        write_word(uc, regs[i].reg, regs[i].value,
                   regs[i].reg != UC_X86_REG_EFLAGS);
    }
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &rdi));
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_fetch, NULL, 1, 0));
    OK(uc_emu_start(uc, Code, counted ? end + 1 : end, 0, count));
    TEST_CHECK(read_word(uc, UC_X86_REG_RIP) == end);
    result = read_word(uc, UC_X86_REG_RDX);
    OK(uc_close(uc));
    return use == 0 ? result & Status : result;
}

static void test_callback_x86_flags(void)
{
    const size_t number = sizeof(x86_rows) / sizeof(x86_rows[0]);
    const unsigned sets = sizeof(x86_sets) / sizeof(x86_sets[0]);
    const unsigned uses = sizeof(x86_uses) / sizeof(x86_uses[0]);

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (size_t i = 0; i < number * sets * uses * Actions * Variants; i++) {
        const unsigned variant = i % Variants;
        const enum action action = i / Variants % Actions;
        const unsigned use = i / Variants / Actions % uses;
        const unsigned set = i / Variants / Actions / uses % sets;
        const struct x86_row *row =
            &x86_rows[i / Variants / Actions / uses / sets];
        const uint64_t flags = x86_run(NULL, set, 0, false);
        const uint64_t others = action >= WriteOther ? Status : 0;
        const uint64_t expected = x86_result(use, flags ^ others);
        uint64_t result;

        memset(&c, 0, sizeof(c));
        c.wide = true;
        c.flags = UC_X86_REG_EFLAGS;
        c.pc = UC_X86_REG_RIP;
        c.result = UC_X86_REG_RAX;
        c.others = others;
        c.action = action;
        c.takes_code = variant & TakesCode;
        result = x86_run(row, set, use, variant & Counted);
        TEST_CHECK(c.calls && (c.seen & Status) == flags &&
                   result == expected && c.fetches == c.takes_code);
        TEST_MSG("%s; %s; %s, the callback %s%s: it saw %x, not %x, and the "
                 "result is %x, not %x, with %u fetches",
                 x86_sets[set].name, row->code.name, x86_uses[use].name,
                 actions[action], variants[variant],
                 (unsigned)(c.seen & Status), (unsigned)flags, (unsigned)result,
                 (unsigned)expected, c.fetches);
    }
}

/* A refused access or an explicit stop leaves the CPU at the memory
 * instruction unless the callback changes the PC. In either case it has
 * replaced the flags since the CPU was synchronized. */
enum fault_kind {
    Missing, Protected, TlbRefused, TlbDenied, DeviceStop, FaultKinds
};

static bool refuse(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                   int64_t value, void *user_data)
{
    act(uc);
    return false;
}

static bool refuse_fill(uc_engine *uc, uint64_t at, uc_mem_type type,
                        uc_tlb_entry *result, void *user_data)
{
    const enum fault_kind *kind = user_data;

    result->paddr = at;
    result->perms = UC_PROT_ALL;
    if (at != Data) {
        return true;
    }
    act(uc);
    result->perms = UC_PROT_NONE;
    return *kind == TlbDenied;
}

static void test_x86_flags_after_fault(void)
{
    static const uc_err errors[][2] = {
        {UC_ERR_READ_UNMAPPED, UC_ERR_WRITE_UNMAPPED},
        {UC_ERR_READ_PROT, UC_ERR_WRITE_PROT},
        {UC_ERR_MMU_READ, UC_ERR_MMU_WRITE},
        {UC_ERR_MMU_READ, UC_ERR_MMU_WRITE},
        {UC_ERR_OK, UC_ERR_OK},
    };

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (unsigned i = 0; i < FaultKinds * 2 * 2 * 2; i++) {
        enum fault_kind kind = i % FaultKinds;
        bool store = (i / FaultKinds) & 1;
        bool counted = (i / FaultKinds) & 2;
        bool redirect = (i / FaultKinds) & 4;
        /* sub eax,eax; mov esi,[edi] or mov [edi],esi; nop */
        uint8_t code[] = {0x29, 0xc0, store ? 0x89 : 0x8b, 0x37, 0x90};
        const uint64_t data = Data;
        uc_engine *uc;
        uc_hook hook;
        uc_err error;
        uint64_t flags, pc;

        memset(&c, 0, sizeof(c));
        c.wide = true;
        c.flags = UC_X86_REG_EFLAGS;
        c.pc = UC_X86_REG_RIP;
        c.result = UC_X86_REG_RAX;
        c.others = Status;
        c.action = redirect ? SkipsInsn : WriteOther;
        c.next = Code + 4;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &data));
        if (kind == DeviceStop) {
            uc_tb tb;
            /* Translate before the first device is mapped. */
            c.stop = true;
            OK(uc_ctl_request_cache(uc, (uint64_t)Code, &tb));
            OK(uc_mmio_map(uc, Data, Size, device_read, NULL, device_write,
                           NULL));
        } else if (kind == TlbRefused || kind == TlbDenied) {
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, refuse_fill, &kind,
                           1, 0));
        } else {
            if (kind == Protected) {
                OK(uc_mem_map(uc, Data, Size, UC_PROT_NONE));
            }
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_INVALID, refuse, NULL, 1, 0));
        }
        error = uc_emu_start(uc, Code, Code + sizeof(code), 0, counted ? 4 : 0);
        flags = read_word(uc, c.flags);
        pc = read_word(uc, c.pc);
        TEST_CHECK(error == errors[kind][store] && c.calls == 1 &&
                   (c.seen & Status) == (Zero | 4) &&
                   ((flags ^ c.seen) & Status) == Status &&
                   pc == (redirect ? c.next : Code + 2));
        TEST_MSG("case %u, error %u, %u callbacks, flags %x -> %x, PC %x", i,
                 (unsigned)error, c.calls, (unsigned)c.seen, (unsigned)flags,
                 (unsigned)pc);
        OK(uc_close(uc));
    }
}

typedef struct {
    bool after, set_flags, late;
    unsigned repairs, instructions, writes, late_calls;
} install_state;

static void count_store(uc_engine *uc, uint64_t address, uint32_t size,
                        void *user_data)
{
    unsigned *calls = user_data;

    ++*calls;
}

static void installed_write(uc_engine *uc, uc_mem_type type, uint64_t at,
                            int size, int64_t value, void *user_data)
{
    install_state *s = user_data;
    const uint32_t flags = 0xd7;
    uint8_t byte;

    ++s->writes;
    OK(uc_mem_read(uc, Hole, &byte, 1));
    TEST_CHECK(byte == (s->after ? 0x55 : 0));
    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
}

static bool repair_store(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                         int64_t value, void *user_data)
{
    install_state *s = user_data;
    const uint32_t flags = 0x43;
    uc_hook hook;

    ++s->repairs;
    if (type == UC_MEM_WRITE_PROT) {
        OK(uc_mem_protect(uc, Hole, Size, UC_PROT_ALL));
    } else {
        OK(uc_mem_map(uc, Hole, Size, UC_PROT_ALL));
    }
    if (s->set_flags) {
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
    }
    if (s->late) {
        /* This code hook was not in the block that called us. */
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, count_store, &s->late_calls,
                       Code + 3, Code + 3));
    }
    OK(uc_hook_add(uc, &hook,
                   s->after ? UC_HOOK_MEM_WRITE_AFTER : UC_HOOK_MEM_WRITE,
                   installed_write, s, Hole, Hole));
    return true;
}

/* A fault handler adds the first memory observer. The new hook must see
 * the write once, including when a code hook has seen its instruction. */
static void test_x86_install_during_store(void)
{
    /* add edx,1; mov [rdi],esi; setc al; nop */
    static const uint8_t code[] = {0x83, 0xc2, 1,    0x89, 0x37,
                                   0x0f, 0x92, 0xc0, 0x90};
    const uint64_t where = Hole, value = 0x55;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (unsigned i = 0; i < 64; i++) {
        install_state state = {!!(i & 1), !!(i & 2), !!(i & 32)};
        bool traced = i & 4, mapped = i & 8, counted = i & 16;
        uc_engine *uc;
        uc_hook hook;
        uint8_t byte;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        if (mapped) {
            OK(uc_mem_map(uc, Hole, Size, UC_PROT_READ));
        }
        if (traced) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, count_store,
                           &state.instructions, Code + 3, Code + 3));
        }
        OK(uc_hook_add(uc, &hook,
                       UC_HOOK_MEM_WRITE_UNMAPPED | UC_HOOK_MEM_WRITE_PROT,
                       repair_store, &state, Hole, Hole));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &where));
        OK(uc_reg_write(uc, UC_X86_REG_RSI, &value));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, counted ? 4 : 0));
        OK(uc_mem_read(uc, Hole, &byte, 1));
        TEST_CHECK(state.repairs == 1 && state.instructions == traced &&
                   state.writes == 1 && state.late_calls <= 1 && byte == value);
        TEST_MSG("case %u, repairs %u, code hooks %u, writes %u, byte %x", i,
                 state.repairs, state.instructions, state.writes,
                 (unsigned)byte);
        TEST_CHECK(read_word(uc, UC_X86_REG_RIP) == Code + sizeof(code) &&
                   read_word(uc, UC_X86_REG_RAX) == 1 &&
                   (read_word(uc, UC_X86_REG_EFLAGS) & Status) == 0xd5);
        TEST_MSG("case %u", i);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_callback_condition_codes", test_callback_condition_codes},
             {"test_callback_x86_flags", test_callback_x86_flags},
             {"test_x86_flags_after_fault", test_x86_flags_after_fault},
             {"test_x86_install_during_store", test_x86_install_during_store},
             {NULL, NULL}};
