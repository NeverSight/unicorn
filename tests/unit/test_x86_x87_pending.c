/* Modified by NeverD contributors, 2026-12-31:
 * pack the two fields of an x87 register in host order. */
/* Original pending x87 exception regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* ES and B report an exception flag that the control word leaves unmasked,
 * and loading either word recomputes them. With CR0.NE set, which reset
 * now does, the next waiting x87 instruction, or an instruction that uses
 * MMX registers, raises such an exception as #MF; FNSTSW, FNSTCW, FNCLEX,
 * FNINIT, FXSAVE and SSE instructions do not. */
typedef struct {
    const char *Name;
    uint16_t Status;
    int Vector;
    int RipOffset;
    uint16_t StatusAfter;
    uint16_t ControlAfter;
    uint16_t AxAfter;
    uint8_t Code[12];
    size_t Size;
} PendingCase;

static const PendingCase Cases[] = {
#define UC_X86_X87_PENDING_CASE(Name, Status, Vector, RipOffset, StatusAfter, \
                                ControlAfter, AxAfter, ...)                   \
    {#Name,        Status,       Vector,       RipOffset,                     \
     StatusAfter,  ControlAfter, AxAfter,      {__VA_ARGS__},                 \
     sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_x87_pending.def"
#undef UC_X86_X87_PENDING_CASE
};

static const uint64_t CodePage = 0x70000000, Insn = 0x70000800;
static const uint64_t DataPage = 0x60000000;

typedef struct {
    int Count;
    uint32_t Vector;
} Interrupts;

static void on_interrupt(uc_engine *UC, uint32_t Vector, void *Seen)
{
    ((Interrupts *)Seen)->Count++;
    ((Interrupts *)Seen)->Vector = Vector;
    OK(uc_emu_stop(UC));
}

/* Four ones on the stack, TOP 0, the given status and control words. */
static uc_engine *open_x87(const uint8_t *Code, size_t Size, uint16_t Status,
                           uint16_t Control, Interrupts *Seen)
{
    static const uint8_t ControlWord[2] = {0x7e, 0x03};
    uc_engine *UC = NULL;
    const uint64_t Significand = UINT64_C(0x8000000000000000);
    const uint16_t Exponent = 0x3fff;
    uint8_t Bytes[16], One[10];
    uint64_t Rax = 0x60001000, Rbx = Insn + 12, Rsp = 0x6000bc00;
    uint16_t TagWord = 0xff00;
    uc_hook Hook;

    memset(Bytes, 0x90, sizeof(Bytes));
    memcpy(Bytes, Code, Size);
    memcpy(Bytes + 12, ControlWord, sizeof(ControlWord));
    memcpy(One, &Significand, sizeof(Significand));
    memcpy(One + sizeof(Significand), &Exponent, sizeof(Exponent));
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, CodePage, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, DataPage, 0x10000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Insn, Bytes, sizeof(Bytes)));
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &Rax));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_reg_write(UC, UC_X86_REG_RSP, &Rsp));
    OK(uc_reg_write(UC, UC_X86_REG_FPCW, &Control));
    OK(uc_reg_write(UC, UC_X86_REG_FPSW, &Status));
    for (int J = 0; J < 8; J++) {
        OK(uc_reg_write(UC, UC_X86_REG_FP0 + J, One));
    }
    OK(uc_reg_write(UC, UC_X86_REG_FPTAG, &TagWord));
    OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, on_interrupt, Seen, 1, 0));
    return UC;
}

static void RecordedCases(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const PendingCase *Case = &Cases[I];
        Interrupts Seen = {0};
        uc_engine *UC = open_x87(Case->Code, Case->Size, Case->Status, 0x37f,
                                 &Seen);
        uint64_t Rip = 0, Rax = 0;
        uint16_t Status = 0, Control = 0;

        TEST_CASE(Case->Name);
        OK(uc_emu_start(UC, Insn, Insn + Case->Size, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
        OK(uc_reg_read(UC, UC_X86_REG_FPSW, &Status));
        OK(uc_reg_read(UC, UC_X86_REG_FPCW, &Control));
        OK(uc_reg_read(UC, UC_X86_REG_RAX, &Rax));
        if (Case->Vector < 0) {
            TEST_CHECK(Seen.Count == 0);
        } else {
            TEST_CHECK(Seen.Count == 1 &&
                       Seen.Vector == (uint32_t)Case->Vector);
        }
        TEST_MSG("raised %d, the last %u", Seen.Count, Seen.Vector);
        TEST_CHECK(Rip == Insn + (uint64_t)Case->RipOffset);
        TEST_CHECK(Status == Case->StatusAfter &&
                   Control == Case->ControlAfter);
        TEST_MSG("status %04x control %04x, expected %04x %04x", Status,
                 Control, Case->StatusAfter, Case->ControlAfter);
        TEST_CHECK((Rax & 0xffff) == Case->AxAfter);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

/* Without CR0.NE an unmasked x87 exception is not reported as #MF. */
static void NoReportWithoutNe(void)
{
    static const uint8_t Code[] = {0xd9, 0x2b, 0xd9, 0xe8}; /* fldcw; fld1 */
    Interrupts Seen = {0};
    uc_engine *UC = open_x87(Code, sizeof(Code), 0x0001, 0x37f, &Seen);
    uint64_t Cr0;

    OK(uc_reg_read(UC, UC_X86_REG_CR0, &Cr0));
    TEST_CHECK(Cr0 & (1u << 5));
    Cr0 &= ~(uint64_t)(1u << 5);
    OK(uc_reg_write(UC, UC_X86_REG_CR0, &Cr0));
    OK(uc_emu_start(UC, Insn, Insn + sizeof(Code), 0, 0));
    TEST_CHECK(Seen.Count == 0);
    OK(uc_close(UC));
}

/* An exception that an instruction raises unmasked, in a block translated
 * while the control word already unmasked it, is raised by the next one. */
static void RaisedInsideBlock(void)
{
    static const uint8_t Code[] = {0xd8, 0xf1, 0xd9, 0xe8}; /* fdiv st1; fld1 */
    Interrupts Seen = {0};
    uc_engine *UC = open_x87(Code, sizeof(Code), 0x0000, 0x37b, &Seen);
    uint8_t Zero[10] = {0};
    uint64_t Rip = 0;

    OK(uc_reg_write(UC, UC_X86_REG_FP1, Zero));
    OK(uc_emu_start(UC, Insn, Insn + sizeof(Code), 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
    TEST_CHECK(Seen.Count == 1 && Seen.Vector == 16 && Rip == Insn + 2);
    TEST_MSG("raised %d at %llx", Seen.Count, (unsigned long long)Rip);
    OK(uc_close(UC));
}

TEST_LIST = {{"RecordedCases", RecordedCases},
             {"NoReportWithoutNe", NoReportWithoutNe},
             {"RaisedInsideBlock", RaisedInsideBlock},
             {NULL, NULL}};
