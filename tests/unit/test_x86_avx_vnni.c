/* Modified by NeverD contributors, 2026-12-31:
 * write the source qwords in guest order. */
/* Original AVX-VNNI regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

/* The VEX forms of VPDPBUSD, VPDPBUSDS, VPDPWSSD and VPDPWSSDS, as recorded
 * on hardware, under a model that enumerates AVX-VNNI. Models without it
 * raise #UD for them. */
typedef struct {
    const char *Name;
    int Memory;
    uint64_t Ymm1[4], Ymm2[4], Source[4], Ymm1After[4];
    uint8_t Code[8];
    size_t Size;
} VnniCase;

#define UC_X86_VNNI_GROUP(...) {__VA_ARGS__}
static const VnniCase Cases[] = {
#define UC_X86_VNNI_CASE(Name, Memory, Ymm1, Ymm2, Source, Ymm1After, ...)    \
    {#Name,                                                                   \
     Memory,                                                                  \
     UC_X86_VNNI_GROUP Ymm1,                                                  \
     UC_X86_VNNI_GROUP Ymm2,                                                  \
     UC_X86_VNNI_GROUP Source,                                                \
     UC_X86_VNNI_GROUP Ymm1After,                                             \
     {__VA_ARGS__},                                                           \
     sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_avx_vnni.def"
#undef UC_X86_VNNI_CASE
};

static const uint64_t Code = 0x1000, Data = 0x3000;

static uc_engine *open_model(int Model, const uint8_t *Bytes, size_t Size)
{
    uc_engine *UC = NULL;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    if (Model >= 0) {
        OK(uc_ctl_set_cpu_model(UC, Model));
    }
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, Size));
    return UC;
}

static void Recorded(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const VnniCase *Case = &Cases[I];
        uc_engine *UC = open_model(UC_CPU_X86_APX, Case->Code, Case->Size);
        uint64_t Rbx = Data, Ymm1[4];

        TEST_CASE(Case->Name);
        OK(uc_reg_write(UC, UC_X86_REG_YMM1, Case->Ymm1));
        OK(uc_reg_write(UC, UC_X86_REG_YMM2, Case->Ymm2));
        OK(uc_reg_write(UC, UC_X86_REG_YMM3, Case->Source));
        OK(WRITE_VALUES(UC, Data, Case->Source, sizeof(Case->Source)));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        OK(uc_emu_start(UC, Code, Code + Case->Size, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_YMM1, Ymm1));
        TEST_CHECK(memcmp(Ymm1, Case->Ymm1After, sizeof(Ymm1)) == 0);
        TEST_MSG("ymm1 %016llx %016llx %016llx %016llx",
                 (unsigned long long)Ymm1[0], (unsigned long long)Ymm1[1],
                 (unsigned long long)Ymm1[2], (unsigned long long)Ymm1[3]);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

static void UndefinedWithoutTheFeature(void)
{
    /* vpdpbusd ymm1, ymm2, ymm3 under the default model, then W1, which
     * the encoding reserves, under one with AVX-VNNI. */
    static const uint8_t Vnni[] = {0xc4, 0xe2, 0x6d, 0x50, 0xcb};
    static const uint8_t VnniW1[] = {0xc4, 0xe2, 0xed, 0x50, 0xcb};
    uc_engine *UC = open_model(-1, Vnni, sizeof(Vnni));

    uc_assert_err(UC_ERR_INSN_INVALID,
                  uc_emu_start(UC, Code, Code + sizeof(Vnni), 0, 0));
    OK(uc_close(UC));
    UC = open_model(UC_CPU_X86_APX, VnniW1, sizeof(VnniW1));
    uc_assert_err(UC_ERR_INSN_INVALID,
                  uc_emu_start(UC, Code, Code + sizeof(VnniW1), 0, 0));
    OK(uc_close(UC));
}

TEST_LIST = {{"Recorded", Recorded},
             {"UndefinedWithoutTheFeature", UndefinedWithoutTheFeature},
             {NULL, NULL}};
