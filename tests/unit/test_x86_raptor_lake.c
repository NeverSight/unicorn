/* Original Raptor Lake model regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* UC_CPU_X86_RAPTORLAKE reports what a 13th-generation Core client does:
 * AVX2, AVX-VNNI, SHA, GFNI, VAES, VPCLMULQDQ and MOVDIR*, without AVX-512
 * or TSX. Software finds CPUID leaf 7's sub-leaf 1 through the sub-leaf
 * count, which every model with sub-leaf 1 features must report. */
static const uint64_t Code = 0x1000, Data = 0x10000;

static uc_engine *open_model(int Model)
{
    uc_engine *UC = NULL;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_ctl_set_cpu_model(UC, Model));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    return UC;
}

static void cpuid(uc_engine *UC, uint32_t Leaf, uint32_t Sub, uint32_t R[4])
{
    static const uint8_t Insn[] = {0x0f, 0xa2};
    uint64_t Rax = Leaf, Rcx = Sub, Rbx = 0, Rdx = 0;

    OK(uc_mem_write(UC, Code, Insn, sizeof(Insn)));
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &Rax));
    OK(uc_reg_write(UC, UC_X86_REG_RCX, &Rcx));
    OK(uc_emu_start(UC, Code, Code + sizeof(Insn), 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RAX, &Rax));
    OK(uc_reg_read(UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_reg_read(UC, UC_X86_REG_RCX, &Rcx));
    OK(uc_reg_read(UC, UC_X86_REG_RDX, &Rdx));
    R[0] = (uint32_t)Rax;
    R[1] = (uint32_t)Rbx;
    R[2] = (uint32_t)Rcx;
    R[3] = (uint32_t)Rdx;
}

static void ReportsTheClient(void)
{
    uc_engine *UC = open_model(UC_CPU_X86_RAPTORLAKE);
    uint32_t R[4];

    cpuid(UC, 1, 0, R);
    TEST_CHECK(R[0] == 0x000b06a2); /* family 6, model 0xba, stepping 2 */
    cpuid(UC, 7, 0, R);
    TEST_CHECK(R[0] == 1);
    TEST_CHECK((R[1] & (1u << 5)) && (R[1] & (1u << 29))); /* AVX2, SHA */
    TEST_CHECK((R[1] & (1u << 23)) && (R[1] & (1u << 24))); /* CLFLUSHOPT, CLWB */
    TEST_CHECK(!(R[1] & (1u << 16)) && !(R[1] & (1u << 4)) &&
               !(R[1] & (1u << 11))); /* no AVX512F, HLE or RTM */
    TEST_CHECK((R[2] & (7u << 8)) == (7u << 8)); /* GFNI, VAES, VPCLMULQDQ */
    TEST_CHECK((R[2] & (3u << 27)) == (3u << 27)); /* MOVDIRI, MOVDIR64B */
    cpuid(UC, 7, 1, R);
    TEST_CHECK(R[0] & (1u << 4)); /* AVX-VNNI */
    cpuid(UC, 0xd, 0, R);
    TEST_CHECK((R[0] & 0x2e7) == 0x207); /* x87, SSE, AVX, PKRU */
    OK(uc_close(UC));

    UC = open_model(UC_CPU_X86_APX);
    cpuid(UC, 7, 0, R);
    TEST_CHECK(R[0] >= 1);
    OK(uc_close(UC));
}

static void RunsItsInstructions(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[8];
        size_t Size;
        uc_err Error;
    } Cases[] = {
        {"sha1rnds4 xmm1, xmm2, 0", {0x0f, 0x3a, 0xcc, 0xca, 0x00}, 5,
         UC_ERR_OK},
        {"vgf2p8mulb ymm1, ymm2, ymm3", {0xc4, 0xe2, 0x6d, 0xcf, 0xcb}, 5,
         UC_ERR_OK},
        {"vaesenc ymm1, ymm2, ymm3", {0xc4, 0xe2, 0x6d, 0xdc, 0xcb}, 5,
         UC_ERR_OK},
        {"vpclmulqdq ymm1, ymm2, ymm3, 0x11",
         {0xc4, 0xe3, 0x6d, 0x44, 0xcb, 0x11}, 6, UC_ERR_OK},
        {"vpdpbusd ymm1, ymm2, ymm3", {0xc4, 0xe2, 0x6d, 0x50, 0xcb}, 5,
         UC_ERR_OK},
        {"movdiri [rbx], eax", {0x0f, 0x38, 0xf9, 0x03}, 4, UC_ERR_OK},
        /* vpaddd zmm1, zmm2, zmm3: AVX-512 is not there. */
        {"vpaddd zmm1, zmm2, zmm3", {0x62, 0xf1, 0x6d, 0x48, 0xfe, 0xcb}, 6,
         UC_ERR_INSN_INVALID},
    };

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
        uc_engine *UC = open_model(UC_CPU_X86_RAPTORLAKE);
        uint64_t Rbx = Data;

        TEST_CASE(Cases[I].Name);
        OK(uc_mem_write(UC, Code, Cases[I].Bytes, Cases[I].Size));
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
        uc_assert_err(Cases[I].Error, uc_emu_start(UC, Code,
                                                   Code + Cases[I].Size, 0,
                                                   0));
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"ReportsTheClient", ReportsTheClient},
             {"RunsItsInstructions", RunsItsInstructions},
             {NULL, NULL}};
