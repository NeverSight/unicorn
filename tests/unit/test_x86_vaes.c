/* Original VAES regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* VAES applies an AES round to every 128-bit lane: the 256-bit VEX forms
 * as recorded on hardware, and the EVEX forms lane by lane as legacy AES
 * does. Models without VAES keep raising #UD for the wide forms. */
typedef struct {
    const char *Name;
    int Memory;
    uint64_t Ymm0[4], Ymm1[4], Source[4], Ymm0After[4];
    uint8_t Code[8];
    size_t Size;
} VaesCase;

#define UC_X86_VAES_GROUP(...) {__VA_ARGS__}
static const VaesCase Cases[] = {
#define UC_X86_VAES_CASE(Name, Memory, Ymm0, Ymm1, Source, Ymm0After, ...)    \
    {#Name,                                                                   \
     Memory,                                                                  \
     UC_X86_VAES_GROUP Ymm0,                                                  \
     UC_X86_VAES_GROUP Ymm1,                                                  \
     UC_X86_VAES_GROUP Source,                                                \
     UC_X86_VAES_GROUP Ymm0After,                                             \
     {__VA_ARGS__},                                                           \
     sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_vaes.def"
#undef UC_X86_VAES_CASE
};

static const uint64_t Code = 0x1000, Data = 0x3000;

static uc_engine *open_model(int Model, const uint8_t *Bytes, size_t Size)
{
    uc_engine *UC = NULL;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_ctl_set_cpu_model(UC, Model));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, Size));
    return UC;
}

static void RecordedVex256(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const VaesCase *Case = &Cases[I];
        uc_engine *UC =
            open_model(UC_CPU_X86_ICELAKE_CLIENT, Case->Code, Case->Size);
        uint64_t Rbx = Data, Ymm0[4];

        TEST_CASE(Case->Name);
        OK(uc_reg_write(UC, UC_X86_REG_YMM0, Case->Ymm0));
        OK(uc_reg_write(UC, UC_X86_REG_YMM1, Case->Ymm1));
        OK(uc_reg_write(UC, UC_X86_REG_YMM2, Case->Source));
        OK(uc_mem_write(UC, Data, Case->Source, sizeof(Case->Source)));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_emu_start(UC, Code, Code + Case->Size, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_YMM0, Ymm0));
        TEST_CHECK(memcmp(Ymm0, Case->Ymm0After, sizeof(Ymm0)) == 0);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

/* Each lane of an EVEX VAES result equals the legacy round on that lane,
 * at every vector length; write masks are not encodable. */
static void EvexLanes(void)
{
    uint8_t Z1[64], Z2[64];

    for (int I = 0; I < 64; I++) {
        Z1[I] = (uint8_t)(I * 37 + 11);
        Z2[I] = (uint8_t)(I * 101 + 7);
    }
    for (int Op = 0xdc; Op <= 0xdf; Op++) {
        for (int Length = 0; Length < 3; Length++) {
            /* vaes* {x,y,z}mm0, {x,y,z}mm1, {x,y,z}mm2 */
            const uint8_t Evex[] = {0x62, 0xf2, 0x75,
                                    (uint8_t)(0x08 | (Length << 5)),
                                    (uint8_t)Op, 0xc2};
            uc_engine *UC = open_model(UC_CPU_X86_ICELAKE_SERVER, Evex,
                                       sizeof(Evex));
            uint8_t Wide[64];

            OK(uc_reg_write(UC, UC_X86_REG_ZMM1, Z1));
            OK(uc_reg_write(UC, UC_X86_REG_ZMM2, Z2));
            OK(uc_emu_start(UC, Code, Code + sizeof(Evex), 0, 0));
            OK(uc_reg_read(UC, UC_X86_REG_ZMM0, Wide));
            OK(uc_close(UC));
            for (int Lane = 0; Lane < 4; Lane++) {
                const uint8_t Legacy[] = {0x66, 0x0f, 0x38, (uint8_t)Op, 0xc2};
                uint8_t A[64] = {0}, B[64] = {0}, Round[64];

                memcpy(A, Z1 + 16 * Lane, 16);
                memcpy(B, Z2 + 16 * Lane, 16);
                UC = open_model(UC_CPU_X86_ICELAKE_SERVER, Legacy,
                                sizeof(Legacy));
                OK(uc_reg_write(UC, UC_X86_REG_XMM0, A));
                OK(uc_reg_write(UC, UC_X86_REG_XMM2, B));
                OK(uc_emu_start(UC, Code, Code + sizeof(Legacy), 0, 0));
                OK(uc_reg_read(UC, UC_X86_REG_XMM0, Round));
                OK(uc_close(UC));
                if (Lane < (1 << Length)) {
                    TEST_CHECK(memcmp(Round, Wide + 16 * Lane, 16) == 0);
                    TEST_MSG("opcode %x length %d lane %d", Op, Length, Lane);
                } else {
                    static const uint8_t Zero[16];

                    TEST_CHECK(memcmp(Zero, Wide + 16 * Lane, 16) == 0);
                    TEST_MSG("opcode %x length %d lane %d not zeroed", Op,
                             Length, Lane);
                }
            }
        }
    }
    {
        /* vaesenc zmm0{k1}, zmm1, zmm2 */
        const uint8_t Masked[] = {0x62, 0xf2, 0x75, 0x49, 0xdc, 0xc2};
        uc_engine *UC = open_model(UC_CPU_X86_ICELAKE_SERVER, Masked,
                                   sizeof(Masked));

        uc_assert_err(UC_ERR_INSN_INVALID,
                      uc_emu_start(UC, Code, Code + sizeof(Masked), 0, 0));
        OK(uc_close(UC));
    }
}

/* Haswell has AES and AVX but not VAES: the 128-bit form runs, the
 * 256-bit one raises #UD. */
static void HaswellKeepsWideFormsOut(void)
{
    const uint8_t Narrow[] = {0xc4, 0xe2, 0x79, 0xdc, 0xc1};
    const uint8_t Wide[] = {0xc4, 0xe2, 0x7d, 0xdc, 0xc1};
    uc_engine *UC = open_model(UC_CPU_X86_HASWELL, Narrow, sizeof(Narrow));

    OK(uc_emu_start(UC, Code, Code + sizeof(Narrow), 0, 0));
    OK(uc_close(UC));
    UC = open_model(UC_CPU_X86_HASWELL, Wide, sizeof(Wide));
    uc_assert_err(UC_ERR_INSN_INVALID,
                  uc_emu_start(UC, Code, Code + sizeof(Wide), 0, 0));
    OK(uc_close(UC));
}

TEST_LIST = {{"RecordedVex256", RecordedVex256},
             {"EvexLanes", EvexLanes},
             {"HaswellKeepsWideFormsOut", HaswellKeepsWideFormsOut},
             {NULL, NULL}};
