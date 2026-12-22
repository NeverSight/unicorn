/* Original direct-store regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* Legacy MOVDIRI (NP 0F 38 F9) and MOVDIR64B (66 0F 38 F8) on a model that
 * enumerates them, as both core types of an Intel Core i9-13900H run them:
 * MOVDIRI stores a doubleword or, with REX.W, a quadword at any alignment;
 * MOVDIR64B copies 64 bytes to ES:reg, which must be 64-byte aligned. The
 * register forms, LOCK and a 66 prefix on MOVDIRI raise #UD. */
static const uint64_t Code = 0x1000, Data = 0x10000;

typedef struct {
    int Count;
    uint32_t Vector;
} Interrupts;

static void on_interrupt(uc_engine *UC, uint32_t Vector, void *Seen)
{
    ((Interrupts *)Seen)->Count++;
    ((Interrupts *)Seen)->Vector = Vector;
    OK(uc_emu_stop(UC));
}

static void fill(uint8_t Memory[0x2000])
{
    for (size_t I = 0; I < 0x2000; I++) {
        Memory[I] = (uint8_t)(I * 7 + 3);
    }
}

/* Runs the bytes with the data pages filled, RBX at Data + 0x1000 and RDI
 * at Data + 0x100, and returns the run's error, the pages and interrupts. */
static uc_err run(int Model, const uint8_t *Bytes, size_t Size,
                  uint8_t Memory[0x2000], Interrupts *Seen)
{
    uc_engine *UC = NULL;
    uc_hook Hook;
    uint64_t Rbx = Data + 0x1000, Rdi = Data + 0x100;
    uint64_t Rcx = UINT64_C(0x1122334455667788);
    uc_err Err;

    fill(Memory);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    if (Model >= 0) {
        OK(uc_ctl_set_cpu_model(UC, Model));
    }
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, Size));
    OK(uc_mem_write(UC, Data, Memory, 0x2000));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
    OK(uc_reg_write(UC, UC_X86_REG_RCX, &Rcx));
    OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, on_interrupt, Seen, 1, 0));
    Err = uc_emu_start(UC, Code, Code + Size, 0, 0);
    OK(uc_mem_read(UC, Data, Memory, 0x2000));
    OK(uc_close(UC));
    return Err;
}

static void DirectStores(void)
{
    static const uint8_t Movdiri[] = {0x0f, 0x38, 0xf9, 0x0b};
    static const uint8_t MovdiriQuadMisaligned[] = {0x48, 0x0f, 0x38,
                                                    0xf9, 0x4b, 0x01};
    static const uint8_t Movdir64b[] = {0x66, 0x0f, 0x38, 0xf8, 0x3b};
    uint8_t Before[0x2000], After[0x2000];
    Interrupts Seen = {0};
    const uint32_t Ecx = 0x55667788;
    const uint64_t Rcx = UINT64_C(0x1122334455667788);

    OK(run(UC_CPU_X86_APX, Movdiri, sizeof(Movdiri), After, &Seen));
    fill(Before);
    memcpy(Before + 0x1000, &Ecx, 4);
    TEST_CHECK(Seen.Count == 0 && memcmp(Before, After, sizeof(After)) == 0);

    OK(run(UC_CPU_X86_APX, MovdiriQuadMisaligned,
           sizeof(MovdiriQuadMisaligned), After, &Seen));
    fill(Before);
    memcpy(Before + 0x1001, &Rcx, 8);
    TEST_CHECK(Seen.Count == 0 && memcmp(Before, After, sizeof(After)) == 0);

    OK(run(UC_CPU_X86_APX, Movdir64b, sizeof(Movdir64b), After, &Seen));
    fill(Before);
    memcpy(Before + 0x100, Before + 0x1000, 64);
    TEST_CHECK(Seen.Count == 0 && memcmp(Before, After, sizeof(After)) == 0);
}

static void Movdir64bChecksDestination(void)
{
    /* mov rdi, Data + 0x108; movdir64b rdi, [rbx] */
    static const uint8_t Misaligned[] = {0x48, 0xc7, 0xc7, 0x08, 0x01,
                                         0x01, 0x00, 0x66, 0x0f, 0x38,
                                         0xf8, 0x3b};
    /* mov rdi, -1 << 32 | (Data + 0x140); movdir64b edi, [rbx] */
    static const uint8_t AddressSize[] = {
        0x48, 0xbf, 0x40, 0x01, 0x01, 0x00, 0xff, 0xff, 0xff, 0xff,
        0x67, 0x66, 0x0f, 0x38, 0xf8, 0x3b};
    uint8_t Before[0x2000], After[0x2000];
    Interrupts Seen = {0};

    fill(Before);
    run(UC_CPU_X86_APX, Misaligned, sizeof(Misaligned), After, &Seen);
    TEST_CHECK(Seen.Count == 1 && Seen.Vector == 13);
    TEST_CHECK(memcmp(Before, After, sizeof(After)) == 0);

    Seen.Count = 0;
    OK(run(UC_CPU_X86_APX, AddressSize, sizeof(AddressSize), After, &Seen));
    memcpy(Before + 0x140, Before + 0x1000, 64);
    TEST_CHECK(Seen.Count == 0 && memcmp(Before, After, sizeof(After)) == 0);
}

/* 16-bit code: MOVDIRI has no 16-bit form and stores ECX whole, as both
 * core types do in a 16-bit code segment. */
static void RealModeMovdiri(void)
{
    /* movdiri [bx], ecx */
    static const uint8_t Movdiri[] = {0x0f, 0x38, 0xf9, 0x0f};
    uint8_t Before[0x2000], After[0x2000];
    uc_engine *UC = NULL;
    const uint16_t Ds = Data >> 4, Bx = 0x100;
    const uint32_t Ecx = 0x11223344;

    fill(Before);
    OK(uc_open(UC_ARCH_X86, UC_MODE_16, &UC));
    OK(uc_ctl_set_cpu_model(UC, UC_CPU_X86_APX));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Movdiri, sizeof(Movdiri)));
    OK(uc_mem_write(UC, Data, Before, sizeof(Before)));
    OK(uc_reg_write(UC, UC_X86_REG_DS, &Ds));
    OK(uc_reg_write(UC, UC_X86_REG_BX, &Bx));
    OK(uc_reg_write(UC, UC_X86_REG_ECX, &Ecx));
    OK(uc_emu_start(UC, Code, Code + sizeof(Movdiri), 0, 0));
    OK(uc_mem_read(UC, Data, After, sizeof(After)));
    OK(uc_close(UC));
    memcpy(Before + Bx, &Ecx, 4);
    TEST_CHECK(memcmp(Before, After, sizeof(After)) == 0);
}

static void InvalidForms(void)
{
    static const uint8_t Forms[][6] = {
        {4, 0x0f, 0x38, 0xf9, 0xcb},       /* MOVDIRI register */
        {5, 0xf0, 0x0f, 0x38, 0xf9, 0x0b}, /* LOCK MOVDIRI */
        {5, 0x66, 0x0f, 0x38, 0xf9, 0x0b}, /* 66 MOVDIRI */
        {5, 0x66, 0x0f, 0x38, 0xf8, 0xfb}, /* MOVDIR64B register */
    };
    uint8_t Memory[0x2000];
    Interrupts Seen = {0};

    for (size_t I = 0; I < sizeof(Forms) / sizeof(Forms[0]); I++) {
        uc_assert_err(UC_ERR_INSN_INVALID,
                      run(UC_CPU_X86_APX, Forms[I] + 1, Forms[I][0], Memory,
                          &Seen));
    }
    /* The default Haswell model enumerates neither instruction. */
    uc_assert_err(UC_ERR_INSN_INVALID,
                  run(-1, (const uint8_t *)"\x0f\x38\xf9\x0b", 4, Memory,
                      &Seen));
    uc_assert_err(UC_ERR_INSN_INVALID,
                  run(-1, (const uint8_t *)"\x66\x0f\x38\xf8\x3b", 5, Memory,
                      &Seen));
}

TEST_LIST = {{"DirectStores", DirectStores},
             {"RealModeMovdiri", RealModeMovdiri},
             {"Movdir64bChecksDestination", Movdir64bChecksDestination},
             {"InvalidForms", InvalidForms},
             {NULL, NULL}};
