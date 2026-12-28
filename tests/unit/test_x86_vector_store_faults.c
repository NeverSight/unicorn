/* Original unaligned vector store fault regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* As both core types of an Intel Core i9-13900H show, an unaligned 16- or
 * 32-byte store that faults on the next page writes nothing, however much of
 * the operand lies on the mapped page, and the fault is on the first byte of
 * that page. A MOV to the mapped page runs first, so that the vector store
 * finds the page in the TLB and takes the inline path. No write is reported
 * to the write hooks for a store that faults. */
static const uint64_t Code = 0x1000, Data = 0x10000;

static const struct {
    const char *Name;
    uint8_t Bytes[6];
    size_t Size;
    size_t Width;
} Stores[] = {
    {"movups [rdi], xmm1", {0x0f, 0x11, 0x0f}, 3, 16},
    {"movdqu [rdi], xmm1", {0xf3, 0x0f, 0x7f, 0x0f}, 4, 16},
    {"vmovdqu [rdi], xmm1", {0xc5, 0xfa, 0x7f, 0x0f}, 4, 16},
    {"vmovdqu [rdi], ymm1", {0xc5, 0xfe, 0x7f, 0x0f}, 4, 32},
    {"vmovupd [rdi], ymm1", {0xc5, 0xfd, 0x11, 0x0f}, 4, 32},
    {"vcvtps2ph [rdi], ymm1, 0", {0xc4, 0xe3, 0x7d, 0x1d, 0x0f, 0x00}, 6, 16},
};

struct Watch {
    uint64_t Fault;
    uint64_t Writes;
    bool Map;
};

static bool on_unmapped(uc_engine *uc, uc_mem_type type, uint64_t address,
                        int size, int64_t value, void *user_data)
{
    struct Watch *W = user_data;

    if (W->Fault == 0) {
        W->Fault = address;
    }
    if (W->Map) {
        OK(uc_mem_map(uc, address & ~UINT64_C(0xfff), 0x1000,
                      UC_PROT_READ | UC_PROT_WRITE));
        return true;
    }
    return false;
}

static void on_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    struct Watch *W = user_data;

    if (address >= Data + 0x200) {
        W->Writes++;
    }
}

/* Run each store with Mapped bytes of the operand on the data page and the
 * rest on the next page, which is missing (Next == 0), read-only or mapped
 * by the hook. */
/* What the store writes when every byte of its operand is mapped. */
static void expected_bytes(size_t I, const uint8_t *Value, uint8_t *Expected)
{
    uc_engine *UC = NULL;
    uint64_t Rdi = Data + 0x400;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Stores[I].Bytes, Stores[I].Size));
    OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
    OK(uc_reg_write(UC, UC_X86_REG_YMM1, Value));
    OK(uc_emu_start(UC, Code, Code + Stores[I].Size, 0, 0));
    OK(uc_mem_read(UC, Rdi, Expected, Stores[I].Width));
    OK(uc_close(UC));
}

static void run_stores(uint32_t Next, bool Hooked, bool Lazy)
{
    uint8_t Value[32], Expected[32];

    for (size_t I = 0; I < 32; I++) {
        Value[I] = (uint8_t)(0x40 + I);
    }
    for (size_t I = 0; I < sizeof(Stores) / sizeof(Stores[0]); I++) {
        TEST_CASE(Stores[I].Name);
        expected_bytes(I, Value, Expected);
        for (size_t Mapped = 1; Mapped < Stores[I].Width; Mapped++) {
            uc_engine *UC = NULL;
            uc_hook Unmapped, Write;
            struct Watch W = {0, 0, Lazy};
            uint64_t Rdi = Data + 0x1000 - Mapped, Rbx = Data + 0x100;
            uint8_t Code_[16] = {0x89, 0x03}; /* mov [rbx], eax */
            uint8_t Page[0x1000], Now[0x1000], Second[32];
            uc_err Err;

            memcpy(Code_ + 2, Stores[I].Bytes, Stores[I].Size);
            memset(Page, 0xee, sizeof(Page));
            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
            OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
            OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
            if (Next) {
                OK(uc_mem_map(UC, Data + 0x1000, 0x1000, Next));
            }
            OK(uc_mem_write(UC, Code, Code_, 2 + Stores[I].Size));
            OK(uc_mem_write(UC, Data, Page, sizeof(Page)));
            OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
            OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
            OK(uc_reg_write(UC, UC_X86_REG_YMM1, Value));
            OK(uc_hook_add(UC, &Unmapped,
                           UC_HOOK_MEM_WRITE_UNMAPPED | UC_HOOK_MEM_WRITE_PROT,
                           on_unmapped, &W, 1, 0));
            if (Hooked) {
                OK(uc_hook_add(UC, &Write, UC_HOOK_MEM_WRITE, on_write, &W,
                               Data, Data + 0xfff));
            }
            Err = uc_emu_start(UC, Code, Code + 2 + Stores[I].Size, 0, 0);
            OK(uc_mem_read(UC, Data, Now, sizeof(Now)));
            if (Lazy) {
                /* The hook maps the page, and the whole operand lands. */
                OK(Err);
                OK(uc_mem_read(UC, Data + 0x1000, Second, sizeof(Second)));
                TEST_CHECK(memcmp(Now + 0x1000 - Mapped, Expected, Mapped) ==
                           0);
                TEST_CHECK(memcmp(Second, Expected + Mapped,
                                  Stores[I].Width - Mapped) == 0);
            } else {
                TEST_CHECK(Err == (Next ? UC_ERR_WRITE_PROT
                                        : UC_ERR_WRITE_UNMAPPED));
                TEST_CHECK(memcmp(Now + 0x200, Page + 0x200,
                                  sizeof(Now) - 0x200) == 0);
                TEST_CHECK(W.Fault == Data + 0x1000);
                TEST_CHECK(W.Writes == 0);
            }
            TEST_MSG("%u bytes on the data page: error %u, fault %llx, "
                     "%llu writes reported, last byte %02x",
                     (unsigned)Mapped, Err, (unsigned long long)W.Fault,
                     (unsigned long long)W.Writes, Now[0xfff]);
            OK(uc_close(UC));
        }
    }
    TEST_CASE(NULL);
}

static void StoresToMissingPage(void) { run_stores(0, false, false); }

static void StoresToReadOnlyPage(void)
{
    run_stores(UC_PROT_READ, false, false);
}

static void StoresWithWriteHook(void) { run_stores(0, true, false); }

static void StoresToLazyPage(void) { run_stores(0, false, true); }

static void on_exception(uc_engine *UC, uint32_t Vector, void *Seen)
{
    *(uint32_t *)Seen = Vector;
    OK(uc_emu_stop(UC));
}

/* A VCVTPS2PH that cannot store leaves MXCSR as it was, as the manual says of
 * every fault and as the E-cores of an Intel Core i9-13900H do it (the P-cores
 * keep the flags); when the page is there, the same instruction raises them.
 * An exception that MXCSR does not mask is raised in front of the fault of the
 * store, as on the P-cores, and it is in MXCSR. */
static void ConversionsThatFaultKeepTheFlags(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[8];
        size_t Size, Width;
    } Forms[] = {
        {"vcvtps2ph [rdi], xmm1, 4", {0xc4, 0xe3, 0x79, 0x1d, 0x0f, 4}, 6, 8},
        {"vcvtps2ph [rdi], ymm1, 4", {0xc4, 0xe3, 0x7d, 0x1d, 0x0f, 4}, 6, 16},
        {"vcvtps2ph [rdi], zmm1, 4",
         {0x62, 0xf3, 0x7d, 0x48, 0x1d, 0x0f, 4},
         7,
         32},
    };
    static const struct {
        const char *Name;
        uint32_t Value, Raised;
    } Values[] = {
        {"exact", 0x3f800000, 0},
        {"inexact", 0x3dcccccd, 0x20},
        {"overflow", 0x7149f2ca, 0x28},
        {"underflow", 0x33012345, 0x30},
        {"a signaling NaN", 0x7f800001, 0x01},
    };

    for (size_t F = 0; F < sizeof(Forms) / sizeof(Forms[0]); F++) {
        for (size_t V = 0; V < sizeof(Values) / sizeof(Values[0]); V++) {
            /* Which flags are set before: none, all, the ones to come. */
            for (int Before = 0; Before < 3; Before++) {
                for (int Unmasked = 0; Unmasked < 2; Unmasked++) {
                    const uint32_t Flags = Before == 0   ? 0
                                           : Before == 1 ? 0x3f
                                                         : Values[V].Raised;
                    const uint32_t Old = Flags | (Unmasked ? 0 : 0x1f80);
                    const uint32_t New = Old | Values[V].Raised;
                    const bool Traps = Unmasked && Values[V].Raised;
                    const uint8_t Fill[32] = {0};
                    uint64_t Rdi = Data + 0x1000 - 4, Xcr0 = 0xe7;
                    struct Watch W = {0, 0, false};
                    uint32_t Vector = UINT32_MAX, Mxcsr = 0;
                    uint32_t Zmm[16];
                    uint8_t First[4], Zero[4] = {0};
                    uc_hook Unmapped, Exception;
                    uc_engine *UC = NULL;
                    uc_err Err;

                    TEST_CASE_("%s, %s, flags %x, unmasked %d", Forms[F].Name,
                               Values[V].Name, Flags, Unmasked);
                    for (int E = 0; E < 16; E++) {
                        Zmm[E] = Values[V].Value;
                    }
                    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
                    OK(uc_ctl_set_cpu_model(UC, UC_CPU_X86_ICELAKE_SERVER));
                    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
                    OK(uc_mem_map(UC, Data, 0x1000,
                                  UC_PROT_READ | UC_PROT_WRITE));
                    OK(uc_mem_write(UC, Code, Forms[F].Bytes, Forms[F].Size));
                    OK(uc_reg_write(UC, UC_X86_REG_XCR0, &Xcr0));
                    OK(uc_reg_write(UC, UC_X86_REG_ZMM1, Zmm));
                    OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
                    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Old));
                    OK(uc_hook_add(UC, &Unmapped, UC_HOOK_MEM_WRITE_UNMAPPED,
                                   on_unmapped, &W, 1, 0));
                    OK(uc_hook_add(UC, &Exception, UC_HOOK_INTR, on_exception,
                                   &Vector, 1, 0));
                    Err = uc_emu_start(UC, Code, Code + Forms[F].Size, 0, 0);
                    OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
                    TEST_CHECK(Err ==
                               (Traps ? UC_ERR_OK : UC_ERR_WRITE_UNMAPPED));
                    TEST_CHECK(Vector == (Traps ? 19 : UINT32_MAX));
                    TEST_CHECK(Mxcsr == (Traps ? New : Old));
                    TEST_MSG("without the page: error %d, vector %d, %x", Err,
                             (int)Vector, Mxcsr);
                    OK(uc_mem_read(UC, Data + 0xffc, First, sizeof(First)));
                    TEST_CHECK(memcmp(First, Zero, sizeof(First)) == 0);

                    /* and with the page */
                    OK(uc_mem_map(UC, Data + 0x1000, 0x1000,
                                  UC_PROT_READ | UC_PROT_WRITE));
                    OK(uc_mem_write(UC, Data + 0x1000, Fill, sizeof(Fill)));
                    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Old));
                    Vector = UINT32_MAX;
                    OK(uc_emu_start(UC, Code, Code + Forms[F].Size, 0, 0));
                    OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
                    TEST_CHECK(Vector == (Traps ? 19 : UINT32_MAX));
                    TEST_CHECK(Mxcsr == New);
                    TEST_MSG("with the page: vector %d, %x", (int)Vector,
                             Mxcsr);
                    OK(uc_mem_read(UC, Data + 0xffc, First, sizeof(First)));
                    TEST_CHECK(!memcmp(First, Zero, sizeof(First)) == Traps);
                    OK(uc_close(UC));
                }
            }
        }
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"StoresToMissingPage", StoresToMissingPage},
             {"ConversionsThatFaultKeepTheFlags",
              ConversionsThatFaultKeepTheFlags},
             {"StoresToReadOnlyPage", StoresToReadOnlyPage},
             {"StoresWithWriteHook", StoresWithWriteHook},
             {"StoresToLazyPage", StoresToLazyPage},
             {NULL, NULL}};
