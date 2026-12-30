/* Modified by NeverD contributors, 2026-12-30: x86 descriptor byte order. */
/* Original VEX upper-bit regression, NeverD contributors, 2026-12-21,
 * 2026-12-27.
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

/* VZEROUPPER and VZEROALL clear the registers that the code can name: in 32-bit
 * code of a 64-bit system registers 8 to 15 keep what they have. */
static void CompatibilityCodeClearsEight(void)
{
    /* A 32-bit code descriptor. */
    static const uint64_t Table[] = {0, LEINT64(0x00cf9a000000ffffull)};
    /* push 8; push Code + 0x100; retfq */
    static const uint8_t Enter[] = {0x6a, 0x08, 0x68, 0x00, 0x11,
                                    0x00, 0x00, 0x48, 0xcb};
    static const uint8_t Clear[2][3] = {{0xc5, 0xf8, 0x77}, {0xc5, 0xfc, 0x77}};
    static const int Models[] = {UC_CPU_X86_HASWELL, UC_CPU_X86_APX};

    for (int Case = 0; Case < 4; Case++) {
        const bool All = Case & 1;
        const int Size = Case & 2 ? 64 : 32;
        uint64_t Rsp = Data + 0x800, Ones[8], Value[8];
        uc_x86_mmr Gdtr = {0, Data, sizeof(Table) - 1, 0};
        uc_engine *UC = NULL;

        TEST_CASE(All ? "vzeroall" : "vzeroupper");
        memset(Ones, 0xff, sizeof(Ones));
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_ctl_set_cpu_model(UC, Models[Case >> 1]));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Data, Table, sizeof(Table)));
        OK(uc_mem_write(UC, Code, Enter, sizeof(Enter)));
        OK(uc_mem_write(UC, Code + 0x100, Clear[All], sizeof(Clear[All])));
        OK(uc_reg_write(UC, UC_X86_REG_GDTR, &Gdtr));
        OK(uc_reg_write(UC, UC_X86_REG_RSP, &Rsp));
        for (int R = 0; R < 16; R++) {
            OK(uc_reg_write(
                UC, (Size == 64 ? UC_X86_REG_ZMM0 : UC_X86_REG_YMM0) + R,
                Ones));
        }
        OK(uc_emu_start(UC, Code, Code + 0x100 + sizeof(Clear[All]), 0, 0));
        for (int R = 0; R < 16; R++) {
            const int Kept = R >= 8 ? Size / 8 : All ? 0 : 2;

            OK(uc_reg_read(UC,
                           (Size == 64 ? UC_X86_REG_ZMM0 : UC_X86_REG_YMM0) + R,
                           Value));
            for (int I = 0; I < Size / 8; I++) {
                TEST_CHECK(Value[I] == (I < Kept ? UINT64_MAX : 0));
                TEST_MSG("register %d, bits from %d: %" PRIx64, R, I * 64,
                         Value[I]);
            }
        }
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"VexClearsWhatItWrites", VexClearsWhatItWrites},
             {"CompatibilityCodeClearsEight", CompatibilityCodeClearsEight},
             {NULL, NULL}};
