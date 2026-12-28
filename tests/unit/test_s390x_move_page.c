/* Original tests of MOVE PAGE of s390x with dynamic address translation,
 * NeverD contributors, 2026-12-27. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

enum {
    Page = 0x1000,
    Code = 0x2000,
    Segments = 0x10000, /* the segment table, one page of it */
    Table = 0x14000,    /* the page table of the first MB */
    Memory = 0x40000,
    Source = 0x20,      /* virtual pages, which have real ones */
    Destination = 0x21, /* of the same number */
    No_segment = 0x500, /* a page of a segment that is not there */

    Invalid = 0x400, /* in a page table entry */
    Protected = 0x200,

    CC_option = 0x100, /* in R0 */
    Operands_at = 0xa2,
    Protection = 0x04, /* program interruption codes */
    Segment_translation = 0x10,
    Page_translation = 0x11,
};

struct place {
    const char *name;
    uint32_t source, destination;             /* pages */
    uint32_t source_entry, destination_entry; /* bits of theirs */
    int cc;                   /* with the option, or -1 for an exception */
    int with_option, without; /* the exceptions, 0 for none */
};

static const struct place Places[] = {
    {"both are there", Source, Destination, 0, 0, 0, 0, 0},
    {"no source", Source, Destination, Invalid, 0, 2, 0, Page_translation},
    {"no destination", Source, Destination, 0, Invalid, 1, 0, Page_translation},
    {"neither", Source, Destination, Invalid, Invalid, 2, 0, Page_translation},
    {"a protected destination", Source, Destination, 0, Protected, -1,
     Protection, Protection},
    {"no source for a protected destination", Source, Destination, Invalid,
     Protected, 2, 0, Page_translation},
    {"a protected source", Source, Destination, Protected, 0, 0, 0, 0},
    {"no segment of the source", No_segment, Destination, 0, 0, -1,
     Segment_translation, Segment_translation},
    {"no segment of the destination", Source, No_segment, 0, 0, -1,
     Segment_translation, Segment_translation},
    {"no segment of the source, no destination", No_segment, Destination, 0,
     Invalid, -1, Segment_translation, Segment_translation},
};

static void write_word(uc_engine *UC, uint64_t Address, uint64_t Value)
{
    Value = BEINT64(Value);
    OK(uc_mem_write(UC, Address, &Value, sizeof(Value)));
}

static void write_entry(uc_engine *UC, uint32_t Number, uint32_t Bits)
{
    if (Number < 0x100) {
        write_word(UC, Table + Number * 8, Number * Page | Bits);
    }
}

static void test_s390x_move_page(void)
{
    /* MVPG %r4,%r7; IPM %r2 */
    static const uint8_t Program[] = {0xb2, 0x54, 0x00, 0x47,
                                      0xb2, 0x22, 0x00, 0x20};
    static uint8_t Before[Page], After[Page], Bytes[Page];
    /* with the option and without, in an engine that has used the pages before
     * and in one that has not */
    for (unsigned Case = 0; Case < 4 * sizeof(Places) / sizeof(*Places);
         Case++) {
        const struct place *P = &Places[Case / 4];
        const bool Option = Case & 1, Used = Case & 2;
        const int Exception = Option ? P->with_option : P->without;
        const uint64_t Dat = UINT64_C(0x0400000180000000);
        const uint64_t Cr0 = 0, Cr1 = Segments, Condition = UINT32_C(3) << 28;
        uint64_t R0 = 0, R2 = Condition, R4, R7, Mask;
        uint8_t Operands = 0;
        uc_engine *UC;
        uc_err Err;

        OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &UC));
        OK(uc_mem_map(UC, 0, Memory, UC_PROT_ALL));
        OK(uc_mem_write(UC, Code, Program, sizeof(Program)));
        for (unsigned I = 0; I < 512; I++) {
            write_word(UC, Segments + I * 8, I ? 0x20 : Table);
        }
        for (unsigned I = 0; I < 256; I++) {
            write_entry(UC, I, I * Page < Memory ? 0 : Invalid);
        }
        for (unsigned I = 0; I < Page; I++) {
            Before[I] = I * 7 + 1;
            After[I] = I * 5 + 3;
        }
        OK(uc_mem_write(UC, Source * Page, Before, Page));
        OK(uc_mem_write(UC, Destination * Page, After, Page));
        OK(uc_reg_write(UC, UC_S390X_REG_CR0, &Cr0));
        OK(uc_reg_write(UC, UC_S390X_REG_CR1, &Cr1));
        OK(uc_reg_write(UC, UC_S390X_REG_PSWM, &Dat));
        if (Used) {
            R4 = Destination * Page;
            R7 = Source * Page;
            OK(uc_reg_write(UC, UC_S390X_REG_R0, &R0));
            OK(uc_reg_write(UC, UC_S390X_REG_R4, &R4));
            OK(uc_reg_write(UC, UC_S390X_REG_R7, &R7));
            OK(uc_emu_start(UC, Code, Code + sizeof(Program), 0, 0));
            OK(uc_mem_write(UC, Destination * Page, After, Page));
        }
        write_entry(UC, P->source, P->source_entry);
        write_entry(UC, P->destination, P->destination_entry);
        OK(uc_ctl_flush_tlb(UC));

        /* the bits of an address behind its page do not count */
        R0 = Option ? CC_option : 0;
        R4 = P->destination * Page + 0x123;
        R7 = P->source * Page + 0xff8;
        OK(uc_reg_write(UC, UC_S390X_REG_R0, &R0));
        OK(uc_reg_write(UC, UC_S390X_REG_R2, &R2));
        OK(uc_reg_write(UC, UC_S390X_REG_R4, &R4));
        OK(uc_reg_write(UC, UC_S390X_REG_R7, &R7));
        Err = uc_emu_start(UC, Code, Code + sizeof(Program), 0, 0);
        TEST_CHECK(Err == (Exception ? UC_ERR_EXCEPTION : UC_ERR_OK));
        TEST_MSG("%s, option %d: %s", P->name, Option, uc_strerror(Err));
        OK(uc_reg_read(UC, UC_S390X_REG_R2, &R2));
        OK(uc_reg_read(UC, UC_S390X_REG_PSWM, &Mask));
        OK(uc_mem_read(UC, Operands_at, &Operands, 1));
        if (!Exception) {
            const int CC = (R2 >> 28) & 3;

            TEST_CHECK(CC == (Option ? P->cc : 0));
            TEST_MSG("%s, option %d: condition code %d", P->name, Option, CC);
        }
        TEST_CHECK(Operands == (Exception == Page_translation ? 0x47 : 0));
        TEST_MSG("%s, option %d: operands %02x", P->name, Option, Operands);
        OK(uc_mem_read(UC, Destination * Page, Bytes, Page));
        TEST_CHECK(!memcmp(
            Bytes, !Exception && !(Option && P->cc) ? Before : After, Page));
        TEST_MSG("%s, option %d: the destination", P->name, Option);
        OK(uc_close(UC));
    }
}

TEST_LIST = {{"test_s390x_move_page", test_s390x_move_page}, {NULL, NULL}};
