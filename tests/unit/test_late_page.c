/* Original tests of memory that the hook of a failed access maps, NeverD
 * contributors, 2026-12-27. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

/* The access that has failed is made in the page that is there now, and is
 * told to the hooks at its address. This holds for the last page of the
 * address space as well, whose address is all ones but for the offset. */
enum {
    Code = 0x10000,
    Data = 0x20000,
    Other = 0x20000000,
    Size = 0x4000,
    At = Size - 64, /* in the page */
};

struct target {
    const char *name;
    uc_arch arch;
    int mode;
    int isa_bit;
    int pc, address, value;
    unsigned width, size;
    const char *load, *store; /* of the value, at the address */
    uint64_t last;            /* page, or none that a run can reach */
    uint64_t physical;        /* address of it */
};

#define LAST32 0xffffc000
#define LAST64 0xffffffffffffc000

static const struct target targets[] = {
    {"x86-32", UC_ARCH_X86, UC_MODE_32, 0, UC_X86_REG_EIP, UC_X86_REG_EDI,
     UC_X86_REG_EAX, 4, 2, "\x8b\x07", "\x89\x07", LAST32, LAST32},
    {"x86-64", UC_ARCH_X86, UC_MODE_64, 0, UC_X86_REG_RIP, UC_X86_REG_RDI,
     UC_X86_REG_RAX, 8, 3, "\x48\x8b\x07", "\x48\x89\x07", LAST64,
     LAST64 & 0xfffffffffffff}, /* of 52 bits */
    {"ARM", UC_ARCH_ARM, UC_MODE_ARM, 0, UC_ARM_REG_PC, UC_ARM_REG_R1,
     UC_ARM_REG_R0, 4, 4, "\x00\x00\x91\xe5", "\x00\x00\x81\xe5", LAST32,
     LAST32},
    {"Thumb", UC_ARCH_ARM, UC_MODE_THUMB, 1, UC_ARM_REG_PC, UC_ARM_REG_R1,
     UC_ARM_REG_R0, 4, 2, "\x08\x68", "\x08\x60", LAST32, LAST32},
    {"ARM64", UC_ARCH_ARM64, UC_MODE_ARM, 0, UC_ARM64_REG_PC, UC_ARM64_REG_X1,
     UC_ARM64_REG_X0, 8, 4, "\x20\x00\x40\xf9", "\x20\x00\x00\xf9", LAST64,
     LAST64},
    {"MIPS", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, 0,
     UC_MIPS_REG_PC, UC_MIPS_REG_5, UC_MIPS_REG_4, 4, 4, "\x8c\xa4\x00\x00",
     "\xac\xa4\x00\x00", 0, 0},
    {"RISC-V 32", UC_ARCH_RISCV, UC_MODE_RISCV32, 0, UC_RISCV_REG_PC,
     UC_RISCV_REG_A1, UC_RISCV_REG_A0, 4, 4, "\x03\xa5\x05\x00",
     "\x23\xa0\xa5\x00", LAST32, LAST32},
    {"RISC-V 64", UC_ARCH_RISCV, UC_MODE_RISCV64, 0, UC_RISCV_REG_PC,
     UC_RISCV_REG_A1, UC_RISCV_REG_A0, 8, 4, "\x03\xb5\x05\x00",
     "\x23\xb0\xa5\x00", LAST64, LAST64},
    {"PowerPC 32", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, 0,
     UC_PPC_REG_PC, UC_PPC_REG_4, UC_PPC_REG_3, 4, 4, "\x80\x64\x00\x00",
     "\x90\x64\x00\x00", LAST32, LAST32},
    {"PowerPC 64", UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, 0,
     UC_PPC_REG_PC, UC_PPC_REG_4, UC_PPC_REG_3, 8, 4, "\xe8\x64\x00\x00",
     "\xf8\x64\x00\x00", LAST64, LAST64 & 0xfffffffffffffff}, /* 60 bits */
    {"SPARC", UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, 0,
     UC_SPARC_REG_PC, UC_SPARC_REG_O1, UC_SPARC_REG_O0, 4, 4,
     "\xd0\x02\x40\x00", "\xd0\x22\x40\x00", LAST32, LAST32},
    {"SPARC64", UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, 0,
     UC_SPARC_REG_PC, UC_SPARC_REG_O1, UC_SPARC_REG_O0, 8, 4,
     "\xd0\x5a\x40\x00", "\xd0\x72\x40\x00", LAST64,
     LAST64 & 0x1ffffffffff}, /* of 41 bits */
    {"s390x", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, 0, UC_S390X_REG_PC,
     UC_S390X_REG_R3, UC_S390X_REG_R2, 8, 6, "\xe3\x20\x30\x00\x00\x04",
     "\xe3\x20\x30\x00\x00\x24", LAST64, LAST64},
    {"m68k", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, 0, UC_M68K_REG_PC,
     UC_M68K_REG_A0, UC_M68K_REG_D0, 4, 2, "\x20\x10", "\x20\x80", LAST32,
     LAST32},
    {"TriCore", UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, 0, UC_TRICORE_REG_PC,
     UC_TRICORE_REG_A2, UC_TRICORE_REG_D2, 4, 2, "\x54\x22", "\x74\x22", LAST32,
     LAST32},
};

enum access { Load, Store, Fetch, Accesses };

static const char *const names[] = {"load", "store", "fetch"};

static uint8_t host[Size];

static struct {
    const struct target *t;
    enum access access;
    uint64_t page; /* physical */
    unsigned faults, told;
} c;

static bool on_fault(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    c.faults++;
    TEST_CHECK(address == c.page + At);
    TEST_MSG("%s, %s: a fault at %llx, not %llx", c.t->name, names[c.access],
             (unsigned long long)address, (unsigned long long)c.page + At);
    OK(uc_mem_map_ptr(uc, c.page, Size, UC_PROT_ALL, host));
    return true;
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    const uint64_t expected = c.access == Fetch ? Data : c.page + At;

    c.told++;
    TEST_CHECK(address == expected);
    TEST_MSG("%s, %s: told of %llx, not %llx", c.t->name, names[c.access],
             (unsigned long long)address, (unsigned long long)expected);
}

static void check(const struct target *t, enum access access, bool last,
                  bool hooked)
{
    const uint64_t at = (last ? t->last : Other) + At;
    const uint64_t begin = access == Fetch ? at : Code;
    const uint64_t ones = t->width == 8 ? 0xffffffffffffffff : 0xffffffff;
    const uint64_t loaded = 0x5a5a5a5a5a5a5a5a & ones;
    const uint64_t kept = 0xa5a5a5a5a5a5a5a5 & ones;
    const uint64_t address = access == Fetch ? Data : at;
    uint64_t value = kept, memory = 0, pc = 0;
    uc_hook fault, hook;
    uc_engine *uc;
    uc_err err;

    c.t = t;
    c.access = access;
    c.page = last ? t->physical : Other;
    c.faults = c.told = 0;
    memset(host, 0x5a, sizeof(host));
    OK(uc_open(t->arch, t->mode, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Data, host, 8));
    if (access == Fetch) {
        memcpy(host + At, t->load, t->size);
    } else {
        OK(uc_mem_write(uc, Code, access == Load ? t->load : t->store,
                        t->size));
    }
    if (t->arch == UC_ARCH_S390X) {
        const uint64_t mask = 3ull << 31; /* addresses of 64 bits */

        OK(uc_reg_write(uc, UC_S390X_REG_PSWM, &mask));
    }
    OK(uc_reg_write(uc, t->address, &address));
    OK(uc_reg_write(uc, t->value, &value));
    OK(uc_hook_add(uc, &fault, UC_HOOK_MEM_UNMAPPED, on_fault, NULL, 1, 0));
    if (hooked) {
        OK(uc_hook_add(uc, &hook,
                       UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE |
                           UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER,
                       on_access, NULL, 1, 0));
    }

    err = uc_emu_start(uc, begin | (uint64_t)t->isa_bit, begin + t->size, 0, 0);
    value = 0;
    OK(uc_reg_read(uc, t->value, &value));
    OK(uc_reg_read(uc, t->pc, &pc));
    memcpy(&memory, host + At, t->width);
    TEST_CHECK(err == UC_ERR_OK && pc == begin + t->size && c.faults == 1);
    TEST_MSG("%s, %s in %s page: %s at %llx, %u faults", t->name, names[access],
             last ? "the last" : "another", uc_strerror(err),
             (unsigned long long)pc, c.faults);
    TEST_CHECK(
        (value & ones) == (access == Store ? kept : loaded) &&
        (access == Fetch || memory == (access == Store ? kept : loaded)));
    TEST_MSG("%s, %s in %s page: the register is %llx, memory %llx", t->name,
             names[access], last ? "the last" : "another",
             (unsigned long long)value, (unsigned long long)memory);
    TEST_CHECK(c.told == (hooked ? 2 : 0));
    TEST_MSG("%s, %s in %s page: %u calls", t->name, names[access],
             last ? "the last" : "another", c.told);
    OK(uc_close(uc));
}

static void test_page_mapped_by_fault_hook(void)
{
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        const struct target *t = &targets[i];

        if (!uc_arch_supported(t->arch)) {
            continue;
        }
        for (int access = 0; access < Accesses; access++) {
            /* Peripherals are there on TriCore, and no code. */
            const bool reached =
                t->last && !(t->arch == UC_ARCH_TRICORE && access == Fetch);

            for (int last = 0; last < (reached ? 2 : 1); last++) {
                check(t, access, last, false);
                check(t, access, last, true);
            }
        }
    }
}

TEST_LIST = {
    {"test_page_mapped_by_fault_hook", test_page_mapped_by_fault_hook},
    {NULL, NULL}};
