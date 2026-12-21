/* Original repeated string regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. The behaviour
 * was recorded on both core types of an Intel Core i9-13900H by single
 * stepping the instructions with TF. */
#include "unicorn_test.h"
#include <string.h>

static const uint64_t Code = 0x1000, Data = 0x10000;

static uc_engine *open_with(const uint8_t *Bytes, size_t Size)
{
    uc_engine *UC = NULL;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, Size));
    return UC;
}

/* REPE and REPNE CMPS and SCAS keep the flags they started with between
 * iterations and set them only from the comparison that ends the
 * instruction. SCAS compares only the part of the accumulator its operand
 * size names. */
static void CompareFlagsBetweenIterations(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[3];
        size_t Size;
        uint64_t Count, Rax;
        uint8_t SourceFill, TargetFill;
        int Index; /* target byte that differs from the fill, or -1 */
        uint8_t Value;
        uint64_t Flags; /* flags & 0x8d5 when the instruction ends */
        uint64_t Rcx;
    } Cases[] = {
        {"RepeScan", {0xf3, 0xae}, 2, 100, 0x41, 0, 0x41, 5, 0x42, 0x095, 94},
        {"RepeCompare",
         {0xf3, 0xa6},
         2,
         100,
         0,
         0x41,
         0x41,
         5,
         0x42,
         0x095,
         94},
        {"RepeScanCount", {0xf3, 0xae}, 2, 3, 0x41, 0, 0x41, -1, 0, 0x044, 0},
        {"RepneScanWideAccumulator",
         {0xf2, 0xae},
         2,
         100,
         0x1234567800000041ULL,
         0,
         0x50,
         4,
         0x41,
         0x044,
         95},
        {"RepneScanWordWideAccumulator",
         {0x66, 0xf2, 0xaf},
         3,
         100,
         0xffffffffffff5041ULL,
         0,
         0x50,
         4,
         0x41,
         0x044,
         97},
    };

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        uint8_t Source[256], Target[256];
        uint64_t Rcx = Cases[I].Count, Rsi = Data, Rdi = Data + 0x100;
        uint64_t Rax = Cases[I].Rax, Flags = 0xad7, Rip = 0;
        uc_engine *UC;
        int Steps = 0;

        TEST_CASE(Cases[I].Name);
        memset(Source, Cases[I].SourceFill, sizeof(Source));
        memset(Target, Cases[I].TargetFill, sizeof(Target));
        if (Cases[I].Index >= 0) {
            Target[Cases[I].Index] = Cases[I].Value;
        }
        UC = open_with(Cases[I].Bytes, Cases[I].Size);
        OK(uc_mem_write(UC, Data, Source, sizeof(Source)));
        OK(uc_mem_write(UC, Data + 0x100, Target, sizeof(Target)));
        OK(uc_reg_write(UC, UC_X86_REG_RCX, &Rcx));
        OK(uc_reg_write(UC, UC_X86_REG_RSI, &Rsi));
        OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
        OK(uc_reg_write(UC, UC_X86_REG_RAX, &Rax));
        OK(uc_reg_write(UC, UC_X86_REG_EFLAGS, &Flags));
        do {
            OK(uc_emu_start(UC, Code, Code + Cases[I].Size, 0, 1));
            OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
            OK(uc_reg_read(UC, UC_X86_REG_EFLAGS, &Flags));
            if (Rip == Code) {
                /* still repeating: the flags it started with */
                TEST_CHECK((Flags & 0x8d5) == (0xad7 & 0x8d5));
                TEST_MSG("step %d flags %03llx", Steps,
                         (unsigned long long)(Flags & 0x8d5));
            }
        } while (Rip == Code && ++Steps < 200);
        OK(uc_reg_read(UC, UC_X86_REG_RCX, &Rcx));
        TEST_CHECK((Flags & 0x8d5) == Cases[I].Flags);
        TEST_MSG("final flags %03llx", (unsigned long long)(Flags & 0x8d5));
        TEST_CHECK(Rcx == Cases[I].Rcx);
        TEST_MSG("final rcx %llu", (unsigned long long)Rcx);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"CompareFlagsBetweenIterations", CompareFlagsBetweenIterations},
             {NULL, NULL}};
