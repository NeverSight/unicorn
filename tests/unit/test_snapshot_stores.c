/* Modified by NeverD contributors, 2026-12-30:
 * match the guest register width. */
/* Original tests of the memory that a context has kept while the program goes
 * on, NeverD contributors, 2026-12-27. Licensed under the same terms as the
 * Unicorn unit tests. */
#define TEST_CASE_MAXSIZE 160
#include "run_targets.h"

/* The first store to a page that a context holds makes a copy of the page, and
 * the store goes there. A restore brings the old page back. */
enum {
    Low = 0,       /* where s390x keeps what belongs to the system */
    Code = 0x8000, /* within the reach of 16-bit code */
    Data = 0x20000,
    Size = 0x4000,
    Areas = 3,
    Registers = 5,
};

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

static const uint64_t areas[Areas] = {Low, Code, Data};

struct memory {
    uint8_t bytes[Areas][Size];
};

static struct memory before, after, now;

struct store {
    const char *name;
    uc_arch arch;
    int mode, model;
    unsigned size;
    const char *code;
    struct {
        int reg;
        uint64_t value;
    } registers[Registers];
    void (*set_up)(uc_engine *uc);
    uc_err error;
};

static void write_msr(uc_engine *uc, uint32_t number, uint64_t value)
{
    uc_x86_msr msr = {.rid = number, .value = value};

    OK(uc_reg_write(uc, UC_X86_REG_MSR, &msr));
}

/* The state of the host is kept at the start of the data. That of the guest is
 * not valid: the instruction says so in memory, and leaves the guest again,
 * which ends the run. */
static void permit_svm(uc_engine *uc)
{
    uc_x86_msr efer = {.rid = 0xc0000080};

    OK(uc_reg_read(uc, UC_X86_REG_MSR, &efer));
    write_msr(uc, 0xc0000080, efer.value | 1 << 12);
    write_msr(uc, 0xc0010117, Data);
}

#define S390X UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1
#define PPC32 UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, -1
#define SPARC32                                                                \
    UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN,                       \
        UC_CPU_SPARC32_TI_SUPERSPARC_II
#define PSWM_64 {UC_S390X_REG_PSWM, (uint64_t)3 << 31}

/* Instructions that store by a way of their own: to the memory of the host at
 * once, or to physical addresses */
static const struct store stores[] = {
    {"mvc 4(32,%r2),0(%r2)", S390X, 6, "\xd2\x1f\x20\x04\x20\x00",
     {{UC_S390X_REG_R2, Data + 0x100}, PSWM_64}},
    {"mvc 0(64,%r2),0(%r3)", S390X, 6, "\xd2\x3f\x20\x00\x30\x00",
     {{UC_S390X_REG_R2, Data + 0x100}, {UC_S390X_REG_R3, Data + 0x1100},
      PSWM_64}},
    {"mvc 0(64,%r2),0(%r3) across pages", S390X, 6, "\xd2\x3f\x20\x00\x30\x00",
     {{UC_S390X_REG_R2, Data + 0xff0}, {UC_S390X_REG_R3, Data + 0xfe9},
      PSWM_64}},
    {"xc 2(16,%r2),0(%r2)", S390X, 6, "\xd7\x0f\x20\x02\x20\x00",
     {{UC_S390X_REG_R2, Data + 0x100}, PSWM_64}},
    {"xc 0(16,%r2),0(%r2)", S390X, 6, "\xd7\x0f\x20\x00\x20\x00",
     {{UC_S390X_REG_R2, Data + 0x100}, PSWM_64}},
    {"nc 4(32,%r2),0(%r2)", S390X, 6, "\xd4\x1f\x20\x04\x20\x00",
     {{UC_S390X_REG_R2, Data + 0x100}, PSWM_64}},
    {"mvcin 4(8,%r2),7(%r2)", S390X, 6, "\xe8\x07\x20\x04\x20\x07",
     {{UC_S390X_REG_R2, Data + 0x100}, PSWM_64}},
    {"mvn 4(32,%r2),0(%r2)", S390X, 6, "\xd1\x1f\x20\x04\x20\x00",
     {{UC_S390X_REG_R2, Data + 0x100}, PSWM_64}},
    {"mvo 1(8,%r2),0(8,%r2)", S390X, 6, "\xf1\x77\x20\x01\x20\x00",
     {{UC_S390X_REG_R2, Data + 0x100}, PSWM_64}},
    {"mvcl %r2,%r4", S390X, 2, "\x0e\x24",
     {{UC_S390X_REG_R2, Data + 0x100}, {UC_S390X_REG_R3, 0x1800},
      {UC_S390X_REG_R4, Data + 0x2200}, {UC_S390X_REG_R5, 0x1700}, PSWM_64}},
    {"mvpg %r2,%r3", S390X, 4, "\xb2\x54\x00\x23",
     {{UC_S390X_REG_R0, 0}, {UC_S390X_REG_R2, Data},
      {UC_S390X_REG_R3, Data + 0x1000}, PSWM_64}},
    {"stfl", S390X, 4, "\xb2\xb1\x00\x00", {PSWM_64}},
    {"stfl, protected low addresses", S390X, 4, "\xb2\xb1\x00\x00",
     {{UC_S390X_REG_CR0, 0x10000000}, PSWM_64}},
    {"stmw 25, 0(4)", PPC32, 4, "\xbf\x24\x00\x00",
     {{UC_PPC_REG_4, Data + 0x100}, {UC_PPC_REG_25, 0x01020304}}},
    {"stmw 25, 0(4) across pages", PPC32, 4, "\xbf\x24\x00\x00",
     {{UC_PPC_REG_4, Data + 0xff8}, {UC_PPC_REG_25, 0x01020304}}},
    {"stswi 25, 4, 16", PPC32, 4, "\x7f\x24\x85\xaa",
     {{UC_PPC_REG_4, Data + 0x101}, {UC_PPC_REG_25, 0x01020304}}},
    {"dcbz 0, 4", PPC32, 4, "\x7c\x00\x27\xec", {{UC_PPC_REG_4, Data + 0x100}}},
    {"dc zva, x1", UC_ARCH_ARM64, UC_MODE_ARM, -1, 4, "\x21\x74\x0b\xd5",
     {{UC_ARM64_REG_X1, Data + 0x100}}},
    {"sta %o3, [%g1] 0x20", SPARC32, 4, "\xd6\xa0\x44\x00",
     {{UC_SPARC_REG_PSR, 0x80}, {UC_SPARC_REG_G1, Data + 0x100},
      {UC_SPARC_REG_O3, 0x01020304}}},
    {"stda %o2, [%g1] 2", SPARC32, 4, "\xd4\xb8\x40\x40",
     {{UC_SPARC_REG_PSR, 0x80}, {UC_SPARC_REG_G1, 0x01c00200},
      {UC_SPARC_REG_O2, 0}, {UC_SPARC_REG_O3, Data + 0x100}}},
    {"fxsave [rsi]", UC_ARCH_X86, UC_MODE_64, -1, 3, "\x0f\xae\x06",
     {{UC_X86_REG_RSI, Data + 0x100}}},
    /* A load puts the page into the TLB, the first store makes the copy, and
     * the second one goes there. */
    {"mov eax, [rsi]; vpcmpeqd ymm1, ymm1, ymm1; vmaskmovps [rsi], ymm1, ymm1; "
     "and [rsi+64]",
     UC_ARCH_X86, UC_MODE_64, -1, 17,
     "\x8b\x06\xc5\xf5\x76\xc9\xc4\xe2\x75\x2e\x0e"
     "\xc4\xe2\x75\x2e\x4e\x40",
     {{UC_X86_REG_RSI, Data + 0x100}}},
    {"mov eax, [rdi]; pcmpeqd xmm1, xmm1; maskmovdqu xmm1, xmm1; add edi, 64; "
     "maskmovdqu",
     UC_ARCH_X86, UC_MODE_64, -1, 17,
     "\x8b\x07\x66\x0f\x76\xc9\x66\x0f\xf7\xc9"
     "\x83\xc7\x40\x66\x0f\xf7\xc9",
     {{UC_X86_REG_RDI, Data + 0x100}}},
    {"mov eax, [rsi]; pcmpeqd xmm1, xmm1; vcvtps2ph [rsi], xmm1, 0; "
     "and [rsi+64]",
     UC_ARCH_X86, UC_MODE_64, -1, 19,
     "\x8b\x06\x66\x0f\x76\xc9\xc4\xe3\x79\x1d\x0e\x00"
     "\xc4\xe3\x79\x1d\x4e\x40\x00",
     {{UC_X86_REG_RSI, Data + 0x100}}},
    {"vmrun", UC_ARCH_X86, UC_MODE_64, UC_CPU_X86_EPYC, 3, "\x0f\x01\xd8",
     {{UC_X86_REG_RAX, Data + 0x1000}}, permit_svm, UC_ERR_EXCEPTION},
};

static void read_memory(uc_engine *uc, struct memory *m)
{
    for (unsigned i = 0; i < Areas; i++) {
        OK(uc_mem_read(uc, areas[i], m->bytes[i], Size));
    }
}

static void fill_memory(struct memory *m)
{
    uint32_t seed = 1227;

    for (unsigned i = 0; i < Areas; i++) {
        for (unsigned k = 0; k < Size; k++) {
            seed = seed * 1664525 + 1013904223;
            m->bytes[i][k] = (uint8_t)(seed >> 24);
        }
    }
}

static bool check_memory(const struct store *s, const char *when,
                         const struct memory *is, const struct memory *should)
{
    for (unsigned i = 0; i < Areas; i++) {
        for (unsigned k = 0; k < Size; k++) {
            if (!TEST_CHECK(is->bytes[i][k] == should->bytes[i][k])) {
                TEST_MSG("%s, %s: %02x at %x, not %02x", s->name, when,
                         is->bytes[i][k], (unsigned)areas[i] + k,
                         should->bytes[i][k]);
                return false;
            }
        }
    }
    return true;
}

static uc_engine *open_with_store(const struct store *s)
{
    uc_engine *uc;

    OK(uc_open(s->arch, s->mode, &uc));
    if (s->model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, s->model));
    }
    for (unsigned i = 0; i < Areas; i++) {
        /* The TLB watches what can be executed in any case. */
        OK(uc_mem_map(uc, areas[i], Size,
                      areas[i] == Code ? UC_PROT_ALL
                                       : UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, areas[i], before.bytes[i], Size));
    }
    return uc;
}

static void run_store(uc_engine *uc, const struct store *s)
{
    uc_err err;

    if (s->set_up) {
        s->set_up(uc);
    }
    for (unsigned i = 0; i < Registers; i++) {
        if (s->registers[i].reg) {
            write_word(uc, s->registers[i].reg, s->registers[i].value,
                       wide_words(s->arch, s->mode));
        }
    }
    err = uc_emu_start(uc, Code, Code + s->size, 0, 0);
    TEST_CHECK(err == s->error);
    TEST_MSG("%s: %s", s->name, uc_strerror(err));
}

static void test_stores_stay_out_of_context(void)
{
    for (const struct store *s = stores; s < stores + LENGTH(stores); s++) {
        uc_context *context;
        uc_engine *uc;

        if (!uc_arch_supported(s->arch)) {
            continue;
        }
        fill_memory(&before);
        memcpy(before.bytes[1], s->code, s->size);

        /* what the instruction does without a context */
        uc = open_with_store(s);
        run_store(uc, s);
        read_memory(uc, &after);
        TEST_CHECK(memcmp(&before, &after, sizeof(before)));
        TEST_MSG("%s stores nothing", s->name);
        OK(uc_close(uc));

        uc = open_with_store(s);
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_context_alloc(uc, &context));
        OK(uc_context_save(uc, context));
        for (unsigned turn = 0; turn < 3; turn++) {
            run_store(uc, s);
            read_memory(uc, &now);
            if (!check_memory(s, "stored", &now, &after)) {
                break;
            }
            OK(uc_context_restore(uc, context));
            read_memory(uc, &now);
            if (!check_memory(s, "restored", &now, &before)) {
                break;
            }
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

/* The instruction of a target that adds two, not one, or takes one away */
static void add_two(const struct run_target *t, uint8_t *instruction)
{
    static const struct {
        const char *name;
        unsigned at;
        uint8_t byte;
    } changes[] = {
        {"x86-16", 0, 0x48},  {"x86-32", 0, 0x48},   {"x86-64", 3, 2},
        {"arm64", 1, 8},      {"arm", 0, 2},         {"thumb", 0, 2},
        {"mips32", 3, 2},     {"mips64el", 0, 2},    {"riscv32", 2, 0x25},
        {"riscv64", 2, 0x25}, {"ppc32", 3, 2},       {"ppc64", 3, 2},
        {"sparc32", 3, 2},    {"sparc64", 3, 2},     {"s390x", 3, 2},
        {"m68k", 0, 0x54},    {"tricore", 1, 0x22},
    };

    memcpy(instruction, t->add, t->size);
    for (unsigned i = 0; i < LENGTH(changes); i++) {
        if (!strcmp(changes[i].name, t->name)) {
            instruction[changes[i].at] = changes[i].byte;
            return;
        }
    }
    TEST_CHECK(false);
    TEST_MSG("%s has no such instruction here", t->name);
}

/* A page of instructions is more than one block, and the first one leads to
 * the second. */
enum {
    Instructions = 1000,
    Changed = 900,
    Runs = 100, /* before the context is saved */
};

struct change {
    const struct run_target *t;
    bool wanted;
};

static void on_first(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    const struct change *change = user_data;
    uint8_t instruction[8];

    if (change->wanted) {
        add_two(change->t, instruction);
        OK(uc_mem_write(uc, Code + Changed * change->t->size, instruction,
                        change->t->size));
    }
}

static uint64_t run_page(uc_engine *uc, const struct run_target *t)
{
    run_target_write(uc, t->reg, 1000);
    OK(uc_emu_start(uc, Code | t->isa_bit, Code + Instructions * t->size, 0,
                    0));
    return run_target_read(uc, t->reg) - 1000;
}

/* A callback changes code that is in another block of the running page. */
static void test_blocks_of_copied_page(void)
{
    FOREACH_RUN_TARGET(t) {
        const bool down = t->arch == UC_ARCH_X86 && t->size == 1;
        const uint64_t changed = Instructions + (down ? -2 : 1);
        struct change change = {t, false};
        uc_context *context;
        uint64_t result = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(t->arch, t->mode, &uc));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL)); /* RAM in front of it */
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        run_target_fill(t, uc, Code, Instructions);
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_first, &change, Code, Code));
        for (unsigned i = 0; i < Runs; i++) {
            result = run_page(uc, t);
        }
        TEST_CHECK(result == Instructions);
        TEST_MSG("%s: %llu", t->name, (unsigned long long)result);
        OK(uc_context_alloc(uc, &context));
        OK(uc_context_save(uc, context));
        for (unsigned turn = 0; turn < 6; turn++) {
            change.wanted = turn & 1;
            result = run_page(uc, t);
            TEST_CHECK(result == (change.wanted ? changed : Instructions));
            TEST_MSG("%s, turn %u: %llu", t->name, turn,
                     (unsigned long long)result);
            OK(uc_context_restore(uc, context));
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

/* The program itself changes it, with a store that goes by the TLB and with one
 * that goes to the memory of the host at once. */
static void test_program_changes_next_block(void)
{
    /* st %r5, 0(%r2), or mvc 0(4,%r2),0(%r3); j .+6; ahi %r1, 1;
     * brct %r4, .-16 */
    static const char *const changing[] = {"\x50\x50\x20\x00\x07\x00",
                                           "\xd2\x03\x20\x00\x30\x00"};
    static const char rest[] = "\xa7\xf4\x00\x03\x07\x00\xa7\x1a\x00\x01"
                               "\xa7\x46\xff\xf8";
    enum { Next = 12, All = 20, Turns = 5, Source = Data, Other = Data + 8 };

    if (!uc_arch_supported(UC_ARCH_S390X)) {
        return;
    }
    for (unsigned i = 0; i < LENGTH(changing); i++) {
        uint64_t pswm = (uint64_t)3 << 31, source = Source, sum;
        uint64_t instruction = 0xa71a0064; /* ahi %r1, 100 */
        const uint32_t in_memory = BEINT32(0xa71a0064);
        uc_context *context;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, changing[i], 6));
        OK(uc_mem_write(uc, Code + 6, rest, sizeof(rest) - 1));
        OK(uc_mem_write(uc, Source, &in_memory, 4));
        OK(uc_reg_write(uc, UC_S390X_REG_PSWM, &pswm));
        OK(uc_reg_write(uc, UC_S390X_REG_R3, &source));
        OK(uc_reg_write(uc, UC_S390X_REG_R5, &instruction));
        OK(uc_context_alloc(uc, &context));
        for (unsigned turn = 0; turn < 4; turn++) {
            /* The first one stores elsewhere, and leaves blocks behind. */
            uint64_t target = turn ? Code + Next : Other, left = Turns;
            const uint64_t expected = turn ? 100 * Turns : Turns;

            sum = 0;
            OK(uc_reg_write(uc, UC_S390X_REG_R1, &sum));
            OK(uc_reg_write(uc, UC_S390X_REG_R2, &target));
            OK(uc_reg_write(uc, UC_S390X_REG_R4, &left));
            OK(uc_emu_start(uc, Code, Code + All, 0, 0));
            OK(uc_reg_read(uc, UC_S390X_REG_R1, &sum));
            TEST_CHECK((uint32_t)sum == expected);
            TEST_MSG("%s, turn %u: %u, not %u", i ? "mvc" : "st", turn,
                     (uint32_t)sum, (uint32_t)expected);
            if (turn) {
                OK(uc_context_restore(uc, context));
            } else {
                OK(uc_context_save(uc, context));
            }
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

/* The first store to the page of the block that runs makes the copy, and the
 * block goes on on the copy. It is this store that changes an instruction
 * behind it in the same block, or the one that follows. */
static void test_program_changes_running_block(void)
{
    /* mov [edi], al; mov [esi], cl; mov dl, 11h; mov dh, 22h */
    static const char code[] = "\x88\x07\x88\x0e\xb2\x11\xb6\x22";
    enum { Dl = Code + 5, Dh = Code + 7, OnPage = Code + 0x100 };
    static const uint32_t targets[][2] = {
        {Dl, OnPage}, {OnPage, Dh}, {OnPage, Dl}, {Dl, Dh}, {Dh, Data}};
    static const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDI,
                               UC_X86_REG_ESI};
    const uint64_t end = Code + sizeof(code) - 1;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (unsigned mode = 0; mode < 2; mode++) {
        uc_context *context;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_X86, mode ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code) - 1));
        /* Runs with exits are translated from their first one. */
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, &end, 1));
        OK(uc_context_alloc(uc, &context));
        for (unsigned i = 0; i < 4 * LENGTH(targets); i++) {
            /* Every other run leaves the code as it is. */
            const bool changes = i & 1;
            const uint32_t *to = targets[i / 2 % LENGTH(targets)];
            const uint32_t values[] = {0x40 + i, 0x80 + i,
                                       changes ? to[0] : Data,
                                       changes ? to[1] : Data + 1};
            uint32_t dl = 0x11, dh = 0x22, edx = 0;

            for (unsigned k = 0; k < 2; k++) {
                dl = values[2 + k] == Dl ? values[k] : dl;
                dh = values[2 + k] == Dh ? values[k] : dh;
            }
            for (unsigned k = 0; k < LENGTH(regs); k++) {
                OK(uc_reg_write(uc, regs[k], &values[k]));
            }
            OK(uc_context_save(uc, context));
            OK(uc_emu_start(uc, Code, 0, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EDX, &edx));
            TEST_CHECK((edx & 0xff) == dl && (edx >> 8 & 0xff) == dh);
            TEST_MSG("%u bits, run %u, stores to %x and %x: %x, not %x",
                     mode ? 64 : 32, i, values[2], values[3], edx & 0xffff,
                     dh << 8 | dl);
            OK(uc_context_restore(uc, context));
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

/* As before, but the copy is made by a callback of the first store: it writes
 * to the page, or starts a run that does. */
enum { Device = 0x40000, Nested = Data + 0x2000, Turns = 4 };

struct copier {
    bool copies, runs;
};

static void copy_page(uc_engine *uc, struct copier *c)
{
    const uint8_t byte = 0x77;

    if (!c->copies) {
        return;
    }
    c->copies = false;
    if (c->runs) {
        OK(uc_emu_start(uc, Nested, 0, 0, 0));
    } else {
        OK(uc_mem_write(uc, Code + 0x200, &byte, 1));
    }
}

static void on_first_store(uc_engine *uc, uc_mem_type type, uint64_t address,
                           int size, int64_t value, void *user_data)
{
    copy_page(uc, user_data);
}

static void on_device(uc_engine *uc, uint64_t offset, unsigned size,
                      uint64_t value, void *user_data)
{
    copy_page(uc, user_data);
}

static void test_callback_copies_page_of_running_block(void)
{
    /* mov [edi], al; mov [esi], cl; mov dl, 11h; mov dh, 22h */
    static const char code[] = "\x88\x07\x88\x0e\xb2\x11\xb6\x22";
    static const char nested[] = "\x88\x46\x40"; /* mov [esi + 40h], al */
    const uint64_t ends[] = {Code + sizeof(code) - 1,
                             Nested + sizeof(nested) - 1};

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (unsigned i = 0; i < 16; i++) {
        const bool wide = i & 1, device = i & 4;
        const unsigned at = i & 8 ? 7 : 5; /* what the second store changes */
        struct copier c = {false, i & 2};
        uc_context *context;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code) - 1));
        OK(uc_mem_write(uc, Nested, nested, sizeof(nested) - 1));
        OK(uc_mmio_map(uc, Device, Size, NULL, NULL, on_device, &c));
        if (!device) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, on_first_store, &c,
                           Data, Data));
        }
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, ends, LENGTH(ends)));
        OK(uc_context_alloc(uc, &context));
        for (unsigned k = 0; k < Turns; k++) {
            /* Every other run leaves the code as it is. */
            const bool changes = k & 1;
            const uint32_t eax = 0x40 + k, ecx = 0x80 + k,
                           edi = device ? Device : Data,
                           esi = changes ? Code + at : Code + 0x100;
            uint32_t dl = 0x11, dh = 0x22, edx = 0;

            if (changes) {
                *(at == 5 ? &dl : &dh) = ecx;
            }
            OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
            OK(uc_reg_write(uc, UC_X86_REG_ECX, &ecx));
            OK(uc_reg_write(uc, UC_X86_REG_EDI, &edi));
            OK(uc_reg_write(uc, UC_X86_REG_ESI, &esi));
            OK(uc_context_save(uc, context));
            c.copies = changes;
            OK(uc_emu_start(uc, Code, 0, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EDX, &edx));
            TEST_CHECK((edx & 0xff) == dl && (edx >> 8 & 0xff) == dh);
            TEST_MSG("%u bits, a %s%s, run %u, store to +%u: %x, not %x",
                     wide ? 64 : 32, device ? "device" : "hook",
                     c.runs ? " with a run" : "", k, at, edx & 0xffff,
                     dh << 8 | dl);
            OK(uc_context_restore(uc, context));
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_stores_stay_out_of_context", test_stores_stay_out_of_context},
    {"test_blocks_of_copied_page", test_blocks_of_copied_page},
    {"test_program_changes_next_block", test_program_changes_next_block},
    {"test_program_changes_running_block", test_program_changes_running_block},
    {"test_callback_copies_page_of_running_block",
     test_callback_copies_page_of_running_block},
    {NULL, NULL}};
