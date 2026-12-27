/* The width of memory operands, NeverD contributors, 2026-12-27. Licensed
 * under the same terms as the Unicorn unit tests. */

/* An instruction reads as many bytes as the processor does: no hook is told
 * of others, and an operand may be the last bytes that are mapped. The widths
 * were recorded on an Intel Core i9-13900H, as the least distance to the end
 * of the mapped memory at which the instruction does not fault. */
#include "unicorn_test.h"

#define LENGTH(array) (sizeof(array) / sizeof(*(array)))

enum { Code = 0x10000, Data = 0x20000, Page = 0x1000, Once = 1, Often = 100 };

typedef struct {
    const char *Name;
    uint8_t Width;
    uint8_t Size;
    uint8_t Bytes[6]; /* with the operand at RDI */
} Operand;

static const Operand Operands[] = {
    {"movsxd r16, m16", 2, 3, {0x66, 0x63, 0x07}},
    {"movsxd r32, m32", 4, 2, {0x63, 0x07}},
    {"movsxd r64, m32", 4, 3, {0x48, 0x63, 0x07}},
    {"punpcklbw mm, m32", 4, 3, {0x0f, 0x60, 0x07}},
    {"punpcklwd mm, m32", 4, 3, {0x0f, 0x61, 0x07}},
    {"punpckldq mm, m32", 4, 3, {0x0f, 0x62, 0x07}},
    {"punpckhbw mm, m64", 8, 3, {0x0f, 0x68, 0x07}},
    {"punpckhdq mm, m64", 8, 3, {0x0f, 0x6a, 0x07}},
    {"cvtps2pd xmm, m64", 8, 3, {0x0f, 0x5a, 0x07}},
    {"vcvtps2pd xmm, m64", 8, 4, {0xc5, 0xf8, 0x5a, 0x07}},
    {"vcvtps2pd ymm, m128", 16, 4, {0xc5, 0xfc, 0x5a, 0x07}},
    {"vcvtpd2ps xmm, m256", 32, 4, {0xc5, 0xfd, 0x5a, 0x07}},
    {"cvtdq2pd xmm, m64", 8, 4, {0xf3, 0x0f, 0xe6, 0x07}},
    {"vcvtdq2pd xmm, m64", 8, 4, {0xc5, 0xfa, 0xe6, 0x07}},
    {"vcvtdq2pd ymm, m128", 16, 4, {0xc5, 0xfe, 0xe6, 0x07}},
    {"vcvttpd2dq xmm, m256", 32, 4, {0xc5, 0xfd, 0xe6, 0x07}},
    {"vcvtph2ps xmm, m64", 8, 5, {0xc4, 0xe2, 0x79, 0x13, 0x07}},
    {"vcvtph2ps ymm, m128", 16, 5, {0xc4, 0xe2, 0x7d, 0x13, 0x07}},
    {"pmovsxbw xmm, m64", 8, 5, {0x66, 0x0f, 0x38, 0x20, 0x07}},
    {"vpmovsxbw ymm, m128", 16, 5, {0xc4, 0xe2, 0x7d, 0x20, 0x07}},
    {"pmovsxbd xmm, m32", 4, 5, {0x66, 0x0f, 0x38, 0x21, 0x07}},
    {"vpmovsxbd ymm, m64", 8, 5, {0xc4, 0xe2, 0x7d, 0x21, 0x07}},
    {"pmovsxbq xmm, m16", 2, 5, {0x66, 0x0f, 0x38, 0x22, 0x07}},
    {"vpmovsxbq ymm, m32", 4, 5, {0xc4, 0xe2, 0x7d, 0x22, 0x07}},
    {"pmovsxwd xmm, m64", 8, 5, {0x66, 0x0f, 0x38, 0x23, 0x07}},
    {"vpmovsxwd ymm, m128", 16, 5, {0xc4, 0xe2, 0x7d, 0x23, 0x07}},
    {"pmovsxwq xmm, m32", 4, 5, {0x66, 0x0f, 0x38, 0x24, 0x07}},
    {"vpmovsxwq ymm, m64", 8, 5, {0xc4, 0xe2, 0x7d, 0x24, 0x07}},
    {"pmovsxdq xmm, m64", 8, 5, {0x66, 0x0f, 0x38, 0x25, 0x07}},
    {"vpmovsxdq ymm, m128", 16, 5, {0xc4, 0xe2, 0x7d, 0x25, 0x07}},
    {"pmovzxbw xmm, m64", 8, 5, {0x66, 0x0f, 0x38, 0x30, 0x07}},
    {"vpmovzxbw ymm, m128", 16, 5, {0xc4, 0xe2, 0x7d, 0x30, 0x07}},
    {"pmovzxbd xmm, m32", 4, 5, {0x66, 0x0f, 0x38, 0x31, 0x07}},
    {"vpmovzxbd ymm, m64", 8, 5, {0xc4, 0xe2, 0x7d, 0x31, 0x07}},
    {"pmovzxbq xmm, m16", 2, 5, {0x66, 0x0f, 0x38, 0x32, 0x07}},
    {"vpmovzxbq ymm, m32", 4, 5, {0xc4, 0xe2, 0x7d, 0x32, 0x07}},
    {"pmovzxwd xmm, m64", 8, 5, {0x66, 0x0f, 0x38, 0x33, 0x07}},
    {"vpmovzxwd ymm, m128", 16, 5, {0xc4, 0xe2, 0x7d, 0x33, 0x07}},
    {"pmovzxwq xmm, m32", 4, 5, {0x66, 0x0f, 0x38, 0x34, 0x07}},
    {"vpmovzxwq ymm, m64", 8, 5, {0xc4, 0xe2, 0x7d, 0x34, 0x07}},
    {"pmovzxdq xmm, m64", 8, 5, {0x66, 0x0f, 0x38, 0x35, 0x07}},
    {"vpmovzxdq ymm, m128", 16, 5, {0xc4, 0xe2, 0x7d, 0x35, 0x07}},
    {"vbroadcastss ymm, m32", 4, 5, {0xc4, 0xe2, 0x7d, 0x18, 0x07}},
    {"vbroadcastsd ymm, m64", 8, 5, {0xc4, 0xe2, 0x7d, 0x19, 0x07}},
    {"vbroadcastf128 ymm, m128", 16, 5, {0xc4, 0xe2, 0x7d, 0x1a, 0x07}},
    {"vpbroadcastb xmm, m8", 1, 5, {0xc4, 0xe2, 0x79, 0x78, 0x07}},
    {"vpbroadcastw ymm, m16", 2, 5, {0xc4, 0xe2, 0x7d, 0x79, 0x07}},
    {"movddup xmm, m64", 8, 4, {0xf2, 0x0f, 0x12, 0x07}},
    {"vmovddup ymm, m256", 32, 4, {0xc5, 0xff, 0x12, 0x07}},
    {"vpsllw ymm, ymm, m128", 16, 4, {0xc5, 0xf5, 0xf1, 0x07}},
    {"insertps xmm, m32, 0", 4, 6, {0x66, 0x0f, 0x3a, 0x21, 0x07, 0x00}},
    {"pinsrw xmm, m16, 0", 2, 5, {0x66, 0x0f, 0xc4, 0x07, 0x00}},
    {"addss xmm, m32", 4, 4, {0xf3, 0x0f, 0x58, 0x07}},
    {"cvttsd2si r32, m64", 8, 4, {0xf2, 0x0f, 0x2c, 0x07}},
};

static void on_read(uc_engine *UC, uc_mem_type Type, uint64_t Address, int Size,
                    int64_t Value, void *Told)
{
    *(int *)Told += Size;
}

/* Runs the operand TURNS times with its first byte at ADDRESS. */
static uc_err run_operand(uc_engine *UC, const Operand *O, uint64_t Address,
                          uint32_t Turns)
{
    static const uint8_t Again[] = {0xff, 0xc9, 0x75}; /* dec ecx; jnz */
    uint8_t Bytes[sizeof(O->Bytes) + sizeof(Again) + 1];
    size_t Size = O->Size;

    memcpy(Bytes, O->Bytes, Size);
    memcpy(Bytes + Size, Again, sizeof(Again));
    Size += sizeof(Again);
    Bytes[Size] = (uint8_t)-(int)(Size + 1);
    Size++;
    OK(uc_mem_write(UC, Code, Bytes, Size));
    OK(uc_reg_write(UC, UC_X86_REG_RDI, &Address));
    OK(uc_reg_write(UC, UC_X86_REG_ECX, &Turns));
    return uc_emu_start(UC, Code, Code + Size, 0, 0);
}

static void run_operands(uint32_t Turns)
{
    for (size_t I = 0; I < LENGTH(Operands); I++) {
        const Operand *O = &Operands[I];
        const uint64_t Last = Data + Page - O->Width;
        uc_engine *UC;
        uc_hook Hook;
        int Told = 0;

        TEST_CASE(O->Name);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, Page, UC_PROT_READ));
        uc_assert_err(UC_ERR_OK, run_operand(UC, O, Last, Turns));
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      run_operand(UC, O, Last + 1, Turns));
        OK(uc_hook_add(UC, &Hook, UC_HOOK_MEM_READ, (void *)on_read, &Told, 1,
                       0));
        uc_assert_err(UC_ERR_OK, run_operand(UC, O, Last, Turns));
        TEST_CHECK(Told == (int)(O->Width * Turns));
        TEST_MSG("%d bytes, not %d in each of %d", Told, O->Width, Turns);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

static void test_x86_operand_sizes(void)
{
    run_operands(Once);
}

static void test_x86_operand_sizes_in_loop(void)
{
    run_operands(Often);
}

TEST_LIST = {{"test_x86_operand_sizes", test_x86_operand_sizes},
             {"test_x86_operand_sizes_in_loop", test_x86_operand_sizes_in_loop},
             {NULL, NULL}};
