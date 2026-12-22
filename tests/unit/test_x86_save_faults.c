/* Original x87 save and PUSHA fault regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* As both core types of an Intel Core i9-13900H show, FNSTENV, FNSAVE and
 * FXSAVE write nothing when any byte of their area faults, FXSAVE's
 * unwritten last 48 bytes included, and FLDENV, FRSTOR and FXRSTOR load
 * nothing; FXRSTOR's #PF comes before its check of MXCSR. PUSHA pushes EAX
 * first, at the highest address, and keeps the pushes made before a
 * fault. */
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

TEST_LIST = {{"SaveAreasWriteNothing", SaveAreasWriteNothing},
             {"PushaOrder", PushaOrder},
             {"RestoresLoadNothing", RestoresLoadNothing},
             {"EnvironmentPointersRoundTrip", EnvironmentPointersRoundTrip},
             {NULL, NULL}};
