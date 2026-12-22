/* Original x87, FXSAVE and XSAVE state area and PUSHA fault regression,
 * NeverD contributors, 2026-12-21. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* As both core types of an Intel Core i9-13900H show, FNSTENV, FNSAVE,
 * FXSAVE and XSAVE write nothing when any byte of their area faults,
 * FXSAVE's unwritten last 48 bytes included, and FLDENV, FRSTOR, FXRSTOR
 * and XRSTOR load nothing; the #PF comes before a bad MXCSR. XSAVE and
 * XRSTOR handle MXCSR with SSE or AVX state, and XRSTOR ignores bytes 63:24
 * of the standard header. PUSHA pushes EAX first, at the highest address,
 * and keeps the pushes made before a fault. */
static const uint64_t Code = 0x1000, Data = 0x10000;

static uc_err run(uc_mode Mode, const uint8_t *Bytes, size_t Size,
                  uint64_t Rbx, uint64_t Rsp, uint8_t Page[0x1000])
{
    uc_engine *UC = NULL;
    uc_err Err;

    memset(Page, 0xa5, 0x1000);
    OK(uc_open(UC_ARCH_X86, Mode, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, Size));
    OK(uc_mem_write(UC, Data, Page, 0x1000));
    if (Mode == UC_MODE_64) {
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_reg_write(UC, UC_X86_REG_RSP, &Rsp));
    } else {
        uint32_t Ebx = (uint32_t)Rbx, Esp = (uint32_t)Rsp;
        uint32_t Values[8] = {0x11, 0x22, 0x33, Ebx, Esp, 0x66, 0x77, 0x88};
        static const int Regs[8] = {UC_X86_REG_EAX, UC_X86_REG_ECX,
                                    UC_X86_REG_EDX, UC_X86_REG_EBX,
                                    UC_X86_REG_ESP, UC_X86_REG_EBP,
                                    UC_X86_REG_ESI, UC_X86_REG_EDI};

        for (int I = 0; I < 8; I++) {
            OK(uc_reg_write(UC, Regs[I], &Values[I]));
        }
    }
    Err = uc_emu_start(UC, Code, Code + Size, 0, 0);
    OK(uc_mem_read(UC, Data, Page, 0x1000));
    OK(uc_close(UC));
    return Err;
}

static void SaveAreasWriteNothing(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[3];
        size_t Size;
        uint64_t Rbx;
    } Cases[] = {
        {"fxsave [rbx]", {0x0f, 0xae, 0x03}, 3, Data + 0x1000 - 32},
        {"fxsave, reserved tail only", {0x0f, 0xae, 0x03}, 3,
         Data + 0x1000 - 480},
        {"fnsave [rbx]", {0xdd, 0x33}, 2, Data + 0x1000 - 7},
        {"fnstenv [rbx]", {0xd9, 0x33}, 2, Data + 0x1000 - 4},
    };
    uint8_t Page[0x1000], Fill[0x1000];

    memset(Fill, 0xa5, sizeof(Fill));
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
        TEST_CASE(Cases[I].Name);
        uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                      run(UC_MODE_64, Cases[I].Bytes, Cases[I].Size,
                          Cases[I].Rbx, Data + 0x800, Page));
        TEST_CHECK(memcmp(Page, Fill, sizeof(Page)) == 0);
    }
    TEST_CASE(NULL);
}

static void PushaOrder(void)
{
    static const uint8_t Pusha[] = {0x60};
    uint8_t Page[0x1000], Fill[0x1000];
    uint32_t Stored[5];

    /* The highest push faults first: nothing is written. */
    memset(Fill, 0xa5, sizeof(Fill));
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  run(UC_MODE_32, Pusha, sizeof(Pusha), 0, Data + 0x1000 + 28,
                      Page));
    TEST_CHECK(memcmp(Page, Fill, sizeof(Page)) == 0);

    /* EAX, ECX, EDX, EBX and ESP land before EBP faults below the page. */
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  run(UC_MODE_32, Pusha, sizeof(Pusha), 0x44, Data + 20,
                      Page));
    memcpy(Stored, Page, sizeof(Stored));
    TEST_CHECK(Stored[0] == Data + 20 && Stored[1] == 0x44 &&
               Stored[2] == 0x33 && Stored[3] == 0x22 && Stored[4] == 0x11);
    TEST_MSG("%x %x %x %x %x", Stored[0], Stored[1], Stored[2], Stored[3],
             Stored[4]);
}

/* Each restore reads an area whose last part lies on an unmapped page and
 * whose words would change every x87 control and status bit. */
static void RestoresLoadNothing(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[3];
        size_t Size;
        uint64_t Rbx;
        uc_err Error;
    } Cases[] = {
        {"fldenv [rbx]", {0xd9, 0x23}, 2, Data + 0x1000 - 20,
         UC_ERR_READ_UNMAPPED},
        {"frstor [rbx]", {0xdd, 0x23}, 2, Data + 0x1000 - 60,
         UC_ERR_READ_UNMAPPED},
        {"fxrstor, bad MXCSR", {0x0f, 0xae, 0x0b}, 3, Data + 0x1000 - 256,
         UC_ERR_READ_UNMAPPED},
        {"fxrstor, unread tail only", {0x0f, 0xae, 0x0b}, 3,
         Data + 0x1000 - 480, UC_ERR_READ_UNMAPPED},
    };

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
        uc_engine *UC = NULL;
        uint8_t Image[0x1000];
        uint64_t Rbx = Cases[I].Rbx;
        uint32_t Mxcsr = 0x1f80, MxcsrAfter = 0;
        uint16_t Control = 0x037f, ControlAfter = 0, Status = 0x0000;
        uint16_t StatusAfter = 0, Tags = 0xffff, TagsAfter = 0;

        TEST_CASE(Cases[I].Name);
        memset(Image, 0x00, sizeof(Image));
        /* MXCSR in the FXSAVE image has reserved bits set. */
        memset(Image + 0xf00 + 24, 0xff, 4);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Cases[I].Bytes, Cases[I].Size));
        OK(uc_mem_write(UC, Data, Image, sizeof(Image)));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
        OK(uc_reg_write(UC, UC_X86_REG_FPCW, &Control));
        OK(uc_reg_write(UC, UC_X86_REG_FPSW, &Status));
        OK(uc_reg_write(UC, UC_X86_REG_FPTAG, &Tags));
        uc_assert_err(Cases[I].Error, uc_emu_start(UC, Code,
                                                   Code + Cases[I].Size, 0,
                                                   0));
        OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &MxcsrAfter));
        OK(uc_reg_read(UC, UC_X86_REG_FPCW, &ControlAfter));
        OK(uc_reg_read(UC, UC_X86_REG_FPSW, &StatusAfter));
        OK(uc_reg_read(UC, UC_X86_REG_FPTAG, &TagsAfter));
        TEST_CHECK(MxcsrAfter == Mxcsr && ControlAfter == Control &&
                   StatusAfter == Status && TagsAfter == Tags);
        TEST_MSG("mxcsr %x fcw %x fsw %x ftw %x", MxcsrAfter, ControlAfter,
                 StatusAfter, TagsAfter);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

/* FLDENV loads the instruction and data pointers FNSTENV stores. */
static void EnvironmentPointersRoundTrip(void)
{
    /* fldenv [rbx]; fnstenv [rbx + 32] */
    static const uint8_t Bytes[] = {0xd9, 0x23, 0xd9, 0x73, 0x20};
    static const uint32_t Image[7] = {0xffff037f, 0xffff0000, 0xffffffff,
                                      0x12345678, 0x0000abcd, 0x9abcdef0,
                                      0xffff4321};
    uint32_t Stored[7];
    uint64_t Rbx = Data;
    uc_engine *UC = NULL;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, sizeof(Bytes)));
    OK(uc_mem_write(UC, Data, Image, sizeof(Image)));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_emu_start(UC, Code, Code + sizeof(Bytes), 0, 0));
    OK(uc_mem_read(UC, Data + 32, Stored, sizeof(Stored)));
    TEST_CHECK(Stored[3] == Image[3] && (Stored[4] & 0xffff) == 0xabcd &&
               Stored[5] == Image[5] && (Stored[6] & 0xffff) == 0x4321);
    TEST_MSG("fip %x fcs %x fdp %x fds %x", Stored[3], Stored[4], Stored[5],
             Stored[6]);
    OK(uc_close(UC));
}

static bool record_fault(uc_engine *UC, uc_mem_type Type, uint64_t Address,
                         int Size, int64_t Value, void *Data_)
{
    *(uint64_t *)Data_ = Address;
    return false;
}

typedef struct {
    uc_engine *UC;
    uint64_t Fault;
} Machine;

/* 64-bit code at Code, one read-write page at Data, nothing around it. */
static void open_machine(Machine *M, const uint8_t *Bytes, size_t Size)
{
    uc_hook Hook;
    uint8_t Zero[0x1000] = {0};

    M->Fault = 0;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &M->UC));
    OK(uc_mem_map(M->UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(M->UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(M->UC, Code, Bytes, Size));
    OK(uc_mem_write(M->UC, Data, Zero, sizeof(Zero)));
    OK(uc_hook_add(M->UC, &Hook,
                   UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED,
                   record_fault, &M->Fault, 1, 0));
}

static uc_err run_machine(Machine *M, const uint8_t *Bytes, size_t Size,
                          uint64_t Rbx, uint64_t Rfbm)
{
    uint64_t Rax = Rfbm & 0xffffffff, Rdx = Rfbm >> 32;

    OK(uc_reg_write(M->UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_reg_write(M->UC, UC_X86_REG_RAX, &Rax));
    OK(uc_reg_write(M->UC, UC_X86_REG_RDX, &Rdx));
    return uc_emu_start(M->UC, Code, Code + Size, 0, 0);
}

static const uint8_t Xsave[] = {0x0f, 0xae, 0x23};  /* xsave [rbx] */
static const uint8_t Xrstor[] = {0x0f, 0xae, 0x2b}; /* xrstor [rbx] */

/* The area the requested features span is checked from its last byte. */
static void XsaveWritesNothing(void)
{
    static const struct {
        uint64_t Rfbm, Back, Last;
    } Cases[] = {{7, 640, 831}, {7, 576, 831}, {4, 768, 831}, {1, 512, 575},
                 {0, 512, 575}};

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
        Machine M;
        uint8_t Page[0x1000], Zero[0x1000] = {0};
        uint64_t Area = Data + 0x1000 - Cases[I].Back;

        open_machine(&M, Xsave, sizeof(Xsave));
        uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                      run_machine(&M, Xsave, sizeof(Xsave), Area,
                                  Cases[I].Rfbm));
        OK(uc_mem_read(M.UC, Data, Page, sizeof(Page)));
        TEST_CHECK(memcmp(Page, Zero, sizeof(Page)) == 0);
        TEST_CHECK(M.Fault == Area + Cases[I].Last);
        TEST_MSG("rfbm %u: fault at +%d", (unsigned)Cases[I].Rfbm,
                 (int)(M.Fault - Area));
        OK(uc_close(M.UC));
    }
}

/* XSAVE stores MXCSR and its mask for AVX state alone. */
static void XsaveAvxStoresMxcsr(void)
{
    Machine M;
    uint32_t Words[2], Mxcsr = 0x9fc0;

    open_machine(&M, Xsave, sizeof(Xsave));
    OK(uc_reg_write(M.UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(run_machine(&M, Xsave, sizeof(Xsave), Data, 4));
    OK(uc_mem_read(M.UC, Data + 24, Words, sizeof(Words)));
    TEST_CHECK(Words[0] == Mxcsr && Words[1] == 0xffff);
    TEST_MSG("mxcsr %x mask %x", Words[0], Words[1]);
    OK(uc_close(M.UC));
}

/* Write a standard header and MXCSR into an area at Data + 0x1000 - Back. */
static uint64_t put_xrstor_area(Machine *M, uint64_t Back, uint64_t XstateBv,
                                uint32_t Mxcsr, int ExtraByte)
{
    uint64_t Area = Data + 0x1000 - Back;
    uint8_t Header[64] = {0};

    memcpy(Header, &XstateBv, sizeof(XstateBv));
    if (ExtraByte >= 0) {
        Header[ExtraByte] = 1;
    }
    OK(uc_mem_write(M->UC, Area + 512, Header, sizeof(Header)));
    OK(uc_mem_write(M->UC, Area + 24, &Mxcsr, sizeof(Mxcsr)));
    return Area;
}

static void XrstorLoadsNothing(void)
{
    Machine M;
    uint16_t Control = 0x027f, After = 0;
    uint32_t Mxcsr = 0x1f80, MxcsrAfter = 0;
    uint64_t Area;

    /* The AVX part lies on the unmapped page: the #PF comes before the bad
     * MXCSR, and nothing is loaded. */
    open_machine(&M, Xrstor, sizeof(Xrstor));
    OK(uc_reg_write(M.UC, UC_X86_REG_FPCW, &Control));
    OK(uc_reg_write(M.UC, UC_X86_REG_MXCSR, &Mxcsr));
    Area = put_xrstor_area(&M, 576, 7, 0xffffffff, -1);
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  run_machine(&M, Xrstor, sizeof(Xrstor), Area, 7));
    TEST_CHECK(M.Fault == Area + 831);
    OK(uc_reg_read(M.UC, UC_X86_REG_FPCW, &After));
    OK(uc_reg_read(M.UC, UC_X86_REG_MXCSR, &MxcsrAfter));
    TEST_CHECK(After == Control && MxcsrAfter == Mxcsr);
    TEST_MSG("fault +%d fcw %x mxcsr %x", (int)(M.Fault - Area), After,
             MxcsrAfter);
    OK(uc_close(M.UC));

    /* A whole unmapped area faults on XCOMP_BV, which is read first. */
    open_machine(&M, Xrstor, sizeof(Xrstor));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  run_machine(&M, Xrstor, sizeof(Xrstor), Data + 0x1000, 7));
    TEST_CHECK(M.Fault == Data + 0x1000 + 520);
    OK(uc_close(M.UC));
}

static void XrstorMxcsrAndHeader(void)
{
    Machine M;
    uint32_t Mxcsr = 0;
    uint64_t Area;

    /* AVX state alone loads MXCSR... */
    open_machine(&M, Xrstor, sizeof(Xrstor));
    Area = put_xrstor_area(&M, 0x1000, 4, 0x9fc0, -1);
    OK(run_machine(&M, Xrstor, sizeof(Xrstor), Area, 4));
    OK(uc_reg_read(M.UC, UC_X86_REG_MXCSR, &Mxcsr));
    TEST_CHECK(Mxcsr == 0x9fc0);
    TEST_MSG("mxcsr %x", Mxcsr);
    OK(uc_close(M.UC));

    /* ...and checks it. */
    open_machine(&M, Xrstor, sizeof(Xrstor));
    Area = put_xrstor_area(&M, 0x1000, 0, 0x10000, -1);
    uc_assert_err(UC_ERR_EXCEPTION,
                  run_machine(&M, Xrstor, sizeof(Xrstor), Area, 4));
    OK(uc_close(M.UC));

    /* Bytes 23:8 of the header must be zero; bytes 63:24 are ignored. */
    open_machine(&M, Xrstor, sizeof(Xrstor));
    Area = put_xrstor_area(&M, 0x1000, 1, 0x1f80, 16);
    uc_assert_err(UC_ERR_EXCEPTION,
                  run_machine(&M, Xrstor, sizeof(Xrstor), Area, 1));
    OK(uc_close(M.UC));
    for (int Byte = 24; Byte < 64; Byte += 13) {
        open_machine(&M, Xrstor, sizeof(Xrstor));
        Area = put_xrstor_area(&M, 0x1000, 1, 0x1f80, Byte);
        OK(run_machine(&M, Xrstor, sizeof(Xrstor), Area, 1));
        OK(uc_close(M.UC));
    }
}

/* Which byte each save or restore reports when its area faults. */
static void FaultAddresses(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[3];
        size_t Size;
        int64_t Area; /* relative to the end of the page */
        int Reported;
        uc_err Error;
    } Cases[] = {
        {"fxsave, all unmapped", {0x0f, 0xae, 0x03}, 3, 0, 511,
         UC_ERR_WRITE_UNMAPPED},
        {"fxsave, low page unmapped", {0x0f, 0xae, 0x03}, 3, -0x1010, 0,
         UC_ERR_WRITE_UNMAPPED},
        {"fxrstor, all unmapped", {0x0f, 0xae, 0x0b}, 3, 0, 511,
         UC_ERR_READ_UNMAPPED},
        {"fnstenv, all unmapped", {0xd9, 0x33}, 2, 4, 0,
         UC_ERR_WRITE_UNMAPPED},
        {"fnsave, high page unmapped", {0xdd, 0x33}, 2, -7, 107,
         UC_ERR_WRITE_UNMAPPED},
        /* The first field is checked first: a doubleword in the 32-bit
         * format, a word in the 16-bit one. */
        {"fnstenv, first field split", {0xd9, 0x33}, 2, -3, 3,
         UC_ERR_WRITE_UNMAPPED},
        {"fnstenv, first field mapped", {0xd9, 0x33}, 2, -4, 27,
         UC_ERR_WRITE_UNMAPPED},
        {"o16 fnsave, first field split", {0x66, 0xdd, 0x33}, 3, -1, 1,
         UC_ERR_WRITE_UNMAPPED},
        {"o16 frstor, first field mapped", {0x66, 0xdd, 0x23}, 3, -2, 93,
         UC_ERR_READ_UNMAPPED},
        /* FBLD faults on the first byte that is missing; FBSTP checks its
         * top two bytes first, as the E-cores do. */
        {"fbld, high page unmapped", {0xdf, 0x23}, 2, -2, 2,
         UC_ERR_READ_UNMAPPED},
        {"fbstp, high page unmapped", {0xdf, 0x33}, 2, -2, 8,
         UC_ERR_WRITE_UNMAPPED},
        {"fldenv, high page unmapped", {0xd9, 0x23}, 2, -20, 27,
         UC_ERR_READ_UNMAPPED},
        {"frstor, all unmapped", {0xdd, 0x23}, 2, 4, 0,
         UC_ERR_READ_UNMAPPED},
        {"xsave, low page unmapped", {0x0f, 0xae, 0x23}, 3, -0x1040, 0,
         UC_ERR_WRITE_UNMAPPED},
        {"xsave, all unmapped", {0x0f, 0xae, 0x23}, 3, 0, 831,
         UC_ERR_WRITE_UNMAPPED},
    };

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
        Machine M;
        uint64_t Area = Data + 0x1000 + Cases[I].Area;

        TEST_CASE(Cases[I].Name);
        open_machine(&M, Cases[I].Bytes, Cases[I].Size);
        uc_assert_err(Cases[I].Error, run_machine(&M, Cases[I].Bytes,
                                                  Cases[I].Size, Area, 7));
        TEST_CHECK(M.Fault == Area + Cases[I].Reported);
        TEST_MSG("reported +%d", (int)(M.Fault - Area));
        OK(uc_close(M.UC));
    }
    TEST_CASE(NULL);
}

/* POPA reads the slot of the ESP it discards; a VEX masked store checks
 * the first byte of its first active element and then the last byte of its
 * last one. */
static void OtherFaultAddresses(void)
{
    static const uint8_t Popa[] = {0x61};
    /* vmaskmovps [rbx], ymm2, ymm1 */
    static const uint8_t MaskedStore[] = {0xc4, 0xe2, 0x6d, 0x2e, 0x0b};
    uint8_t Mask[32] = {0};
    uint32_t Esp = Data + 0x1000 - 12;
    uint64_t Area;
    uc_engine *UC = NULL;
    Machine M;
    uint64_t Fault = 0;
    uc_hook Hook;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Popa, sizeof(Popa)));
    OK(uc_reg_write(UC, UC_X86_REG_ESP, &Esp));
    OK(uc_hook_add(UC, &Hook, UC_HOOK_MEM_READ_UNMAPPED, record_fault, &Fault,
                   1, 0));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(UC, Code, Code + sizeof(Popa), 0, 0));
    TEST_CHECK(Fault == Data + 0x1000);
    TEST_MSG("popa fault at %llx", (unsigned long long)Fault);
    OK(uc_close(UC));

    /* Active elements 0, 3 and 6 of a store at the page end minus 16: the
     * last byte of element 6 is reported, 11 bytes into the next page. */
    open_machine(&M, MaskedStore, sizeof(MaskedStore));
    Mask[3] = Mask[15] = Mask[27] = 0x80;
    OK(uc_reg_write(M.UC, UC_X86_REG_YMM2, Mask));
    Area = Data + 0x1000 - 16;
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  run_machine(&M, MaskedStore, sizeof(MaskedStore), Area, 0));
    TEST_CHECK(M.Fault == Data + 0x1000 + 11);
    TEST_MSG("masked store fault at +%d", (int)(M.Fault - Area));
    OK(uc_close(M.UC));

    /* With every active element on the missing page, the first one's first
     * byte is reported. */
    open_machine(&M, MaskedStore, sizeof(MaskedStore));
    memset(Mask, 0, sizeof(Mask));
    Mask[11] = Mask[23] = 0x80;
    OK(uc_reg_write(M.UC, UC_X86_REG_YMM2, Mask));
    Area = Data + 0x1000 - 4;
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  run_machine(&M, MaskedStore, sizeof(MaskedStore), Area, 0));
    TEST_CHECK(M.Fault == Data + 0x1000 + 4);
    TEST_MSG("masked store fault at +%d", (int)(M.Fault - Area));
    OK(uc_close(M.UC));
}

static bool map_on_fault(uc_engine *UC, uc_mem_type Type, uint64_t Address,
                         int Size, int64_t Value, void *Data_)
{
    int *Calls = Data_;

    ++*Calls;
    return uc_mem_map(UC, Address & ~UINT64_C(0xfff), 0x1000,
                      UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK;
}

/* A hook that maps the missing page lets the whole area be saved or
 * restored, and runs once. */
static void LazyMapping(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[3];
        uint64_t Back;
        int Type;
    } Cases[] = {
        {"fxsave", {0x0f, 0xae, 0x03}, 32, UC_HOOK_MEM_WRITE_UNMAPPED},
        {"xsave", {0x0f, 0xae, 0x23}, 64, UC_HOOK_MEM_WRITE_UNMAPPED},
        {"fxrstor", {0x0f, 0xae, 0x0b}, 32, UC_HOOK_MEM_READ_UNMAPPED},
        {"fnstenv", {0xd9, 0x33, 0x90}, 12, UC_HOOK_MEM_WRITE_UNMAPPED},
    };

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
        uc_engine *UC = NULL;
        uc_hook Hook;
        int Calls = 0;
        uint64_t Rbx = Data + 0x1000 - Cases[I].Back, Rax = 7, Rdx = 0;
        uint32_t Mxcsr = 0x1f80, Word = 0;
        uint8_t Image[512];

        TEST_CASE(Cases[I].Name);
        memset(Image, 0, sizeof(Image));
        memcpy(Image + 24, &Mxcsr, sizeof(Mxcsr));
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Cases[I].Bytes, sizeof(Cases[I].Bytes)));
        OK(uc_mem_write(UC, Rbx, Image, Cases[I].Back));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_reg_write(UC, UC_X86_REG_RAX, &Rax));
        OK(uc_reg_write(UC, UC_X86_REG_RDX, &Rdx));
        OK(uc_hook_add(UC, &Hook, Cases[I].Type, map_on_fault, &Calls, 1, 0));
        OK(uc_emu_start(UC, Code, Code + sizeof(Cases[I].Bytes), 0, 0));
        TEST_CHECK(Calls == 1);
        TEST_MSG("hook calls %d", Calls);
        if (Cases[I].Type == UC_HOOK_MEM_WRITE_UNMAPPED &&
            Cases[I].Bytes[0] == 0x0f) {
            /* FXSAVE and XSAVE wrote MXCSR, which lies before the page end,
             * and the x87 registers that run past it. */
            OK(uc_mem_read(UC, Rbx + 24, &Word, sizeof(Word)));
            TEST_CHECK(Word == Mxcsr);
        }
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"SaveAreasWriteNothing", SaveAreasWriteNothing},
             {"PushaOrder", PushaOrder},
             {"RestoresLoadNothing", RestoresLoadNothing},
             {"EnvironmentPointersRoundTrip", EnvironmentPointersRoundTrip},
             {"XsaveWritesNothing", XsaveWritesNothing},
             {"XsaveAvxStoresMxcsr", XsaveAvxStoresMxcsr},
             {"XrstorLoadsNothing", XrstorLoadsNothing},
             {"XrstorMxcsrAndHeader", XrstorMxcsrAndHeader},
             {"FaultAddresses", FaultAddresses},
             {"OtherFaultAddresses", OtherFaultAddresses},
             {"LazyMapping", LazyMapping},
             {NULL, NULL}};
