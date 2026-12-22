/* Original BCD adjust flag regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* AAA, AAS and AAD in 32-bit code, recorded on both core types of an Intel
 * Core i9-13900H, which agree. After AAA and AAS, SF and OF are clear and
 * ZF and PF follow the final AL; AAD sets every flag from its byte
 * addition of AH times the base to AL. The SDM leaves those flags
 * undefined. */
typedef struct {
    uint8_t code[2];
    uint8_t length;
    uint32_t eax, flags, expect_eax, expect_flags;
} bcd_case;

static const bcd_case cases[] = {
    {{0x37}, 1, 0x48760100, 0x0c0, 0x48760100, 0x044},       /* aaa */
    {{0x37}, 1, 0x14300100, 0x851, 0x14300206, 0x015},       /* aaa */
    {{0x3f}, 1, 0xbfba0000, 0x004, 0xbfba0000, 0x044},       /* aas */
    {{0x3f}, 1, 0x8ff00100, 0x011, 0x8ff0ff0a, 0x015},       /* aas */
    {{0xd5, 0x0a}, 2, 0x3fdf2e04, 0x0d5, 0x3fdf00d0, 0x090}, /* aad */
    {{0xd5, 0x0a}, 2, 0xd3b93306, 0x011, 0xd3b90004, 0x011}, /* aad */
    {{0xd5, 0x10}, 2, 0x6ddcff10, 0x011, 0x6ddc0000, 0x045}, /* aad 16 */
    {{0xd5, 0xff}, 2, 0xad120103, 0x081, 0xad120002, 0x011}, /* aad 255 */
    {{0xd5, 0xff}, 2, 0x50a30104, 0x051, 0x50a30003, 0x015}, /* aad 255 */
};

static void test_x86_bcd_adjust_flags(void)
{
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const bcd_case *c = &cases[i];
        uc_engine *uc = NULL;
        uint32_t eax = c->eax, flags = 0x202 | c->flags;

        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
        OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, 0x1000, c->code, c->length));
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &eax));
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
        OK(uc_emu_start(uc, 0x1000, 0x1000 + c->length, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
        OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
        OK(uc_close(uc));
        TEST_CHECK(eax == c->expect_eax);
        TEST_CHECK((flags & 0x8d5) == c->expect_flags);
        TEST_MSG("case %u: eax %08x flags %03x", (unsigned)i, eax,
                 flags & 0x8d5);
    }
}

TEST_LIST = {{"test_x86_bcd_adjust_flags", test_x86_bcd_adjust_flags},
             {NULL, NULL}};
