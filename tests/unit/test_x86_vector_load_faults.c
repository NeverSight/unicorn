/* Original unaligned vector load fault regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* As both core types of an Intel Core i9-13900H show, an unaligned 16- or
 * 32-byte load that faults on the next page leaves its destination as it
 * was, however much of the operand lies on the mapped page. */
static const uint64_t Code = 0x1000, Data = 0x10000;

static void LoadsLeaveRegisterAlone(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[5];
        size_t Size;
        size_t Width;
    } Loads[] = {
        {"movups xmm1, [rbx]", {0x0f, 0x10, 0x0b}, 3, 16},
        {"movdqu xmm1, [rbx]", {0xf3, 0x0f, 0x6f, 0x0b}, 4, 16},
        {"lddqu xmm1, [rbx]", {0xf2, 0x0f, 0xf0, 0x0b}, 4, 16},
        {"vmovdqu xmm1, [rbx]", {0xc5, 0xfa, 0x6f, 0x0b}, 4, 16},
        {"vmovdqu ymm1, [rbx]", {0xc5, 0xfe, 0x6f, 0x0b}, 4, 32},
        {"vlddqu ymm1, [rbx]", {0xc5, 0xff, 0xf0, 0x0b}, 4, 32},
    };
    uint8_t Before[32], After[32];

    for (size_t I = 0; I < 32; I++) {
        Before[I] = (uint8_t)(0x40 + I);
    }
    for (size_t I = 0; I < sizeof(Loads) / sizeof(Loads[0]); I++) {
        TEST_CASE(Loads[I].Name);
        /* Every 8-byte split, so each later part is the one that faults. */
        for (size_t Mapped = 8; Mapped < Loads[I].Width; Mapped += 4) {
            uc_engine *UC = NULL;
            uint64_t Rbx = Data + 0x1000 - Mapped;
            uint8_t Page[0x1000];

            memset(Page, 0xee, sizeof(Page));
            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
            OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
            OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
            OK(uc_mem_write(UC, Code, Loads[I].Bytes, Loads[I].Size));
            OK(uc_mem_write(UC, Data, Page, sizeof(Page)));
            OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
            OK(uc_reg_write(UC, UC_X86_REG_YMM1, Before));
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(UC, Code, Code + Loads[I].Size, 0, 0));
            OK(uc_reg_read(UC, UC_X86_REG_YMM1, After));
            TEST_CHECK(memcmp(Before, After, sizeof(After)) == 0);
            TEST_MSG("%u bytes mapped: %02x%02x%02x%02x...", (unsigned)Mapped,
                     After[0], After[1], After[2], After[3]);
            OK(uc_close(UC));
        }
    }
    TEST_CASE(NULL);
}

/* A load that faults on the next page reports no read to the hooks and
 * reads nothing of a device on the mapped page, whether it is a vector load
 * in parts or a scalar load that the slow path splits. */
static const struct {
    const char *Name;
    uint8_t Bytes[5];
    size_t Size;
    size_t Width;
} Crossing[] = {
    {"mov rcx, [rbx]", {0x48, 0x8b, 0x0b}, 3, 8},
    {"movups xmm1, [rbx]", {0x0f, 0x10, 0x0b}, 3, 16},
    {"vmovdqu ymm1, [rbx]", {0xc5, 0xfe, 0x6f, 0x0b}, 4, 32},
};

struct ReadWatch {
    uint64_t Fault;
    uint64_t Reads;
};

static bool on_unmapped_read(uc_engine *uc, uc_mem_type type,
                             uint64_t address, int size, int64_t value,
                             void *user_data)
{
    struct ReadWatch *W = user_data;

    if (W->Fault == 0) {
        W->Fault = address;
    }
    return false;
}

static void on_read(uc_engine *uc, uc_mem_type type, uint64_t address,
                    int size, int64_t value, void *user_data)
{
    ((struct ReadWatch *)user_data)->Reads++;
}

static uint64_t on_device_read(uc_engine *uc, uint64_t offset, unsigned size,
                               void *user_data)
{
    ((struct ReadWatch *)user_data)->Reads++;
    return 0;
}

static void run_crossing(bool Device)
{
    for (size_t I = 0; I < sizeof(Crossing) / sizeof(Crossing[0]); I++) {
        TEST_CASE(Crossing[I].Name);
        for (size_t Mapped = 1; Mapped < Crossing[I].Width; Mapped++) {
            uc_engine *UC = NULL;
            uc_hook Unmapped, Read;
            struct ReadWatch W = {0, 0};
            uint64_t Rbx = Data + 0x1000 - Mapped;

            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
            OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
            if (Device) {
                OK(uc_mmio_map(UC, Data, 0x1000, on_device_read, &W, NULL,
                               NULL));
            } else {
                OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
                OK(uc_hook_add(UC, &Read, UC_HOOK_MEM_READ, on_read, &W, Data,
                               Data + 0xfff));
            }
            OK(uc_mem_write(UC, Code, Crossing[I].Bytes, Crossing[I].Size));
            OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
            OK(uc_hook_add(UC, &Unmapped, UC_HOOK_MEM_READ_UNMAPPED,
                           on_unmapped_read, &W, 1, 0));
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(UC, Code, Code + Crossing[I].Size, 0,
                                       0));
            TEST_CHECK(W.Reads == 0);
            TEST_CHECK(W.Fault == Data + 0x1000);
            TEST_MSG("%u bytes mapped: %llu reads, fault %llx",
                     (unsigned)Mapped, (unsigned long long)W.Reads,
                     (unsigned long long)W.Fault);
            OK(uc_close(UC));
        }
    }
    TEST_CASE(NULL);
}

static void LoadsReportNoRead(void) { run_crossing(false); }

static void LoadsSkipDevice(void) { run_crossing(true); }

TEST_LIST = {{"LoadsLeaveRegisterAlone", LoadsLeaveRegisterAlone},
             {"LoadsReportNoRead", LoadsReportNoRead},
             {"LoadsSkipDevice", LoadsSkipDevice},
             {NULL, NULL}};
