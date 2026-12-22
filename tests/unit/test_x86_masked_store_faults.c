/* Original masked store fault regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* VMASKMOVPS and VPMASKMOVD stores check every active element before they
 * write any: as both core types of an Intel Core i9-13900H show, a fault
 * on a later element leaves memory as it was. Elements whose mask sign bit
 * is clear are never accessed, so they cannot fault. MASKMOVQ and
 * MASKMOVDQU are different: they check their whole operand, whatever the
 * mask selects, and write nothing when any of it faults. */
static const uint64_t Code = 0x1000, Data = 0x10000;

static uc_err store(const uint8_t *Bytes, size_t Size, uint64_t Rbx,
                    const uint32_t Mask[8], uint8_t Page[0x1000])
{
    uint32_t Source[8];
    uc_engine *UC = NULL;
    uc_err Err;

    for (int I = 0; I < 8; I++) {
        Source[I] = 0x11223300u + (uint32_t)I;
    }
    memset(Page, 0xa5, 0x1000);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, Size));
    OK(uc_mem_write(UC, Data, Page, 0x1000));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_reg_write(UC, UC_X86_REG_YMM0, Source));
    OK(uc_reg_write(UC, UC_X86_REG_YMM2, Mask));
    Err = uc_emu_start(UC, Code, Code + Size, 0, 0);
    OK(uc_mem_read(UC, Data, Page, 0x1000));
    OK(uc_close(UC));
    return Err;
}

static void FaultWritesNothing(void)
{
    /* vmaskmovps [rbx], ymm2, ymm0 with elements 0-3 mapped, 4-7 not */
    static const uint8_t Bytes[] = {0xc4, 0xe2, 0x6d, 0x2e, 0x03};
    static const uint32_t Mask[8] = {0x80000000, 0, 0xffffffff, 0x80000000,
                                     0, 0x80000000, 0, 0};
    uint8_t Page[0x1000], Fill[0x1000];

    memset(Fill, 0xa5, sizeof(Fill));
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  store(Bytes, sizeof(Bytes), Data + 0x1000 - 16, Mask, Page));
    TEST_CHECK(memcmp(Page, Fill, sizeof(Page)) == 0);
}

static void MaskedOffElementsDoNotFault(void)
{
    static const uint8_t Bytes[] = {0xc4, 0xe2, 0x6d, 0x2e, 0x03};
    static const uint32_t Mask[8] = {0x80000000, 0, 0xffffffff, 0x80000000};
    uint8_t Page[0x1000];
    uint32_t Stored[4];

    OK(store(Bytes, sizeof(Bytes), Data + 0x1000 - 16, Mask, Page));
    memcpy(Stored, Page + 0x1000 - 16, sizeof(Stored));
    TEST_CHECK(Stored[0] == 0x11223300 && Stored[1] == 0xa5a5a5a5 &&
               Stored[2] == 0x11223302 && Stored[3] == 0x11223303);
}

static void IntegerFormFaultWritesNothing(void)
{
    /* vpmaskmovd [rbx], xmm2, xmm0 with elements 0-1 mapped, 2-3 not */
    static const uint8_t Bytes[] = {0xc4, 0xe2, 0x69, 0x8e, 0x03};
    static const uint32_t Mask[8] = {0xffffffff, 0xffffffff, 0, 0x80000000};
    uint8_t Page[0x1000], Fill[0x1000];

    memset(Fill, 0xa5, sizeof(Fill));
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  store(Bytes, sizeof(Bytes), Data + 0x1000 - 8, Mask, Page));
    TEST_CHECK(memcmp(Page, Fill, sizeof(Page)) == 0);
}

static bool record_address(uc_engine *UC, uc_mem_type Type, uint64_t Address,
                           int Size, int64_t Value, void *Data_)
{
    *(uint64_t *)Data_ = Address;
    return false;
}

/* MASKMOVDQU and MASKMOVQ store to [RDI]. The P-cores check the upper half
 * of MASKMOVDQU's 16 bytes first. */
static void ByteMaskedStoresCheckTheWholeOperand(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[4];
        size_t Size;
        uint64_t Back;
        uint8_t Selected; /* bit i: byte i selected, of the low eight */
        uint64_t Reported;
    } Cases[] = {
        /* maskmovdqu xmm0, xmm1 */
        {"maskmovdqu, nothing selected", {0x66, 0x0f, 0xf7, 0xc1}, 4, 4, 0x00,
         8},
        {"maskmovdqu, low bytes on the page", {0x66, 0x0f, 0xf7, 0xc1}, 4, 8,
         0x0f, 8},
        {"maskmovdqu, upper half split", {0x66, 0x0f, 0xf7, 0xc1}, 4, 12,
         0xff, 12},
        /* maskmovq mm0, mm1 */
        {"maskmovq, low bytes on the page", {0x0f, 0xf7, 0xc1}, 3, 4, 0x03,
         4},
    };

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
        uc_engine *UC = NULL;
        uc_hook Hook;
        uint8_t Mask[16] = {0}, Value[16], Page[0x1000], Fill[0x1000];
        uint64_t Rdi = Data + 0x1000 - Cases[I].Back, Fault = 0;
        uint8_t Mm[10] = {0};

        TEST_CASE(Cases[I].Name);
        for (int B = 0; B < 8; B++) {
            Mask[B] = Mm[B] = (Cases[I].Selected >> B) & 1 ? 0x80 : 0;
        }
        memset(Value, 0x5a, sizeof(Value));
        memset(Fill, 0xa5, sizeof(Fill));
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Cases[I].Bytes, Cases[I].Size));
        OK(uc_mem_write(UC, Data, Fill, sizeof(Fill)));
        OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
        OK(uc_reg_write(UC, UC_X86_REG_XMM0, Value));
        OK(uc_reg_write(UC, UC_X86_REG_XMM1, Mask));
        OK(uc_reg_write(UC, UC_X86_REG_FP0, Value));
        OK(uc_reg_write(UC, UC_X86_REG_FP1, Mm));
        OK(uc_hook_add(UC, &Hook, UC_HOOK_MEM_WRITE_UNMAPPED, record_address,
                       &Fault, 1, 0));
        uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                      uc_emu_start(UC, Code, Code + Cases[I].Size, 0, 0));
        OK(uc_mem_read(UC, Data, Page, sizeof(Page)));
        TEST_CHECK(memcmp(Page, Fill, sizeof(Page)) == 0);
        TEST_CHECK(Fault == Rdi + Cases[I].Reported);
        TEST_MSG("fault at +%d", (int)(Fault - Rdi));
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"FaultWritesNothing", FaultWritesNothing},
             {"ByteMaskedStoresCheckTheWholeOperand",
              ByteMaskedStoresCheckTheWholeOperand},
             {"MaskedOffElementsDoNotFault", MaskedOffElementsDoNotFault},
             {"IntegerFormFaultWritesNothing", IntegerFormFaultWritesNothing},
             {NULL, NULL}};
