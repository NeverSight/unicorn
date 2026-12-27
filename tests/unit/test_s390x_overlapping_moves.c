/* Original tests of the s390x MOVE LONG EXTENDED with operands that overlap,
 * NeverD contributors, 2026-12-26. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Data = 0x20000, Size = 0x3000 };

static void seen(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                 int64_t value, void *user_data)
{
    (void)uc;
    (void)type;
    (void)address;
    (void)size;
    (void)value;
    ++*(unsigned *)user_data;
}

/* The architecture leaves open what is behind a destructive overlap. Here it
 * is what memmove() gives, and so with a hook on the pages. */
static void test_s390x_overlap(void)
{
    /* mvcle %r2, %r4, 0; jo .-4 */
    static const uint8_t code[] = {0xa8, 0x24, 0x00, 0x00,
                                   0xa7, 0x14, 0xff, 0xfe};
    static const struct {
        uint16_t from, to, length;
    } rows[] = {
        {0x100, 0x101, 0x40},   {0x100, 0x120, 0x40},
        {0x120, 0x100, 0x40},   {0x100, 0x1f0, 0x100},
        {0x100, 0x200, 0x100},  {0xff8, 0xffa, 0x20},
        {0xffa, 0xff8, 0x20},   {0x0f00, 0x0f03, 0x1200},
        {0x0f03, 0x0f00, 0x1200},
    };

    for (size_t i = 0; i < 2 * sizeof(rows) / sizeof(rows[0]); i++) {
        const bool hooked = i % 2;
        const uint64_t from = Data + rows[i / 2].from;
        const uint64_t to = Data + rows[i / 2].to;
        const uint64_t length = rows[i / 2].length;
        /* What a page of either operand holds is moved at once. */
        static uint8_t want[Size], is[Size];
        unsigned at = 0, accesses = 0;
        uc_engine *uc;
        uc_hook hh;

        for (size_t k = 0; k < Size; k++) {
            want[k] = (uint8_t)(k * 7 + (k >> 8));
        }
        OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_mem_write(uc, Data, want, Size));
        OK(uc_reg_write(uc, UC_S390X_REG_R2, &to));
        OK(uc_reg_write(uc, UC_S390X_REG_R3, &length));
        OK(uc_reg_write(uc, UC_S390X_REG_R4, &from));
        OK(uc_reg_write(uc, UC_S390X_REG_R5, &length));
        if (hooked) {
            OK(uc_hook_add(uc, &hh, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, seen,
                           &accesses, 1, 0));
        }
        while (at < length) {
            const unsigned f = rows[i / 2].from + at, t = rows[i / 2].to + at;
            unsigned n = (unsigned)length - at;

            if (n > 0x1000 - f % 0x1000) {
                n = 0x1000 - f % 0x1000;
            }
            if (n > 0x1000 - t % 0x1000) {
                n = 0x1000 - t % 0x1000;
            }
            memmove(want + t, want + f, n);
            at += n;
        }

        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        OK(uc_mem_read(uc, Data, is, Size));
        for (at = 0; at < Size && is[at] == want[at]; at++) {
        }
        TEST_CHECK((accesses != 0) == hooked);
        TEST_CHECK(at == Size);
        TEST_MSG("%x bytes from %x to %x, %u accesses told: %x holds %02x, not "
                 "%02x",
                 (int)length, rows[i / 2].from, rows[i / 2].to, accesses, at,
                 is[at % Size], want[at % Size]);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_s390x_overlap", test_s390x_overlap}, {NULL, NULL}};
