/* Original tests of the registers that choose what an address is translated
 * to, set by a restored context and by the register API, NeverD contributors,
 * 2026-12-27. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Two address spaces have the page at Virtual at First, or at Second. What a
 * program has loaded in one of them must not be found in the other. */
enum {
    Page = 0x2000, /* no target has larger ones */
    Code = 0x10000,
    Load = Code + 0x800, /* the instruction that loads the word */
    Tables = 0x20000,
    TableSize = 0x8000, /* for one of the spaces */
    Virtual = 0x200000,
    First = 0x400000,
    Second = 0x600000,
    Hashed = 0x80000, /* the table of PowerPC 64 */
    HashedSize = 0x40000,
};

#define LENGTH(array) (sizeof(array) / sizeof(*(array)))

static const uint32_t words[2] = {0x11223344, 0x55667788};

struct target {
    const char *name;
    uc_arch arch;
    int mode, model;
    int address, result; /* registers */
    unsigned load_size;
    const char *load;
    uint64_t code_base; /* where a program finds physical address 0 */
    void (*set_up)(uc_engine *uc);
    void (*select)(uc_engine *uc, unsigned space);
    /* What the first access to a page and the first store to it set in memory,
     * at a part of the entry of Virtual in the first space, and a store */
    uint32_t entry;
    unsigned entry_size;
    uint32_t accessed, written;
    unsigned store_size;
    const char *store;
};

static void write_reg(uc_engine *uc, int reg, uint64_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static void put(uc_engine *uc, uint64_t address, uint64_t value, unsigned size,
                bool big_endian)
{
    uint8_t bytes[8];

    for (unsigned i = 0; i < size; i++) {
        bytes[i] = (uint8_t)(value >> 8 * (big_endian ? size - 1 - i : i));
    }
    OK(uc_mem_write(uc, address, bytes, size));
}

static uint32_t tables_of(unsigned space)
{
    return Tables + space * TableSize;
}

static uint32_t data_of(unsigned space)
{
    return space ? Second : First;
}

static void run(uc_engine *uc, const struct target *t, uint32_t at,
                const char *code, size_t size)
{
    OK(uc_mem_write(uc, at, code, size));
    OK(uc_emu_start(uc, t->code_base + at, t->code_base + at + size, 0, 0));
}

/* ARM: a table of sections of 1 MB, for the short descriptors */
static void write_arm_cp15(uc_engine *uc, unsigned crn, unsigned opc2,
                           uint32_t value)
{
    uc_arm_cp_reg reg = {.cp = 15, .crn = crn, .opc2 = opc2, .val = value};

    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &reg));
}

static void set_up_arm(uc_engine *uc)
{
    uc_arm_cp_reg control = {.cp = 15, .crn = 1};

    for (unsigned space = 0; space < 2; space++) {
        const uint32_t table = tables_of(space);

        put(uc, table, 0xc02, 4, false);
        put(uc, table + (Virtual >> 20) * 4, data_of(space) | 0xc02, 4, false);
    }
    write_arm_cp15(uc, 3, 0, 1); /* DACR: a client of domain 0 */
    write_arm_cp15(uc, 2, 0, Tables);
    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &control));
    control.val |= 1;
    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &control));
}

static void select_arm(uc_engine *uc, unsigned space)
{
    write_arm_cp15(uc, 2, 0, tables_of(space));
}

/* ARM64: a table of blocks of 2 MB for addresses of 30 bits */
static void write_arm64_sysreg(uc_engine *uc, unsigned crn, unsigned op2,
                               uint64_t value)
{
    uc_arm64_cp_reg reg = {.op0 = 3, .crn = crn, .op2 = op2, .val = value};

    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &reg));
}

static void set_up_arm64(uc_engine *uc)
{
    uc_arm64_cp_reg control = {.op0 = 3, .crn = 1};

    for (unsigned space = 0; space < 2; space++) {
        const uint32_t table = tables_of(space);

        put(uc, table, 0x401, 8, false);
        put(uc, table + (Virtual >> 21) * 8, data_of(space) | 0x401, 8, false);
    }
    write_arm64_sysreg(uc, 2, 2, (uint64_t)2 << 30 | 1 << 23 | 34);
    write_reg(uc, UC_ARM64_REG_TTBR0_EL1, Tables);
    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &control));
    control.val |= 1;
    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &control));
}

static void select_arm64(uc_engine *uc, unsigned space)
{
    write_reg(uc, UC_ARM64_REG_TTBR0_EL1, tables_of(space));
}

/* x86: a table of pages of 4 MB */
static void set_up_x86(uc_engine *uc)
{
    uint64_t cr0 = 0;

    for (unsigned space = 0; space < 2; space++) {
        const uint32_t table = tables_of(space);

        put(uc, table, (table + 0x1000) | 0x63, 4, false);
        for (uint32_t page = 0; page < 1024; page++) {
            const uint32_t at = page << 12;

            put(uc, table + 0x1000 + page * 4,
                (at == Virtual ? data_of(space) : at) | 0x63, 4, false);
        }
    }
    write_reg(uc, UC_X86_REG_CR3, Tables);
    OK(uc_reg_read(uc, UC_X86_REG_CR0, &cr0));
    write_reg(uc, UC_X86_REG_CR0, cr0 | 1u << 31 | 1);
}

static void select_x86(uc_engine *uc, unsigned space)
{
    write_reg(uc, UC_X86_REG_CR3, tables_of(space));
}

/* Four levels, whose last one has pages of 2 MB */
static void set_up_x86_64(uc_engine *uc)
{
    uint64_t cr0 = 0, cr4 = 0;

    for (unsigned space = 0; space < 2; space++) {
        const uint32_t table = tables_of(space);

        put(uc, table, (table + 0x1000) | 0x63, 8, false);
        put(uc, table + 0x1000, (table + 0x2000) | 0x63, 8, false);
        put(uc, table + 0x2000, 0xe3, 8, false);
        put(uc, table + 0x2000 + (Virtual >> 21) * 8, data_of(space) | 0xe3, 8,
            false);
    }
    write_reg(uc, UC_X86_REG_CR3, Tables);
    OK(uc_reg_read(uc, UC_X86_REG_CR4, &cr4));
    write_reg(uc, UC_X86_REG_CR4, cr4 | 1 << 5);
    OK(uc_reg_read(uc, UC_X86_REG_CR0, &cr0));
    write_reg(uc, UC_X86_REG_CR0, cr0 | 1u << 31 | 1);
}

/* RISC-V: the data of the machine mode is accessed as in supervisor mode. */
static void set_up_riscv(uc_engine *uc)
{
    int mode;

    OK(uc_ctl_get_mode(uc, &mode));
    for (unsigned space = 0; space < 2; space++) {
        const bool wide = mode & UC_MODE_RISCV64;
        const uint32_t table = tables_of(space), size = wide ? 8 : 4;
        const uint32_t leaf = data_of(space) >> 2 | 0xc7;

        put(uc, table, (table + 0x1000) >> 2 | 1, size, false);
        put(uc, table + 0x1000 + (Virtual >> (wide ? 21 : 12)) * size, leaf,
            size, false);
    }
    write_reg(uc, UC_RISCV_REG_MSTATUS, 1 << 17 | 1 << 11);
}

static void select_riscv32(uc_engine *uc, unsigned space)
{
    write_reg(uc, UC_RISCV_REG_SATP, 1u << 31 | tables_of(space) >> 12);
}

static void select_riscv64(uc_engine *uc, unsigned space)
{
    write_reg(uc, UC_RISCV_REG_SATP,
              (uint64_t)8 << 60 | tables_of(space) >> 12);
}

/* 68040: tables of three levels, for pages of 4 KB */
static void set_up_m68k(uc_engine *uc)
{
    for (unsigned space = 0; space < 2; space++) {
        const uint32_t root = tables_of(space), pointers = root + 0x200;
        const uint32_t code = root + 0x400, data = root + 0x500;

        put(uc, root, pointers | 3, 4, true);
        put(uc, pointers, code | 3, 4, true);
        put(uc, pointers + (Virtual >> 18) * 4, data | 3, 4, true);
        put(uc, code + (Code >> 12) * 4, Code | 1, 4, true);
        put(uc, data, data_of(space) | 1, 4, true);
    }
    write_reg(uc, UC_M68K_REG_SR, 0x2700);
    write_reg(uc, UC_M68K_REG_CR_SRP, Tables);
    write_reg(uc, UC_M68K_REG_CR_TC, 0x8000);
}

static void select_m68k(uc_engine *uc, unsigned space)
{
    write_reg(uc, UC_M68K_REG_CR_SRP, tables_of(space));
}

/* s390x: a table of segments, and one of the pages of each */
static void set_up_s390x(uc_engine *uc)
{
    for (unsigned space = 0; space < 2; space++) {
        const uint32_t segments = tables_of(space);
        const uint32_t code = segments + 0x1000, data = segments + 0x2000;

        put(uc, segments, code, 8, true);
        put(uc, segments + (Virtual >> 20) * 8, data, 8, true);
        put(uc, code + (Code >> 12) * 8, Code, 8, true);
        put(uc, data, data_of(space), 8, true);
    }
    write_reg(uc, UC_S390X_REG_PSWM, (uint64_t)1 << 58 | (uint64_t)3 << 31);
}

static void select_s390x(uc_engine *uc, unsigned space)
{
    write_reg(uc, UC_S390X_REG_CR1, tables_of(space));
}

static const struct target *target_of(uc_arch arch);

/* PowerPC: a block of 128 KB */
static void set_up_ppc(uc_engine *uc)
{
    write_reg(uc, UC_PPC_REG_MSR, 0x10); /* DR */
}

static void select_ppc(uc_engine *uc, unsigned space)
{
    /* mtspr DBAT0U, r3; mtspr DBAT0L, r4 */
    static const char code[] = "\x7c\x78\x83\xa6\x7c\x99\x83\xa6";

    write_reg(uc, UC_PPC_REG_3, Virtual | 3);
    write_reg(uc, UC_PPC_REG_4, data_of(space) | 2);
    run(uc, target_of(UC_ARCH_PPC), Code, code, 8);
}

/* PowerPC 405: an entry of the TLB for each of two processes */
static void select_ppc405(uc_engine *uc, unsigned space)
{
    static const char code[] = "\x7c\x71\xeb\xa6"; /* mtspr PID, r3 */

    write_reg(uc, UC_PPC_REG_3, space + 1);
    run(uc, target_of(UC_ARCH_PPC), Code, code, 4);
}

static void set_up_ppc405(uc_engine *uc)
{
    /* tlbwe r4, r6, 1; tlbwe r5, r6, 0: the entry has the PID */
    static const char code[] = "\x7c\x86\x0f\xa4\x7c\xa6\x07\xa4";

    for (unsigned space = 0; space < 2; space++) {
        select_ppc405(uc, space);
        write_reg(uc, UC_PPC_REG_4, data_of(space) | 0x300);
        write_reg(uc, UC_PPC_REG_5, Virtual | 1 << 7 | 0x40);
        write_reg(uc, UC_PPC_REG_6, space);
        run(uc, target_of(UC_ARCH_PPC), Code, code, 8);
    }
    write_reg(uc, UC_PPC_REG_MSR, 0x10); /* DR */
}

/* PowerPC 750: a segment with a page of the hashed table */
static void select_ppc750(uc_engine *uc, unsigned space)
{
    /* mtsr 0, r3; isync */
    static const char code[] = "\x7c\x60\x01\xa4\x4c\x00\x01\x2c";

    write_reg(uc, UC_PPC_REG_3, space + 1);
    run(uc, target_of(UC_ARCH_PPC), Code, code, 8);
}

static void set_up_ppc750(uc_engine *uc)
{
    static const char mtsdr1[] = "\x7c\x79\x03\xa6"; /* mtspr SDR1, r3 */

    OK(uc_mem_map(uc, Hashed, HashedSize, UC_PROT_ALL));
    for (unsigned space = 0; space < 2; space++) {
        const uint32_t group = ((space + 1) ^ Virtual >> 12) & 0x3ff;

        put(uc, Hashed + group * 64, 1u << 31 | (space + 1) << 7, 4, true);
        put(uc, Hashed + group * 64 + 4, data_of(space) | 0x182, 4, true);
    }
    write_reg(uc, UC_PPC_REG_3, Hashed);
    run(uc, target_of(UC_ARCH_PPC), Code, mtsdr1, 4);
    write_reg(uc, UC_PPC_REG_MSR, 0x10); /* DR */
}

/* PowerPC 64: a segment with a page of the hashed table, whose entries begin
 * with the number of the segment */
static void select_ppc64(uc_engine *uc, unsigned space)
{
    /* slbie r7; slbmte r3, r4; isync */
    static const char code[] = "\x7c\x00\x3b\x64\x7c\x60\x23\x24"
                               "\x4c\x00\x01\x2c";

    write_reg(uc, UC_PPC_REG_3, (space + 1) << 12);
    write_reg(uc, UC_PPC_REG_4, 0x08000001);
    write_reg(uc, UC_PPC_REG_7, 0);
    run(uc, target_of(UC_ARCH_PPC), Code, code, 12);
}

static void set_up_ppc64(uc_engine *uc)
{
    static const char mtsdr1[] = "\x7c\x79\x03\xa6"; /* mtspr SDR1, r3 */

    OK(uc_mem_map(uc, Hashed, HashedSize, UC_PROT_ALL));
    for (unsigned space = 0; space < 2; space++) {
        const uint64_t group = ((space + 1) ^ Virtual >> 12) & 0x7ff;

        put(uc, Hashed + group * 128, (uint64_t)(space + 1) << 12 | 1, 8, true);
        put(uc, Hashed + group * 128 + 8, data_of(space) | 0x182, 8, true);
    }
    write_reg(uc, UC_PPC_REG_3, Hashed);
    run(uc, target_of(UC_ARCH_PPC), Code, mtsdr1, 4);
    write_reg(uc, UC_PPC_REG_MSR, (uint64_t)1 << 63 | 0x10); /* SF, DR */
}

/* MIPS: an entry of the TLB for each of two address space identifiers */
static void select_mips(uc_engine *uc, unsigned space)
{
    /* mtc0 $t0, EntryHi */
    static const char code[] = "\x40\x88\x50\x00";

    write_reg(uc, UC_MIPS_REG_T0, Virtual | (space + 1));
    run(uc, target_of(UC_ARCH_MIPS), Code, code, 4);
}

static void set_up_mips(uc_engine *uc)
{
    /* mtc0 $t0, EntryHi; mtc0 $t1, EntryLo0; mtc0 $zero, EntryLo1;
     * mtc0 $zero, PageMask; mtc0 $t3, Index; tlbwi */
    static const char code[] = "\x40\x88\x50\x00\x40\x89\x10\x00"
                               "\x40\x80\x18\x00\x40\x80\x28\x00"
                               "\x40\x8b\x00\x00\x42\x00\x00\x02";

    write_reg(uc, UC_MIPS_REG_CP0_STATUS, 0);
    for (unsigned space = 0; space < 2; space++) {
        write_reg(uc, UC_MIPS_REG_T0, Virtual | (space + 1));
        write_reg(uc, UC_MIPS_REG_T1, data_of(space) >> 6 | 0x1e);
        write_reg(uc, UC_MIPS_REG_T3, space);
        run(uc, target_of(UC_ARCH_MIPS), Code, code, sizeof(code) - 1);
    }
}

/* SPARC V8: a table of two contexts, with segments of 256 KB */
static void set_up_sparc(uc_engine *uc)
{
    /* sta %o3, [%g1] 4 */
    static const char code[] = "\xd6\xa0\x40\x80";

    for (unsigned space = 0; space < 2; space++) {
        const uint32_t regions = tables_of(space) + 0x400;
        const uint32_t segments = regions + 0x400;

        put(uc, Tables + space * 4, regions >> 4 | 1, 4, true);
        put(uc, regions, segments >> 4 | 1, 4, true);
        put(uc, segments, 0x6e, 4, true);
        put(uc, segments + (Virtual >> 18) * 4, data_of(space) >> 4 | 0x6e, 4,
            true);
    }
    write_reg(uc, UC_SPARC_REG_PSR, 0x80); /* supervisor mode */
    write_reg(uc, UC_SPARC_REG_G1, 0x100);
    write_reg(uc, UC_SPARC_REG_O3, Tables >> 4);
    run(uc, target_of(UC_ARCH_SPARC), Code, code, 4);
    write_reg(uc, UC_SPARC_REG_G1, 0);
    write_reg(uc, UC_SPARC_REG_O3, 1);
    run(uc, target_of(UC_ARCH_SPARC), Code, code, 4);
}

static void select_sparc(uc_engine *uc, unsigned space)
{
    static const char code[] = "\xd6\xa0\x40\x80";

    write_reg(uc, UC_SPARC_REG_G1, 0x200);
    write_reg(uc, UC_SPARC_REG_O3, space);
    run(uc, target_of(UC_ARCH_SPARC), Code, code, 4);
}

/* SPARC V9: an entry of the TLB for the data of each of two contexts */
static void set_up_sparc64(uc_engine *uc)
{
    /* stxa %o0, [%g1] ASI_DMMU; stxa %o1, [%g2] ASI_DTLB_DATA_ACCESS;
     * stxa %o2, [%g0] ASI_LSU_CONTROL_REG */
    static const char code[] = "\xd0\xf0\x4b\x00\xd2\xf0\x8b\xa0"
                               "\xd4\xf0\x08\xa0";

    write_reg(uc, UC_SPARC_REG_PSTATE, 4); /* privileged mode */
    for (unsigned space = 0; space < 2; space++) {
        write_reg(uc, UC_SPARC_REG_G1, 0x30); /* the tag */
        write_reg(uc, UC_SPARC_REG_O0, Virtual | (space + 1));
        write_reg(uc, UC_SPARC_REG_G2, space << 3);
        write_reg(uc, UC_SPARC_REG_O1,
                  (uint64_t)1 << 63 | data_of(space) | 0x72);
        write_reg(uc, UC_SPARC_REG_O2, 8); /* translation of the data */
        run(uc, target_of(UC_ARCH_MAX), Code, code, sizeof(code) - 1);
    }
}

static void select_sparc64(uc_engine *uc, unsigned space)
{
    /* stxa %o0, [%g1] ASI_DMMU: the primary context */
    static const char code[] = "\xd0\xf0\x4b\x00";

    write_reg(uc, UC_SPARC_REG_G1, 8);
    write_reg(uc, UC_SPARC_REG_O0, space + 1);
    run(uc, target_of(UC_ARCH_MAX), Code, code, 4);
}

static const struct target targets[] = {
    {"x86-32", UC_ARCH_X86, UC_MODE_32, -1, UC_X86_REG_ESI, UC_X86_REG_EAX, 2,
     "\x8b\x06", 0, set_up_x86, select_x86, Tables + 0x1000 + (Virtual >> 10),
     4, 0x20, 0x40, 2, "\x89\x06"},
    {"x86-64", UC_ARCH_X86, UC_MODE_64, -1, UC_X86_REG_RSI, UC_X86_REG_RAX, 2,
     "\x8b\x06", 0, set_up_x86_64, select_x86,
     Tables + 0x2000 + (Virtual >> 18), 8, 0x20, 0x40, 2, "\x89\x06"},
    {"ARM", UC_ARCH_ARM, UC_MODE_ARM, -1, UC_ARM_REG_R2, UC_ARM_REG_R1, 4,
     "\x00\x10\x92\xe5", 0, set_up_arm, select_arm},
    {"ARM64", UC_ARCH_ARM64, UC_MODE_ARM, -1, UC_ARM64_REG_X2, UC_ARM64_REG_X1,
     4, "\x41\x00\x40\xb9", 0, set_up_arm64, select_arm64},
    {"RISC-V 32", UC_ARCH_RISCV, UC_MODE_RISCV32, -1, UC_RISCV_REG_A2,
     UC_RISCV_REG_A1, 4, "\x83\x25\x06\x00", 0, set_up_riscv, select_riscv32,
     Tables + 0x1000 + (Virtual >> 10), 4, 0x40, 0x80, 4, "\x23\x20\xb6\x00"},
    {"RISC-V 64", UC_ARCH_RISCV, UC_MODE_RISCV64, -1, UC_RISCV_REG_A2,
     UC_RISCV_REG_A1, 4, "\x83\x25\x06\x00", 0, set_up_riscv, select_riscv64,
     Tables + 0x1000 + (Virtual >> 18), 8, 0x40, 0x80, 4, "\x23\x20\xb6\x00"},
    {"68040", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_CPU_M68K_M68040,
     UC_M68K_REG_A0, UC_M68K_REG_D1, 2, "\x22\x10", 0, set_up_m68k, select_m68k,
     Tables + 0x500, 4, 0x8, 0x10, 2, "\x20\x81"},
    {"s390x", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, -1, UC_S390X_REG_R2,
     UC_S390X_REG_R1, 4, "\x58\x10\x20\x00", 0, set_up_s390x, select_s390x},
    {"PowerPC", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, -1,
     UC_PPC_REG_6, UC_PPC_REG_5, 4, "\x80\xa6\x00\x00", 0, set_up_ppc,
     select_ppc},
    {"PowerPC 405", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN,
     UC_CPU_PPC32_405GPR, UC_PPC_REG_6, UC_PPC_REG_5, 4, "\x80\xa6\x00\x00", 0,
     set_up_ppc405, select_ppc405},
    {"PowerPC 750", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN,
     UC_CPU_PPC32_750_V3_1, UC_PPC_REG_6, UC_PPC_REG_5, 4, "\x80\xa6\x00\x00",
     0, set_up_ppc750, select_ppc750, Hashed + (1 ^ Virtual >> 12) * 64 + 4, 4,
     0x100, 0x80, 4, "\x90\xa6\x00\x00"},
    {"PowerPC 64", UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN,
     UC_CPU_PPC64_POWER7_V2_3, UC_PPC_REG_6, UC_PPC_REG_5, 4,
     "\x80\xa6\x00\x00", 0, set_up_ppc64, select_ppc64,
     Hashed + (1 ^ Virtual >> 12) * 128 + 8, 8, 0x100, 0x80, 4,
     "\x90\xa6\x00\x00"},
    {"MIPS", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, -1,
     UC_MIPS_REG_4, UC_MIPS_REG_5, 4, "\x8c\x85\x00\x00", 0x80000000,
     set_up_mips, select_mips},
    {"SPARC", UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN,
     UC_CPU_SPARC32_TI_SUPERSPARC_II, UC_SPARC_REG_O1, UC_SPARC_REG_O2, 4,
     "\xd4\x02\x40\x00", 0, set_up_sparc, select_sparc,
     Tables + 0x800 + (Virtual >> 16), 4, 0x20, 0x40, 4, "\xd4\x22\x40\x00"},
    {"SPARC64", UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, -1,
     UC_SPARC_REG_O4, UC_SPARC_REG_O5, 4, "\xda\x03\x00\x00", 0, set_up_sparc64,
     select_sparc64},
};

/* The first row of an architecture, or the last row of all. */
static const struct target *target_of(uc_arch arch)
{
    const struct target *t = targets;

    while (t->arch != arch && t < targets + LENGTH(targets) - 1) {
        t++;
    }
    return t;
}

static uc_engine *open_target(const struct target *t)
{
    uc_engine *uc;

    OK(uc_open(t->arch, t->mode, &uc));
    if (t->model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, t->model));
    }
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Tables, 2 * TableSize, UC_PROT_ALL));
    for (unsigned space = 0; space < 2; space++) {
        OK(uc_mem_map(uc, data_of(space), Page, UC_PROT_ALL));
        put(uc, data_of(space), words[space], 4, t->mode & UC_MODE_BIG_ENDIAN);
    }
    OK(uc_mem_write(uc, Load, t->load, t->load_size));
    t->set_up(uc);
    return uc;
}

static void check_space(uc_engine *uc, const struct target *t, unsigned space,
                        const char *step)
{
    const uint64_t at = t->code_base + Load;
    uint64_t result = 0;

    write_reg(uc, t->address, Virtual);
    OK(uc_emu_start(uc, at, at + t->load_size, 0, 0));
    OK(uc_reg_read(uc, t->result, &result));
    TEST_CHECK((uint32_t)result == words[space]);
    TEST_MSG("%s, %s: %x, not %x", t->name, step, (uint32_t)result,
             words[space]);
}

/* A program that has gone on in another address space, and then goes on from a
 * context that has the first one. */
static void test_restored_context(void)
{
    for (unsigned i = 0; i < LENGTH(targets); i++) {
        const struct target *t = &targets[i];
        uc_context *contexts[2];
        uc_engine *uc;

        if (!uc_arch_supported(t->arch)) {
            continue;
        }
        uc = open_target(t);
        for (unsigned space = 0; space < 2; space++) {
            t->select(uc, space);
            check_space(uc, t, space, "chosen");
            OK(uc_context_alloc(uc, &contexts[space]));
            OK(uc_context_save(uc, contexts[space]));
        }
        for (unsigned turn = 0; turn < 4; turn++) {
            const unsigned space = turn & 1;

            OK(uc_context_restore(uc, contexts[space]));
            check_space(uc, t, space, "restored");
        }
        OK(uc_context_free(contexts[0]));
        OK(uc_context_free(contexts[1]));
        OK(uc_close(uc));
    }
}

/* A block of PowerPC that goes away, or becomes smaller, has its own size, not
 * that which the register gives next. */
static void test_removed_block(void)
{
    static const char write_upper[] = "\x7c\x78\x83\xa6"; /* mtdbatu 0, r3 */
    static const char write_lower[] = "\x7c\x99\x83\xa6"; /* mtdbatl 0, r4 */
    static const char load[] = "\x80\xa6\x00\x00";        /* lwz r5, 0(r6) */
    static const uint32_t uppers[] = {0, Virtual | 3};
    enum { Half = 0x20000 };
    const struct target *t = target_of(UC_ARCH_PPC);

    if (!uc_arch_supported(UC_ARCH_PPC)) {
        return;
    }
    for (unsigned i = 0; i < LENGTH(uppers); i++) {
        uint64_t result = 0;
        uc_engine *uc;

        OK(uc_open(t->arch, t->mode, &uc));
        /* An empty table of pages, for what is in no block */
        OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, First + Half, Page, UC_PROT_ALL));
        put(uc, First + Half, words[0], 4, true);
        write_reg(uc, UC_PPC_REG_MSR, 0x10);               /* DR */
        write_reg(uc, UC_PPC_REG_3, Virtual | 1 << 2 | 3); /* 256 KB */
        write_reg(uc, UC_PPC_REG_4, First | 2);
        run(uc, t, Code, write_upper, 4);
        run(uc, t, Code, write_lower, 4);
        write_reg(uc, UC_PPC_REG_6, Virtual + Half);
        run(uc, t, Load, load, 4);
        OK(uc_reg_read(uc, UC_PPC_REG_5, &result));
        TEST_CHECK((uint32_t)result == words[0]);
        write_reg(uc, UC_PPC_REG_3, uppers[i]);
        run(uc, t, Code, write_upper, 4);
        uc_assert_err(UC_ERR_EXCEPTION, uc_emu_start(uc, Load, Load + 4, 0, 0));
        OK(uc_close(uc));
    }
}

/* A context outlives the engine that it was saved from, and has nothing of
 * that engine but the registers. */
static void test_closed_engine(void)
{
    static const char mftb[] = "\x7c\x6c\x42\xe6"; /* of PowerPC */

    for (unsigned i = 0; i < LENGTH(targets); i++) {
        const struct target *t = &targets[i];
        uc_context *context;
        uc_engine *uc;

        if (!uc_arch_supported(t->arch)) {
            continue;
        }
        uc = open_target(t);
        t->select(uc, 1);
        OK(uc_context_alloc(uc, &context));
        OK(uc_context_save(uc, context));
        OK(uc_close(uc));
        uc = open_target(t);
        t->select(uc, 0);
        check_space(uc, t, 0, "chosen");
        OK(uc_context_restore(uc, context));
        check_space(uc, t, 1, "restored from a closed engine");
        if (t->arch == UC_ARCH_PPC) {
            run(uc, t, Code, mftb, 4);
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

/* A context of another architecture, of the other width, or of another model
 * of PowerPC, is refused before anything of it is used. The two widths of x86
 * are states of the same processor. */
static void test_foreign_context(void)
{
    for (unsigned i = 0; i < LENGTH(targets); i++) {
        const struct target *t = &targets[i];
        const struct target *other = &targets[(i + 1) % LENGTH(targets)];
        uint64_t result = 0;
        uc_context *context;
        uc_engine *uc;

        if (!uc_arch_supported(t->arch) || !uc_arch_supported(other->arch) ||
            (t->arch == UC_ARCH_X86 && other->arch == UC_ARCH_X86)) {
            continue;
        }
        uc = open_target(other);
        write_reg(uc, other->result, 0x5678);
        OK(uc_context_alloc(uc, &context));
        OK(uc_context_save(uc, context));
        OK(uc_close(uc));
        uc = open_target(t);
        write_reg(uc, t->result, 0x1234);
        uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, context));
        OK(uc_reg_read(uc, t->result, &result));
        TEST_CHECK((uint32_t)result == 0x1234);
        TEST_MSG("%s, a context of %s: %x", t->name, other->name,
                 (uint32_t)result);
        t->select(uc, 1);
        check_space(uc, t, 1, "chosen behind another context");
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

static uint64_t get(uc_engine *uc, uint64_t address, unsigned size,
                    bool big_endian)
{
    uint8_t bytes[8];
    uint64_t value = 0;

    OK(uc_mem_read(uc, address, bytes, size));
    for (unsigned i = 0; i < size; i++) {
        value |= (uint64_t)bytes[i] << 8 * (big_endian ? size - 1 - i : i);
    }
    return value;
}

/* The tables say which pages have been accessed, and which ones written to.
 * Those that a context has kept stay as they are. */
static void test_tables_of_context(void)
{
    for (unsigned i = 0; i < LENGTH(targets); i++) {
        const struct target *t = &targets[i];
        const bool big_endian = t->mode & UC_MODE_BIG_ENDIAN;
        const uint64_t at = t->code_base + Load;
        uint64_t clean, entry;
        uint8_t next[16], next_now[16];
        uc_context *context;
        uc_engine *uc;

        if (!t->entry || !uc_arch_supported(t->arch)) {
            continue;
        }
        uc = open_target(t);
        t->select(uc, 0);
        clean = get(uc, t->entry, t->entry_size, big_endian) &
                ~(uint64_t)(t->accessed | t->written);
        put(uc, t->entry, clean, t->entry_size, big_endian);
        OK(uc_ctl_flush_tlb(uc));
        OK(uc_mem_read(uc, t->entry + t->entry_size, next, sizeof(next)));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_context_alloc(uc, &context));
        OK(uc_context_save(uc, context));
        for (unsigned turn = 0; turn < 4; turn++) {
            const bool store = turn & 1;
            const unsigned size = store ? t->store_size : t->load_size;
            const uint64_t used =
                clean | t->accessed | (store ? t->written : 0);

            OK(uc_mem_write(uc, Load, store ? t->store : t->load, size));
            write_reg(uc, t->address, Virtual);
            OK(uc_emu_start(uc, at, at + size, 0, 0));
            entry = get(uc, t->entry, t->entry_size, big_endian);
            TEST_CHECK(entry == used);
            TEST_MSG("%s, turn %u: the entry is %llx, not %llx", t->name, turn,
                     (unsigned long long)entry, (unsigned long long)used);
            OK(uc_mem_read(uc, t->entry + t->entry_size, next_now,
                           sizeof(next_now)));
            TEST_CHECK(!memcmp(next, next_now, sizeof(next)));
            TEST_MSG("%s, turn %u: what is behind the entry", t->name, turn);
            OK(uc_context_restore(uc, context));
            entry = get(uc, t->entry, t->entry_size, big_endian);
            TEST_CHECK(entry == clean);
            TEST_MSG("%s, turn %u: the entry of the context is %llx, not %llx",
                     t->name, turn, (unsigned long long)entry,
                     (unsigned long long)clean);
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"restored_context", test_restored_context},
             {"removed_block", test_removed_block},
             {"closed_engine", test_closed_engine},
             {"foreign_context", test_foreign_context},
             {"tables_of_context", test_tables_of_context},
             {NULL, NULL}};
