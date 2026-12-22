/* Original cache-line instruction fault regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* As both core types of an Intel Core i9-13900H show, CLFLUSH, CLFLUSHOPT
 * and CLWB fault like a byte load: #PF on an unmapped address, #GP on a
 * non-canonical one. They read nothing, so the memory hooks see no access.
 * The prefetches never fault. */
static const uint64_t Code = 0x1000, Data = 0x10000;

static bool count_read(uc_engine *UC, uc_mem_type Type, uint64_t Address,
                       int Size, int64_t Value, void *Count)
{
    ++*(int *)Count;
    return true;
}

static uc_err run(const uint8_t *Bytes, size_t Size, uint64_t Rbx,
                  int *Reads)
{
    uc_engine *UC = NULL;
    uc_hook Hook;
    uc_err Err;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, Size));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_hook_add(UC, &Hook, UC_HOOK_MEM_READ, count_read, Reads, 1, 0));
    Err = uc_emu_start(UC, Code, Code + Size, 0, 0);
    OK(uc_close(UC));
    return Err;
}

static void FlushesFaultLikeLoads(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[4];
        size_t Size;
    } Flushes[] = {
        {"clflush [rbx]", {0x0f, 0xae, 0x3b}, 3},
        {"clflushopt [rbx]", {0x66, 0x0f, 0xae, 0x3b}, 4},
        {"clwb [rbx]", {0x66, 0x0f, 0xae, 0x33}, 4},
    };

    for (size_t I = 0; I < sizeof(Flushes) / sizeof(Flushes[0]); I++) {
        int Reads = 0;

        TEST_CASE(Flushes[I].Name);
        OK(run(Flushes[I].Bytes, Flushes[I].Size, Data + 0x40, &Reads));
        TEST_CHECK(Reads == 0);
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      run(Flushes[I].Bytes, Flushes[I].Size, Data + 0x1000,
                          &Reads));
        uc_assert_err(UC_ERR_EXCEPTION,
                      run(Flushes[I].Bytes, Flushes[I].Size,
                          UINT64_C(0x8000000000000000), &Reads));
    }
    TEST_CASE(NULL);
}

static void PrefetchesNeverFault(void)
{
    /* prefetcht0 [rbx]; prefetchw [rbx]; prefetchnta [rbx] */
    static const uint8_t Bytes[] = {0x0f, 0x18, 0x0b, 0x0f, 0x0d,
                                    0x0b, 0x0f, 0x18, 0x03};
    int Reads = 0;

    OK(run(Bytes, sizeof(Bytes), Data + 0x1000, &Reads));
    OK(run(Bytes, sizeof(Bytes), UINT64_C(0x8000000000000000), &Reads));
    TEST_CHECK(Reads == 0);
}

TEST_LIST = {{"FlushesFaultLikeLoads", FlushesFaultLikeLoads},
             {"PrefetchesNeverFault", PrefetchesNeverFault},
             {NULL, NULL}};
