/* Modified by NeverD contributors, 2026-12-30:
 * vector lane order on both host byte orders. */
/* Original tests of vectors in memory, NeverD contributors, 2026-12-27.
 * Licensed under the same terms as the Unicorn unit tests.
 *
 * The forms of the vector loads and stores are executed where pages meet, by
 * an engine that may move a vector at once and by one whose memory hooks get
 * it in parts. What has to happen follows from the map of the pages, and from
 * the same instruction in the middle of a page. */
#include "test_word.h"
#include <string.h>

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

enum {
    Page = 0x1000,
    Code = 0x10000,
    Slot = 64, /* of the code, for each form */
    Data = 0x40000,
    Read_only = 2, /* the pages of the data */
    Missing = 3,
    Pages = 6,
    Middle = 0x60000, /* a page with nothing around it */
    Rounds = 30000,
};

enum { Store = 1, Aligned = 2, Long = 4 /* only in 64-bit code */ };

/* An instruction whose memory operand is at (R|E)DI and has SIZE bytes. */
struct form {
    const char *name;
    uint8_t size;
    uint8_t flags;
    uint8_t length;
    uint8_t bytes[10];
};

static const struct form Forms[] = {
    {"movups xmm1, [rdi]", 16, 0, 3, {0x0f, 0x10, 0x0f}},
    {"movaps xmm1, [rdi]", 16, Aligned, 3, {0x0f, 0x28, 0x0f}},
    {"movupd xmm1, [rdi]", 16, 0, 4, {0x66, 0x0f, 0x10, 0x0f}},
    {"movapd xmm1, [rdi]", 16, Aligned, 4, {0x66, 0x0f, 0x28, 0x0f}},
    {"movdqu xmm1, [rdi]", 16, 0, 4, {0xf3, 0x0f, 0x6f, 0x0f}},
    {"movdqa xmm1, [rdi]", 16, Aligned, 4, {0x66, 0x0f, 0x6f, 0x0f}},
    {"lddqu xmm1, [rdi]", 16, 0, 4, {0xf2, 0x0f, 0xf0, 0x0f}},
    {"movntdqa xmm1, [rdi]", 16, Aligned, 5, {0x66, 0x0f, 0x38, 0x2a, 0x0f}},
    {"movss xmm1, [rdi]", 4, 0, 4, {0xf3, 0x0f, 0x10, 0x0f}},
    {"movsd xmm1, [rdi]", 8, 0, 4, {0xf2, 0x0f, 0x10, 0x0f}},
    {"movd xmm1, [rdi]", 4, 0, 4, {0x66, 0x0f, 0x6e, 0x0f}},
    {"movq xmm1, [rdi]", 8, 0, 4, {0xf3, 0x0f, 0x7e, 0x0f}},
    {"movlps xmm1, [rdi]", 8, 0, 3, {0x0f, 0x12, 0x0f}},
    {"movhps xmm1, [rdi]", 8, 0, 3, {0x0f, 0x16, 0x0f}},
    {"movddup xmm1, [rdi]", 8, 0, 4, {0xf2, 0x0f, 0x12, 0x0f}},
    {"movsldup xmm1, [rdi]", 16, Aligned, 4, {0xf3, 0x0f, 0x12, 0x0f}},
    {"paddd xmm1, [rdi]", 16, Aligned, 4, {0x66, 0x0f, 0xfe, 0x0f}},
    {"psllw xmm1, [rdi]", 16, Aligned, 4, {0x66, 0x0f, 0xf1, 0x0f}},
    {"pshufb xmm1, [rdi]", 16, Aligned, 5, {0x66, 0x0f, 0x38, 0x00, 0x0f}},
    {"addps xmm1, [rdi]", 16, Aligned, 3, {0x0f, 0x58, 0x0f}},
    {"addss xmm1, [rdi]", 4, 0, 4, {0xf3, 0x0f, 0x58, 0x0f}},
    {"mulsd xmm1, [rdi]", 8, 0, 4, {0xf2, 0x0f, 0x59, 0x0f}},
    {"sqrtpd xmm1, [rdi]", 16, Aligned, 4, {0x66, 0x0f, 0x51, 0x0f}},
    {"cmpps xmm1, [rdi], 1", 16, Aligned, 4, {0x0f, 0xc2, 0x0f, 0x01}},
    {"ucomisd xmm1, [rdi]", 8, 0, 4, {0x66, 0x0f, 0x2e, 0x0f}},
    {"comiss xmm1, [rdi]", 4, 0, 3, {0x0f, 0x2f, 0x0f}},
    {"ptest xmm1, [rdi]", 16, Aligned, 5, {0x66, 0x0f, 0x38, 0x17, 0x0f}},
    {"cvtps2pd xmm1, [rdi]", 8, 0, 3, {0x0f, 0x5a, 0x0f}},
    {"cvtdq2pd xmm1, [rdi]", 8, 0, 4, {0xf3, 0x0f, 0xe6, 0x0f}},
    {"cvtsi2sd xmm1, dword [rdi]", 4, 0, 4, {0xf2, 0x0f, 0x2a, 0x0f}},
    {"cvttsd2si eax, [rdi]", 8, 0, 4, {0xf2, 0x0f, 0x2c, 0x07}},
    {"pmovzxbw xmm1, [rdi]", 8, 0, 5, {0x66, 0x0f, 0x38, 0x30, 0x0f}},
    {"pmovsxbd xmm1, [rdi]", 4, 0, 5, {0x66, 0x0f, 0x38, 0x21, 0x0f}},
    {"pmovzxbq xmm1, [rdi]", 2, 0, 5, {0x66, 0x0f, 0x38, 0x32, 0x0f}},
    {"insertps xmm1, [rdi], 16", 4, 0, 6,
     {0x66, 0x0f, 0x3a, 0x21, 0x0f, 0x10}},
    {"pinsrb xmm1, [rdi], 9", 1, 0, 6, {0x66, 0x0f, 0x3a, 0x20, 0x0f, 0x09}},
    {"pinsrw xmm1, [rdi], 3", 2, 0, 5, {0x66, 0x0f, 0xc4, 0x0f, 0x03}},
    {"pinsrd xmm1, [rdi], 2", 4, 0, 6, {0x66, 0x0f, 0x3a, 0x22, 0x0f, 0x02}},
    {"pinsrq xmm1, [rdi], 1", 8, Long, 7,
     {0x66, 0x48, 0x0f, 0x3a, 0x22, 0x0f, 0x01}},
    {"vpaddd xmm1, xmm2, [rdi]", 16, 0, 4, {0xc5, 0xe9, 0xfe, 0x0f}},
    {"vmovups ymm1, [rdi]", 32, 0, 4, {0xc5, 0xfc, 0x10, 0x0f}},
    {"vmovaps ymm1, [rdi]", 32, Aligned, 4, {0xc5, 0xfc, 0x28, 0x0f}},
    {"vmovdqu ymm1, [rdi]", 32, 0, 4, {0xc5, 0xfe, 0x6f, 0x0f}},
    {"vaddps ymm1, ymm2, [rdi]", 32, 0, 4, {0xc5, 0xec, 0x58, 0x0f}},
    {"vpaddd ymm1, ymm2, [rdi]", 32, 0, 4, {0xc5, 0xed, 0xfe, 0x0f}},
    {"vcvtps2pd ymm1, [rdi]", 16, 0, 4, {0xc5, 0xfc, 0x5a, 0x0f}},
    {"vcvtdq2pd ymm1, [rdi]", 16, 0, 4, {0xc5, 0xfe, 0xe6, 0x0f}},
    {"vbroadcastss ymm1, [rdi]", 4, 0, 5, {0xc4, 0xe2, 0x7d, 0x18, 0x0f}},
    {"vbroadcastsd ymm1, [rdi]", 8, 0, 5, {0xc4, 0xe2, 0x7d, 0x19, 0x0f}},
    {"vbroadcastf128 ymm1, [rdi]", 16, 0, 5, {0xc4, 0xe2, 0x7d, 0x1a, 0x0f}},
    {"vpbroadcastb ymm1, [rdi]", 1, 0, 5, {0xc4, 0xe2, 0x7d, 0x78, 0x0f}},
    {"vpbroadcastw ymm1, [rdi]", 2, 0, 5, {0xc4, 0xe2, 0x7d, 0x79, 0x0f}},
    {"vinserti128 ymm1, ymm2, [rdi], 1", 16, 0, 6,
     {0xc4, 0xe3, 0x6d, 0x38, 0x0f, 0x01}},
    {"vpmovzxbd ymm1, [rdi]", 8, 0, 5, {0xc4, 0xe2, 0x7d, 0x31, 0x0f}},
    {"vpmovzxbw ymm1, [rdi]", 16, 0, 5, {0xc4, 0xe2, 0x7d, 0x30, 0x0f}},
    {"vfmadd231ps ymm1, ymm2, [rdi]", 32, 0, 5,
     {0xc4, 0xe2, 0x6d, 0xb8, 0x0f}},
    {"vfmadd231sd xmm1, xmm2, [rdi]", 8, 0, 5,
     {0xc4, 0xe2, 0xe9, 0xb9, 0x0f}},
    {"vblendvps ymm1, ymm2, [rdi], ymm3", 32, 0, 6,
     {0xc4, 0xe3, 0x6d, 0x4a, 0x0f, 0x30}},
    {"vpermd ymm1, ymm2, [rdi]", 32, 0, 5, {0xc4, 0xe2, 0x6d, 0x36, 0x0f}},
    {"vtestps ymm1, [rdi]", 32, 0, 5, {0xc4, 0xe2, 0x7d, 0x0e, 0x0f}},
    {"movups [rdi], xmm1", 16, Store, 3, {0x0f, 0x11, 0x0f}},
    {"movaps [rdi], xmm1", 16, Store | Aligned, 3, {0x0f, 0x29, 0x0f}},
    {"movdqu [rdi], xmm1", 16, Store, 4, {0xf3, 0x0f, 0x7f, 0x0f}},
    {"movdqa [rdi], xmm1", 16, Store | Aligned, 4, {0x66, 0x0f, 0x7f, 0x0f}},
    {"movntps [rdi], xmm1", 16, Store | Aligned, 3, {0x0f, 0x2b, 0x0f}},
    {"movntdq [rdi], xmm1", 16, Store | Aligned, 4, {0x66, 0x0f, 0xe7, 0x0f}},
    {"movss [rdi], xmm1", 4, Store, 4, {0xf3, 0x0f, 0x11, 0x0f}},
    {"movsd [rdi], xmm1", 8, Store, 4, {0xf2, 0x0f, 0x11, 0x0f}},
    {"movd [rdi], xmm1", 4, Store, 4, {0x66, 0x0f, 0x7e, 0x0f}},
    {"movq [rdi], xmm1", 8, Store, 4, {0x66, 0x0f, 0xd6, 0x0f}},
    {"movlps [rdi], xmm1", 8, Store, 3, {0x0f, 0x13, 0x0f}},
    {"movhps [rdi], xmm1", 8, Store, 3, {0x0f, 0x17, 0x0f}},
    {"pextrb [rdi], xmm1, 9", 1, Store, 6,
     {0x66, 0x0f, 0x3a, 0x14, 0x0f, 0x09}},
    {"pextrd [rdi], xmm1, 2", 4, Store, 6,
     {0x66, 0x0f, 0x3a, 0x16, 0x0f, 0x02}},
    {"vmovups [rdi], ymm1", 32, Store, 4, {0xc5, 0xfc, 0x11, 0x0f}},
    {"vmovaps [rdi], ymm1", 32, Store | Aligned, 4, {0xc5, 0xfc, 0x29, 0x0f}},
    {"vmovdqu [rdi], ymm1", 32, Store, 4, {0xc5, 0xfe, 0x7f, 0x0f}},
    {"vmovntps [rdi], ymm1", 32, Store | Aligned, 4, {0xc5, 0xfc, 0x2b, 0x0f}},
    {"vextracti128 [rdi], ymm1, 1", 16, Store, 6,
     {0xc4, 0xe3, 0x7d, 0x39, 0x0f, 0x01}},
};

struct state {
    uint64_t ymm[4][4];
    uint64_t rax, rdi, pc;
    uint32_t flags, mxcsr;
};

static uint64_t Seed;

static uint64_t next_random(void)
{
    Seed ^= Seed << 13;
    Seed ^= Seed >> 7;
    Seed ^= Seed << 17;
    return Seed * UINT64_C(0x9e3779b97f4a7c15);
}

static void fill(void *Bytes, size_t Size)
{
    uint8_t *P = Bytes;

    for (size_t I = 0; I < Size; I++) {
        P[I] = next_random() >> 40;
    }
}

static void write_state(uc_engine *UC, uc_mode Mode, struct state *S)
{
    const bool Wide = Mode == UC_MODE_64;

    for (int I = 0; I < 4; I++) {
        OK(uc_reg_write(UC, UC_X86_REG_YMM0 + I, S->ymm[I]));
    }
    write_word(UC, Wide ? UC_X86_REG_RAX : UC_X86_REG_EAX, S->rax, Wide);
    write_word(UC, Wide ? UC_X86_REG_RDI : UC_X86_REG_EDI, S->rdi, Wide);
    OK(uc_reg_write(UC, UC_X86_REG_EFLAGS, &S->flags));
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &S->mxcsr));
}

static void read_state(uc_engine *UC, uc_mode Mode, struct state *S)
{
    const bool Wide = Mode == UC_MODE_64;

    memset(S, 0, sizeof(*S));
    for (int I = 0; I < 4; I++) {
        OK(uc_reg_read(UC, UC_X86_REG_YMM0 + I, S->ymm[I]));
    }
    S->rax = read_word(UC, Wide ? UC_X86_REG_RAX : UC_X86_REG_EAX);
    S->rdi = read_word(UC, Wide ? UC_X86_REG_RDI : UC_X86_REG_EDI);
    S->pc = read_word(UC, Wide ? UC_X86_REG_RIP : UC_X86_REG_EIP);
    OK(uc_reg_read(UC, UC_X86_REG_EFLAGS, &S->flags));
    OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &S->mxcsr));
}

static void random_state(struct state *S)
{
    memset(S, 0, sizeof(*S));
    fill(S->ymm, sizeof(S->ymm));
    S->rax = next_random() >> 33;
    S->flags = 2 | (next_random() & 0x8d5);
    S->mxcsr = 0x1f80 | (next_random() & 0x3f);
}

/* An engine with the forms in its code, and the data in regions of one page
 * each, so that neighbours are not neighbours for the host. */
static uc_engine *open_engine(uc_mode Mode, const uint8_t *Shadow)
{
    uint64_t Ends[LENGTH(Forms)];
    uc_engine *UC;

    OK(uc_open(UC_ARCH_X86, Mode, &UC));
    OK(uc_ctl_set_cpu_model(UC, UC_CPU_X86_HASWELL));
    OK(uc_mem_map(UC, Code, 4 * Page, UC_PROT_ALL));
    OK(uc_mem_map(UC, Middle, Page, UC_PROT_READ | UC_PROT_WRITE));
    for (unsigned I = 0; I < Pages; I++) {
        /* The first two are mapped last. */
        const unsigned Which = (I + 2) % Pages;

        if (Which != Missing) {
            OK(uc_mem_map(UC, Data + Which * Page, Page,
                          UC_PROT_READ |
                              (Which == Read_only ? 0 : UC_PROT_WRITE)));
            OK(uc_mem_write(UC, Data + Which * Page, Shadow + Which * Page,
                            Page));
        }
    }
    for (size_t I = 0; I < LENGTH(Forms); I++) {
        OK(uc_mem_write(UC, Code + I * Slot, Forms[I].bytes, Forms[I].length));
        Ends[I] = Code + I * Slot + Forms[I].length;
    }
    /* A run with an exit is translated from the first instruction on. */
    OK(uc_ctl_exits_enable(UC));
    OK(uc_ctl_set_exits(UC, Ends, LENGTH(Forms)));
    return UC;
}

static uc_err run(uc_engine *UC, uc_mode Mode, size_t Form, struct state *S)
{
    uc_err Error;

    write_state(UC, Mode, S);
    Error = uc_emu_start(UC, Code + Form * Slot, 0, 0, 0);
    read_state(UC, Mode, S);
    S->pc -= Code + Form * Slot;
    return Error;
}

/* What has to become of an access of F at AT. */
static uc_err expected_error(const struct form *F, uint64_t At)
{
    if ((F->flags & Aligned) && At % F->size) {
        return UC_ERR_EXCEPTION;
    }
    for (unsigned I = 0; I < F->size; I++) {
        const unsigned Which = (At + I - Data) / Page;

        if (Which == Missing) {
            return F->flags & Store ? UC_ERR_WRITE_UNMAPPED
                                    : UC_ERR_READ_UNMAPPED;
        }
        if (Which == Read_only && (F->flags & Store)) {
            return UC_ERR_WRITE_PROT;
        }
    }
    return UC_ERR_OK;
}

/* A place for F: at the end of a page most of the time. */
static uint64_t random_place(const struct form *F)
{
    const uint64_t R = next_random();
    uint64_t At = Data + (1 + (R >> 8) % (Pages - 1)) * Page;

    if (R % 8 == 0) {
        return At - Page + (R >> 16) % (Page - F->size);
    }
    At -= (R >> 16) % (F->size + 8);
    if ((F->flags & Aligned) && R % 8 < 6) {
        At -= At % F->size;
    }
    return At + F->size <= Data + Pages * Page ? At : At - F->size;
}

static void on_access(uc_engine *UC, uc_mem_type Type, uint64_t Address,
                      int Size, int64_t Value, void *Data)
{
    *(uint64_t *)Data += Size;
}

struct memory {
    uint8_t bytes[Pages * Page];
};

static void check_memory(uc_engine *UC, const uint8_t *Shadow, uint64_t At,
                         bool *Same)
{
    static uint8_t Actual[Page];

    for (int I = 0; I < Pages; I++) {
        if (I != Missing && At + 64 >= (uint64_t)Data + I * Page &&
            At < (uint64_t)Data + (I + 1) * Page + 64) {
            OK(uc_mem_read(UC, Data + I * Page, Actual, Page));
            *Same &= !memcmp(Actual, Shadow + I * Page, Page);
        }
    }
}

/* PARTS is an engine with memory hooks, AT_ONCE one without them. */
static void check_places(uc_mode Mode)
{
    static struct memory Shadow;
    uc_engine *Parts, *At_once;
    uint64_t Told = 0;
    uc_hook Hook;
    unsigned Faults = 0;

    Seed = Mode == UC_MODE_64 ? 20261227 : 1227;
    fill(&Shadow, sizeof(Shadow));
    Parts = open_engine(Mode, Shadow.bytes);
    At_once = open_engine(Mode, Shadow.bytes);
    OK(uc_hook_add(Parts, &Hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                   (void *)on_access, &Told, 1, 0));
    for (unsigned Round = 0; Round < Rounds; Round++) {
        const size_t Which = next_random() % LENGTH(Forms);
        const struct form *F = &Forms[Which];
        const uint64_t At = random_place(F);
        const uc_err Error = expected_error(F, At);
        const uint64_t Inside =
            Middle + 0x100 + ((F->flags & Aligned) ? 0 : At % 32);
        struct state Begin, Expected, State[2];
        uc_engine *const Engine[2] = {Parts, At_once};

        if ((F->flags & Long) && Mode != UC_MODE_64) {
            continue;
        }
        random_state(&Begin);
        Expected = Begin;
        if (Error == UC_ERR_OK) {
            /* The same in the middle of a page. */
            uint8_t Bytes[32];

            Expected.rdi = Inside;
            if (!(F->flags & Store)) {
                OK(uc_mem_write(Parts, Inside, &Shadow.bytes[At - Data],
                                F->size));
            }
            Told = 0;
            OK(run(Parts, Mode, Which, &Expected));
            TEST_CHECK(Told == F->size);
            TEST_MSG("%s told %d bytes", F->name, (int)Told);
            if (F->flags & Store) {
                OK(uc_mem_read(Parts, Inside, Bytes, F->size));
                memcpy(&Shadow.bytes[At - Data], Bytes, F->size);
            }
        } else {
            Faults++;
        }
        Expected.rdi = At;
        if (Round % 4 == 0) {
            /* The next access has to look for its page. */
            OK(uc_ctl_flush_tlb(Parts));
            OK(uc_ctl_flush_tlb(At_once));
        }
        for (int I = 0; I < 2; I++) {
            uc_err Actual;
            bool Same = true;

            State[I] = Begin;
            State[I].rdi = At;
            Actual = run(Engine[I], Mode, Which, &State[I]);
            check_memory(Engine[I], Shadow.bytes, At, &Same);
            Same &= Actual == Error &&
                    !memcmp(&State[I], &Expected, sizeof(Expected));
            if (!TEST_CHECK(Same)) {
                TEST_MSG("%s at %x, %s: %s, not %s; pc %d, mxcsr %x, not %x",
                         F->name, (unsigned)At, I ? "at once" : "in parts",
                         uc_strerror(Actual), uc_strerror(Error),
                         (int)State[I].pc, State[I].mxcsr, Expected.mxcsr);
                Round = Rounds;
                break;
            }
        }
    }
    TEST_CHECK(Faults > Rounds / 20);
    OK(uc_close(Parts));
    OK(uc_close(At_once));
}

static void test_x86_vector_places_64(void)
{
    check_places(UC_MODE_64);
}

static void test_x86_vector_places_32(void)
{
    check_places(UC_MODE_32);
}

/* A device that takes the place of a page. */
struct device {
    uint8_t bytes[Page];
    unsigned read, written;
};

static uint64_t device_read(uc_engine *UC, uint64_t Offset, unsigned Size,
                            void *Data)
{
    struct device *D = Data;
    uint64_t Value = 0;

    for (unsigned I = 0; I < Size; I++) {
        Value |= (uint64_t)D->bytes[Offset + I] << (8 * I);
    }
    D->read += Size;
    return Value;
}

static void device_write(uc_engine *UC, uint64_t Offset, unsigned Size,
                         uint64_t Value, void *Data)
{
    struct device *D = Data;

    for (unsigned I = 0; I < Size; I++) {
        D->bytes[Offset + I] = Value >> (8 * I);
    }
    D->written += Size;
}

/* A device that is mapped after blocks have been translated that move their
 * vectors at once: it gets the part of a vector that is there, whose other
 * part is RAM. */
static void test_x86_vector_device(void)
{
    static struct memory Shadow;
    static struct device Device;
    const uint64_t Base = Data + 4 * Page;
    uc_engine *UC;

    Seed = 4;
    fill(&Shadow, sizeof(Shadow));
    fill(&Device, sizeof(Device));
    UC = open_engine(UC_MODE_64, Shadow.bytes);
    for (int Mapped = 0; Mapped < 2; Mapped++) {
        if (Mapped) {
            OK(uc_mem_unmap(UC, Base, Page));
            OK(uc_mmio_map(UC, Base, Page, device_read, &Device, device_write,
                           &Device));
        }
        for (size_t Which = 0; Which < LENGTH(Forms); Which++) {
            const struct form *F = &Forms[Which];

            for (unsigned In = 1; In <= F->size; In++) {
                /* IN bytes are in the device, the others in RAM. */
                const uint64_t At = Base + Page - In;
                const unsigned First = At - Data;
                struct state Begin, Expected, State;
                uint8_t Before[32], After[32];

                if ((F->flags & Aligned) && In != F->size) {
                    continue;
                }
                random_state(&Begin);
                Expected = State = Begin;
                memcpy(Before, &Shadow.bytes[First], F->size);
                if (Mapped) {
                    memcpy(Before, &Device.bytes[Page - In], In);
                }
                if (!(F->flags & Store)) {
                    OK(uc_mem_write(UC, Middle + 0x100, Before, F->size));
                }
                Expected.rdi = Middle + 0x100;
                OK(run(UC, UC_MODE_64, Which, &Expected));
                OK(uc_mem_read(UC, Middle + 0x100, After, F->size));
                Expected.rdi = State.rdi = At;
                Device.read = Device.written = 0;
                OK(run(UC, UC_MODE_64, Which, &State));
                TEST_CHECK(!memcmp(&State, &Expected, sizeof(State)));
                TEST_MSG("%s, %d bytes in the device", F->name, In);
                if (F->flags & Store) {
                    OK(uc_mem_read(UC, Base + Page, &Shadow.bytes[5 * Page],
                                   Page));
                    TEST_CHECK(!memcmp(&Shadow.bytes[5 * Page], After + In,
                                       F->size - In));
                    if (!Mapped) {
                        OK(uc_mem_read(UC, Base, &Shadow.bytes[4 * Page],
                                       Page));
                    }
                    TEST_CHECK(!memcmp(Mapped ? &Device.bytes[Page - In]
                                              : &Shadow.bytes[5 * Page - In],
                                       After, In));
                    TEST_MSG("%s, %d bytes in the device", F->name, In);
                }
                /* A load that is not aligned asks for the words around it. */
                TEST_CHECK(Mapped && !(F->flags & Store) ? Device.read >= In
                                                         : !Device.read);
                TEST_CHECK(Device.written ==
                           (Mapped && (F->flags & Store) ? In : 0));
                TEST_MSG("%s, %d bytes in the device: %d read, %d written",
                         F->name, In, Device.read, Device.written);
            }
        }
    }
    OK(uc_close(UC));
}

/* Hooks that come after the blocks, and go again. */
static void test_x86_vector_hook_later(void)
{
    static struct memory Shadow;
    uint64_t Told = 0;
    uc_engine *UC;
    uc_hook Hook;

    Seed = 5;
    fill(&Shadow, sizeof(Shadow));
    UC = open_engine(UC_MODE_64, Shadow.bytes);
    for (int Pass = 0; Pass < 3; Pass++) {
        if (Pass == 1) {
            OK(uc_hook_add(UC, &Hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                           (void *)on_access, &Told, Data, Data + Page - 1));
        } else if (Pass == 2) {
            OK(uc_hook_del(UC, Hook));
        }
        for (size_t Which = 0; Which < LENGTH(Forms); Which++) {
            for (int Turn = 0; Turn < 2; Turn++) {
                struct state State;

                random_state(&State);
                State.rdi = Data + (Turn ? 0x100 : Page);
                Told = 0;
                OK(run(UC, UC_MODE_64, Which, &State));
                TEST_CHECK(Told == (Pass == 1 && Turn ? Forms[Which].size : 0));
                TEST_MSG("%s in pass %d: %d bytes told", Forms[Which].name,
                         Pass, (int)Told);
            }
        }
    }
    OK(uc_close(UC));
}

/* Notes the parts of a vector, and stops the run at one of them. */
struct parts {
    uint64_t at[16];
    unsigned told, stop; /* the first one is 1 */
};

static void note_part(uc_engine *UC, struct parts *Parts, uint64_t Address)
{
    if (Parts->told < LENGTH(Parts->at)) {
        Parts->at[Parts->told] = Address;
    }
    if (++Parts->told == Parts->stop) {
        OK(uc_emu_stop(UC));
    }
}

static void on_part(uc_engine *UC, uc_mem_type Type, uint64_t Address, int Size,
                    int64_t Value, void *Data)
{
    note_part(UC, Data, Address);
}

static uint64_t part_read(uc_engine *UC, uint64_t Offset, unsigned Size,
                          void *Data)
{
    const uint64_t Value = (Offset + 1) * UINT64_C(0x0123456789abcdef);

    note_part(UC, Data, Offset);
    return Size == 8 ? Value : Value & ((UINT64_C(1) << 8 * Size) - 1);
}

static void part_write(uc_engine *UC, uint64_t Offset, unsigned Size,
                       uint64_t Value, void *Data)
{
    note_part(UC, Data, Offset);
}

/* A callback that stops the run at one part of a vector: nobody is told of the
 * next part, and the instruction begins anew when the run goes on. */
static void test_x86_vector_stops(void)
{
    enum { Before_access, Behind_access, Of_device, Kinds };
    static struct memory Shadow;

    Seed = 8;
    fill(&Shadow, sizeof(Shadow));
    for (int Kind = 0; Kind < Kinds; Kind++) {
        for (int Later = 0; Later < 2; Later++) {
            uc_engine *UC = open_engine(UC_MODE_64, Shadow.bytes);
            struct parts Parts = {{0}, 0, 0};
            uc_hook Hook;

            for (int Turn = 0; Turn < 3; Turn++) {
                struct state State;

                if (Turn == 2 * Later) {
                    if (Kind == Of_device) {
                        OK(uc_mem_unmap(UC, Data, Page));
                        OK(uc_mmio_map(UC, Data, Page, part_read, &Parts,
                                       part_write, &Parts));
                    } else {
                        OK(uc_hook_add(UC, &Hook,
                                       Kind == Before_access
                                           ? UC_HOOK_MEM_READ |
                                                 UC_HOOK_MEM_WRITE
                                           : UC_HOOK_MEM_READ_AFTER |
                                                 UC_HOOK_MEM_WRITE_AFTER,
                                       (void *)on_part, &Parts, 1, 0));
                    }
                }
                for (size_t Which = 0; Which < LENGTH(Forms); Which++) {
                    random_state(&State);
                    State.rdi = Data + 0x100;
                    OK(run(UC, UC_MODE_64, Which, &State));
                }
            }
            for (size_t Which = 0; Which < LENGTH(Forms); Which++) {
                const struct form *F = &Forms[Which];
                struct state Begin, Expected, State;
                struct parts All;

                random_state(&Begin);
                Begin.rdi = Data + 0x100;
                Expected = Begin;
                memset(&Parts, 0, sizeof(Parts));
                OK(run(UC, UC_MODE_64, Which, &Expected));
                All = Parts;
                TEST_CHECK(All.told >= (F->size + 7u) / 8 &&
                           All.told <= LENGTH(All.at));
                TEST_MSG("%s: %u parts", F->name, All.told);
                for (unsigned Stop = 1; Stop <= All.told; Stop++) {
                    /* A device gets 8 bytes with two calls in any case. */
                    const unsigned Told = Kind == Of_device && F->size >= 8
                                              ? (Stop + 1) & ~1u
                                              : Stop;

                    memset(&Parts, 0, sizeof(Parts));
                    Parts.stop = Stop;
                    State = Begin;
                    OK(run(UC, UC_MODE_64, Which, &State));
                    TEST_CHECK(Parts.told == Told &&
                               !memcmp(Parts.at, All.at, Told * 8));
                    TEST_MSG("%s, kind %d%s, stopped at %u of %u: %u told",
                             F->name, Kind, Later ? " later" : "", Stop,
                             All.told, Parts.told);
                    if (State.pc != F->length) {
                        TEST_CHECK(!State.pc);
                        Parts.stop = 0;
                        OK(run(UC, UC_MODE_64, Which, &State));
                        TEST_CHECK(Parts.told == Told + All.told);
                        TEST_MSG("%s, kind %d%s, stopped at %u of %u: %u told "
                                 "in all",
                                 F->name, Kind, Later ? " later" : "", Stop,
                                 All.told, Parts.told);
                    }
                    TEST_CHECK(!memcmp(&State, &Expected, sizeof(State)));
                    TEST_MSG("%s, kind %d%s, stopped at %u of %u: another end",
                             F->name, Kind, Later ? " later" : "", Stop,
                             All.told);
                }
            }
            OK(uc_close(UC));
        }
    }
}

/* A vector that lands on the instructions behind its store. */
static void test_x86_vector_own_code(void)
{
    enum { At = 0x20000, Nops = 48 };
    uc_engine *UC;

    Seed = 6;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_ctl_set_cpu_model(UC, UC_CPU_X86_HASWELL));
    OK(uc_mem_map(UC, At, 2 * Page, UC_PROT_ALL));
    OK(uc_ctl_exits_enable(UC));
    for (unsigned Round = 0; Round < 3000; Round++) {
        const struct form *F;
        uint8_t Bytes[16 + Nops];
        struct state State;
        uint64_t Exit, Rbx = 0;
        unsigned Offset, Count = 0;
        /* The code is in one page, or the store crosses into its second. */
        const uint64_t Begin =
            At + (Round % 2 ? 0x100 : Page - 4 - next_random() % 40);

        do {
            F = &Forms[next_random() % LENGTH(Forms)];
        } while (!(F->flags & Store));
        random_state(&State);
        /* INC RBX has three bytes, so words of four with a NOP. */
        for (unsigned I = 0; I < LENGTH(State.ymm); I++) {
            for (unsigned J = 0; J < LENGTH(State.ymm[I]); J++) {
                State.ymm[I][J] = UINT64_C(0x90c3ff4890c3ff48);
            }
        }
        memset(Bytes, 0x90, sizeof(Bytes));
        memcpy(Bytes, F->bytes, F->length);
        OK(uc_mem_write(UC, Begin, Bytes, sizeof(Bytes)));
        Exit = Begin + sizeof(Bytes);
        OK(uc_ctl_set_exits(UC, &Exit, 1));
        Offset = 16 + next_random() % (Nops - F->size + 1);
        State.rdi = Begin + Offset;
        if (F->flags & Aligned) {
            State.rdi -= State.rdi % F->size;
            if (State.rdi < Begin + F->length) {
                State.rdi += F->size;
            }
            if (State.rdi + F->size > Exit) {
                continue;
            }
        }
        if (F->size < 4) {
            continue;
        }
        write_state(UC, UC_MODE_64, &State);
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_emu_start(UC, Begin, 0, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_RBX, &Rbx));
        Count = F->size / 4;
        TEST_CHECK(Rbx == Count);
        TEST_MSG("%s at %d: %d of %d instructions", F->name,
                 (int)(State.rdi - Begin), (int)Rbx, Count);
    }
    OK(uc_close(UC));
}

/* Stores around a routine, in a page that has had many beside it: a byte of a
 * vector that lands on one of its instructions changes what it does. */
static void test_x86_vector_beside_code(void)
{
    enum { At = 0x20000, Routine = At + 0x200, Length = 32, Beside = 12 };
    uint64_t Ends[LENGTH(Forms) + 1];
    uc_engine *UC;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &UC));
    OK(uc_ctl_set_cpu_model(UC, UC_CPU_X86_HASWELL));
    OK(uc_mem_map(UC, Code, 4 * Page, UC_PROT_ALL));
    OK(uc_mem_map(UC, At, Page, UC_PROT_ALL));
    for (size_t I = 0; I < LENGTH(Forms); I++) {
        OK(uc_mem_write(UC, Code + I * Slot, Forms[I].bytes, Forms[I].length));
        Ends[I] = Code + I * Slot + Forms[I].length;
    }
    Ends[LENGTH(Forms)] = Routine + Length;
    OK(uc_ctl_exits_enable(UC));
    OK(uc_ctl_set_exits(UC, Ends, LENGTH(Ends)));
    for (size_t Which = 0; Which < LENGTH(Forms); Which++) {
        const struct form *F = &Forms[Which];

        if ((F->flags & (Store | Long)) != Store) {
            continue;
        }
        for (int Place = -F->size - 1; Place <= Length + 1; Place++) {
            struct state State;
            uint8_t Inc[Length];
            uint32_t Ebx;
            int Expected = Length;

            if ((F->flags & Aligned) && Place % F->size) {
                continue;
            }
            memset(Inc, 0x43, sizeof(Inc)); /* INC EBX */
            OK(uc_mem_write(UC, Routine, Inc, sizeof(Inc)));
            for (int Turn = 0; Turn < 2; Turn++) {
                Ebx = 0;
                OK(uc_reg_write(UC, UC_X86_REG_EBX, &Ebx));
                OK(uc_emu_start(UC, Routine, 0, 0, 0));
                OK(uc_reg_read(UC, UC_X86_REG_EBX, &Ebx));
                TEST_CHECK(Ebx == (uint32_t)Expected);
                TEST_MSG("%s at %d: %u INCs, not %d", F->name, Place, Ebx,
                         Expected);
                if (Turn) {
                    break;
                }
                for (int I = 0; I <= Beside; I++) {
                    memset(&State, 0, sizeof(State));
                    memset(State.ymm, 0x90, sizeof(State.ymm)); /* NOP */
                    State.flags = 2;
                    State.mxcsr = 0x1f80;
                    State.rdi =
                        I < Beside ? At + 0x800 + I * 32 : Routine + Place;
                    OK(run(UC, UC_MODE_32, Which, &State));
                }
                for (int I = Place; I < Place + F->size; I++) {
                    Expected -= I >= 0 && I < Length;
                }
            }
        }
    }
    OK(uc_close(UC));
}

/* A vector over the border of two pages that a context has kept. */
static void test_x86_vector_snapshot(void)
{
    static struct memory Shadow;
    uint8_t Actual[2 * Page];
    uc_context *Context;
    uc_engine *UC;

    Seed = 7;
    fill(&Shadow, sizeof(Shadow));
    UC = open_engine(UC_MODE_64, Shadow.bytes);
    OK(uc_ctl_context_mode(UC, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
    OK(uc_context_alloc(UC, &Context));
    for (size_t Which = 0; Which < LENGTH(Forms); Which++) {
        const struct form *F = &Forms[Which];
        struct state State, Begin;

        if (!(F->flags & Store)) {
            continue;
        }
        for (unsigned In = 0; In <= F->size; In++) {
            if ((F->flags & Aligned) && In % F->size) {
                continue;
            }
            random_state(&Begin);
            Begin.rdi = Middle + 0x100;
            State = Begin;
            OK(run(UC, UC_MODE_64, Which, &State));
            OK(uc_context_save(UC, Context));
            for (int Turn = 0; Turn < 2; Turn++) {
                uint8_t Stored[32];

                State = Begin;
                State.rdi = Data + Page - In;
                OK(run(UC, UC_MODE_64, Which, &State));
                OK(uc_mem_read(UC, Middle + 0x100, Stored, F->size));
                OK(uc_mem_read(UC, Data, Actual, sizeof(Actual)));
                TEST_CHECK(!memcmp(Actual + Page - In, Stored, F->size) &&
                           !memcmp(Actual, Shadow.bytes, Page - In) &&
                           !memcmp(Actual + Page - In + F->size,
                                   Shadow.bytes + Page - In + F->size,
                                   Page + In - F->size));
                TEST_MSG("%s, %d bytes in the first page", F->name, In);
                OK(uc_context_restore(UC, Context));
                OK(uc_mem_read(UC, Data, Actual, sizeof(Actual)));
                TEST_CHECK(!memcmp(Actual, Shadow.bytes, sizeof(Actual)));
                TEST_MSG("%s is not taken back", F->name);
            }
        }
    }
    OK(uc_context_free(Context));
    OK(uc_close(UC));
}

/* The API takes host-order qwords, low lane first. Guest memory is always
 * little endian. Check the lanes as well as a store back to memory so two
 * reversed moves cannot hide each other. */
static void test_x86_vector_order(void)
{
    static const struct {
        uint8_t code[8];
        unsigned length, lanes;
        bool keep_high;
    } moves[] = {
        /* movups xmm0,[rdi]; movups [rsi],xmm0 */
        {{0x0f, 0x10, 0x07, 0x0f, 0x11, 0x06}, 6, 2, true},
        /* vmovups xmm0,[rdi]; vmovups [rsi],xmm0 */
        {{0xc5, 0xf8, 0x10, 7, 0xc5, 0xf8, 0x11, 6}, 8, 2, false},
        /* vmovups ymm0,[rdi]; vmovups [rsi],ymm0 */
        {{0xc5, 0xfc, 0x10, 7, 0xc5, 0xfc, 0x11, 6}, 8, 4, false},
    };
    const uint64_t initial[] = {17, 23, 31, 47};
    const uint64_t guard[] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint64_t src = Data + Page - 7, dst = Data + 9;
    uint8_t bytes[32];
    uc_engine *uc;

    for (unsigned i = 0; i < sizeof(bytes); i++) {
        bytes[i] = i + 1;
    }
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_X86_HASWELL));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, src, bytes, sizeof(bytes)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &src));
    OK(uc_reg_write(uc, UC_X86_REG_RSI, &dst));
    for (unsigned i = 0; i < LENGTH(moves); i++) {
        const uint64_t at = Code + i * Slot;
        uint64_t value[4], neighbor[8];
        uint8_t stored[32] = {0};

        TEST_CASE_("move %u", i);
        OK(uc_mem_write(uc, at, moves[i].code, moves[i].length));
        OK(uc_mem_write(uc, dst, stored, sizeof(stored)));
        OK(uc_reg_write(uc, UC_X86_REG_YMM0, initial));
        OK(uc_reg_write(uc, UC_X86_REG_ZMM1, guard));
        OK(uc_emu_start(uc, at, at + moves[i].length, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_YMM0, value));
        OK(uc_reg_read(uc, UC_X86_REG_ZMM1, neighbor));
        OK(uc_mem_read(uc, dst, stored, sizeof(stored)));
        TEST_CHECK(memcmp(neighbor, guard, sizeof(guard)) == 0);
        for (unsigned j = 0; j < LENGTH(value); j++) {
            uint64_t want = 0;

            if (j < moves[i].lanes) {
                memcpy(&want, bytes + 8 * j, 8);
                want = LEINT64(want);
            } else if (moves[i].keep_high) {
                want = initial[j];
            }
            TEST_CHECK(value[j] == want);
            TEST_MSG("lane %u got %llx, expected %llx", j,
                     (unsigned long long)value[j], (unsigned long long)want);
        }
        for (unsigned j = 0; j < sizeof(stored); j++) {
            TEST_CHECK(stored[j] == (j < 8 * moves[i].lanes ? bytes[j] : 0));
        }
    }
    OK(uc_close(uc));
}

/* Insert into both qwords of XMM0, leaving all other elements intact. */
static void test_x86_vector_elements(void)
{
    static const uint64_t initial[] = {0x1112131415161718, 0xb1b2b3b4b5b6b7b8};
    static const uint64_t src[] = {0xc1c2c3c4c5c6c7c8, 0xd1d2d3d4d5d6d7d8};
    static const uint8_t bytes[] = {1, 2, 3, 4};
    static const struct {
        const char *name;
        uint8_t code[7];
        unsigned length, changed;
        uint64_t want;
    } cases[] = {
        {"pinsrb 11", {0x66, 0x0f, 0x3a, 0x20, 0xc0, 11}, 6, 1,
         0xb1b2b3b411b6b7b8},
        {"pinsrw 4", {0x66, 0x0f, 0xc4, 0xc0, 4}, 5, 1, 0xb1b2b3b4b5b60011},
        {"pinsrd 1", {0x66, 0x0f, 0x3a, 0x22, 0xc0, 1}, 6, 0,
         0xeeff001115161718},
        {"pinsrq 0", {0x66, 0x48, 0x0f, 0x3a, 0x22, 0xc0, 0}, 7, 0,
         0xaabbccddeeff0011},
        {"insertps xmm2", {0x66, 0x0f, 0x3a, 0x21, 0xc2, 0x90}, 6, 0,
         0xd5d6d7d815161718},
        {"insertps [rdi]", {0x66, 0x0f, 0x3a, 0x21, 0x07, 0x30}, 6, 1,
         0x04030201b5b6b7b8},
    };
    const uint64_t rax = 0xaabbccddeeff0011, rdi = Data;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_X86_HASWELL));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Data, bytes, sizeof(bytes)));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &rdi));
    OK(uc_reg_write(uc, UC_X86_REG_XMM2, src));
    for (unsigned i = 0; i < LENGTH(cases); i++) {
        const uint64_t at = Code + i * Slot;
        const unsigned j = cases[i].changed;
        uint64_t value[2];

        TEST_CASE(cases[i].name);
        OK(uc_mem_write(uc, at, cases[i].code, cases[i].length));
        OK(uc_reg_write(uc, UC_X86_REG_XMM0, initial));
        OK(uc_emu_start(uc, at, at + cases[i].length, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_XMM0, value));
        TEST_CHECK(value[j] == cases[i].want && value[1 - j] == initial[1 - j]);
        TEST_MSG("%llx %llx", (unsigned long long)value[0],
                 (unsigned long long)value[1]);
    }
    OK(uc_close(uc));
}

/* The low element can be a register operand or a scalar loaded to a
 * temporary. The source can also be the low half of the destination. */
static void test_x86_vector_broadcast(void)
{
    static const struct {
        uint8_t opcode, width;
        uint64_t repeated;
    } cases[] = {
        {0x78, 1, UINT64_C(0x0101010101010101)}, /* vpbroadcastb */
        {0x79, 2, UINT64_C(0x0201020102010201)}, /* vpbroadcastw */
        {0x58, 4, UINT64_C(0x0403020104030201)}, /* vpbroadcastd */
        {0x59, 8, UINT64_C(0x0807060504030201)}, /* vpbroadcastq */
        {0x18, 4, UINT64_C(0x0403020104030201)}, /* vbroadcastss */
        {0x19, 8, UINT64_C(0x0807060504030201)}, /* vbroadcastsd */
    };
    const uint8_t bytes[] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint64_t initial[] = {UINT64_C(0x0807060504030201), 9, 10, 11};
    const uint64_t other[] = {21, 22, 23, 24};
    uint64_t at = Code;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_X86_HASWELL));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
    for (unsigned i = 0; i < LENGTH(cases); i++) {
        /* A load wider than the source would read an unmapped page. */
        const uint64_t end = Data + Page - cases[i].width;

        OK(uc_mem_write(uc, end, bytes, cases[i].width));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &end));
        for (unsigned k = 0; k < 4; k++) {
            const bool wide = k & 1, memory = k & 2;
            const uint8_t code[] = {0xc4, 0xe2, wide ? 0x7d : 0x79,
                                    cases[i].opcode, memory ? 0x07 : 0xc0};
            uint64_t value[4];

            if (!wide && cases[i].opcode == 0x19) {
                continue; /* VBROADCASTSD requires a 256-bit destination. */
            }
            TEST_CASE_("opcode %x, %s, %s", cases[i].opcode,
                       wide ? "YMM" : "XMM", memory ? "memory" : "register");
            OK(uc_mem_write(uc, at, code, sizeof(code)));
            OK(uc_reg_write(uc, UC_X86_REG_YMM0, memory ? other : initial));
            OK(uc_emu_start(uc, at, at + sizeof(code), 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_YMM0, value));
            for (unsigned j = 0; j < LENGTH(value); j++) {
                const uint64_t want = wide || j < 2 ? cases[i].repeated : 0;

                TEST_CHECK(value[j] == want);
                TEST_MSG("qword %u got %llx, expected %llx", j,
                         (unsigned long long)value[j],
                         (unsigned long long)want);
            }
            at += Slot;
        }
    }
    OK(uc_close(uc));
}

TEST_LIST = {{"test_x86_vector_order", test_x86_vector_order},
             {"test_x86_vector_broadcast", test_x86_vector_broadcast},
             {"test_x86_vector_elements", test_x86_vector_elements},
             {"test_x86_vector_places_64", test_x86_vector_places_64},
             {"test_x86_vector_places_32", test_x86_vector_places_32},
             {"test_x86_vector_device", test_x86_vector_device},
             {"test_x86_vector_hook_later", test_x86_vector_hook_later},
             {"test_x86_vector_stops", test_x86_vector_stops},
             {"test_x86_vector_own_code", test_x86_vector_own_code},
             {"test_x86_vector_beside_code", test_x86_vector_beside_code},
             {"test_x86_vector_snapshot", test_x86_vector_snapshot},
             {NULL, NULL}};
