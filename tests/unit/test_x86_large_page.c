/* Original tests of code in a large page that gets other memory, NeverD
 * contributors, 2026-12-27. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

enum {
    Code = 0x1000,
    Stack = 0x3000,
    Tables = 0x4000,
    Large = 0x400000,     /* the page, which begins with the memory here */
    Other = 0x800000,     /* and gets that here */
    Routine = 0x5000,     /* in the page */
    LargeSize = 0x400000, /* of 32-bit code; the others have half of it */
};

enum { Rsp, Rax, Rbx, Rcx, Rdi, Rsi };

static int register_of(int bits, int which)
{
    static const int ids[2][6] = {
        {UC_X86_REG_ESP, UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_ECX,
         UC_X86_REG_EDI, UC_X86_REG_ESI},
        {UC_X86_REG_RSP, UC_X86_REG_RAX, UC_X86_REG_RBX, UC_X86_REG_RCX,
         UC_X86_REG_RDI, UC_X86_REG_RSI}};

    return ids[bits == 64][which];
}

/* Each engine has the first memory at its own addresses, in a large page. */
static uc_engine *open_engine(int bits)
{
    static const uint8_t routines[2][6] = {
        {0xbb, 1, 0, 0, 0, 0xc3},
        {0xbb, 2, 0, 0, 0, 0xc3}}; /* mov ebx, n; ret */
    const uint64_t cr3 = Tables, top = Stack;
    const uint64_t cr4 = bits == 64 ? 0x20 : 0x10; /* PAE or PSE */
    uint64_t cr0 = 0;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, bits == 64 ? UC_MODE_64 : UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_map(uc, Large, 2 * LargeSize, UC_PROT_ALL));
    OK(uc_mem_write(uc, Large + Routine, routines[0], sizeof(routines[0])));
    OK(uc_mem_write(uc, Other + Routine, routines[1], sizeof(routines[1])));
    if (bits == 64) {
        const uint64_t directories[] = {(Tables + 0x1000) | 3,
                                        (Tables + 0x2000) | 3};
        const uint64_t first = 0x83, large = Large | 0x83;

        OK(uc_mem_write(uc, Tables, &directories[0], 8));
        OK(uc_mem_write(uc, Tables + 0x1000, &directories[1], 8));
        OK(uc_mem_write(uc, Tables + 0x2000, &first, 8));
        OK(uc_mem_write(uc, Tables + 0x2010, &large, 8));
    } else {
        const uint32_t directory[] = {0x83, Large | 0x83};

        OK(uc_mem_write(uc, Tables, directory, sizeof(directory)));
    }
    OK(uc_reg_write(uc, UC_X86_REG_CR3, &cr3));
    OK(uc_reg_write(uc, UC_X86_REG_CR4, &cr4));
    OK(uc_reg_read(uc, UC_X86_REG_CR0, &cr0));
    cr0 |= 0x80000001;
    OK(uc_reg_write(uc, UC_X86_REG_CR0, &cr0));
    OK(uc_reg_write(uc, register_of(bits, Rsp), &top));
    return uc;
}

/* INVLPG of any address in a large page is enough for code at all of its
 * addresses, however the program goes there. */
static void test_x86_invalidate_page_of_code(void)
{
    /* call; mov [rdi], ecx; invlpg [rsi]; call */
    static const uint8_t change[] = {0x89, 0x0f, 0x0f, 0x01, 0x3e};

    for (int i = 0; i < 8; i++) {
        const int bits = i & 1 ? 64 : 32;
        const bool direct = i & 2, same = i & 4;
        const uint64_t entry = bits == 64 ? Tables + 0x2010 : Tables + 4;
        const uint64_t target = Large + Routine, value = Other | 0x83;
        const uint64_t address = Large + (same ? Routine : 0);
        uc_engine *uc = open_engine(bits);
        uint8_t code[32];
        uint64_t end, ebx = 0;
        size_t size = 0;
        uc_err err;

        for (int n = 0; n < 2; n++) {
            if (direct) {
                const int32_t distance =
                    Large + Routine - (Code + (int32_t)size + 5);

                code[size] = 0xe8;
                memcpy(code + size + 1, &distance, 4);
                size += 5;
            } else {
                memcpy(code + size, "\xff\xd0", 2); /* call rax */
                size += 2;
            }
            if (!n) {
                memcpy(code + size, change, sizeof(change));
                size += sizeof(change);
            }
        }
        end = Code + size;
        OK(uc_mem_write(uc, Code, code, size));
        OK(uc_reg_write(uc, register_of(bits, Rax), &target));
        OK(uc_reg_write(uc, register_of(bits, Rcx), &value));
        OK(uc_reg_write(uc, register_of(bits, Rdi), &entry));
        OK(uc_reg_write(uc, register_of(bits, Rsi), &address));
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, &end, 1));
        err = uc_emu_start(uc, Code, 0, 0, 0);
        OK(uc_reg_read(uc, register_of(bits, Rbx), &ebx));
        TEST_CHECK(err == UC_ERR_OK && ebx == 2);
        TEST_MSG("%d bits, %s call, INVLPG of %s address: %s, routine %d", bits,
                 direct ? "direct" : "indirect", same ? "its" : "another",
                 uc_strerror(err), (int)ebx);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_x86_invalidate_page_of_code",
              test_x86_invalidate_page_of_code},
             {NULL, NULL}};
