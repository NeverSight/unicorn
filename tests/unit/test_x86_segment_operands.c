/* What the segments of x86 processors allow the instructions whose operand is
 * not one run of bytes with a fixed length: masked and gathered elements,
 * state images, and strings whose source has another segment. NeverD
 * contributors, 2026-12-28. Licensed under the same terms as the Unicorn unit
 * tests.
 *
 * An Intel Core i9-13900H has answered in a virtual machine for every rule
 * here. Each case runs twice: as the first run of its engine, which can
 * interpret instructions, and with an exit address that the code does not
 * reach, which has every instruction translated. */
#include "unicorn_test.h"
#include <string.h>

#define GDT 0x500
#define DIRECTORY 0x1000 /* of the one test with page tables */
#define TABLE 0x2000
#define CODE 0x5000
#define BASE 0x10000 /* of the segment under test */
#define SIZE 0x30000

#define FLAT_CODE 0x08
#define FLAT_DATA 0x10
#define TESTED 0x18

#define WRITABLE 0x93
#define READABLE 0x91

typedef struct {
    uc_engine *uc;
    uc_hook hook;
    int vector; /* of the exception that ended the run, or -1 */
} Machine;

static void on_exception(uc_engine *uc, uint32_t number, void *data)
{
    ((Machine *)data)->vector = (int)number;
    OK(uc_emu_stop(uc));
}

static void put_descriptor(uc_engine *uc, int selector, uint32_t base,
                           uint32_t limit, uint8_t access, uint8_t flags)
{
    uint8_t d[8];

    d[0] = (uint8_t)limit;
    d[1] = (uint8_t)(limit >> 8);
    d[2] = (uint8_t)base;
    d[3] = (uint8_t)(base >> 8);
    d[4] = (uint8_t)(base >> 16);
    d[5] = access;
    d[6] = (uint8_t)(flags << 4 | (limit >> 16 & 15));
    d[7] = (uint8_t)(base >> 24);
    OK(uc_mem_write(uc, GDT + selector, d, sizeof(d)));
}

/* Gives the segment register REG the tested segment, which allows accesses
 * below INSIDE. */
static void load_segment(Machine *m, int reg, uint32_t inside, uint8_t access)
{
    const uint16_t selector = TESTED;

    put_descriptor(m->uc, TESTED, BASE, inside - 1, access, 4);
    OK(uc_reg_write(m->uc, reg, &selector));
}

static void open_machine(Machine *m, int model, int translated)
{
    static const int data[] = {UC_X86_REG_SS, UC_X86_REG_DS, UC_X86_REG_ES};
    uint64_t unreached = 0xdead0000, xcr0 = 0xe7;
    uint16_t selector = FLAT_CODE;
    uint32_t esp = 0x4000;
    uc_x86_mmr table;
    int i;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &m->uc));
    OK(uc_ctl_set_cpu_model(m->uc, model));
    OK(uc_mem_map(m->uc, 0, SIZE, UC_PROT_ALL));
    put_descriptor(m->uc, FLAT_CODE, 0, 0xfffff, 0x9b, 0xc);
    put_descriptor(m->uc, FLAT_DATA, 0, 0xfffff, 0x93, 0xc);
    memset(&table, 0, sizeof(table));
    table.base = GDT;
    table.limit = TESTED + 7;
    OK(uc_reg_write(m->uc, UC_X86_REG_GDTR, &table));
    OK(uc_reg_write(m->uc, UC_X86_REG_CS, &selector));
    selector = FLAT_DATA;
    for (i = 0; i < 3; i++) {
        OK(uc_reg_write(m->uc, data[i], &selector));
    }
    OK(uc_reg_write(m->uc, UC_X86_REG_ESP, &esp));
    OK(uc_reg_write(m->uc, UC_X86_REG_XCR0, &xcr0));
    OK(uc_hook_add(m->uc, &m->hook, UC_HOOK_INTR, on_exception, m, 1, 0));
    if (translated) {
        OK(uc_ctl_exits_enable(m->uc));
        OK(uc_ctl_set_exits(m->uc, &unreached, 1));
    }
}

static void set_register(Machine *m, int reg, uint32_t value)
{
    OK(uc_reg_write(m->uc, reg, &value));
}

/* Runs the instruction of LENGTH bytes, and returns the vector of the
 * exception it raised or -1. */
static int run(Machine *m, const void *code, size_t length)
{
    uint8_t text[16];
    uint32_t eip = 0;

    memset(text, 0xf4, sizeof(text));
    memcpy(text, code, length);
    OK(uc_mem_write(m->uc, CODE, text, sizeof(text)));
    OK(uc_ctl_flush_tb(m->uc));
    m->vector = -1;
    OK(uc_emu_start(m->uc, CODE, 0xdead0000, 0, 0));
    OK(uc_reg_read(m->uc, UC_X86_REG_EIP, &eip));
    /* behind the HLT, or at the instruction */
    TEST_CHECK(eip == (m->vector < 0 ? CODE + length + 1 : CODE));
    TEST_MSG("vector %d at %08x", m->vector, eip);
    return m->vector;
}

/* The elements that the mask selects, and no others, have to lie within the
 * segment and have to be writable when they are stored. When one is not,
 * nothing is stored or loaded. */
static void check_masked_moves(int translated)
{
    static const struct {
        const char *name;
        int bytes, element, store;
        uint8_t code[5]; /* xmm1 is the mask, [ebx] the operand */
    } moves[] = {
        {"vmaskmovps [m], xmm2", 16, 4, 1, {0xc4, 0xe2, 0x71, 0x2e, 0x13}},
        {"vmaskmovps [m], ymm2", 32, 4, 1, {0xc4, 0xe2, 0x75, 0x2e, 0x13}},
        {"vmaskmovpd [m], ymm2", 32, 8, 1, {0xc4, 0xe2, 0x75, 0x2f, 0x13}},
        {"vpmaskmovd [m], xmm2", 16, 4, 1, {0xc4, 0xe2, 0x71, 0x8e, 0x13}},
        {"vpmaskmovq [m], ymm2", 32, 8, 1, {0xc4, 0xe2, 0xf5, 0x8e, 0x13}},
        {"vmaskmovps ymm2, [m]", 32, 4, 0, {0xc4, 0xe2, 0x75, 0x2c, 0x13}},
        {"vmaskmovpd xmm2, [m]", 16, 8, 0, {0xc4, 0xe2, 0x71, 0x2d, 0x13}},
        {"vpmaskmovd ymm2, [m]", 32, 4, 0, {0xc4, 0xe2, 0x75, 0x8c, 0x13}},
        {"vpmaskmovq xmm2, [m]", 16, 8, 0, {0xc4, 0xe2, 0xf1, 0x8c, 0x13}},
    };
    static const uint8_t selections[] = {0, 1, 2, 4, 8, 0x50, 0x80, 0xff};
    enum { At = 0x40 };
    Machine m;
    int i, s, k, j;

    open_machine(&m, UC_CPU_X86_RAPTORLAKE, translated);
    set_register(&m, UC_X86_REG_EBX, At);
    for (i = 0; i < (int)(sizeof(moves) / sizeof(*moves)); i++) {
        const int count = moves[i].bytes / moves[i].element;

        for (s = 0; s < (int)sizeof(selections); s++) {
            const int selected = selections[s] & ((1 << count) - 1);
            uint8_t mask[32] = {0}, value[32], before[32], want[32], got[32];

            for (j = 0; j < 32; j++) {
                value[j] = (uint8_t)(0x20 + j);
                before[j] = (uint8_t)(0xc0 + j);
            }
            for (j = 0; j < count; j++) {
                if (selected >> j & 1) {
                    mask[(j + 1) * moves[i].element - 1] = 0x80;
                }
            }
            /* K is how many bytes of the operand the segment allows; behind
             * that come the whole segment, read-only, and SS. */
            for (k = 0; k <= moves[i].bytes + 2; k++) {
                const int whole = k > moves[i].bytes;
                const int read_only = k == moves[i].bytes + 1;
                const int stack = k == moves[i].bytes + 2;
                uint8_t code[6];
                int vector = -1, result;

                code[0] = stack ? 0x36 : 0x26;
                memcpy(code + 1, moves[i].code, 5);
                load_segment(&m, stack ? UC_X86_REG_SS : UC_X86_REG_ES,
                             stack   ? At + 4
                             : whole ? 0x10000
                                     : At + k,
                             read_only ? READABLE : WRITABLE);
                for (j = 0; j < count; j++) {
                    const int end = (j + 1) * moves[i].element;

                    if ((selected >> j & 1) &&
                        (stack       ? end > 4
                         : read_only ? moves[i].store
                                     : end > k && !whole)) {
                        vector = stack ? 12 : 13;
                    }
                }
                OK(uc_mem_write(m.uc, BASE + At,
                                moves[i].store ? before : value, 32));
                OK(uc_reg_write(m.uc, UC_X86_REG_YMM1, mask));
                OK(uc_reg_write(m.uc, UC_X86_REG_YMM2,
                                moves[i].store ? value : before));
                result = run(&m, code, sizeof(code));
                TEST_CHECK(result == vector);
                TEST_MSG("%s, elements %02x, %d: %d, not %d", moves[i].name,
                         selected, k, result, vector);
                memcpy(want, before, 32);
                if (vector < 0) {
                    for (j = 0; j < 32; j++) {
                        const int in = j < moves[i].bytes &&
                                       (selected >> j / moves[i].element & 1);

                        if (in) {
                            want[j] = value[j];
                        } else if (!moves[i].store) {
                            want[j] = 0;
                        }
                    }
                }
                if (moves[i].store) {
                    OK(uc_mem_read(m.uc, BASE + At, got, 32));
                } else {
                    OK(uc_reg_read(m.uc, UC_X86_REG_YMM2, got));
                }
                TEST_CHECK(memcmp(got, want, 32) == 0);
                TEST_MSG("%s, elements %02x, %d: another result", moves[i].name,
                         selected, k);
                if (stack) {
                    const uint16_t flat = FLAT_DATA;

                    OK(uc_reg_write(m.uc, UC_X86_REG_SS, &flat));
                }
            }
        }
    }
    OK(uc_close(m.uc));
}

static void test_x86_segment_masked_moves(void)
{
    check_masked_moves(0);
    check_masked_moves(1);
}

/* MASKMOVQ and MASKMOVDQU need their whole operand, whatever the mask, and the
 * upper eight bytes of the latter wrap with the address size on their own. */
static void check_masked_bytes(int translated)
{
    static const uint8_t dqu[] = {0x66, 0x0f, 0xf7, 0xd1};
    static const uint8_t q[] = {0x0f, 0xf7, 0xd1};
    static const uint8_t dqu16[] = {0x67, 0x66, 0x0f, 0xf7, 0xd1};
    uint8_t bytes[16], filler[16], got[16];
    Machine m;
    int wide, ones, k, j, vector;

    for (j = 0; j < 16; j++) {
        bytes[j] = (uint8_t)(0x30 + j);
    }
    memset(filler, 0xee, sizeof(filler));
    open_machine(&m, UC_CPU_X86_RAPTORLAKE, translated);
    OK(uc_reg_write(m.uc, UC_X86_REG_XMM2, bytes));
    OK(uc_mem_write(m.uc, 0x6000, bytes, 16));
    for (wide = 0; wide < 2; wide++) {
        const int size = wide ? 16 : 8;

        for (ones = 0; ones < 2; ones++) {
            uint8_t mask[16];

            memset(mask, ones ? 0xff : 0, sizeof(mask));
            for (k = 0; k <= size + 1; k++) {
                if (wide) {
                    OK(uc_reg_write(m.uc, UC_X86_REG_XMM1, mask));
                } else {
                    /* movq mm2, [0x6000]; and the mask, from mm2 or zero */
                    const uint8_t load[] = {0x0f, 0x6f, 0x15, 0,    0x60, 0,
                                            0,    0x0f, 0xef, 0xc9, 0xf4};
                    const uint8_t load1[] = {0x0f, 0x6f, 0x15, 0,    0x60, 0,
                                             0,    0x0f, 0x74, 0xc9, 0xf4};

                    OK(uc_mem_write(m.uc, CODE + 0x100, ones ? load1 : load,
                                    sizeof(load)));
                    OK(uc_emu_start(m.uc, CODE + 0x100, 0xdead0000, 0, 0));
                }
                load_segment(&m, UC_X86_REG_DS, k > size ? 0x1000 : 0x40 + k,
                             k > size ? READABLE : WRITABLE);
                set_register(&m, UC_X86_REG_EDI, 0x40);
                OK(uc_mem_write(m.uc, BASE + 0x40, filler, 16));
                vector =
                    wide ? run(&m, dqu, sizeof(dqu)) : run(&m, q, sizeof(q));
                TEST_CHECK(vector == (k == size ? -1 : 13));
                TEST_MSG("%d bytes, mask %d, %d allowed: %d", size, ones, k,
                         vector);
                OK(uc_mem_read(m.uc, BASE + 0x40, got, 16));
                TEST_CHECK(
                    memcmp(got, k == size && ones ? bytes : filler, size) == 0);
                TEST_MSG("%d bytes, mask %d, %d allowed: memory", size, ones,
                         k);
                {
                    const uint16_t flat = FLAT_DATA;

                    OK(uc_reg_write(m.uc, UC_X86_REG_DS, &flat));
                }
            }
        }
    }
    /* 16-bit addresses: the upper half of an operand at FFF8 lies at 0. */
    memset(got, 0xff, sizeof(got));
    OK(uc_reg_write(m.uc, UC_X86_REG_XMM1, got));
    load_segment(&m, UC_X86_REG_DS, 0x10000, WRITABLE);
    set_register(&m, UC_X86_REG_EDI, 0x5555fff8);
    OK(uc_mem_write(m.uc, BASE + 0x10000, filler, 16));
    TEST_CHECK(run(&m, dqu16, sizeof(dqu16)) == -1);
    OK(uc_mem_read(m.uc, BASE + 0xfff8, got, 8));
    OK(uc_mem_read(m.uc, BASE, got + 8, 8));
    TEST_CHECK(memcmp(got, bytes, 16) == 0);
    OK(uc_mem_read(m.uc, BASE + 0x10000, got, 16));
    TEST_CHECK(memcmp(got, filler, 16) == 0);
    OK(uc_close(m.uc));
}

static void test_x86_segment_masked_bytes(void)
{
    check_masked_bytes(0);
    check_masked_bytes(1);
}

/* A gather loads element after element. One that the segment refuses leaves
 * those in front of it loaded, with their mask elements zero, and the others,
 * with a mask of ones where it selected them: also in the upper half of the
 * mask of a gather with wide indices, which belongs to no element. */
static void check_gathers(int translated)
{
    static const struct {
        const char *name;
        int index, element, bytes; /* the sizes, and that of the vector */
        const char *code;          /* ymm3: mask, ymm1: index, ymm2: result */
    } gathers[] = {
        {"vgatherdps xmm2", 4, 4, 16, "\x26\xc4\xe2\x61\x92\x14\x0b"},
        {"vpgatherdd ymm2", 4, 4, 32, "\x26\xc4\xe2\x65\x90\x14\x0b"},
        {"vgatherqps xmm2", 8, 4, 16, "\x26\xc4\xe2\x61\x93\x14\x0b"},
        {"vpgatherqd ymm2", 8, 4, 32, "\x26\xc4\xe2\x65\x91\x14\x0b"},
        {"vgatherdpd ymm2", 4, 8, 32, "\x26\xc4\xe2\xe5\x92\x14\x0b"},
        {"vpgatherqq xmm2", 8, 8, 16, "\x26\xc4\xe2\xe1\x91\x14\x0b"},
    };
    Machine m;
    int i, bad, j, skip;

    open_machine(&m, UC_CPU_X86_RAPTORLAKE, translated);
    set_register(&m, UC_X86_REG_EBX, 0x100);
    load_segment(&m, UC_X86_REG_ES, 0x200, WRITABLE);
    for (j = 0; j < 0x100; j++) {
        const uint8_t byte = (uint8_t)j;

        OK(uc_mem_write(m.uc, BASE + 0x100 + j, &byte, 1));
    }
    for (i = 0; i < (int)(sizeof(gathers) / sizeof(*gathers)); i++) {
        const int wider = gathers[i].index > gathers[i].element
                              ? gathers[i].index
                              : gathers[i].element;
        const int count = gathers[i].bytes / wider;
        const int element = gathers[i].element;

        /* BAD is the element that lies beyond the limit; SKIP is whether the
         * mask leaves it out. */
        for (bad = 0; bad < count; bad++) {
            for (skip = 0; skip < 2; skip++) {
                uint8_t index[32] = {0}, mask[32], result[32], want[32];
                uint8_t want_mask[32], got[32];
                int vector;

                memset(mask, 0x81, sizeof(mask));
                memset(result, 0xee, sizeof(result));
                for (j = 0; j < count; j++) {
                    index[j * gathers[i].index] = (uint8_t)(16 * j + 1);
                    if (j == bad) {
                        index[j * gathers[i].index + 1] = 1;
                    }
                }
                if (skip) {
                    memset(mask + bad * element, 0x7f, element);
                }
                memcpy(want, result, 32);
                memset(want_mask, 0, sizeof(want_mask));
                if (!skip) {
                    memset(want_mask + bad * element, 0xff,
                           gathers[i].bytes - bad * element);
                }
                for (j = 0; j < count; j++) {
                    int b;

                    if (j == bad) {
                        if (skip) {
                            continue;
                        }
                        break;
                    }
                    for (b = 0; b < element; b++) {
                        want[j * element + b] = (uint8_t)(16 * j + 1 + b);
                    }
                }
                /* What lies behind the vector is zero with the first element,
                 * and all behind the elements at the end. */
                if (bad || skip) {
                    memset(want + gathers[i].bytes, 0, 32 - gathers[i].bytes);
                }
                if (skip) {
                    memset(want + count * element, 0, 32 - count * element);
                }
                OK(uc_reg_write(m.uc, UC_X86_REG_YMM1, index));
                OK(uc_reg_write(m.uc, UC_X86_REG_YMM2, result));
                OK(uc_reg_write(m.uc, UC_X86_REG_YMM3, mask));
                vector = run(&m, gathers[i].code, 7);
                TEST_CHECK(vector == (skip ? -1 : 13));
                TEST_MSG("%s, element %d, %d: %d", gathers[i].name, bad, skip,
                         vector);
                OK(uc_reg_read(m.uc, UC_X86_REG_YMM2, got));
                TEST_CHECK(memcmp(got, want, 32) == 0);
                TEST_MSG("%s, element %d, %d: result", gathers[i].name, bad,
                         skip);
                OK(uc_reg_read(m.uc, UC_X86_REG_YMM3, got));
                TEST_CHECK(memcmp(got, want_mask, 32) == 0);
                TEST_MSG("%s, element %d, %d: mask", gathers[i].name, bad,
                         skip);
            }
        }
    }
    OK(uc_close(m.uc));
}

static void test_x86_segment_gathers(void)
{
    check_gathers(0);
    check_gathers(1);
}

/* The areas of FXSAVE and XSAVE and of their counterparts: the segment has to
 * allow all of an area, which depends on the features asked for and on nothing
 * else, or nothing is stored or loaded. */
static void check_state_areas(int translated)
{
    static const struct {
        const char *name;
        int store;
        uint32_t features, bytes;
        uint8_t code[3]; /* [ebx] */
    } areas[] = {
        {"fxsave", 1, 0, 512, {0x0f, 0xae, 0x03}},
        {"fxrstor", 0, 0, 512, {0x0f, 0xae, 0x0b}},
        {"xsave 0", 1, 0, 576, {0x0f, 0xae, 0x23}},
        {"xsave 3", 1, 3, 576, {0x0f, 0xae, 0x23}},
        {"xsave 7", 1, 7, 832, {0x0f, 0xae, 0x23}},
        {"xsaveopt 4", 1, 4, 832, {0x0f, 0xae, 0x33}},
        {"xrstor 1", 0, 1, 576, {0x0f, 0xae, 0x2b}},
        {"xrstor 7", 0, 7, 832, {0x0f, 0xae, 0x2b}},
    };
    enum { At = 0x40, Room = 0x400 };
    uint8_t image[Room], got[Room], xmm[16];
    Machine m;
    int i, k;

    open_machine(&m, UC_CPU_X86_RAPTORLAKE, translated);
    set_register(&m, UC_X86_REG_EDX, 0);
    for (i = 0; i < (int)(sizeof(areas) / sizeof(*areas)); i++) {
        const uint32_t bytes = areas[i].bytes;
        const struct {
            const char *what;
            uint32_t at, inside;
            int stack, vector;
            uint8_t access;
        } cases[] = {
            {"fits", At, At + bytes, 0, -1, WRITABLE},
            {"a byte less", At, At + bytes - 1, 0, 13, WRITABLE},
            {"half of it", At, At + bytes / 2, 0, 13, WRITABLE},
            {"a byte less in SS", At, At + bytes - 1, 1, 12, WRITABLE},
            {"read-only", At, 0x1000, 0, areas[i].store ? 13 : -1, READABLE},
            /* Four bytes are checked, then the alignment, then the area. */
            {"not aligned", At + 8, 0x1000, 0, 13, WRITABLE},
            {"not aligned, three bytes in SS", At + 8, At + 11, 1, 12,
             WRITABLE},
            {"not aligned, four bytes in SS", At + 8, At + 12, 1, 13, WRITABLE},
        };

        for (k = 0; k < (int)(sizeof(cases) / sizeof(*cases)); k++) {
            const uint32_t mxcsr = 0x1f80, other = 0x1fbf;
            const uint16_t flat = FLAT_DATA;
            uint8_t code[4];
            int vector;

            memset(image, 0xee, sizeof(image));
            if (!areas[i].store) {
                memset(image, 0, sizeof(image));
                image[0] = 0x7f;
                image[1] = 3;
                memcpy(image + 24, &other, 4);
                memset(image + 160, 0x44, 16); /* xmm0 */
                image[512] = bytes == 512 ? 0 : 3;
            }
            OK(uc_mem_write(m.uc, BASE + cases[k].at, image, sizeof(image)));
            memset(xmm, 0x99, sizeof(xmm));
            OK(uc_reg_write(m.uc, UC_X86_REG_XMM0, xmm));
            set_register(&m, UC_X86_REG_MXCSR, mxcsr);
            set_register(&m, UC_X86_REG_EAX, areas[i].features);
            set_register(&m, UC_X86_REG_EBX, cases[k].at);
            load_segment(&m, cases[k].stack ? UC_X86_REG_SS : UC_X86_REG_ES,
                         cases[k].inside, cases[k].access);
            code[0] = cases[k].stack ? 0x36 : 0x26;
            memcpy(code + 1, areas[i].code, 3);
            vector = run(&m, code, sizeof(code));
            TEST_CHECK(vector == cases[k].vector);
            TEST_MSG("%s, %s: %d, not %d", areas[i].name, cases[k].what, vector,
                     cases[k].vector);
            if (vector >= 0) {
                uint32_t value = 0;
                uint8_t same[16];

                OK(uc_mem_read(m.uc, BASE + cases[k].at, got, sizeof(got)));
                TEST_CHECK(memcmp(got, image, sizeof(got)) == 0);
                TEST_MSG("%s, %s: memory", areas[i].name, cases[k].what);
                OK(uc_reg_read(m.uc, UC_X86_REG_XMM0, same));
                TEST_CHECK(memcmp(same, xmm, sizeof(same)) == 0);
                TEST_MSG("%s, %s: xmm0", areas[i].name, cases[k].what);
                OK(uc_reg_read(m.uc, UC_X86_REG_MXCSR, &value));
                TEST_CHECK(value == mxcsr);
                TEST_MSG("%s, %s: mxcsr %x", areas[i].name, cases[k].what,
                         value);
            }
            OK(uc_reg_write(m.uc, UC_X86_REG_SS, &flat));
        }
    }
    OK(uc_close(m.uc));
}

static void test_x86_segment_state_areas(void)
{
    check_state_areas(0);
    check_state_areas(1);
}

/* With 16-bit addresses the images go on at offset 0 behind 64 KiB, through a
 * segment with a limit as through a flat one. */
static void check_wrapped_images(int translated)
{
    static const struct {
        const char *name;
        uint32_t at;
        int bytes, start; /* of the comparison */
        uint8_t code[4];
    } images[] = {
        {"fxsave [bx]", 0xff80, 512, 0, {0x67, 0x0f, 0xae, 0x07}},
        {"xsave [bx]", 0xffc0, 832, 0, {0x67, 0x0f, 0xae, 0x27}},
        {"xsaveopt [bx]", 0xff40, 832, 0, {0x67, 0x0f, 0xae, 0x37}},
        {"fnsave [bx]", 0xffe4, 108, 0, {0x67, 0xdd, 0x37, 0x90}},
        {"fnstenv [bx]", 0xfff0, 28, 0, {0x67, 0xd9, 0x37, 0x90}},
    };
    static const uint8_t straight[][3] = {{0x0f, 0xae, 0x03},
                                          {0x0f, 0xae, 0x23},
                                          {0x0f, 0xae, 0x33},
                                          {0xdd, 0x33, 0x90},
                                          {0xd9, 0x33, 0x90}};
    uint8_t want[832], got[832], filler[832];
    Machine m;
    int i, j, flat;

    memset(filler, 0xee, sizeof(filler));
    for (flat = 0; flat < 2; flat++) {
        open_machine(&m, UC_CPU_X86_RAPTORLAKE, translated);
        for (j = 0; j < 8; j++) {
            uint8_t ymm[32];

            memset(ymm, 0x10 + j, 16);
            memset(ymm + 16, 0x20 + j, 16);
            OK(uc_reg_write(m.uc, UC_X86_REG_YMM0 + j, ymm));
        }
        set_register(&m, UC_X86_REG_EAX, 7);
        set_register(&m, UC_X86_REG_EDX, 0);
        for (i = 0; i < (int)(sizeof(images) / sizeof(*images)); i++) {
            const uint32_t base = flat ? 0 : BASE;
            const int first = 0x10000 - images[i].at;
            const int bytes = images[i].bytes;
            uint8_t low[0x400];
            uint8_t code[5];

            /* What the image is, at an address that needs no wrap. */
            OK(uc_mem_write(m.uc, 0x28000, filler, bytes));
            set_register(&m, UC_X86_REG_EBX, 0x28000);
            TEST_CHECK(run(&m, straight[i], 3) == -1);
            OK(uc_mem_read(m.uc, 0x28000, want, bytes));

            if (flat) {
                OK(uc_mem_read(m.uc, 0, low, sizeof(low)));
            } else {
                load_segment(&m, UC_X86_REG_ES, 0x10000, WRITABLE);
            }
            OK(uc_mem_write(m.uc, base + images[i].at, filler, bytes));
            OK(uc_mem_write(m.uc, base, filler, bytes - first));
            set_register(&m, UC_X86_REG_EBX, 0xabc00000 | images[i].at);
            /* the flat DS, or the tested segment in ES */
            code[0] = flat ? 0x3e : 0x26;
            memcpy(code + 1, images[i].code, 4);
            TEST_CHECK(run(&m, code, sizeof(code)) == -1);
            OK(uc_mem_read(m.uc, base + images[i].at, got, first));
            OK(uc_mem_read(m.uc, base, got + first, bytes - first));
            /* FNSAVE has emptied the registers before, and an environment
             * holds where the last instruction was. */
            if (images[i].bytes == 108 || images[i].bytes == 28) {
                TEST_CHECK(memcmp(got, want, 12) == 0);
                TEST_CHECK(memcmp(got + 20, want + 20, bytes - 20) == 0);
            } else {
                TEST_CHECK(memcmp(got, want, bytes) == 0);
            }
            TEST_MSG("%s, flat %d", images[i].name, flat);
            OK(uc_mem_read(m.uc, base + 0x10000, got, bytes - first));
            TEST_CHECK(memcmp(got, filler, bytes - first) == 0);
            TEST_MSG("%s, flat %d: behind 64 KiB", images[i].name, flat);
            if (flat) {
                OK(uc_mem_write(m.uc, 0, low, sizeof(low)));
            }
        }
        OK(uc_close(m.uc));
    }
}

static void test_x86_segment_wrapped_images(void)
{
    check_wrapped_images(0);
    check_wrapped_images(1);
}

/* An operand of the data segment that a prefix takes from the stack segment
 * raises #SS, like any other of that segment. */
static void check_stack_overrides(int translated)
{
    static const struct {
        const char *name;
        int length;
        uint8_t code[7];
    } insns[] = {
        {"cmpsb", 2, {0x36, 0xa6}},
        {"cmpsd", 2, {0x36, 0xa7}},
        {"repe cmpsb", 3, {0xf3, 0x36, 0xa6}},
        {"lodsb", 2, {0x36, 0xac}},
        {"movsb", 2, {0x36, 0xa4}},
        {"xlat", 2, {0x36, 0xd7}},
        {"mov al, [0x800]", 6, {0x36, 0xa0, 0x00, 0x08, 0, 0}},
        {"mov eax, [0x7fd]", 6, {0x36, 0xa1, 0xfd, 0x07, 0, 0}},
        {"mov [0x800], al", 6, {0x36, 0xa2, 0x00, 0x08, 0, 0}},
    };
    Machine m;
    int i, vector;

    open_machine(&m, UC_CPU_X86_RAPTORLAKE, translated);
    load_segment(&m, UC_X86_REG_SS, 0x800, WRITABLE);
    for (i = 0; i < (int)(sizeof(insns) / sizeof(*insns)); i++) {
        uint32_t esi = 0;

        set_register(&m, UC_X86_REG_ESI, 0x800);
        set_register(&m, UC_X86_REG_EDI, 0x900);
        set_register(&m, UC_X86_REG_EBX, 0x800);
        set_register(&m, UC_X86_REG_EAX, 0);
        set_register(&m, UC_X86_REG_ECX, 3);
        vector = run(&m, insns[i].code, insns[i].length);
        TEST_CHECK(vector == 12);
        TEST_MSG("%s: %d", insns[i].name, vector);
        OK(uc_reg_read(m.uc, UC_X86_REG_ESI, &esi));
        TEST_CHECK(esi == 0x800);
    }
    OK(uc_close(m.uc));
}

static void test_x86_segment_stack_overrides(void)
{
    check_stack_overrides(0);
    check_stack_overrides(1);
}

/* The other operands that a helper loads or stores: the whole of each has to
 * lie within its segment. */
static void check_other_operands(int translated)
{
    enum {
        Icelake = UC_CPU_X86_ICELAKE_SERVER,
        Raptorlake = UC_CPU_X86_RAPTORLAKE
    };
    static const struct {
        const char *name;
        int model;
        uint32_t bytes;
        int length;
        const char *code; /* [ebx] in ES */
    } insns[] = {
        {"clwb", Icelake, 1, 5, "\x26\x66\x0f\xae\x33"},
        {"clflushopt", Icelake, 1, 5, "\x26\x66\x0f\xae\x3b"},
        {"invpcid eax", Icelake, 16, 6, "\x26\x66\x0f\x38\x82\x03"},
        {"movdir64b edi, [m]", Raptorlake, 64, 6, "\x26\x66\x0f\x38\xf8\x3b"},
        /* 64 bytes, 16 elements of four */
        {"vrcp14ps zmm2, [m]", Icelake, 64, 7, "\x26\x62\xf2\x7d\x48\x4c\x13"},
        /* one element for all */
        {"vrcp14ps zmm2, [m]{1to16}", Icelake, 4, 7,
         "\x26\x62\xf2\x7d\x58\x4c\x13"},
        /* k1 selects the elements 0 and 1 */
        {"vrcp14ps zmm2{k1}, [m]", Icelake, 8, 7,
         "\x26\x62\xf2\x7d\x49\x4c\x13"},
    };
    const uint8_t zeros[64] = {0};
    const uint64_t k1 = 3;
    Machine m;
    int i, less, vector;

    for (i = 0; i < (int)(sizeof(insns) / sizeof(*insns)); i++) {
        open_machine(&m, insns[i].model, translated);
        set_register(&m, UC_X86_REG_EAX, 2);
        set_register(&m, UC_X86_REG_EBX, 0x40);
        set_register(&m, UC_X86_REG_EDI, 0x80);
        OK(uc_reg_write(m.uc, UC_X86_REG_K1, &k1));
        OK(uc_mem_write(m.uc, BASE + 0x40, zeros, sizeof(zeros)));
        for (less = 0; less < 2; less++) {
            /* The destination of MOVDIR64B always lies in ES. */
            const int two = insns[i].bytes == 64 && insns[i].length == 6;
            uint32_t inside = 0x40 + insns[i].bytes - less;
            uint8_t code[7];

            memcpy(code, insns[i].code, insns[i].length);
            if (two) {
                code[0] = 0x3e;
                load_segment(&m, UC_X86_REG_DS, inside, WRITABLE);
            } else {
                load_segment(&m, UC_X86_REG_ES, inside, WRITABLE);
            }
            vector = run(&m, code, insns[i].length);
            TEST_CHECK(vector == (less ? 13 : -1));
            TEST_MSG("%s, %d less: %d", insns[i].name, less, vector);
        }
        OK(uc_close(m.uc));
    }
    /* The destination of MOVDIR64B: through ES whatever the prefix, 64 bytes,
     * writable, and nothing is stored when it is refused. */
    open_machine(&m, UC_CPU_X86_RAPTORLAKE, translated);
    set_register(&m, UC_X86_REG_EBX, 0x6000);
    set_register(&m, UC_X86_REG_EDI, 0x80);
    for (i = 0; i < 3; i++) {
        uint8_t got[64], filler[64];
        const uint8_t code[] = {0x66, 0x0f, 0x38, 0xf8, 0x3b};

        memset(filler, 0xee, sizeof(filler));
        OK(uc_mem_write(m.uc, BASE + 0x80, filler, sizeof(filler)));
        load_segment(&m, UC_X86_REG_ES, i == 1 ? 0xbf : 0xc0,
                     i == 2 ? READABLE : WRITABLE);
        vector = run(&m, code, sizeof(code));
        TEST_CHECK(vector == (i ? 13 : -1));
        TEST_MSG("movdir64b to ES, %d: %d", i, vector);
        OK(uc_mem_read(m.uc, BASE + 0x80, got, sizeof(got)));
        TEST_CHECK(memcmp(got, i ? filler : zeros, sizeof(got)) == 0);
        TEST_MSG("movdir64b to ES, %d: memory", i);
    }
    OK(uc_close(m.uc));
}

static void test_x86_segment_other_operands(void)
{
    check_other_operands(0);
    check_other_operands(1);
}

/* The x87 images: the first part is checked, then the last byte, each against
 * the segment and then against its page, and then the parts in order. The
 * page behind BASE + 0x1000 is missing. */
static void check_image_order(int translated)
{
    static const struct {
        const char *name;
        int part, bytes;
        uint8_t code[3]; /* ES:[ebx] */
    } images[] = {
        {"fnstenv", 4, 28, {0x26, 0xd9, 0x33}},
        {"fldenv", 4, 28, {0x26, 0xd9, 0x23}},
        {"fnsave", 4, 108, {0x26, 0xdd, 0x33}},
        {"frstor", 4, 108, {0x26, 0xdd, 0x23}},
    };
    const uint32_t cr3 = DIRECTORY;
    uint32_t entry, cr0 = 0;
    Machine m;
    int i, k;

    open_machine(&m, UC_CPU_X86_RAPTORLAKE, translated);
    entry = TABLE | 7;
    OK(uc_mem_write(m.uc, DIRECTORY, &entry, 4));
    for (i = 0; i < SIZE / 0x1000; i++) {
        entry = i * 0x1000 | (i == (BASE + 0x1000) / 0x1000 ? 0 : 7);
        OK(uc_mem_write(m.uc, TABLE + 4 * i, &entry, 4));
    }
    OK(uc_reg_write(m.uc, UC_X86_REG_CR3, &cr3));
    OK(uc_reg_read(m.uc, UC_X86_REG_CR0, &cr0));
    cr0 |= 0x80000000;
    OK(uc_reg_write(m.uc, UC_X86_REG_CR0, &cr0));
    for (i = 0; i < (int)(sizeof(images) / sizeof(*images)); i++) {
        const int bytes = images[i].bytes;
        /* where the image begins, how much the segment allows from there */
        const struct {
            const char *what;
            uint32_t at;
            int inside, vector;
        } cases[] = {
            {"on the missing page, but not in the segment", 0x1000, 0, 13},
            {"the first part on the missing page", 0x1000, 8, 14},
            {"the first part out of the segment", 0xffe, 3, 13},
            {"the last byte out of the segment", 0xff0, bytes - 1, 13},
            {"the last byte on the missing page", 0xff0, bytes, 14},
        };

        for (k = 0; k < (int)(sizeof(cases) / sizeof(*cases)); k++) {
            int vector;

            load_segment(&m, UC_X86_REG_ES, cases[k].at + cases[k].inside,
                         WRITABLE);
            set_register(&m, UC_X86_REG_EBX, cases[k].at);
            vector = run(&m, images[i].code, sizeof(images[i].code));
            TEST_CHECK(vector == cases[k].vector);
            TEST_MSG("%s, %s: %d", images[i].name, cases[k].what, vector);
        }
    }
    OK(uc_close(m.uc));
}

static void test_x86_segment_image_order(void)
{
    check_image_order(0);
    check_image_order(1);
}

/* VCVTPS2PH to memory converts first: an exception that MXCSR does not mask
 * comes in front of that of the segment. Otherwise the segment's leaves MXCSR
 * and the memory as they were. */
static void check_conversions(int translated)
{
    static const struct {
        const char *name;
        int bytes, length;
        const char *code; /* ES:[ebx] */
    } forms[] = {
        {"vcvtps2ph [m], xmm1", 8, 7, "\x26\xc4\xe3\x79\x1d\x0b\x04"},
        {"vcvtps2ph [m], ymm1", 16, 7, "\x26\xc4\xe3\x7d\x1d\x0b\x04"},
    };
    uint8_t filler[16], got[16];
    uint32_t values[8];
    Machine m;
    int i, less, masked;

    memset(filler, 0xee, sizeof(filler));
    open_machine(&m, UC_CPU_X86_RAPTORLAKE, translated);
    set_register(&m, UC_X86_REG_EBX, 0x40);
    for (i = 0; i < 8; i++) {
        values[i] = 0x7149f2ca; /* beyond the halves: overflow, inexact */
    }
    OK(uc_reg_write(m.uc, UC_X86_REG_YMM1, values));
    for (i = 0; i < (int)(sizeof(forms) / sizeof(*forms)); i++) {
        for (less = 0; less < 3; less++) {
            for (masked = 0; masked < 2; masked++) {
                const uint32_t before = masked ? 0x1f80 : 0;
                const int refused = !masked ? 19 : less ? 13 : -1;
                uint32_t after = 0;
                int vector;

                /* one byte less, or read-only */
                load_segment(&m, UC_X86_REG_ES,
                             less == 2 ? 0x1000 : 0x40 + forms[i].bytes - less,
                             less == 2 ? READABLE : WRITABLE);
                OK(uc_mem_write(m.uc, BASE + 0x40, filler, sizeof(filler)));
                set_register(&m, UC_X86_REG_MXCSR, before);
                vector = run(&m, forms[i].code, forms[i].length);
                OK(uc_reg_read(m.uc, UC_X86_REG_MXCSR, &after));
                TEST_CHECK(vector == refused);
                TEST_CHECK(after == (refused == 13 ? before : before | 0x28));
                TEST_MSG("%s, %d less, masked %d: %d, mxcsr %x", forms[i].name,
                         less, masked, vector, after);
                OK(uc_mem_read(m.uc, BASE + 0x40, got, sizeof(got)));
                TEST_CHECK(!memcmp(got, filler, forms[i].bytes) ==
                           (refused >= 0));
            }
        }
    }
    OK(uc_close(m.uc));
}

static void test_x86_segment_conversions(void)
{
    check_conversions(0);
    check_conversions(1);
}

TEST_LIST = {
    {"test_x86_segment_masked_moves", test_x86_segment_masked_moves},
    {"test_x86_segment_masked_bytes", test_x86_segment_masked_bytes},
    {"test_x86_segment_gathers", test_x86_segment_gathers},
    {"test_x86_segment_state_areas", test_x86_segment_state_areas},
    {"test_x86_segment_wrapped_images", test_x86_segment_wrapped_images},
    {"test_x86_segment_stack_overrides", test_x86_segment_stack_overrides},
    {"test_x86_segment_other_operands", test_x86_segment_other_operands},
    {"test_x86_segment_image_order", test_x86_segment_image_order},
    {"test_x86_segment_conversions", test_x86_segment_conversions},
    {NULL, NULL}};
