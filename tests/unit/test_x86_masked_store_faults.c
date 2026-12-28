/* Original masked store fault regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <stddef.h>
#include <string.h>

/* VMASKMOVPS and VPMASKMOVD stores check every active element before they
 * write any: as both core types of an Intel Core i9-13900H show, a fault
 * on a later element leaves memory as it was. Elements whose mask sign bit
 * is clear are never accessed, so they cannot fault. MASKMOVQ and
 * MASKMOVDQU are different: they check their whole operand, whatever the
 * mask selects, and write nothing when any of it faults. */
static const uint64_t Code = 0x1000, Data = 0x10000;

static uc_err store(const uint8_t *Bytes, size_t Size, uint64_t Rbx,
                    const uint32_t Mask[8], uint8_t Page[0x1000])
{
    uint32_t Source[8];
    uc_engine *UC = NULL;
    uc_err Err;

    for (int I = 0; I < 8; I++) {
        Source[I] = 0x11223300u + (uint32_t)I;
    }
    memset(Page, 0xa5, 0x1000);
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, Size));
    OK(uc_mem_write(UC, Data, Page, 0x1000));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_reg_write(UC, UC_X86_REG_YMM0, Source));
    OK(uc_reg_write(UC, UC_X86_REG_YMM2, Mask));
    Err = uc_emu_start(UC, Code, Code + Size, 0, 0);
    OK(uc_mem_read(UC, Data, Page, 0x1000));
    OK(uc_close(UC));
    return Err;
}

static void FaultWritesNothing(void)
{
    /* vmaskmovps [rbx], ymm2, ymm0 with elements 0-3 mapped, 4-7 not */
    static const uint8_t Bytes[] = {0xc4, 0xe2, 0x6d, 0x2e, 0x03};
    static const uint32_t Mask[8] = {0x80000000, 0, 0xffffffff, 0x80000000,
                                     0, 0x80000000, 0, 0};
    uint8_t Page[0x1000], Fill[0x1000];

    memset(Fill, 0xa5, sizeof(Fill));
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  store(Bytes, sizeof(Bytes), Data + 0x1000 - 16, Mask, Page));
    TEST_CHECK(memcmp(Page, Fill, sizeof(Page)) == 0);
}

static void MaskedOffElementsDoNotFault(void)
{
    static const uint8_t Bytes[] = {0xc4, 0xe2, 0x6d, 0x2e, 0x03};
    static const uint32_t Mask[8] = {0x80000000, 0, 0xffffffff, 0x80000000};
    uint8_t Page[0x1000];
    uint32_t Stored[4];

    OK(store(Bytes, sizeof(Bytes), Data + 0x1000 - 16, Mask, Page));
    memcpy(Stored, Page + 0x1000 - 16, sizeof(Stored));
    TEST_CHECK(Stored[0] == 0x11223300 && Stored[1] == 0xa5a5a5a5 &&
               Stored[2] == 0x11223302 && Stored[3] == 0x11223303);
}

static void IntegerFormFaultWritesNothing(void)
{
    /* vpmaskmovd [rbx], xmm2, xmm0 with elements 0-1 mapped, 2-3 not */
    static const uint8_t Bytes[] = {0xc4, 0xe2, 0x69, 0x8e, 0x03};
    static const uint32_t Mask[8] = {0xffffffff, 0xffffffff, 0, 0x80000000};
    uint8_t Page[0x1000], Fill[0x1000];

    memset(Fill, 0xa5, sizeof(Fill));
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  store(Bytes, sizeof(Bytes), Data + 0x1000 - 8, Mask, Page));
    TEST_CHECK(memcmp(Page, Fill, sizeof(Page)) == 0);
}

static bool record_address(uc_engine *UC, uc_mem_type Type, uint64_t Address,
                           int Size, int64_t Value, void *Data_)
{
    *(uint64_t *)Data_ = Address;
    return false;
}

/* MASKMOVDQU and MASKMOVQ store to [RDI]. The P-cores check the upper half
 * of MASKMOVDQU's 16 bytes first. */
static void ByteMaskedStoresCheckTheWholeOperand(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[4];
        size_t Size;
        uint64_t Back;
        uint8_t Selected; /* bit i: byte i selected, of the low eight */
        uint64_t Reported;
    } Cases[] = {
        /* maskmovdqu xmm0, xmm1 */
        {"maskmovdqu, nothing selected", {0x66, 0x0f, 0xf7, 0xc1}, 4, 4, 0x00,
         8},
        {"maskmovdqu, low bytes on the page", {0x66, 0x0f, 0xf7, 0xc1}, 4, 8,
         0x0f, 8},
        {"maskmovdqu, upper half split", {0x66, 0x0f, 0xf7, 0xc1}, 4, 12,
         0xff, 12},
        /* maskmovq mm0, mm1 */
        {"maskmovq, low bytes on the page", {0x0f, 0xf7, 0xc1}, 3, 4, 0x03,
         4},
    };

    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
        uc_engine *UC = NULL;
        uc_hook Hook;
        uint8_t Mask[16] = {0}, Value[16], Page[0x1000], Fill[0x1000];
        uint64_t Rdi = Data + 0x1000 - Cases[I].Back, Fault = 0;
        uint8_t Mm[10] = {0};

        TEST_CASE(Cases[I].Name);
        for (int B = 0; B < 8; B++) {
            Mask[B] = Mm[B] = (Cases[I].Selected >> B) & 1 ? 0x80 : 0;
        }
        memset(Value, 0x5a, sizeof(Value));
        memset(Fill, 0xa5, sizeof(Fill));
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Cases[I].Bytes, Cases[I].Size));
        OK(uc_mem_write(UC, Data, Fill, sizeof(Fill)));
        OK(uc_reg_write(UC, UC_X86_REG_RDI, &Rdi));
        OK(uc_reg_write(UC, UC_X86_REG_XMM0, Value));
        OK(uc_reg_write(UC, UC_X86_REG_XMM1, Mask));
        OK(uc_reg_write(UC, UC_X86_REG_FP0, Value));
        OK(uc_reg_write(UC, UC_X86_REG_FP1, Mm));
        OK(uc_hook_add(UC, &Hook, UC_HOOK_MEM_WRITE_UNMAPPED, record_address,
                       &Fault, 1, 0));
        uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                      uc_emu_start(UC, Code, Code + Cases[I].Size, 0, 0));
        OK(uc_mem_read(UC, Data, Page, sizeof(Page)));
        TEST_CHECK(memcmp(Page, Fill, sizeof(Page)) == 0);
        TEST_CHECK(Fault == Rdi + Cases[I].Reported);
        TEST_MSG("fault at +%d", (int)(Fault - Rdi));
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

/* The same stores to pages of every kind: plain memory, memory that a hook
 * watches, a device, and memory with translated code. What the mask selects
 * is stored, and a hook or a device is told of each selected element: a device
 * in parts of four bytes at most. */
typedef enum { Plain, Watched, Device, Translated, Kinds } PageKind;

typedef struct {
    int Count;
    struct {
        uint64_t Offset, Value;
        unsigned Size;
    } Stores[64];
    uint8_t Memory[0x1000]; /* of the device */
} Told;

static void note(Told *T, uint64_t Offset, unsigned Size, uint64_t Value)
{
    if (T->Count < 64) {
        T->Stores[T->Count].Offset = Offset;
        T->Stores[T->Count].Size = Size;
        T->Stores[T->Count].Value =
            Size == 8 ? Value : Value & ((UINT64_C(1) << (8 * Size)) - 1);
    }
    T->Count++;
}

static void on_store(uc_engine *UC, uc_mem_type Type, uint64_t Address,
                     int Size, int64_t Value, void *Seen)
{
    note(Seen, Address - (Data + 0x1000), (unsigned)Size, (uint64_t)Value);
}

static uint64_t on_device_read(uc_engine *UC, uint64_t Offset, unsigned Size,
                               void *Seen)
{
    uint64_t Value = 0;

    memcpy(&Value, ((Told *)Seen)->Memory + Offset, Size);
    return Value;
}

static void on_device_write(uc_engine *UC, uint64_t Offset, unsigned Size,
                            uint64_t Value, void *Seen)
{
    note(Seen, Offset, Size, Value);
    memcpy(((Told *)Seen)->Memory + Offset, &Value, Size);
}

static void StoresToEveryKindOfPage(void)
{
    static const struct {
        const char *Name;
        uint8_t Bytes[5];
        size_t Size;
        int Width, Element;
    } Insns[] = {
        /* [rbx], the mask in register 2 and the value in register 0 */
        {"vmaskmovps xmm", {0xc4, 0xe2, 0x69, 0x2e, 0x03}, 5, 16, 4},
        {"vmaskmovps ymm", {0xc4, 0xe2, 0x6d, 0x2e, 0x03}, 5, 32, 4},
        {"vmaskmovpd ymm", {0xc4, 0xe2, 0x6d, 0x2f, 0x03}, 5, 32, 8},
        {"vpmaskmovd xmm", {0xc4, 0xe2, 0x69, 0x8e, 0x03}, 5, 16, 4},
        {"vpmaskmovq ymm", {0xc4, 0xe2, 0xed, 0x8e, 0x03}, 5, 32, 8},
        /* [rdi] */
        {"maskmovdqu", {0x66, 0x0f, 0xf7, 0xc2}, 4, 16, 1},
        {"maskmovq", {0x0f, 0xf7, 0xc2}, 3, 8, 1},
    };
    static const uint32_t Selections[] = {0,          1,          0xffffffff,
                                          0x5a5a5a5a, 0xa5a50081, 0x00008000};
    /* in the second page, and across its start */
    static const int Offsets[] = {0x200, -8};

    for (size_t I = 0; I < sizeof(Insns) / sizeof(Insns[0]); I++) {
        for (int Kind = Plain; Kind < Kinds; Kind++) {
            static Told T;
            /* mov eax, imm32, whose value is at the first offset */
            const uint8_t Mov[] = {0xb8, 0x44, 0x33, 0x22, 0x11};
            const uint64_t Second = Data + 0x1000, Moves = Second + 0x1ff;
            const int Part =
                Kind == Device && Insns[I].Element == 8 ? 4 : Insns[I].Element;
            static uint8_t Want[0x2000], Got[0x2000];
            uc_engine *UC = NULL;
            uc_hook Hook;

            TEST_CASE_("%s, kind %d", Insns[I].Name, Kind);
            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
            OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
            OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
            memset(Want, 0xa5, sizeof(Want));
            memset(T.Memory, 0xa5, sizeof(T.Memory));
            if (Kind == Device) {
                OK(uc_mmio_map(UC, Second, 0x1000, on_device_read, &T,
                               on_device_write, &T));
            } else {
                OK(uc_mem_map(UC, Second, 0x1000,
                              Kind == Translated
                                  ? UC_PROT_ALL
                                  : UC_PROT_READ | UC_PROT_WRITE));
                OK(uc_mem_write(UC, Second, Want + 0x1000, 0x1000));
            }
            OK(uc_mem_write(UC, Data, Want, 0x1000));
            if (Kind == Watched) {
                OK(uc_hook_add(UC, &Hook, UC_HOOK_MEM_WRITE, on_store, &T,
                               Second, Second + 0xfff));
            }
            if (Kind == Translated) {
                memcpy(Want + 0x11ff, Mov, sizeof(Mov));
                OK(uc_mem_write(UC, Moves, Mov, sizeof(Mov)));
            }
            OK(uc_mem_write(UC, Code, Insns[I].Bytes, Insns[I].Size));
            for (int Turn = 0; Turn < 24; Turn++) {
                const int Offset = Offsets[Turn >> 1 & 1];
                const uint32_t Selected = Selections[Turn % 6];
                const uint64_t At = Second + Offset;
                const int Count = Insns[I].Width / Insns[I].Element;
                uint8_t Mask[32], Value[32], Mm[2][10] = {{0}};
                int Expected = 0;

                memset(Mask, 0x7f, sizeof(Mask));
                memset(&T, 0, offsetof(Told, Memory));
                for (int B = 0; B < 32; B++) {
                    Value[B] = (uint8_t)(Turn * 37 + B * 5 + 1);
                }
                for (int E = 0; E < Count; E++) {
                    if (Selected >> E & 1) {
                        Mask[(E + 1) * Insns[I].Element - 1] = 0x80;
                        memcpy(Want + 0x1000 + Offset + E * Insns[I].Element,
                               Value + E * Insns[I].Element, Insns[I].Element);
                    }
                }
                memcpy(Mm[0], Value, 8);
                memcpy(Mm[1], Mask, 8);
                OK(uc_reg_write(UC, UC_X86_REG_RBX, &At));
                OK(uc_reg_write(UC, UC_X86_REG_RDI, &At));
                if (Insns[I].Width == 8) {
                    OK(uc_reg_write(UC, UC_X86_REG_FP0, Mm[0]));
                    OK(uc_reg_write(UC, UC_X86_REG_FP2, Mm[1]));
                } else {
                    OK(uc_reg_write(UC, UC_X86_REG_YMM0, Value));
                    OK(uc_reg_write(UC, UC_X86_REG_YMM2, Mask));
                }
                OK(uc_emu_start(UC, Code, Code + Insns[I].Size, 0, 0));

                OK(uc_mem_read(UC, Data, Got, 0x1000));
                if (Kind == Device) {
                    memcpy(Got + 0x1000, T.Memory, 0x1000);
                } else {
                    OK(uc_mem_read(UC, Second, Got + 0x1000, 0x1000));
                }
                TEST_CHECK(memcmp(Got, Want, sizeof(Got)) == 0);
                TEST_MSG("turn %d: another content", Turn);
                for (int B = 0; B < Insns[I].Width; B += Part) {
                    uint64_t Stored = 0;

                    if (!(Selected >> B / Insns[I].Element & 1) ||
                        Offset + B < 0 || (Kind != Watched && Kind != Device)) {
                        continue;
                    }
                    memcpy(&Stored, Value + B, Part);
                    TEST_CHECK(Expected < T.Count &&
                               T.Stores[Expected].Offset ==
                                   (uint64_t)(Offset + B) &&
                               T.Stores[Expected].Size == (unsigned)Part &&
                               T.Stores[Expected].Value == Stored);
                    TEST_MSG("turn %d: the store at +%d is not told", Turn, B);
                    Expected++;
                }
                TEST_CHECK(T.Count == Expected);
                TEST_MSG("turn %d: %d told, not %d", Turn, T.Count, Expected);
                if (Kind == Translated) {
                    uint32_t Eax = 0, Now;

                    memcpy(&Now, Want + 0x1200, sizeof(Now));
                    OK(uc_emu_start(UC, Moves, Moves + sizeof(Mov), 0, 0));
                    OK(uc_reg_read(UC, UC_X86_REG_EAX, &Eax));
                    TEST_CHECK(Eax == Now);
                    TEST_MSG("turn %d: the old code ran: %08x, not %08x", Turn,
                             Eax, Now);
                }
            }
            OK(uc_close(UC));
        }
    }
    TEST_CASE(NULL);
}

TEST_LIST = {{"FaultWritesNothing", FaultWritesNothing},
             {"StoresToEveryKindOfPage", StoresToEveryKindOfPage},
             {"ByteMaskedStoresCheckTheWholeOperand",
              ByteMaskedStoresCheckTheWholeOperand},
             {"MaskedOffElementsDoNotFault", MaskedOffElementsDoNotFault},
             {"IntegerFormFaultWritesNothing", IntegerFormFaultWritesNothing},
             {NULL, NULL}};
