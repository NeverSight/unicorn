/* Original m68k memory shift tests, NeverD contributors, 2026-12-25.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The shifts and rotations of a word in memory move it by one bit. Which one
 * an instruction is stands in its bits 8 to 10, and bit 3 is one of the
 * addressing mode, which used to tell ASL from LSL here as it does in the
 * forms on a register: V was always 0 for some modes. */
enum { ASR, ASL, LSR, LSL, ROXR, ROXL, ROR, ROL, Operations };
enum { C = 1, V = 2, Z = 4, N = 8, X = 16 };
enum { Code = 0x10000, Data = 0x20000, Supervisor = 0x2700 };

static const char *const names[Operations] = {"asr",  "asl",  "lsr", "lsl",
                                              "roxr", "roxl", "ror", "rol"};

static const struct {
    const char *name;
    uint8_t mode; /* and the register */
    uint8_t length;
    int8_t before, after; /* of A0 to the operand */
    uint8_t extension[4];
} modes[] = {
    {"(a0)", 020, 2, 0, 0, {0}},
    {"(a0)+", 030, 2, 0, 2, {0}},
    {"-(a0)", 040, 2, 2, 0, {0}},
    {"4(a0)", 050, 4, -4, -4, {0, 4}},
    {"8(a0,d0.w)", 060, 4, -8, -8, {0, 8}},
    {"$20000.l", 071, 6, 0, 0, {0, 2, 0, 0}},
};

/* VALUE moved by one bit with the flags FLAGS; sets FLAGS. */
static uint16_t shift(int operation, uint16_t value, uint32_t *flags)
{
    const bool left = operation & 1;
    const bool x = *flags & X;
    const bool out = left ? value >> 15 : value & 1;
    uint16_t result = left ? value << 1 : value >> 1;
    bool overflow = false;

    switch (operation) {
    case ASR:
        result |= value & 0x8000;
        break;
    case ASL:
        overflow = (result ^ value) & 0x8000;
        break;
    case ROXR:
    case ROXL:
        result |= x ? left ? 1 : 0x8000 : 0;
        break;
    case ROR:
    case ROL:
        result |= out ? left ? 1 : 0x8000 : 0;
        break;
    default:
        break;
    }
    *flags = (out ? C : 0) | (overflow ? V : 0) | (result ? 0 : Z) |
             (result & 0x8000 ? N : 0) | ((operation >= ROR ? x : out) ? X : 0);
    return result;
}

static void test_m68k_memory_shifts(void)
{
    static const uint16_t values[] = {0,      1,      0x4000, 0x8000, 0x8001,
                                      0xc000, 0x7fff, 0xffff, 0x1234, 0xa5a5};
    uint64_t code = Code;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68040));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
    for (int op = 0; op < Operations; op++) {
        for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++) {
            const uint16_t word =
                0xe0c0 | (op >> 1) << 9 | (op & 1) << 8 | modes[m].mode;
            const uint8_t bytes[6] = {word >> 8,
                                      word & 0xff,
                                      modes[m].extension[0],
                                      modes[m].extension[1],
                                      modes[m].extension[2],
                                      modes[m].extension[3]};

            code += sizeof(bytes);
            OK(uc_mem_write(uc, code, bytes, sizeof(bytes)));
            for (size_t i = 0; i < 2 * sizeof(values) / sizeof(values[0]);
                 i++) {
                const uint16_t value = values[i / 2];
                uint32_t expected = i & 1 ? X : 0, d0 = 0;
                uint32_t sr = Supervisor | expected;
                uint32_t a0 = Data + modes[m].before;
                const uint16_t result = shift(op, value, &expected);
                uint8_t data[2] = {value >> 8, value & 0xff};

                OK(uc_mem_write(uc, Data, data, sizeof(data)));
                OK(uc_reg_write(uc, UC_M68K_REG_D0, &d0));
                OK(uc_reg_write(uc, UC_M68K_REG_A0, &a0));
                OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
                OK(uc_emu_start(uc, code, code + modes[m].length, 0, 0));
                OK(uc_reg_read(uc, UC_M68K_REG_SR, &sr));
                OK(uc_reg_read(uc, UC_M68K_REG_A0, &a0));
                OK(uc_mem_read(uc, Data, data, sizeof(data)));
                TEST_CHECK((data[0] << 8 | data[1]) == result &&
                           sr == (Supervisor | expected) &&
                           a0 == (uint32_t)(Data + modes[m].after));
                TEST_MSG("%s.w %s of %04x: %02x%02x, SR %04x, A0 %x; not "
                         "%04x, %04x",
                         names[op], modes[m].name, value, data[0], data[1], sr,
                         a0, result, Supervisor | expected);
            }
        }
    }
    OK(uc_close(uc));
}

TEST_LIST = {{"test_m68k_memory_shifts", test_m68k_memory_shifts},
             {NULL, NULL}};
