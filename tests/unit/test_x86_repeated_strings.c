/* Original repeated string regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. The behaviour
 * was recorded on both core types of an Intel Core i9-13900H by single
 * stepping the instructions with TF and by faulting them. */
/* Modified by NeverD contributors, 2026-12-27: comparisons that end at a
 * missing page. */
/* Modified by NeverD contributors, 2027-01-01: EFLAGS buffer width. */
/* Modified by NeverD contributors, 2027-01-01: first stopping element. */
#include "unicorn_test.h"
#include <string.h>

static const uint64_t Code = 0x1000, Data = 0x10000, Missing = 0x40000;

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
        uint32_t Flags; /* flags & 0x8d5 when the instruction ends */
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
        uint64_t Rax = Cases[I].Rax, Rip = 0;
        uint32_t Flags = 0xad7;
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

/* With REPNE, a zero XOR next to a one can borrow across an element
 * boundary in a packed zero test. The first stop must be exact in both
 * directions. REPE must also notice changes in the highest byte. */
static void FirstStoppingElement(void)
{
    enum { Count = 19 };
    const uint64_t Source = Data + 1, Target = Data + 0x203;

    for (unsigned Form = 0; Form < 8; ++Form) {
        bool Back = Form & 1, Compare = Form & 2, Repe = Form & 4;
        for (unsigned K = 0; K < 4; ++K) {
            unsigned Width = 1u << K, Size = 2 + (K & 1);
            uint8_t CodeBytes[] = {Repe ? 0xf3 : 0xf2, K == 1 ? 0x66 : 0x48, 0};
            uint8_t A[Count * 8] = {0}, B[sizeof(A)];
            uint64_t Start = Back ? (Count - 1) * Width : 0;
            uint64_t Rax = Compare ? 0x5a : UINT64_MAX << (Width * 8 - 1);

            CodeBytes[Size - 1] = (Compare ? 0xa6 : 0xae) + (Width != 1);
            uc_engine *UC = open_with(CodeBytes, Size);
            for (unsigned I = 0; I < Count; ++I) {
                A[(I + 1) * Width - 1] = 0x80;
            }
            OK(uc_mem_write(UC, Source, A, Count * Width));
            OK(uc_reg_write(UC, UC_X86_REG_RAX, &Rax));
            for (unsigned Stop = 0; Stop <= Count; ++Stop) {
                unsigned Done = Stop == Count ? Count : Stop + 1;
                uint64_t Step = Back ? -(uint64_t)Width : Width;
                uint64_t Rsi = Source + Start, Rdi = Target + Start;
                uint64_t Rcx = Count, Rip = 0;
                uint32_t Flags = 0x8d7 | (Back << 10);
                uint32_t Mismatch = Repe ? (Width == 1 ? 0x80 : 0x84) : 0x95;
                bool Equal = (Stop == Count) == Repe;

                TEST_CASE_("form %u, width %u, stop %u", Form, Width, Stop);
                memcpy(B, A, Count * Width);
                for (unsigned I = 0; I < Count; ++I) {
                    unsigned Pos = (Back ? Count - 1 - I : I) * Width;
                    /* A lone first mismatch checks the compared interval.
                     * Later stops also check the order of adjacent hits. */
                    bool Hit = I == Stop || (Stop && I == Stop + 1);
                    if (Hit == Repe) {
                        if (Repe) {
                            B[Pos + Width - 1] = 0;
                        } else {
                            B[Pos] ^= 1;
                            if (I % 2 && I + 1 < Count) {
                                B[Pos + Width - 1] ^= 0x80;
                            }
                        }
                    }
                }
                OK(uc_mem_write(UC, Target, B, Count * Width));
                OK(uc_reg_write(UC, UC_X86_REG_RCX, &Rcx));
                OK(uc_reg_write(UC, UC_X86_REG_RSI, &Rsi));
                OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
                OK(uc_reg_write(UC, UC_X86_REG_EFLAGS, &Flags));
                OK(uc_emu_start(UC, Code, Code + Size, 0, 0));
                OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
                OK(uc_reg_read(UC, UC_X86_REG_RCX, &Rcx));
                OK(uc_reg_read(UC, UC_X86_REG_RSI, &Rsi));
                OK(uc_reg_read(UC, UC_X86_REG_RDI, &Rdi));
                OK(uc_reg_read(UC, UC_X86_REG_EFLAGS, &Flags));
                TEST_CHECK(Rip == Code + Size && Rcx == Count - Done);
                TEST_CHECK(Rsi == Source + Start + (Compare ? Done * Step : 0));
                TEST_CHECK(Rdi == Target + Start + Done * Step);
                TEST_CHECK(Flags ==
                           ((Back << 10) | 2u | (Equal ? 0x44 : Mismatch)));
            }
            OK(uc_close(UC));
        }
    }
    TEST_CASE(NULL);
}

/* A page that is missing ends a comparison of many elements in front of the
 * one that needs it. The flags are still those from before the instruction:
 * nobody has made the comparison that sets them. */
static void MissingPageKeepsFlags(void)
{
    static const uint8_t Codes[][3] = {
        {0xf3, 0xa6},       /* repe cmpsb */
        {0xf3, 0xae},       /* repe scasb */
        {0xf2, 0xae},       /* repne scasb */
        {0xf3, 0x48, 0xa7}, /* repe cmpsq */
    };

    for (size_t I = 0; I < sizeof(Codes) / sizeof(Codes[0]); ++I) {
        const size_t Size = Codes[I][1] == 0x48 ? 3 : 2;
        uc_engine *UC = open_with(Codes[I], Size);
        uint8_t Bytes[0x100];

        memset(Bytes, 0x41, sizeof(Bytes));
        OK(uc_mem_write(UC, Data, Bytes, sizeof(Bytes)));
        OK(uc_mem_write(UC, Data + 0x1000 - sizeof(Bytes), Bytes,
                        sizeof(Bytes)));
        /* cold code, then code that has run before */
        for (int Run = 0; Run < 100; ++Run) {
            const uint64_t Count = 200, Rest = 64 / (Size == 3 ? 8 : 1);
            uint64_t Rcx = Count, Rsi = Data, Rdi = Data + 0x1000 - 64;
            uint64_t Rax = I == 2 ? 0 : 0x41, Rip = 0;
            uint32_t Flags = Run & 1 ? 0xad7 : 0x202;
            const uint32_t Before = Flags;

            OK(uc_reg_write(UC, UC_X86_REG_RCX, &Rcx));
            OK(uc_reg_write(UC, UC_X86_REG_RSI, &Rsi));
            OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
            OK(uc_reg_write(UC, UC_X86_REG_RAX, &Rax));
            OK(uc_reg_write(UC, UC_X86_REG_EFLAGS, &Flags));
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(UC, Code, Code + Size, 0, 0));
            OK(uc_reg_read(UC, UC_X86_REG_RCX, &Rcx));
            OK(uc_reg_read(UC, UC_X86_REG_RDI, &Rdi));
            OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
            OK(uc_reg_read(UC, UC_X86_REG_EFLAGS, &Flags));
            if (!TEST_CHECK(Flags == Before && Rcx == Count - Rest &&
                            Rdi == Data + 0x1000 && Rip == Code)) {
                TEST_MSG("case %u, run %d, flags %x, expected %x, rcx %llu",
                         (unsigned)I, Run, (unsigned)Flags, (unsigned)Before,
                         (unsigned long long)Rcx);
                break;
            }
        }
        OK(uc_close(UC));
    }
}

/* With 32-bit addresses in 64-bit mode a REP string instruction
 * zero-extends RCX as it starts, even with ECX zero or a fault on the first
 * element; REP MOVS and REP STOS also zero-extend the pointers they use.
 * REP LODS is left out: the efficiency cores keep RCX for it. */
static void AddressSize32Registers(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[4];
        size_t Size;
        uint32_t Ecx;
        uint64_t Esi, Edi;
        bool Faults;
        bool ClearsRsi, ClearsRdi;
    } Cases[] = {
        {"MoveNone",
         {0x67, 0xf3, 0xa4},
         3,
         0,
         Data,
         Data + 0x100,
         false,
         true,
         true},
        {"MoveFault",
         {0x67, 0xf3, 0xa4},
         3,
         2,
         Missing,
         Data,
         true,
         true,
         true},
        {"StoreNone", {0x67, 0xf3, 0xaa}, 3, 0, Data, Data, false, false, true},
        {"StoreFault",
         {0x67, 0xf3, 0xaa},
         3,
         2,
         Data,
         Missing,
         true,
         false,
         true},
        {"ScanNone", {0x67, 0xf2, 0xae}, 3, 0, Data, Data, false, false, false},
        {"ScanFault",
         {0x67, 0xf2, 0xae},
         3,
         2,
         Data,
         Missing,
         true,
         false,
         false},
        {"CompareFault",
         {0x67, 0xf3, 0xa6},
         3,
         2,
         Missing,
         Data,
         true,
         false,
         false},
    };

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        uint64_t Rcx = 0xaaaaaaaa00000000ULL | Cases[I].Ecx;
        uint64_t Rsi = 0xbbbbbbbb00000000ULL | Cases[I].Esi;
        uint64_t Rdi = 0xcccccccc00000000ULL | Cases[I].Edi;
        uc_engine *UC;
        uc_err Err;

        TEST_CASE(Cases[I].Name);
        UC = open_with(Cases[I].Bytes, Cases[I].Size);
        OK(uc_reg_write(UC, UC_X86_REG_RCX, &Rcx));
        OK(uc_reg_write(UC, UC_X86_REG_RSI, &Rsi));
        OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
        Err = uc_emu_start(UC, Code, Code + Cases[I].Size, 0, 0);
        TEST_CHECK((Err != UC_ERR_OK) == Cases[I].Faults);
        TEST_MSG("%s", uc_strerror(Err));
        OK(uc_reg_read(UC, UC_X86_REG_RCX, &Rcx));
        OK(uc_reg_read(UC, UC_X86_REG_RSI, &Rsi));
        OK(uc_reg_read(UC, UC_X86_REG_RDI, &Rdi));
        TEST_CHECK(Rcx >> 32 == 0);
        TEST_CHECK((Rsi >> 32 == 0) == Cases[I].ClearsRsi);
        TEST_CHECK((Rdi >> 32 == 0) == Cases[I].ClearsRdi);
        TEST_MSG("rcx %016llx rsi %016llx rdi %016llx", (unsigned long long)Rcx,
                 (unsigned long long)Rsi, (unsigned long long)Rdi);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"CompareFlagsBetweenIterations", CompareFlagsBetweenIterations},
             {"FirstStoppingElement", FirstStoppingElement},
             {"MissingPageKeepsFlags", MissingPageKeepsFlags},
             {"AddressSize32Registers", AddressSize32Registers},
             {NULL, NULL}};
