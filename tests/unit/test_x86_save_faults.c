/* Original x87 save and PUSHA fault regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* As both core types of an Intel Core i9-13900H show, FNSTENV, FNSAVE and
 * FXSAVE write nothing when any byte of their area faults, FXSAVE's
 * unwritten last 48 bytes included. PUSHA pushes EAX first, at the highest
 * address, and keeps the pushes made before a fault. */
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

TEST_LIST = {{"SaveAreasWriteNothing", SaveAreasWriteNothing},
             {"PushaOrder", PushaOrder},
             {NULL, NULL}};
