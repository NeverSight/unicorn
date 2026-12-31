/* Modified by NeverD contributors, 2026-12-31:
 * encode memory fields separately from register fields. */
/* Original unmasked x87 exception regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

/* With IE, ZE or DE unmasked the processor stops before the result: it
 * writes no destination, stores nothing and does not pop. A load still
 * converts a denormal operand, and a compare still sets the condition
 * codes. With OE or UE unmasked a register result that overflows or is
 * tiny moves into range by 3 * 2^13, while a store to memory does not
 * happen. */
typedef struct {
    const char *Name;
    uint16_t Control;
    uint8_t Tags;
    uint16_t Exponent0;
    uint64_t Significand0;
    uint16_t Exponent1;
    uint64_t Significand1;
    int BaseOffset; /* into the code bytes; 0 for the data page */
    uint16_t Status;
    uint8_t TagsAfter;
    uint16_t Exponent0After;
    uint64_t Significand0After;
    uint16_t Exponent1After;
    uint64_t Significand1After;
    uint64_t DataAfter;
    uint8_t Code[16];
} UnmaskedCase;

static const UnmaskedCase Cases[] = {
#define UC_X86_X87_UNMASKED_CASE(Name, Control, Tags, E0, S0, E1, S1, Base,    \
                                 Status, TagsAfter, E0After, S0After, E1After, \
                                 S1After, DataAfter, ...)                      \
    {#Name,   Control, Tags,      E0,           S0,      E1,                   \
     S1,      Base,    Status,    TagsAfter,    E0After, S0After,              \
     E1After, S1After, DataAfter, {__VA_ARGS__}},
#include "x86_x87_unmasked.def"
#undef UC_X86_X87_UNMASKED_CASE
};

static const uint64_t CodePage = 0x70000000, Insn = 0x70000800;
static const uint64_t DataPage = 0x60001000;

static void put_register(uc_engine *UC, int Index, uint16_t Exponent,
                         uint64_t Significand)
{
    uint8_t Bytes[10];

    memcpy(Bytes, &Significand, 8);
    memcpy(Bytes + 8, &Exponent, 2);
    OK(uc_reg_write(UC, UC_X86_REG_FP0 + Index, Bytes));
}

static void get_register(uc_engine *UC, int Index, uint16_t *Exponent,
                         uint64_t *Significand)
{
    uint8_t Bytes[10];

    OK(uc_reg_read(UC, UC_X86_REG_FP0 + Index, Bytes));
    memcpy(Significand, Bytes, 8);
    memcpy(Exponent, Bytes + 8, 2);
}

static void UnmaskedExceptions(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const UnmaskedCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint8_t Fill[8];
        uint64_t Rbx = Case->BaseOffset ? Insn + Case->BaseOffset : DataPage;
        uint64_t Data = 0;
        uint16_t Control = Case->Control, Status = 0, TagWord = 0, Exponent;
        uint64_t Significand;
        uint8_t Tags = 0;
        int Top;

        TEST_CASE(Case->Name);
        memset(Fill, 0xa5, sizeof(Fill));
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, CodePage, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, DataPage, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Insn, Case->Code, sizeof(Case->Code)));
        OK(uc_mem_write(UC, DataPage, Fill, sizeof(Fill)));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_reg_write(UC, UC_X86_REG_FPCW, &Control));
        OK(uc_reg_write(UC, UC_X86_REG_FPSW, &Status));
        /* TOP is 0, so physical register j is ST(j) */
        for (int J = 0; J < 8; J++) {
            if (!((Case->Tags >> J) & 1)) {
                TagWord |= (uint16_t)(3 << (2 * J));
            }
            put_register(UC, J, (uint16_t)(0x3fff + J),
                         0x8000000000000000ULL | (uint64_t)(J * 0x1111));
        }
        OK(uc_reg_write(UC, UC_X86_REG_FPTAG, &TagWord));
        put_register(UC, 0, Case->Exponent0, Case->Significand0);
        put_register(UC, 1, Case->Exponent1, Case->Significand1);
        /* one instruction: the bytes after it may be its memory operand */
        OK(uc_emu_start(UC, Insn, Insn + 16, 0, 1));
        OK(uc_reg_read(UC, UC_X86_REG_FPSW, &Status));
        OK(uc_reg_read(UC, UC_X86_REG_FPTAG, &TagWord));
        for (int J = 0; J < 8; J++) {
            if (((TagWord >> (2 * J)) & 3) != 3) {
                Tags |= (uint8_t)(1 << J);
            }
        }
        TEST_CHECK(Status == Case->Status && Tags == Case->TagsAfter);
        TEST_MSG("status %04x tags %02x, expected %04x %02x", Status, Tags,
                 Case->Status, Case->TagsAfter);
        Top = (Status >> 11) & 7;
        get_register(UC, Top, &Exponent, &Significand);
        TEST_CHECK(Exponent == Case->Exponent0After &&
                   Significand == Case->Significand0After);
        TEST_MSG("st0 %04x %016llx, expected %04x %016llx", Exponent,
                 (unsigned long long)Significand, Case->Exponent0After,
                 (unsigned long long)Case->Significand0After);
        get_register(UC, (Top + 1) & 7, &Exponent, &Significand);
        TEST_CHECK(Exponent == Case->Exponent1After &&
                   Significand == Case->Significand1After);
        TEST_MSG("st1 %04x %016llx, expected %04x %016llx", Exponent,
                 (unsigned long long)Significand, Case->Exponent1After,
                 (unsigned long long)Case->Significand1After);
        OK(READ_VALUES(UC, DataPage, &Data, sizeof(Data)));
        TEST_CHECK(Data == Case->DataAfter);
        TEST_MSG("data %016llx, expected %016llx", (unsigned long long)Data,
                 (unsigned long long)Case->DataAfter);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

/* FCW decides how the engine translates x87 code: an FLDCW that unmasks an
 * exception inside a block must take effect for the rest of it. A load the
 * unmasked IE cancels leaves that exception pending, and the next waiting
 * instruction raises #MF at its own address. */
static void UnmaskInsideBlock(void)
{
    /* fld qword [rbx+16]; fldcw [rbx]; fld qword [rbx+8]; fadd qword
     * [rbx+16]; fldcw [rbx+24]; fld qword [rbx+8] */
    static const uint8_t Code[] = {0xdd, 0x43, 0x10, 0xd9, 0x2b, 0xdd,
                                   0x43, 0x08, 0xdc, 0x43, 0x10, 0xd9,
                                   0x6b, 0x18, 0xdd, 0x43, 0x08};
    const uint64_t CodeBase = 0x1000, Data = 0x10000;
    uint8_t Image[32] = {0};
    const uint16_t UnmaskIE = 0x037e, MaskAll = 0x037f;
    const uint64_t SignalingNaN = UINT64_C(0x7ff4000000000000);
    const uint64_t One = UINT64_C(0x3ff0000000000000);
    uint64_t Rbx = Data, Rip = 0, Significand;
    uint16_t Exponent, Status, Tags;
    uint8_t Top[10];
    uc_engine *UC = NULL;

    store_x86_le(Image, sizeof(UnmaskIE), UnmaskIE);
    store_x86_le(Image + 8, sizeof(SignalingNaN), SignalingNaN);
    store_x86_le(Image + 16, sizeof(One), One);
    store_x86_le(Image + 24, sizeof(MaskAll), MaskAll);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, CodeBase, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, CodeBase, Code, sizeof(Code)));
    OK(uc_mem_write(UC, Data, Image, sizeof(Image)));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));

    /* The SNaN load is cancelled, and the FADD raises #MF for its IE. */
    uc_assert_err(UC_ERR_EXCEPTION,
                  uc_emu_start(UC, CodeBase, CodeBase + 11, 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
    OK(uc_reg_read(UC, UC_X86_REG_ST0, Top));
    memcpy(&Significand, Top, 8);
    memcpy(&Exponent, Top + 8, 2);
    OK(uc_reg_read(UC, UC_X86_REG_FPSW, &Status));
    TEST_CHECK(Rip == CodeBase + 8);
    TEST_CHECK(Exponent == 0x3fff && Significand == UINT64_C(1) << 63);
    TEST_CHECK((Status & 0x38ff) == 0x3881);
    TEST_MSG("rip %llx st0 %04x %016llx fsw %04x", (unsigned long long)Rip,
             Exponent, (unsigned long long)Significand, Status);

    /* With the exception cleared the FADD computes 1 + 1, and masked again
     * inside the block, the same load pushes the QNaN. */
    Status = 0x3800;
    OK(uc_reg_write(UC, UC_X86_REG_FPSW, &Status));
    OK(uc_emu_start(UC, CodeBase + 8, CodeBase + sizeof(Code), 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_ST1, Top));
    memcpy(&Significand, Top, 8);
    memcpy(&Exponent, Top + 8, 2);
    TEST_CHECK(Exponent == 0x4000 && Significand == UINT64_C(1) << 63);
    OK(uc_reg_read(UC, UC_X86_REG_ST0, Top));
    memcpy(&Significand, Top, 8);
    memcpy(&Exponent, Top + 8, 2);
    OK(uc_reg_read(UC, UC_X86_REG_FPTAG, &Tags));
    TEST_CHECK(Exponent == 0x7fff &&
               Significand == UINT64_C(0xe000000000000000));
    TEST_MSG("st0 %04x %016llx tags %04x", Exponent,
             (unsigned long long)Significand, Tags);
    OK(uc_close(UC));
}

/* FPREM and FPREM1 stop before their result when DE is unmasked and an
 * operand is denormal: ST0 keeps its value, C2 and C1 are cleared, and C3
 * and C0 are kept, as both core types show. */
static void PartialRemainderCancelled(void)
{
    static const uint8_t Fprem[] = {0xd9, 0xf8}, Fprem1[] = {0xd9, 0xf5};
    const uint8_t *Codes[] = {Fprem, Fprem1};

    for (int I = 0; I < 2; I++) {
        uc_engine *UC = NULL;
        uint16_t Control = 0x037d, Status = 0x4100 | 0x0600, Tags = 0xfff0;
        uint16_t StatusAfter = 0;
        uint64_t Significand;
        uint16_t Exponent;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, 0x1000, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(UC, 0x1000, Codes[I], 2));
        OK(uc_reg_write(UC, UC_X86_REG_FPCW, &Control));
        OK(uc_reg_write(UC, UC_X86_REG_FPSW, &Status));
        OK(uc_reg_write(UC, UC_X86_REG_FPTAG, &Tags));
        put_register(UC, 0, 0x4004, UINT64_C(0xc000000000000000)); /* 48 */
        put_register(UC, 1, 0x0000, UINT64_C(0x0000123456789abc));
        OK(uc_emu_start(UC, 0x1000, 0x1002, 0, 0));
        get_register(UC, 0, &Exponent, &Significand);
        OK(uc_reg_read(UC, UC_X86_REG_FPSW, &StatusAfter));
        TEST_CHECK(Exponent == 0x4004 &&
                   Significand == UINT64_C(0xc000000000000000));
        TEST_CHECK((StatusAfter & 0x4700) == 0x4100);
        TEST_CHECK((StatusAfter & 0x3f) == 0x02);
        TEST_MSG("st0 %04x %016llx fsw %04x", Exponent,
                 (unsigned long long)Significand, StatusAfter);
        OK(uc_close(UC));
    }
}

TEST_LIST = {{"UnmaskedExceptions", UnmaskedExceptions},
             {"UnmaskInsideBlock", UnmaskInsideBlock},
             {"PartialRemainderCancelled", PartialRemainderCancelled},
             {NULL, NULL}};
