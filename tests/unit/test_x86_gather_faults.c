/* Original gather fault regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* A VEX gather that faults on an element keeps the elements gathered
 * before it, with their mask elements cleared. As both core types of an
 * Intel Core i9-13900H show, the 128-bit form zeroes the destination above
 * 128 bits with the first gathered element, while a fault on the first
 * active element leaves the destination as it was. Either way the mask
 * register is canonicalized and zeroed above the gathered elements. */
static const uint64_t Code = 0x1000, Data = 0x60000000, Base = 0x6000ffc0;

static void gather(const uint32_t Index[8], const uint32_t Mask[8],
                   uint32_t Destination[8], uint32_t MaskAfter[8])
{
    /* vgatherdps xmm0, [rax + xmm1*4], xmm2 */
    static const uint8_t Bytes[] = {0xc4, 0xe2, 0x69, 0x92, 0x04, 0x88};
    uint32_t Initial[8], Values[0x40];
    uint64_t Rax = Base;
    uc_engine *UC = NULL;

    for (int I = 0; I < 8; I++) {
        Initial[I] = 0x11110000u + (uint32_t)I;
    }
    for (int I = 0; I < 0x40; I++) {
        Values[I] = 0xabcd0000u + (uint32_t)I;
    }
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x10000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, sizeof(Bytes)));
    OK(uc_mem_write(UC, Base - 0xc0, Values, sizeof(Values)));
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &Rax));
    OK(uc_reg_write(UC, UC_X86_REG_YMM0, Initial));
    OK(uc_reg_write(UC, UC_X86_REG_YMM1, Index));
    OK(uc_reg_write(UC, UC_X86_REG_YMM2, Mask));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_emu_start(UC, Code, Code + sizeof(Bytes), 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_YMM0, Destination));
    OK(uc_reg_read(UC, UC_X86_REG_YMM2, MaskAfter));
    OK(uc_close(UC));
}

static void FaultAfterProgress(void)
{
    /* Lanes 0 to 2 lie below Base, lane 3 past the mapped page. */
    static const uint32_t Index[8] = {0xffffffff, 0xfffffff0, 0xffffffd0,
                                      0x17};
    static const uint32_t Mask[8] = {0x80000000, 0xffffffff, 0xffffffff,
                                     0xffffffff, 0, 0xffffffff, 0xffffffff,
                                     0};
    static const uint32_t Expected[8] = {0xabcd002f, 0xabcd0020, 0xabcd0000,
                                         0x11110003, 0, 0, 0, 0};
    static const uint32_t ExpectedMask[8] = {0, 0, 0, 0xffffffff};
    uint32_t Destination[8], MaskAfter[8];

    gather(Index, Mask, Destination, MaskAfter);
    TEST_CHECK(memcmp(Destination, Expected, sizeof(Expected)) == 0);
    TEST_CHECK(memcmp(MaskAfter, ExpectedMask, sizeof(ExpectedMask)) == 0);
}

static void FaultOnFirstElement(void)
{
    static const uint32_t Index[8] = {0xffffffff, 0x15, 0xffffffd0,
                                      0xfffffff0};
    static const uint32_t Mask[8] = {0, 0xffffffff, 0, 0x80000000,
                                     0x80000000, 0xffffffff, 0xffffffff,
                                     0x80000000};
    static const uint32_t ExpectedMask[8] = {0, 0xffffffff, 0, 0xffffffff};
    uint32_t Destination[8], MaskAfter[8];

    gather(Index, Mask, Destination, MaskAfter);
    for (int I = 0; I < 8; I++) {
        TEST_CHECK(Destination[I] == 0x11110000u + (uint32_t)I);
        TEST_MSG("lane %d is %08x", I, Destination[I]);
    }
    TEST_CHECK(memcmp(MaskAfter, ExpectedMask, sizeof(ExpectedMask)) == 0);
}

TEST_LIST = {{"FaultAfterProgress", FaultAfterProgress},
             {"FaultOnFirstElement", FaultOnFirstElement},
             {NULL, NULL}};
