/* Original VEX upper-bit regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* With AVX-512 enabled, a VEX-encoded instruction clears bits 511:256 of
 * the vector register it writes, as the SDM specifies; legacy SSE keeps
 * them, and an instruction that writes memory, flags or a general register
 * leaves every vector register alone. */
static const uint64_t Code = 0x1000, Data = 0x10000;

typedef struct {
    const char *Name;
    uint8_t Bytes[8];
    size_t Size;
    uint32_t Cleared; /* bit i: ZMMi's bits 511:256 end up clear */
} UpperCase;

static void VexClearsWhatItWrites(void)
{
    static const UpperCase Cases[] = {
        {"vpaddd ymm1, ymm2, ymm3", {0xc5, 0xed, 0xfe, 0xcb}, 4, 1u << 1},
        {"vmovaps xmm1, xmm2", {0xc5, 0xf8, 0x28, 0xca}, 4, 1u << 1},
        /* The store form's register operand is r/m: XMM1 here. */
        {"vmovaps xmm1, xmm2 (store form)", {0xc5, 0xf8, 0x29, 0xd1}, 4,
         1u << 1},
        /* The shifts by an immediate write VEX.vvvv: XMM1 here. */
        {"vpslld xmm1, xmm2, 3", {0xc5, 0xf1, 0x72, 0xf2, 0x03}, 5, 1u << 1},
        {"vmovdqu [rbx], ymm1", {0xc5, 0xfe, 0x7f, 0x0b}, 4, 0},
        {"vpextrd eax, xmm1, 1", {0xc4, 0xe3, 0x79, 0x16, 0xc8, 0x01}, 6, 0},
        {"andn eax, ebx, ecx", {0xc4, 0xe2, 0x60, 0xf2, 0xc1}, 5, 0},
        {"vptest ymm1, ymm2", {0xc4, 0xe2, 0x7d, 0x17, 0xca}, 5, 0},
        {"vzeroupper", {0xc5, 0xf8, 0x77}, 3, 0xffff},
        /* A gather clears its destination and its mask. */
        {"vpgatherdd xmm1, [rbx+xmm2*4], xmm3",
         {0xc4, 0xe2, 0x61, 0x90, 0x0c, 0x93}, 6, (1u << 1) | (1u << 3)},
        {"movaps xmm1, xmm2 (legacy)", {0x0f, 0x28, 0xca}, 3, 0},
        /* Mask instructions write mask registers, not ZMM1 or ZMM2. */
        {"kmovw k1, k2", {0xc5, 0xf8, 0x90, 0xca}, 4, 0},
        {"kortestw k1, k2", {0xc5, 0xf8, 0x98, 0xca}, 4, 0},
        {"kshiftlw k1, k2, 3", {0xc4, 0xe3, 0xf9, 0x32, 0xca, 0x03}, 6, 0},
    };

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
        uc_engine *UC = NULL;
        uint8_t Ones[64], Zmm[64], Zero[32] = {0};
        uint64_t Rbx = Data;

        TEST_CASE(Cases[I].Name);
        memset(Ones, 0xff, sizeof(Ones));
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_ctl_set_cpu_model(UC, UC_CPU_X86_APX));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Cases[I].Bytes, Cases[I].Size));
        for (int R = 0; R < 16; R++) {
            OK(uc_reg_write(UC, UC_X86_REG_ZMM0 + R, Ones));
        }
        /* The gather's indices: XMM2 all zero, its mask XMM3 all set. */
        OK(uc_reg_write(UC, UC_X86_REG_XMM2, Zero));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_emu_start(UC, Code, Code + Cases[I].Size, 0, 0));
        for (int R = 0; R < 16; R++) {
            bool Clear;

            OK(uc_reg_read(UC, UC_X86_REG_ZMM0 + R, Zmm));
            Clear = memcmp(Zmm + 32, Zero, 32) == 0;
            TEST_CHECK(Clear == ((Cases[I].Cleared >> R) & 1));
            TEST_MSG("zmm%d bits 511:256 %s", R, Clear ? "clear" : "kept");
        }
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"VexClearsWhatItWrites", VexClearsWhatItWrites},
             {NULL, NULL}};
