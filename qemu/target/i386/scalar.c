/* SPDX-License-Identifier: LGPL-2.1-or-later
 * First-pass execution of scalar x86 instructions.
 * Copyright (c) 2026 NeverD contributors
 */
/* Modified by NeverD contributors, 2026-12-28: only code of a flat segment is
   interpreted. */
/* Modified by NeverD contributors, 2026-12-31: countdown operands. */
/* Modified by NeverD contributors, 2026-12-31: loop and short block entry. */
/* Modified by NeverD contributors, 2026-12-31: independent register clears. */
/* Modified by NeverD contributors, 2026-12-31: increasing loop counters. */
/* Modified by NeverD contributors, 2027-01-01: common scalar forms. */
/* Modified by NeverD contributors, 2027-01-01: repeated comparisons. */
#include "qemu/osdep.h"
#include "cpu.h"
#include "exec/exec-all.h"
#include "exec/tb-hash.h"
#include "exec/helper-proto.h"
#include "exec/cpu_ldst.h"
#include "qemu/atomic.h"
#include "qemu/host-utils.h"
#include "scalar.h"
#include "scalar-loop.h"
#include "uc_priv.h"
#include "unicorn.h"
#include "uc_trace.h"

/* Group 1 extensions and the corresponding primary opcodes. Carry-consuming
 * instructions, prefixes other than one REX, and all other forms use TCG. */
static const X86ScalarOp group1[] = {
    SC_ADD, SC_OR, SC_INVALID, SC_INVALID, SC_AND, SC_SUB, SC_XOR, SC_CMP,
};

/* The ModR/M opcode field selects the operation, ignoring REX.R.
 * Rotates through carry and extension 6 stay with TCG. */
static const uint8_t group2[8] = {
    SC_ROL, SC_ROR, SC_INVALID, SC_INVALID,
    SC_SHL, SC_SHR, SC_INVALID, SC_SAR,
};

/* Caller has checked that all the operand bytes are available. */
static inline int decode_signed(const uint8_t *code, unsigned n, bool byte,
                                X86ScalarInsn *insn)
{
    insn->immediate = true;
    if (byte) {
        insn->value = (int8_t)code[n];
        return n + 1;
    }
    insn->value = (int32_t)ldl_le_p(code + n);
    return n + 4;
}

static inline int decode_shift(const uint8_t *code, unsigned available,
                               unsigned n, unsigned op, X86ScalarInsn *insn)
{
    insn->op = group2[insn->src & 7];
    if (insn->op == SC_INVALID) {
        return 0;
    }
    if (op == 0xc1) {
        if (n == available) {
            return -1;
        }
        return decode_signed(code, n, true, insn);
    }
    insn->value = 1;
    return n;
}

static inline unsigned decode_sib(X86ScalarInsn *insn, unsigned sib,
                                  unsigned rex)
{
    insn->index = ((sib >> 3) & 7) | ((rex & 2) << 2);
    insn->indexed = insn->index != R_ESP;
    insn->scale = sib >> 6;
    return (sib & 7) | ((rex & 1) << 3);
}

static int decode_scalar(const uint8_t *code, unsigned available, bool code64,
                         X86ScalarInsn *insn, bool loop)
{
    unsigned n = 0, rex = 0, bytes = 0;
    unsigned op, modrm, ext, rm, reg;
    bool binary = false;

    if (!available) {
        return -1;
    }
    op = code[n++];
    if (code64 && (op & 0xf0) == 0x40) {
        rex = op;
        if (n == available) {
            return -1;
        }
        op = code[n++];
    }
    if (op == 0x0f) {
        if (n == available) {
            return -1;
        }
        op = 0x100 | code[n++];
    }
    *insn = (X86ScalarInsn){ .wide = (rex & 8) != 0 };
    /* One dispatch on the opcode: the forms without a ModR/M byte are
     * decoded in their case, and the admitted ones with it go on below.
     * Every other opcode is left to TCG. */
    switch (op) {
    case 0xb8: case 0xb9: case 0xba: case 0xbb:
    case 0xbc: case 0xbd: case 0xbe: case 0xbf:
        insn->op = SC_MOV;
        insn->dst = (op & 7) | ((rex & 1) << 3);
        bytes = insn->wide ? 8 : 4;
        goto operand;
    case 0x1c8: case 0x1c9: case 0x1ca: case 0x1cb:
    case 0x1cc: case 0x1cd: case 0x1ce: case 0x1cf:
        insn->op = SC_BSWAP;
        insn->dst = (op & 7) | ((rex & 1) << 3);
        goto operand;
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47:
    case 0x48: case 0x49: case 0x4a: case 0x4b:
    case 0x4c: case 0x4d: case 0x4e: case 0x4f:
        /* A second REX prefix in 64-bit code. */
        if (code64) {
            return 0;
        }
        insn->op = op & 8 ? SC_DEC : SC_INC;
        insn->dst = op & 7;
        goto operand;
    case 0xa8:
        insn->op = SC_TEST_BYTE;
        insn->wide = false;
        insn->dst = R_EAX;
        bytes = 1;
        goto operand;
    case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7a: case 0x7b:
    case 0x7c: case 0x7d: case 0x7e: case 0x7f:
        insn->op = SC_JCC;
        insn->condition = op & X86_CONDITION_MASK;
        bytes = 1;
        goto operand;
    case 0x180: case 0x181: case 0x182: case 0x183:
    case 0x184: case 0x185: case 0x186: case 0x187:
    case 0x188: case 0x189: case 0x18a: case 0x18b:
    case 0x18c: case 0x18d: case 0x18e: case 0x18f:
        insn->op = SC_JCC;
        insn->condition = op & X86_CONDITION_MASK;
        bytes = 4;
        goto operand;
    case 0xeb:
        insn->op = SC_JMP;
        bytes = 1;
        goto operand;
    case 0xe9:
        insn->op = SC_JMP;
        bytes = 4;
        goto operand;
    case 0x05: case 0x0d: case 0x15: case 0x1d:
    case 0x25: case 0x2d: case 0x35: case 0x3d:
        insn->op = group1[op >> 3];
        insn->dst = R_EAX;
        bytes = 4;
        goto operand;
    case 0xa9:
        insn->op = SC_TEST;
        insn->dst = R_EAX;
        bytes = 4;
        goto operand;
    /* The opcodes with a ModR/M byte: the binary operations in both
     * directions, and the others below. */
    case 0x01: case 0x03: case 0x09: case 0x0b:
    case 0x11: case 0x13: case 0x19: case 0x1b:
    case 0x21: case 0x23: case 0x29: case 0x2b:
    case 0x31: case 0x33: case 0x39: case 0x3b:
        binary = true;
        break;
    case 0x69: case 0x6b: case 0x81: case 0x83: case 0x85: case 0x89:
    case 0x8b: case 0x8d: case 0xc1: case 0xc7: case 0xd1: case 0xf6:
    case 0xf7: case 0xff: case 0x1af: case 0x1b6: case 0x1b7:
        break;
    default:
        return 0;
    }
    {
        if (n == available) {
            return -1;
        }
        modrm = code[n++];
        ext = (modrm >> 3) & 7;
        rm = (modrm & 7) | ((rex & 1) << 3);
        reg = ext | ((rex & 4) << 1);
        insn->dst = rm;
        insn->src = reg;
        if (modrm < 0xc0) {
            /* Base plus optional scaled index and displacement. No-base
             * SIB, absolute and PC-relative addresses remain with TCG. */
            /* Only non-locking arithmetic with no carry input writes its
             * first operand and has no other visible side effect. */
            bool update = loop && ((op == 0xff && ext <= 1) ||
                                   (op == 0x83 && group1[ext] != SC_INVALID &&
                                    group1[ext] != SC_CMP));
            if (update) {
                insn->arithmetic = op == 0x83 ? group1[ext] :
                                   ext ? SC_SUB : SC_ADD;
            } else if (binary) {
                insn->arithmetic = group1[op >> 3];
                if (insn->arithmetic == SC_INVALID ||
                    (!loop && insn->arithmetic == SC_CMP)) {
                    return 0;
                }
            } else if (op != 0x89 && op != 0x8b && op != 0x8d &&
                       op != 0x1b6 && op != 0x1b7) {
                return 0;
            }
            if ((modrm & 7) == 4) {
                if (n == available) {
                    return -1;
                }
                rm = decode_sib(insn, code[n++], rex);
            }
            if (modrm < 0x40 && (rm & 7) == 5) {
                return 0;
            }
            insn->op = binary ? (op & 2 ? SC_ALU_LOAD : SC_ALU_STORE) :
                       op == 0x89 ? SC_STORE : op == 0x8d ? SC_LEA :
                       op == 0x1b6 ? SC_LOAD8 : op == 0x1b7 ? SC_LOAD16 :
                       SC_LOAD;
            insn->dst = reg;
            insn->src = rm;
            bytes = modrm >= 0x80 ? 4 : modrm >= 0x40 ? 1 : 0;
            if (update) {
                unsigned end = n + bytes;
                if (!insn->indexed || end + (op == 0x83) > available) {
                    return 0;
                }
                insn->op = SC_TABLE_IMM;
                insn->imm8 = op == 0x83 ? code[end] : 1;
                if (bytes) {
                    insn->value = bytes == 1 ? (int8_t)code[n] :
                                                (int32_t)ldl_le_p(code + n);
                }
                return end + (op == 0x83);
            }
        } else if (binary || op == 0x89 || op == 0x8b) {
            /* The commonest register forms first. */
            insn->op = op >= 0x80 ? SC_MOV : group1[op >> 3];
            if (op & 2) {
                insn->dst = reg;
                insn->src = rm;
            }
        } else {
            switch (op) {
            case 0x83:
            case 0x81:
                insn->op = group1[ext];
                if (loop && (ext == 2 || ext == 3)) {
                    insn->op = ext == 2 ? SC_ADC : SC_SBB;
                }
                bytes = op == 0x83 ? 1 : 4;
                break;
            case 0x85:
                insn->op = SC_TEST;
                break;
            case 0xc1:
            case 0xd1:
                return decode_shift(code, available, n, op, insn);
            case 0xff:
                if (ext <= 1) {
                    insn->op = ext ? SC_DEC : SC_INC;
                }
                break;
            case 0xc7:
                if (!ext) {
                    insn->op = SC_MOV;
                    bytes = 4;
                }
                break;
            case 0x69:
            case 0x6b:
            case 0x1af:
                insn->op = SC_IMUL;
                insn->dst = reg;
                insn->src = rm;
                bytes = op == 0x69 ? 4 : op == 0x6b ? 1 : 0;
                break;
            case 0xf7:
                if (!ext) {
                    insn->op = SC_TEST;
                    bytes = 4;
                }
                break;
            case 0xf6:
                /* Leave AH..BH to TCG. REX selects the low byte instead. */
                if (!ext && (rex || rm < 4)) {
                    insn->op = SC_TEST_BYTE;
                    insn->wide = false;
                    bytes = 1;
                }
                break;
            default:
                /* 0x8d, 0x1b6 and 0x1b7 have no register form here. */
                break;
            }
        }
    }
operand:
    if (insn->op == SC_INVALID) {
        return 0;
    }
    if (bytes) {
        if (n + bytes > available) {
            return -1;
        }
        insn->immediate = true;
        if (bytes == 1) {
            insn->value = insn->op == SC_TEST_BYTE ? code[n] : (int8_t)code[n];
        } else if (bytes == 4) {
            insn->value = (int32_t)ldl_le_p(code + n);
        } else {
            insn->value = ldq_le_p(code + n);
        }
    }
    return n + bytes;
}

/* Decode common register and memory forms, immediate IMUL, shifts,
 * rotates and direct branches with one initial length check. Return zero
 * for other forms or if the available bytes might not suffice. The full
 * decoder then distinguishes incomplete from unsupported instructions. */
static inline int decode_common(const uint8_t *code, unsigned available,
                                bool code64, X86ScalarInsn *insn)
{
    unsigned n = 0, rex = 0, op, modrm, rm, reg;

    /* At most REX, opcode, ModR/M, SIB and four displacement bytes. */
    if (available < 8) {
        return 0;
    }
    op = code[n++];
    if (code64 && (op & 0xf0) == 0x40) {
        rex = op;
        op = code[n++];
    }
    *insn = (X86ScalarInsn){ .wide = (rex & 8) != 0 };
    /* The length check lets us peek without committing to a ModR/M byte. */
    modrm = code[n];
    rm = (modrm & 7) | ((rex & 1) << 3);
    reg = ((modrm >> 3) & 7) | ((rex & 4) << 1);
    switch (op) {
    case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7a: case 0x7b:
    case 0x7c: case 0x7d: case 0x7e: case 0x7f:
        insn->op = SC_JCC;
        insn->condition = op & X86_CONDITION_MASK;
        return decode_signed(code, n, true, insn);
    case 0xeb: case 0xe9:
        insn->op = SC_JMP;
        return decode_signed(code, n, op == 0xeb, insn);
    case 0x0f:
        op = code[n++];
        if ((op & 0xf0) != 0x80) {
            return 0;
        }
        insn->op = SC_JCC;
        insn->condition = op & X86_CONDITION_MASK;
        return decode_signed(code, n, false, insn);
    case 0xb8: case 0xb9: case 0xba: case 0xbb:
    case 0xbc: case 0xbd: case 0xbe: case 0xbf:
        if (insn->wide) {
            return 0;
        }
        insn->op = SC_MOV;
        insn->dst = (op & 7) | ((rex & 1) << 3);
        return decode_signed(code, n, false, insn);
    case 0x01: case 0x03: case 0x09: case 0x0b:
    case 0x21: case 0x23: case 0x29: case 0x2b:
    case 0x31: case 0x33: case 0x39: case 0x3b:
        if (modrm >= 0xc0) {
            insn->op = group1[op >> 3];
            goto registers;
        }
        if (group1[op >> 3] == SC_CMP) {
            return 0;
        }
        insn->op = op & 2 ? SC_ALU_LOAD : SC_ALU_STORE;
        insn->arithmetic = group1[op >> 3];
        break;
    case 0x89: case 0x8b: case 0x8d:
        if (modrm >= 0xc0) {
            if (op == 0x8d) {
                return 0;
            }
            insn->op = SC_MOV;
            goto registers;
        }
        insn->op = op == 0x89 ? SC_STORE : op == 0x8d ? SC_LEA : SC_LOAD;
        break;
    case 0x85:
        if (modrm < 0xc0) {
            return 0;
        }
        insn->op = SC_TEST;
        goto registers;
    case 0x81: case 0x83:
        if (modrm < 0xc0) {
            return 0;
        }
        insn->op = group1[reg & 7];
        if (insn->op == SC_INVALID) {
            return 0;
        }
        insn->dst = rm;
        insn->src = reg;
        return decode_signed(code, n + 1, op == 0x83, insn);
    case 0x69: case 0x6b:
        if (modrm < 0xc0) {
            return 0;
        }
        insn->op = SC_IMUL;
        insn->dst = reg;
        insn->src = rm;
        return decode_signed(code, n + 1, op == 0x6b, insn);
    case 0xc1: case 0xd1:
        if (modrm < 0xc0) {
            return 0;
        }
        insn->dst = rm;
        insn->src = reg;
        return decode_shift(code, available, n + 1, op, insn);
    default:
        return 0;
    }
    /* MOV, LEA or a supported arithmetic memory operand. */
    ++n;
    if ((modrm & 7) == 4) {
        rm = decode_sib(insn, code[n++], rex);
    }
    insn->dst = reg;
    insn->src = rm;
    if (modrm < 0x40) {
        return (rm & 7) == 5 ? 0 : n;
    }
    return decode_signed(code, n, modrm < 0x80, insn);

registers:
    if (op & 2) {
        insn->dst = reg;
        insn->src = rm;
    } else {
        insn->dst = rm;
        insn->src = reg;
    }
    return n + 1;
}

int x86_decode_scalar(const uint8_t *code, unsigned available, bool code64,
                      X86ScalarInsn *insn)
{
    int size = decode_common(code, available, code64, insn);

    return size ? size : decode_scalar(code, available, code64, insn, false);
}

/* The interpreter peeks: it promotes no victim, so a code page and a data page
 * with the same direct-mapped index both stay. Exact comparison intentionally
 * rejects every slow flag, including write protection. */
static inline target_ulong scalar_tag(const CPUTLBEntry *entry,
                                      MMUAccessType access)
{
    return access == MMU_INST_FETCH ? entry->addr_code :
           access == MMU_DATA_LOAD ? entry->addr_read : entry->addr_write;
}

/* The entry of a page that has lost its slot, or NULL. */
static inline QEMU_ALWAYS_INLINE CPUTLBEntry *
scalar_find_victim(CPUTLBDesc *desc, target_ulong page, MMUAccessType access)
{
    if (desc->vindex == 0) {
        return NULL; /* None has lost it since the last flush. */
    }
    for (unsigned i = 0; i < CPU_VTLB_SIZE; ++i) {
        if (scalar_tag(&desc->vtable[i], access) == page) {
            return &desc->vtable[i];
        }
    }
    return NULL;
}

/* A function of its own, since most pages have their slots. It changes nothing,
 * so its callers can keep what they have in registers. */
static QEMU_NOINLINE CPUTLBEntry *scalar_victim_entry(CPUX86State *env,
                                                      target_ulong page,
                                                      int mmu,
                                                      MMUAccessType access)
{
    return scalar_find_victim(&env_tlb(env)->d[mmu], page, access);
}

/* The same for the first look-ups of a run. Where runs are short, they are the
 * most of its work, and the next run has them again: when they have been here
 * often, the page gets a slot. */
static QEMU_NOINLINE CPUTLBEntry *scalar_victim_of_run(CPUX86State *env,
                                                       target_ulong page,
                                                       int mmu,
                                                       MMUAccessType access)
{
    CPUTLBDesc *desc = &env_tlb(env)->d[mmu];
    CPUTLBEntry *entry = scalar_find_victim(desc, page, access);

    if (entry && unlikely(++desc->n_peeks % 512 == 0)) {
        return x86_part_peeked(env, mmu, page, entry - desc->vtable);
    }
    return entry;
}

static inline CPUTLBEntry *scalar_cached_entry(CPUX86State *env,
                                               target_ulong addr, int mmu,
                                               MMUAccessType access,
                                               bool short_run)
{
    target_ulong page = addr & TARGET_PAGE_MASK;
    CPUTLBEntry *entry = tlb_entry(env, mmu, addr);
    target_ulong tag = scalar_tag(entry, access);

    if (tag == page) {
        return entry;
    }
    if ((tag & TARGET_PAGE_MASK) == page) {
        return NULL;
    }
    return short_run ? scalar_victim_of_run(env, page, mmu, access)
                     : scalar_victim_entry(env, page, mmu, access);
}

static inline const uint8_t *
scalar_cached_code(CPUX86State *env, target_ulong addr, int mmu, bool short_run)
{
    CPUTLBEntry *entry =
        scalar_cached_entry(env, addr, mmu, MMU_INST_FETCH, short_run);
    return entry ? (void *)((uintptr_t)addr + entry->addend) : NULL;
}

static target_ulong scalar_address(CPUX86State *env, const X86ScalarInsn *insn,
                                   bool code64)
{
    target_ulong addr = env->regs[insn->src] + insn->value;
    if (insn->indexed) {
        addr += env->regs[insn->index] << insn->scale;
    }
    return code64 ? addr : (uint32_t)addr;
}

/* No fills or exceptions are possible here. A read-modify-write needs
 * both permissions and identical host storage for its two translations. */
static inline uintptr_t scalar_resident_ram(CPUX86State *env, target_ulong addr,
                                            unsigned access, bool short_run)
{
    int mmu = cpu_mmu_index(env, false);
    bool read = access & X86_LOOP_READ;
    MMUAccessType type = read ? MMU_DATA_LOAD : MMU_DATA_STORE;
    CPUTLBEntry *entry = scalar_cached_entry(env, addr, mmu, type, short_run);
    /* A read-modify-write must have both exact tags on the same entry.
     * Its addend already identifies the common host storage. */
    if (!entry || (read && (access & X86_LOOP_WRITE) &&
                   entry->addr_write != (addr & TARGET_PAGE_MASK))) {
        return 0;
    }
    return (uintptr_t)addr + entry->addend;
}

/* A page that holds translated code takes its stores through the slow
 * path, which looks for code under each one, and so does a page of
 * executable memory that has not been written since it was filled in.
 * The part of such a page that holds no code can be written directly:
 * nothing is translated while a host loop runs, so what is free of code
 * when the loop is entered stays so until it leaves. Returns the host
 * address of ADDR, with the page offsets that bound the free bytes
 * around it, or zero. */
static uintptr_t scalar_code_page_ram(CPUX86State *env, target_ulong addr,
                                      unsigned access, unsigned *first,
                                      unsigned *end)
{
    uc_engine *uc = env->uc;
    int mmu = cpu_mmu_index(env, false);
    const target_ulong page = addr & TARGET_PAGE_MASK;
    const target_ulong tag = page | TLB_NOTDIRTY;
    CPUTLBEntry *entry = tlb_entry(env, mmu, addr);

    /* The one slow flag that stands for code, and no other. */
    if (entry->addr_write != tag) {
        entry = NULL;
        for (unsigned i = 0; i < CPU_VTLB_SIZE; ++i) {
            CPUTLBEntry *victim = &env_tlb(env)->d[mmu].vtable[i];
            if (victim->addr_write == tag) {
                entry = victim;
                break;
            }
        }
    }
    if (!entry ||
        ((access & X86_LOOP_READ) && entry->addr_read != page)) {
        return 0;
    }
    uintptr_t host = (uintptr_t)addr + entry->addend;
    hwaddr paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
    MemoryRegion *mr = uc->memory_mapping(uc, paddr);
    RAMBlock *ram = mr ? mr->ram_block : NULL;
    /* A write to aliased storage can change code of another mapping. */
    if (!ram || ram->host_aliases || host < (uintptr_t)ram->host ||
        host - (uintptr_t)ram->host >= ram->used_length) {
        return 0;
    }
    *first = 0;
    *end = TARGET_PAGE_SIZE;
    if ((mr->perms & UC_PROT_EXEC) &&
        !tb_page_code_free_range(uc,
                                 ram->offset + (host - (uintptr_t)ram->host),
                                 first, end)) {
        return 0;
    }
    if (!*first && *end == TARGET_PAGE_SIZE &&
        mr->priority >= uc->snapshot_level) {
        /* No code at all: the first store would have found that out. */
        entry->addr_write = page;
    }
    return host;
}

static inline target_ulong scalar_load_word(const void *p, bool wide)
{
    /* ldl_le_p returns signed int. A dword load clears the high half. */
    return wide ? ldq_le_p(p) : (uint32_t)ldl_le_p(p);
}

static inline void scalar_transfer(CPUX86State *env, const X86ScalarInsn *insn,
                                   void *p)
{
    unsigned width = scalar_memory_width(insn);
    if (insn->op != SC_STORE) {
        env->regs[insn->dst] = width == 1 ? ldub_p(p) :
                               width == 2 ? lduw_le_p(p) :
                               scalar_load_word(p, insn->wide);
    } else if (insn->wide) {
        stq_le_p(p, env->regs[insn->dst]);
    } else {
        stl_le_p(p, env->regs[insn->dst]);
    }
}

static unsigned scalar_memory_access(const X86ScalarInsn *op)
{
    switch (op->op) {
    case SC_LOAD8:
    case SC_LOAD16:
    case SC_LOAD:
    case SC_ALU_LOAD:
        return X86_LOOP_READ;
    case SC_STORE:
        return X86_LOOP_WRITE;
    case SC_ALU_STORE:
        return op->arithmetic == SC_CMP ? X86_LOOP_READ :
                                          X86_LOOP_READ | X86_LOOP_WRITE;
    case SC_TABLE_IMM:
        return X86_LOOP_READ | X86_LOOP_WRITE;
    default:
        return 0;
    }
}

/* The regular TLB is the authority for permissions and slow paths.
 * Resolve both halves of a read-modify-write before changing flags or
 * memory. Never complete an access partially and then retry it in TCG. */
static inline void *scalar_memory_ptr(CPUX86State *env,
                                      const X86ScalarInsn *insn,
                                      bool code64, bool probe)
{
    target_ulong addr = scalar_address(env, insn, code64);
    unsigned width = scalar_memory_width(insn);
    unsigned access = scalar_memory_access(insn);

    if ((addr & ~TARGET_PAGE_MASK) > TARGET_PAGE_SIZE - width) {
        return NULL;
    }
    uintptr_t ptr = scalar_resident_ram(env, addr, access, !probe);
    if (ptr || !probe) {
        return (void *)ptr;
    }

    int mmu = cpu_mmu_index(env, false);
    void *src = NULL;
    if (access & X86_LOOP_READ) {
        src = tlb_vaddr_to_host(env, addr, MMU_DATA_LOAD, mmu);
        if (!src) {
            return NULL;
        }
    }
    if (access & X86_LOOP_WRITE) {
        void *dst = tlb_vaddr_to_host(env, addr, MMU_DATA_STORE, mmu);
        return (!src || src == dst) ? dst : NULL;
    }
    return src;
}

/* All entries share TCG's lazy flag representation. Only execution
 * inside cpu_exec may fill a missing translation. */
typedef enum ScalarRun {
    SCALAR_STEP,
    SCALAR_PREFIX,
    SCALAR_SHORT,
    SCALAR_DEAD_FLAGS,
} ScalarRun;

static inline CCOp scalar_binary_cc(X86ScalarOp kind, bool wide)
{
    switch (kind) {
    case SC_ADD:
        return wide ? CC_OP_ADDQ : CC_OP_ADDL;
    case SC_CMP:
    case SC_SUB:
        return wide ? CC_OP_SUBQ : CC_OP_SUBL;
    case SC_OR:
    case SC_AND:
    case SC_TEST:
    case SC_XOR:
        return wide ? CC_OP_LOGICQ : CC_OP_LOGICL;
    default:
        g_assert_not_reached();
    }
}

/* Return the untruncated result and the corresponding lazy flag operation.
 * Callers publish the flags only after any faulting store has completed. */
static inline QEMU_ALWAYS_INLINE target_ulong
scalar_binary(X86ScalarOp kind, bool wide, target_ulong a, target_ulong b,
              CCOp *op)
{
    switch (kind) {
    case SC_ADD:
        *op = scalar_binary_cc(kind, wide);
        return a + b;
    case SC_CMP:
    case SC_SUB:
        *op = scalar_binary_cc(kind, wide);
        return a - b;
    case SC_OR:
    case SC_AND:
    case SC_TEST:
    case SC_XOR:
        *op = scalar_binary_cc(kind, wide);
        return kind == SC_OR ? a | b : kind == SC_XOR ? a ^ b : a & b;
    default:
        g_assert_not_reached();
    }
}

/* Arithmetic CC operations encode their width in groups of four. As
 * in gen_prepare_eflags_z, only the low result at that width determines
 * ZF. Rotates and explicit flags must use their own representations. */
static inline bool scalar_condition(CPUX86State *env, unsigned condition)
{
    /* an operation whose carry a bit test replaced has its ZF all the same */
    unsigned op = ((unsigned)env->cc_op & ~(unsigned)CC_OP_CARRY) - CC_OP_MULB;
    if ((condition | 1) == X86_CONDITION_NE &&
        op <= CC_OP_BMILGQ - CC_OP_MULB) {
        static const uint64_t masks[] = {
            UINT8_MAX, UINT16_MAX, UINT32_MAX, UINT64_MAX,
        };
        bool nonzero = (env->cc_dst & masks[op & 3]) != 0;
        return nonzero == (condition == X86_CONDITION_NE);
    }
    return x86_condition_holds(condition, cpu_cc_compute_all(env, env->cc_op));
}

/* Keep the same lazy flag representation as the translator. In particular
 * INC and DEC retain carry, and ROL/ROR replace only overflow and carry. */
static inline QEMU_ALWAYS_INLINE bool
scalar_execute(CPUX86State *env, const X86ScalarInsn *insn, bool code64,
               target_ulong *next, ScalarRun run, void *resident)
{
    target_ulong mask = insn->wide ? UINT64_MAX : UINT32_MAX;
    target_ulong a = env->regs[insn->dst] & mask;
    target_ulong b = insn->immediate ? insn->value : env->regs[insn->src];
    target_ulong result;
    CCOp op;
    bool dead = run == SCALAR_DEAD_FLAGS;
    bool cached_block = dead || run == SCALAR_SHORT;

    X86ScalarOp kind = insn->op;
    if (kind == SC_ALU_LOAD || kind == SC_ALU_STORE) {
        if (!cached_block) {
            resident = scalar_memory_ptr(env, insn, code64, run == SCALAR_PREFIX);
            if (!resident) {
                return false;
            }
        }
        b = scalar_load_word(resident, insn->wide);
        if (kind == SC_ALU_STORE) {
            target_ulong reg = a;
            a = b;
            b = reg;
        }
        kind = insn->arithmetic;
    }
    switch (kind) {
    case SC_LEA:
        env->regs[insn->dst] = scalar_address(env, insn, code64) & mask;
        return true;
    case SC_LOAD8:
    case SC_LOAD16:
    case SC_LOAD:
    case SC_STORE:
        if (!cached_block) {
            resident = scalar_memory_ptr(env, insn, code64, run == SCALAR_PREFIX);
            if (!resident) {
                return false;
            }
        }
        scalar_transfer(env, insn, resident);
        return true;
    case SC_BSWAP:
        env->regs[insn->dst] = insn->wide ? bswap64(a) : bswap32(a);
        return true;
    case SC_MOV:
        env->regs[insn->dst] = b & mask;
        return true;
    case SC_JCC:
        if (cached_block) {
            return false;
        }
        if (!scalar_condition(env, insn->condition)) {
            return true;
        }
        /* fall through */
    case SC_JMP:
        if (cached_block) {
            return false;
        }
        *next += insn->value;
        return code64 || *next <= UINT32_MAX;
    case SC_TEST_BYTE:
        result = (uint8_t)(a & b);
        op = CC_OP_LOGICB;
        break;
    case SC_ADD:
    case SC_CMP:
    case SC_SUB:
    case SC_OR:
    case SC_AND:
    case SC_TEST:
    case SC_XOR:
        result = scalar_binary(kind, insn->wide, a, b, &op);
        if (!dead && (kind == SC_ADD || kind == SC_SUB || kind == SC_CMP)) {
            env->cc_src = b;
        }
        break;
    case SC_IMUL:
        if (insn->immediate) {
            a = env->regs[insn->src];
        }
        if (dead) {
            env->regs[insn->dst] = (a * b) & mask;
            return true;
        }
        if (insn->wide) {
            uint64_t low, high;
            muls64(&low, &high, (int64_t)a, (int64_t)b);
            result = low;
            env->cc_src = high != ((int64_t)low < 0 ? UINT64_MAX : 0);
            op = CC_OP_MULQ;
        } else {
            int64_t full = (int64_t)(int32_t)a * (int32_t)b;
            result = full;
            env->cc_src = full != (int32_t)full;
            op = CC_OP_MULL;
        }
        break;
    case SC_SHL:
    case SC_SHR:
    case SC_SAR: {
        unsigned shift = insn->value & (insn->wide ? 63 : 31);
        if (!shift) {
            env->regs[insn->dst] = a;
            return true;
        }
        /* The flag helpers need the penultimate shifted value. */
        if (insn->op == SC_SHL) {
            if (!dead) {
                env->cc_src = a << (shift - 1);
            }
            result = a << shift;
            op = insn->wide ? CC_OP_SHLQ : CC_OP_SHLL;
        } else {
            if (insn->op == SC_SAR) {
                int64_t value = insn->wide ? (int64_t)a : (int32_t)a;
                if (!dead) {
                    env->cc_src = value >> (shift - 1);
                }
                result = value >> shift;
            } else {
                if (!dead) {
                    env->cc_src = a >> (shift - 1);
                }
                result = a >> shift;
            }
            op = insn->wide ? CC_OP_SARQ : CC_OP_SARL;
        }
        break;
    }
    case SC_INC:
    case SC_DEC:
        if (!dead) {
            env->cc_src = helper_cc_compute_c(env->cc_dst, env->cc_src,
                                               env->cc_src2, env->cc_op);
        }
        if (insn->op == SC_INC) {
            result = a + 1;
            op = insn->wide ? CC_OP_INCQ : CC_OP_INCL;
        } else {
            result = a - 1;
            op = insn->wide ? CC_OP_DECQ : CC_OP_DECL;
        }
        break;
    case SC_ROL:
    case SC_ROR: {
        unsigned bits = insn->wide ? 64 : 32;
        unsigned shift = insn->value & (bits - 1);
        bool right = insn->op == SC_ROR;
        if (!shift) {
            env->regs[insn->dst] = a;
            return true;
        }
        if (right) {
            shift = bits - shift;
        }
        result = ((a << shift) | (a >> (bits - shift))) & mask;
        if (!dead) {
            env->cc_src = cpu_cc_compute_all(env, env->cc_op);
            env->cc_dst = right ? result >> (bits - 1) : result & 1;
            env->cc_src2 = ((result >> (bits - 1 - right)) & 1) ^ env->cc_dst;
            env->cc_op = CC_OP_ADCOX;
        }
        env->regs[insn->dst] = result;
        return true;
    }
    default:
        return false;
    }
    result &= mask;
    if (!dead) {
        env->cc_op = op;
        env->cc_dst = result;
    }
    if (insn->op == SC_ALU_STORE) {
        if (insn->wide) {
            stq_le_p(resident, result);
        } else {
            stl_le_p(resident, result);
        }
    } else if (kind != SC_CMP && kind != SC_TEST && kind != SC_TEST_BYTE) {
        env->regs[insn->dst] = result;
    }
    return true;
}

static inline bool scalar_flat_memory(CPUState *cpu, CPUX86State *env)
{
    return !(env->cr[0] & CR0_PG_MASK) &&
           cpu->cc->tlb_fill == cpu->cc->tlb_fill_cpu;
}

static inline bool scalar_register_op(const X86ScalarInsn *op)
{
    return op->op == SC_MOV || op->op == SC_LEA || op->op == SC_BSWAP ||
           (op->op >= SC_ADD && op->op <= SC_ROR);
}

/* Modes in which code is fetched from where EIP points and nothing but
 * the instruction itself happens. FORBIDDEN adds flags that must be off.
 * The code size must be that of the engine's mode. All of it is asked with
 * one branch, since every step asks: each term is zero in such a mode. */
static inline QEMU_ALWAYS_INLINE bool
scalar_code_mode(CPUState *cpu, CPUX86State *env, uint32_t forbidden)
{
    const uint32_t size =
        HF_CS32_MASK | (cpu->uc->mode == UC_MODE_64 ? HF_CS64_MASK : 0);
    const uint32_t flags = HF_CS32_MASK | HF_CS64_MASK | HF_INHIBIT_IRQ_MASK |
                           HF_GUEST_MASK | HF_MPX_EN_MASK | HF_SMM_MASK |
                           forbidden;
    return !(((env->hflags ^ size) & flags) | (env->hflags2 & HF2_NPT_MASK) |
             (env->eflags & (TF_MASK | RF_MASK | VM_MASK | AC_MASK)) |
             env->cs_key | cpu->singlestep_enabled |
             (uintptr_t)QTAILQ_FIRST(&cpu->breakpoints) |
             (uintptr_t)QTAILQ_FIRST(&cpu->watchpoints));
}

/* What the run loop looks at before it executes anything. */
static inline QEMU_ALWAYS_INLINE bool scalar_run_waits(CPUState *cpu)
{
    return cpu->halted | cpu->interrupt_request | cpu_loop_exit_requested(cpu) |
           ~cpu->cflags_next_tb | cpu->uc->exit_request;
}

/* For a loop: another thread may ask for the end of the run. */
static inline bool scalar_exit_asked(CPUState *cpu)
{
    return (int32_t)atomic_read(&cpu_neg(cpu)->icount_decr.u32) < 0;
}

/* A register-only step needs just the current executable translation.
 * The caller checks its exact fetch tag and instruction bytes. Keep data
 * accesses and control transfers behind the full flat-memory guard.
 * Nothing here adds a segment's base or compares with its limit: the flag
 * that tells the translator to do so for DS, ES and SS, a null selector
 * included, must be off. 64-bit code never has it. */
static inline QEMU_ALWAYS_INLINE bool scalar_cpu_mode(CPUState *cpu,
                                                      CPUX86State *env)
{
    return scalar_code_mode(cpu, env, HF_ADDSEG_MASK);
}

static inline QEMU_ALWAYS_INLINE bool scalar_mode(CPUState *cpu,
                                                  CPUX86State *env)
{
    return scalar_cpu_mode(cpu, env) && scalar_flat_memory(cpu, env);
}

/* A cross-page direct edge must never hide a page walk, a translation
 * callback or a fetch from a device. TLB invalidation detaches the edge. */
bool x86_can_link_pages(CPUState *cpu)
{
    CPUX86State *env = cpu->env_ptr;
    uc_engine *uc = cpu->uc;
    return !uc->active_hook_entries && !uc->mapped_mmio_count &&
           !uc->snapshot_level && !uc->use_exits && uc->nested_level <= 1 &&
           x86_get_a20_mask(env) == -1 && scalar_flat_memory(cpu, env) &&
           scalar_code_mode(cpu, env, 0);
}

/* Only a prediction. A hit never authorizes executing the cached block. */
static inline TranslationBlock *scalar_cached_tb(CPUState *cpu,
                                                target_ulong pc)
{
    TranslationBlock *tb;

    /* Until the first translation the cache is uninitialized. */
    if (cpu->tb_jmp_cache_raw) {
        return NULL;
    }
    tb = atomic_read(&cpu->tb_jmp_cache[tb_jmp_cache_hash_func(cpu->uc, pc)]);
    if (!tb || tb->pc != pc || tb->cs_base ||
        (tb_cflags(tb) & ~CF_CLUSTER_MASK)) {
        return NULL;
    }
    return tb;
}

/* A dispatcher whose page has left the TLB is often still known from its
 * own translated block. Invalidation removes stale entries from the jump
 * cache, and linking checks the block that is actually reached. */
static unsigned cached_dispatcher(CPUState *cpu, target_ulong pc)
{
    TranslationBlock *tb = scalar_cached_tb(cpu, pc);

    return tb && tb->icount == 1 ? tb->x86_register_jump : 0;
}

static inline bool scalar_cached_loop(CPUState *cpu, target_ulong pc,
                                      target_ulong until)
{
#ifdef HOST_X86_64
    /* Only the x86-64 backend emits loop prefixes. Leave exits inside
     * the covered instructions to the usual scalar and block checks. */
    TranslationBlock *tb = scalar_cached_tb(cpu, pc);

    return tb && tb->x86_loop_size && !tb_covers_code(tb, until);
#else
    return false;
#endif
}

/* Predict a single JMP r32/r64 from resident code or an existing block
 * only. No fetch, exception or TLB fill may be introduced by this
 * lookahead. */
unsigned x86_dispatch_hint(CPUState *cpu, target_ulong pc)
{
    CPUX86State *env = cpu->env_ptr;
    unsigned available = TARGET_PAGE_SIZE - (pc & ~TARGET_PAGE_MASK);
    const uint8_t *code;
    unsigned high = 0;

    if (!x86_can_link_pages(cpu)) {
        return 0;
    }
    code = scalar_cached_code(env, pc, cpu_mmu_index(env, true), false);
    if (!code) {
        return cached_dispatcher(cpu, pc);
    }
    if (available < 2) {
        return 0;
    }
    if ((env->hflags & HF_CS64_MASK) && (code[0] & 0xf0) == 0x40) {
        if (available < 3) {
            return 0;
        }
        high = (*code++ & 1) << 3;
    }
    if (code[0] != 0xff || (code[1] & 0xf8) != 0xe0) {
        return 0;
    }
    return high + (code[1] & 7) + 1;
}

/* Read a second page only when the first page ends mid-instruction.
 * Failed probes and unrecognized encodings fall back at the original PC. */
static int scalar_cross_page(CPUX86State *env, target_ulong pc,
                             const uint8_t *code, unsigned available,
                             bool code64, X86ScalarInsn *insn)
{
    uint8_t bytes[TARGET_MAX_INSN_SIZE];
    const uint8_t *rest;

    if (available >= sizeof(bytes) || pc + available < pc ||
        (!code64 && pc + available > UINT32_MAX)) {
        return 0;
    }
    rest = tlb_vaddr_to_host(env, pc + available, MMU_INST_FETCH,
                             cpu_mmu_index(env, true));
    if (!rest) {
        return 0;
    }
    memcpy(bytes, code, available);
    memcpy(bytes + available, rest, sizeof(bytes) - available);
    return x86_decode_scalar(bytes, sizeof(bytes), code64, insn);
}

bool x86_scalar_crosses_page(CPUState *cpu, uint64_t pc)
{
    CPUX86State *env = cpu->env_ptr;
    const unsigned available = TARGET_PAGE_SIZE - (pc & ~TARGET_PAGE_MASK);
    const uint8_t *code;
    X86ScalarInsn insn;

    if (available >= TARGET_MAX_INSN_SIZE) {
        return false;
    }
    code = tlb_vaddr_to_host(env, pc, MMU_INST_FETCH, cpu_mmu_index(env, true));
    return code && x86_decode_scalar(code, available,
                                     env->hflags & HF_CS64_MASK, &insn) < 0;
}

/* A chunk contains only whole elements on one page. A split element, a
 * slow tag or an inaccessible page resumes at REP with the registers from
 * the preceding completed chunk. */
static unsigned string_page_count(target_ulong addr, unsigned width,
                                  bool backward)
{
    unsigned offset = addr & ~TARGET_PAGE_MASK;

    if (offset > TARGET_PAGE_SIZE - width) {
        return 0;
    }
    return backward ? 1 + offset / width : (TARGET_PAGE_SIZE - offset) / width;
}

static void string_fill(uint8_t *dst, target_ulong value, unsigned width,
                        unsigned bytes)
{
    /* Broadcast in guest byte order. Fixed-size copies permit unaligned
     * stores on all hosts without a separate alignment prologue. */
    uint64_t block[2], word = value;
    if (width == 1) {
        memset(dst, value, bytes);
        return;
    }
    if (width == 2) {
        word = (uint16_t)word;
        word |= word << 16;
    }
    if (width <= 4) {
        word = (uint32_t)word;
        word |= word << 32;
    }
    block[0] = block[1] = cpu_to_le64(word);
    while (bytes >= sizeof(block)) {
        memcpy(dst, block, sizeof(block));
        bytes -= sizeof(block);
        dst += sizeof(block);
    }
    if (bytes) {
        memcpy(dst, block, bytes);
    }
}

static void string_copy(uint8_t *dst, const uint8_t *src, unsigned width,
                        unsigned bytes, bool backward)
{
    uintptr_t d = (uintptr_t)dst, s = (uintptr_t)src;

    if (d - s >= bytes && s - d >= bytes) {
        memcpy(dst, src, bytes);
        return;
    }
    /* A later MOVS can read a previous store. For aliasing operands the
     * guest order, including overlapping bytes in one element, matters. */
    for (unsigned i = 0; i < bytes; i += width) {
        unsigned offset = backward ? bytes - i - width : i;
        memmove(dst + offset, src + offset, width);
    }
}

/* scalar_mode already excludes paging, non-flat segments, nested page
 * tables and custom TLB fills. In an unobserved run the whole span can
 * share one translation if it fits one plain RAM section. Executable,
 * aliased and copy-on-write destinations still need per-page checks. */
static uint8_t *string_ram(CPUX86State *env, target_ulong addr, size_t bytes,
                           size_t retreat, bool write)
{
    target_ulong limit = env->hflags & HF_LMA_MASK
                             ? PG_ADDRESS_MASK | ~TARGET_PAGE_MASK
                             : UINT32_MAX;
    hwaddr len = bytes, offset;
    MemoryRegion *mr;

    if (addr < retreat || addr - retreat > limit ||
        bytes - 1 > limit - (addr - retreat)) {
        return NULL;
    }
    mr = address_space_translate(&env->uc->address_space_memory, addr - retreat,
                                 &offset, &len, write, cpu_get_mem_attrs(env));
    if (len != bytes || !memory_region_is_ram(mr) ||
        !(mr->perms & (write ? UC_PROT_WRITE : UC_PROT_READ))) {
        return NULL;
    }
    if (write && (mr->readonly || (mr->perms & UC_PROT_EXEC) ||
                  mr->ram_block->host_aliases ||
                  mr->priority < env->uc->snapshot_level)) {
        return NULL;
    }
    return (uint8_t *)memory_region_get_ram_ptr(mr) + offset;
}

static target_ulong string_element(const uint8_t *p, unsigned width)
{
    if (width == 1) {
        return ldub_p(p);
    }
    if (width == 2) {
        return lduw_le_p(p);
    }
    return scalar_load_word(p, width == 8);
}

/* Test qwords in pairs. For an odd count the caller already reads
 * the last element to compute the flags. */
static unsigned
string_compare_qwords(const uint8_t *dst, const uint8_t *src, target_ulong value,
                      unsigned count, bool backward, bool repz)
{
    unsigned offset = backward ? (count - 1) * 8 : 0;

    for (unsigned i = 0; i + 2 <= count; i += 2) {
        for (unsigned j = 0; j < 2; ++j) {
            uint64_t lhs = src ? ldq_le_p(src + offset) : value;
            if ((lhs == ldq_le_p(dst + offset)) != repz) {
                return i + j + 1;
            }
            offset += backward ? -8 : 8;
        }
    }
    return count;
}

static QEMU_NOINLINE unsigned
string_compare_packed(const uint8_t *dst, const uint8_t *src, target_ulong value,
                      unsigned width, unsigned count, bool backward, bool repz)
{
    /* value has been masked to the element width by scalar_rep.
     * Multiplication broadcasts it without carrying between elements. */
    static const uint64_t ones[] = {
        UINT64_C(0x0101010101010101),
        UINT64_C(0x0001000100010001),
        UINT64_C(0x0000000100000001),
    };
    unsigned shift = ctz32(width);
    unsigned lanes = 8u >> shift;
    uint64_t pattern = ones[shift] * value;
    uint64_t low = ~(ones[shift] << (width * 8 - 1));
    unsigned i = 0;

    while (count - i >= lanes) {
        unsigned offset = (backward ? count - i - lanes : i) * width;
        uint64_t lhs = src ? ldq_le_p(src + offset) : pattern;
        uint64_t stop = lhs ^ ldq_le_p(dst + offset);

        if (!repz) {
            /* Keep only the high bit of each zero element. Clearing the
             * high bits before adding prevents carries across elements,
             * so the first match is exact in either direction. */
            stop = ~(((stop & low) + low) | stop | low);
        }
        if (stop) {
            unsigned bit = backward ? clz64(stop) : ctz64(stop);
            return i + (bit >> (shift + 3)) + 1;
        }
        i += lanes;
    }

    for (; i < count - 1; ++i) {
        unsigned offset = (backward ? count - 1 - i : i) * width;
        target_ulong lhs = src ? string_element(src + offset, width) : value;
        if ((lhs == string_element(dst + offset, width)) != repz) {
            return i + 1;
        }
    }
    return count;
}

/* Return the number of completed comparisons, including the one that
 * stops the repetition. Both intervals are validated plain RAM. */
static unsigned string_compare_count(const uint8_t *dst, const uint8_t *src,
                                     target_ulong value, unsigned width,
                                     unsigned count, bool backward, bool repz)
{
    if (count == 1) {
        return 1;
    }
    if (!src && !repz && !backward && width == 1) {
        const uint8_t *end = memchr(dst, (uint8_t)value, count);
        return end ? (unsigned)(end - dst) + 1 : count;
    }
    if (src && repz && !memcmp(src, dst, count * width)) {
        return count;
    }

    if (width == 8) {
        return string_compare_qwords(dst, src, value, count, backward, repz);
    }

    return string_compare_packed(dst, src, value, width, count, backward, repz);
}

/* Only the ordinary address size and flat DS/ES are admitted. Counted
 * execution retains TCG's per-iteration instruction boundaries. */
static QEMU_NOINLINE int
scalar_rep(CPUState *cpu, const uint8_t *page, target_ulong pc,
           unsigned available, bool code64)
{
    CPUX86State *env = cpu->env_ptr;
    const uint8_t *code = page + (pc & ~TARGET_PAGE_MASK);
    target_ulong mask = code64 ? UINT64_MAX : UINT32_MAX;
    target_ulong left = env->regs[R_ECX] & mask;
    bool backward = env->df < 0;
    int mmu = cpu_mmu_index(env, false);
    unsigned n = 1, width = 4;
    bool repz = code[0] == 0xf3;
    bool source = false, compare = false;

    if (available < 2) {
        return 0;
    }
    if (code[n] == 0x66 || (code64 && code[n] == 0x48)) {
        width = code[n++] == 0x66 ? 2 : 8;
    }
    if (n == available || pc > mask - (n + 1)) {
        return 0;
    }
    uint8_t opcode = code[n++];
    switch (opcode & ~1u) {
    case 0xa4: /* MOVS */
        source = true;
        break;
    case 0xaa: /* STOS */
        break;
    case 0xa6: /* CMPS */
        source = true;
        /* fall through */
    case 0xae: /* SCAS */
        compare = true;
        break;
    default:
        return 0;
    }
    if (!repz && !compare) {
        return 0;
    }
    if (!(opcode & 1)) {
        width = 1;
    }

    target_ulong total = left;
    uint8_t *out = NULL;
    const uint8_t *in = NULL;
    if (left > TARGET_PAGE_SIZE / width && left <= SIZE_MAX / width &&
        x86_get_a20_mask(env) == -1) {
        size_t bytes = left * width;
        size_t retreat = backward ? bytes - width : 0;
        if (source) {
            in = string_ram(env, env->regs[R_ESI] & mask, bytes, retreat, false);
        }
        if (!source || in) {
            out = string_ram(env, env->regs[R_EDI] & mask, bytes, retreat,
                             !compare);
        }
    }

    while (left) {
        target_ulong si = env->regs[R_ESI] & mask;
        target_ulong di = env->regs[R_EDI] & mask;
        unsigned count;
        const uint8_t *src = NULL;
        uint8_t *dst;

        if (scalar_exit_asked(cpu)) {
            return 0;
        }
        if (out) {
            /* Keep the stop granularity bounded and commit the pointers
             * after each piece, including for overlapping operands. */
            count = MIN(left, TARGET_PAGE_SIZE / width);
            size_t offset = (backward ? left - count : total - left) * width;
            dst = out + offset;
            if (source) {
                src = in + offset;
            }
        } else {
            count = string_page_count(di, width, backward);
            if (source) {
                count = MIN(count, string_page_count(si, width, backward));
            }
            count = MIN(left, count);
            if (!count) {
                return 0;
            }
            unsigned adjust = backward ? (count - 1) * width : 0;
            if (source) {
                src = tlb_vaddr_to_host(env, si, MMU_DATA_LOAD, mmu);
                if (!src) {
                    return 0;
                }
                src -= adjust;
            }
            MMUAccessType access = compare ? MMU_DATA_LOAD : MMU_DATA_STORE;
            dst = tlb_vaddr_to_host(env, di, access, mmu);
            if (!dst) {
                return 0;
            }
            dst -= adjust;
        }
        bool stop = false;
        if (compare) {
            /* Never consume the incoming ZF. The flags are those of the
             * comparison that ends the instruction: until then they stay as
             * they were, for a page that is missing or a request to stop. */
            target_ulong bits = UINT64_MAX >> (64 - width * 8);
            target_ulong value = env->regs[R_EAX] & bits;
            unsigned done = string_compare_count(dst, src, value, width, count,
                                                 backward, repz);
            unsigned offset = (backward ? count - done : done - 1) * width;
            target_ulong lhs = src ? string_element(src + offset, width) : value;
            target_ulong rhs = string_element(dst + offset, width);
            count = done;
            stop = (lhs == rhs) != repz;
            if (stop || count == left) {
                env->cc_src = rhs;
                env->cc_dst = (lhs - rhs) & bits;
                env->cc_op = CC_OP_SUBB + ctz32(width);
            }
        } else {
            unsigned bytes = count * width;
            uintptr_t start = (uintptr_t)dst;
            if (start - (uintptr_t)page < TARGET_PAGE_SIZE ||
                (uintptr_t)page - start < bytes) {
                return 0; /* Keep writes to the executing page on the SMC path. */
            }
            if (source) {
                string_copy(dst, src, width, bytes, backward);
            } else {
                string_fill(dst, env->regs[R_EAX], width, bytes);
            }
        }
        target_ulong delta = count * width;
        if (backward) {
            delta = -delta;
        }
        if (source) {
            env->regs[R_ESI] = (si + delta) & mask;
        }
        env->regs[R_EDI] = (di + delta) & mask;
        left -= count;
        env->regs[R_ECX] = left;
        if (stop) {
            break;
        }
    }
    return n;
}

/* An observed access must use the normal softmmu path, including its
 * before/after hooks, remapping, split accesses and protection faults.
 * The current instruction PC is already live, so there is no generated
 * return address from which to reconstruct it. */
/* Every scalar memory operand has a base register and no segment prefix:
 * a base of RSP or RBP addresses it through SS, so outside the canonical
 * form it raises #SS rather than #GP. */
static inline MemOp scalar_segment_flags(const X86ScalarInsn *op)
{
    return op->src == R_ESP || op->src == R_EBP ? MO_STACK : 0;
}

static inline target_ulong scalar_observed_load(CPUX86State *env,
                                                 target_ulong addr,
                                                 unsigned width, MemOp flags)
{
    const MemOp op = width == 1 ? MO_UB : width == 2 ? MO_TEUW :
                     width == 4 ? MO_TEUL : MO_TEQ;
    target_ulong value = cpu_ld_flagged_mmuidx_ra(
        env, addr, op, flags, cpu_mmu_index(env, false), 0);
    if (cpu_loop_exit_requested(env_cpu(env))) {
        helper_check_stop(env);
    }
    return value;
}

/* A plain store starts over behind a stop. One that writes what it has
 * calculated from MODIFIED memory would do that twice: the instruction is
 * completed, and scalar_modified asks for the stop. */
static inline void scalar_observed_store(CPUX86State *env, target_ulong addr,
                                         target_ulong value, bool wide,
                                         MemOp flags, bool modified)
{
    cpu_st_flagged_mmuidx_ra(env, addr, value, wide ? MO_TEQ : MO_TEUL, flags,
                             cpu_mmu_index(env, false), 0);
    if (cpu_loop_exit_requested(env_cpu(env))) {
        if (modified) {
            helper_check_new_pc(env);
        } else {
            helper_check_stop(env);
        }
    }
}

static inline bool scalar_modified(CPUState *cpu, const X86ScalarInsn *op)
{
    return op->op == SC_ALU_STORE && unlikely(cpu_loop_exit_requested(cpu));
}

static void scalar_observed_memory(CPUX86State *env, const X86ScalarInsn *op,
                                   bool code64)
{
    target_ulong addr = scalar_address(env, op, code64);
    unsigned width = scalar_memory_width(op);
    const MemOp flags = scalar_segment_flags(op);
    if (op->op == SC_STORE) {
        scalar_observed_store(env, addr, env->regs[op->dst], op->wide, flags,
                              false);
    } else if (op->op == SC_ALU_LOAD || op->op == SC_ALU_STORE) {
        /* TCG captures the source of an RMW before the read. A register
         * destination, however, is read after the load hooks. Keep the
         * original address and defer flags until the store succeeds. */
        target_ulong lhs, rhs;
        CCOp cc;
        if (op->op == SC_ALU_STORE) {
            rhs = env->regs[op->dst];
            lhs = scalar_observed_load(env, addr, width, flags);
        } else {
            rhs = scalar_observed_load(env, addr, width, flags);
            lhs = env->regs[op->dst];
        }
        target_ulong result = scalar_binary(op->arithmetic, op->wide,
                                            lhs, rhs, &cc);
        if (!op->wide) {
            result = (uint32_t)result;
        }
        if (op->op == SC_ALU_STORE) {
            scalar_observed_store(env, addr, result, op->wide, flags, true);
        } else {
            env->regs[op->dst] = result;
        }
        env->cc_src = rhs;
        env->cc_dst = result;
        env->cc_op = cc;
    } else {
        env->regs[op->dst] = scalar_observed_load(env, addr, width, flags);
    }
}

/* Only instruction, data and exception hooks can be served without a TB.
 * Recheck after callbacks: they may add hooks or change the CPU mode. */
static bool scalar_trace_allowed(CPUState *cpu, CPUX86State *env, bool code64)
{
    uc_engine *uc = cpu->uc;
    return uc->active_hook_entries && uc_x86_trace_eligible(uc) &&
           !uc->mapped_mmio_count && !uc->snapshot_level &&
           !cpu->interrupt_request && !cpu->halted &&
           ((env->hflags & HF_CS64_MASK) != 0) == code64 &&
           scalar_mode(cpu, env);
}

/* Out of line: a store to a page whose tag for writes has no flag, which
 * most are, does not ask. */
static QEMU_NOINLINE bool scalar_code_is_aliased(uc_engine *uc,
                                                 target_ulong pc)
{
    const MemoryRegion *mr = uc->memory_mapping(uc, pc);

    return !mr || !mr->ram_block || mr->ram_block->host_aliases;
}

/* A store to the executing page can trigger a precise retry, in which
 * translated code tells its code hooks of the storing instruction a
 * second time: such a store is left to translated code whatever the page
 * is tagged with, for the hooks to see what they have always seen. An
 * external mapping can alias the executing page at a different guest
 * address. It does not where the page stored to has a tag for writes
 * without a flag, since storage that is mapped twice keeps one. */
static inline QEMU_ALWAYS_INLINE bool
scalar_may_modify_code(CPUX86State *env, target_ulong pc, target_ulong addr)
{
    const CPUTLBEntry *entry;

    if (((addr ^ pc) & TARGET_PAGE_MASK) == 0) {
        return true;
    }
    entry = tlb_entry(env, cpu_mmu_index(env, false), addr);
    return tlb_addr_write(entry) != (addr & TARGET_PAGE_MASK) &&
           scalar_code_is_aliased(env->uc, pc);
}

/* Both fast step paths run only at the top level. A nested run cannot
 * replace this CPU-owned slot. No guest pointer survives a callback. */
static inline QEMU_ALWAYS_INLINE const X86ScalarInsn *
scalar_decode_step(CPUState *cpu, target_ulong pc, const uint8_t *code,
                   unsigned available, bool code64, X86ScalarInsn *decoded,
                   int *size)
{
    X86StepEntry *entry =
        &X86_CPU(cpu)->step_cache[pc & (X86_STEP_CACHE_SIZE - 1)];
    uint64_t bytes = 0;
    if (likely(available >= sizeof(bytes))) {
        bytes = ldq_le_p(code);
        if (likely(entry->bytes == bytes && entry->code64 == code64 &&
                   entry->length)) {
            *size = entry->length;
            return &entry->insn;
        }
    }
    *size = x86_decode_scalar(code, available, code64, decoded);
    if (*size <= 0) {
        return NULL;
    }
    if (available >= sizeof(bytes) && *size <= sizeof(bytes)) {
        entry->length = *size;
        entry->bytes = bytes;
        entry->code64 = code64;
        entry->insn = *decoded;
    }
    return decoded;
}

/* Decode and validate both successors before notifying observers. A
 * bounded step is a one-instruction block. No scalar operation has a
 * dedicated x86 instruction hook (see x86_insn_hook_validate). Hooks
 * observing edges, translation or fetch still require an ordinary TB.
 * Planning makes no change that the guest or an observer can see. */
static inline QEMU_ALWAYS_INLINE bool
observed_plan(uc_engine *uc, uint64_t pc, uint64_t until, X86ObservedStep *step)
{
    CPUState *cpu = uc->cpu;
    CPUX86State *env = cpu->env_ptr;
    bool code64 = (env->hflags & HF_CS64_MASK) != 0;
    unsigned available = TARGET_PAGE_SIZE - (pc & ~TARGET_PAGE_MASK);
    const X86ScalarInsn *op;
    const uint8_t *code;
    target_ulong next;
    int size;

    bool flat = scalar_flat_memory(cpu, env);
    bool first = cpu->stopped && cpu->created && !cpu->stop && flat;
    if ((cpu->stopped && !first) || scalar_run_waits(cpu) ||
        (uc->hook_mask &
         (UC_HOOK_BIT(EDGE_GENERATED) | UC_HOOK_BIT(TCG_OPCODE) |
          UC_HOOK_BIT(TLB_FILL) | UC_HOOK_BIT(MEM_FETCH))) ||
        !scalar_cpu_mode(cpu, env) || pc == until) {
        return false;
    }
    code = scalar_cached_code(env, pc, cpu_mmu_index(env, true), true);
    if (unlikely(!code && first)) {
        /* No translated block has primed the TLB. Probe only flat RAM,
         * leaving faults, virtual translation and devices to the VM. */
        code = tlb_vaddr_to_host(env, pc, MMU_INST_FETCH,
                                 cpu_mmu_index(env, true));
    }
    if (!code) {
        return false;
    }
    op = scalar_decode_step(cpu, pc, code, available, code64, &step->decoded,
                            &size);
    if (!op || op->op > SC_JCC ||
        (unlikely(!flat) && !scalar_register_op(op))) {
        return false;
    }
    next = pc + size;
    if (next < pc || (!code64 && next > UINT32_MAX) ||
        (!code64 && op->op >= SC_JMP && next + op->value > UINT32_MAX)) {
        return false;
    }
    if (op->op == SC_STORE || op->op == SC_ALU_STORE) {
        target_ulong addr = scalar_address(env, op, code64);
        if ((addr & ~TARGET_PAGE_MASK) >
                TARGET_PAGE_SIZE - scalar_memory_width(op) ||
            scalar_may_modify_code(env, pc, addr)) {
            return false;
        }
    }
    step->op = op;
    step->next = next;
    step->size = size;
    step->first = first;
    step->code64 = code64;
    return true;
}

/* check_run_exit after an observer, for a step that has changed no guest
 * state and has no TB to restore: make the same updates it makes before
 * unwinding. The caller then resumes the ordinary loop as after a jump. */
static void observed_stop(uc_engine *uc, CPUState *cpu)
{
    if (uc->nested_level == 1) {
        tb_exec_unlock(uc);
    }
    cpu->tcg_exit_req = 0;
    /* A one-instruction run has no redirect refund. */
    uc->skip_sync_pc_on_exit = false;
    /* cpu_loop_exit */
    if (uc->nested_level == 1) {
        tb_exec_unlock(uc);
    }
    cpu->can_do_io = 1;
}

/* Behind an observer that raised the exit flag. A step that accesses memory
 * leaves from here, to its exception target; for any other the answer is
 * whether it ends. */
static QEMU_NOINLINE bool observed_leaves(uc_engine *uc, CPUState *cpu,
                                          bool memory)
{
    if (memory) {
        helper_check_stop(cpu->env_ptr);
        return false;
    }
    if (cpu_exit_flag_is_late(cpu)) {
        return false;
    }
    observed_stop(uc, cpu);
    return true;
}

/* A step is a block of one instruction. Out of line so that block hooks
 * keep their code. Returns false if an observer stopped the run. */
static QEMU_NOINLINE bool observed_step_icount(uc_engine *uc, CPUState *cpu,
                                               uint64_t pc, bool memory)
{
    uc_dispatch_trace(uc, UC_HOOK_BLOCK_ICOUNT_IDX, pc, 1,
                      memory ? UC_NO_RETADDR : UC_NO_CATCH);
    return !cpu_loop_exit_requested(cpu) || !observed_leaves(uc, cpu, memory);
}

/* A memory operation can fault and needs the caller's exception target,
 * which also receives stop requests. Any other operation returns false
 * when an observer stops it. */
static inline QEMU_ALWAYS_INLINE bool
observed_take(uc_engine *uc, const X86ObservedStep *step, uint64_t pc,
              uint64_t until, bool memory)
{
    CPUState *cpu = uc->cpu;
    CPUX86State *env = cpu->env_ptr;
    const X86ScalarInsn *op = step->op;
    target_ulong next = step->next;

    if (unlikely(step->first)) {
        cpu_resume(cpu);
    }
    cpu->created = true;
    cpu->exception_index = -1;
    uc->emu_count = 1;
    uc->exits[0] = until;
    uc->quit_request = false;
    uc->scalar_entry = false;
    uc->skip_sync_pc_on_exit = false;
    env->eip = pc;
    x86_prepare_exec_flags(env);
    tb_exec_lock(uc);
    if (uc->hook_mask & UC_HOOK_BIT(BLOCK)) {
        uc_dispatch_trace(uc, UC_HOOK_BLOCK_IDX, pc, step->size,
                          memory ? UC_NO_RETADDR : UC_NO_CATCH);
        if (cpu_loop_exit_requested(cpu) && observed_leaves(uc, cpu, memory)) {
            return false;
        }
    }
    if (unlikely(uc->hook_mask & UC_HOOK_BIT(BLOCK_ICOUNT)) &&
        !observed_step_icount(uc, cpu, pc, memory)) {
        return false;
    }
    uc->emu_counter = 1;
    if (uc->hook_mask & UC_HOOK_BIT(CODE)) {
        uc_dispatch_trace(uc, UC_HOOK_CODE_IDX, pc, step->size,
                          memory ? UC_NO_RETADDR : UC_NO_CATCH);
        if (cpu_loop_exit_requested(cpu) && observed_leaves(uc, cpu, memory)) {
            return false;
        }
    }
    if (memory) {
        uc->interpreting = true;
        scalar_observed_memory(env, op, step->code64);
        uc->interpreting = false;
        if (scalar_modified(cpu, op)) {
            env->eip = next;
            observed_stop(uc, cpu);
            return false;
        }
    } else if (!scalar_execute(env, op, step->code64, &next, SCALAR_STEP,
                               NULL)) {
        g_assert_not_reached();
    }
    env->eip = next;
    tb_exec_unlock(uc);
    return true;
}

/* The memory half, called under the exception target. */
bool x86_take_observed_step(uc_engine *uc, const X86ObservedStep *step,
                            uint64_t pc, uint64_t until)
{
    return observed_take(uc, step, pc, until, true);
}

/* A single observed instruction. A memory step can fault and runs under an
 * exception target; any other step returns when an observer stops it.
 * After either kind of exit, resume the ordinary loop with the original
 * fault or stop request, without reissuing callbacks for the instruction.
 * A register or branch step stays in this function. Each step entry is
 * aligned so that edits elsewhere cannot shift it within a cache line:
 * one 32-byte shift of x86_resident_scalar cost 4% per step. */
QEMU_ALIGNED(64) bool x86_observed_step(uc_engine *uc, uint64_t pc,
                                        uint64_t until)
{
    CPUState *cpu = uc->cpu;
    X86ObservedStep step;
    bool done;

    if (!observed_plan(uc, pc, until, &step)) {
        return false;
    }
    if (x86_observed_memory(&step)) {
        done = x86_observed_memory_step(uc, &step, pc, until);
    } else {
        done = observed_take(uc, &step, pc, until, false);
    }
    if (!done) {
        x86_observed_resume(uc);
    }
    cpu->created = false;
    return true;
}

static bool scalar_traced_prefix(CPUState *cpu, CPUX86State *env, bool code64)
{
    uc_engine *uc = cpu->uc;
    /* The page the code is read from and where it lies in the host. Like
     * the admission below they hold until a callback calls the API: no
     * instruction here can change the mapping of its own code. */
    target_ulong page = -1;
    const uint8_t *base = NULL;
    uint32_t epoch;

    if (!scalar_trace_allowed(cpu, env, code64)) {
        return false;
    }
    epoch = uc->api_epoch;
    uc->interpreting = true;
    tb_exec_lock(uc);
    while (env->eip != uc->exits[0] && !scalar_exit_asked(cpu)) {
        target_ulong pc = env->eip;
        unsigned available = TARGET_PAGE_SIZE - (pc & ~TARGET_PAGE_MASK);
        const uint8_t *code;
        X86ScalarInsn op;

        if (unlikely((pc & TARGET_PAGE_MASK) != page)) {
            const int mmu = cpu_mmu_index(env, true);

            code = scalar_cached_code(env, pc, mmu, false);
            if (!code) {
                code = tlb_vaddr_to_host(env, pc, MMU_INST_FETCH, mmu);
                if (!code) {
                    break;
                }
            }
            page = pc & TARGET_PAGE_MASK;
            base = code - (pc & ~TARGET_PAGE_MASK);
        }
        code = base + (pc & ~TARGET_PAGE_MASK);
        /* Commit to handling the instruction before notifying observers.
         * Leave back edges and unknown encodings to TCG. No pointer to
         * guest memory is kept across a callback that calls the API. */
        int size = x86_decode_scalar(code, available, code64, &op);
        if (unlikely(size < 0)) {
            size = scalar_cross_page(env, pc, code, available, code64, &op);
        }
        target_ulong limit = code64 ? UINT64_MAX : UINT32_MAX;
        if (size <= 0 || op.op > SC_JCC || pc > limit - size) {
            break;
        }
        target_ulong next = pc + size;
        /* Ensure both successors fit before the hook can change flags. */
        if (op.op >= SC_JMP &&
            ((target_long)op.value < 0 || op.value > limit - next)) {
            break;
        }
        if (op.op == SC_STORE || op.op == SC_ALU_STORE) {
            /* Check both instruction pages before notifying observers. */
            target_ulong addr = scalar_address(env, &op, code64);
            if ((addr & ~TARGET_PAGE_MASK) >
                    TARGET_PAGE_SIZE - scalar_memory_width(&op) ||
                scalar_may_modify_code(env, pc, addr) ||
                (size > available &&
                 scalar_may_modify_code(env, next - 1, addr))) {
                break;
            }
        }
        if (uc->hook_mask & UC_HOOK_BIT(CODE)) {
            uc_dispatch_trace(uc, UC_HOOK_CODE_IDX, pc, size, UC_NO_RETADDR);
        }
        if (cpu_loop_exit_requested(cpu)) {
            helper_check_stop(env);
        }
        if (op.op >= SC_LOAD8 && op.op <= SC_ALU_STORE) {
            scalar_observed_memory(env, &op, code64);
            if (scalar_modified(cpu, &op)) {
                env->eip = next;
                helper_check_stop(env);
            }
        } else if (!scalar_execute(env, &op, code64, &next, SCALAR_PREFIX,
                                   NULL)) {
            g_assert_not_reached();
        }
        env->eip = next;
        /* What the loop was admitted with is changed by an API call from
         * a callback and by nothing an instruction here does, so it is
         * asked about again only behind such a call. An interrupt or a
         * halt comes from elsewhere and is looked at each time. */
        if (unlikely(uc->api_epoch != epoch || cpu->interrupt_request ||
                     cpu->halted)) {
            if (!scalar_trace_allowed(cpu, env, code64)) {
                break;
            }
            epoch = uc->api_epoch;
            page = -1;
        }
    }
    tb_exec_unlock(uc);
    uc->interpreting = false;
    return env->eip == uc->exits[0] && !uc->use_exits;
}

bool x86_run_scalar(CPUState *cpu)
{
    CPUX86State *env = cpu->env_ptr;
    uc_engine *uc = cpu->uc;
    bool code64 = (env->hflags & HF_CS64_MASK) != 0;
    target_ulong pc = env->eip, page = -1;
    const uint8_t *base = NULL;
    size_t left = uc->emu_count;
    target_ulong until = uc->exits[0];

    if (!scalar_mode(cpu, env)) {
        return false;
    }
    if (uc->active_hook_entries) {
        return scalar_traced_prefix(cpu, env, code64);
    }
    /* Avoid interpreting a first pass of an already translated loop. */
    if (!left && scalar_cached_loop(cpu, pc, until)) {
        return false;
    }
    while (pc != until && !scalar_exit_asked(cpu)) {
        X86ScalarInsn insn;
        unsigned offset = pc & ~TARGET_PAGE_MASK;
        unsigned available = TARGET_PAGE_SIZE - offset;
        target_ulong next;
        int size;

        if (unlikely((pc & TARGET_PAGE_MASK) != page)) {
            page = pc & TARGET_PAGE_MASK;
            base = tlb_vaddr_to_host(env, page, MMU_INST_FETCH,
                                     cpu_mmu_index(env, true));
            if (!base) {
                break;
            }
        }
        if (unlikely((base[offset] & 0xfe) == 0xf2) && !left) {
            size = scalar_rep(cpu, base, pc, available, code64);
            if (!size) {
                break;
            }
            pc += size;
            continue;
        }
        size = x86_decode_scalar(base + offset, available, code64, &insn);
        if (unlikely(size < 0)) {
            size = scalar_cross_page(env, pc, base + offset, available,
                                     code64, &insn);
        }
        if (size <= 0) {
            break;
        }
        next = pc + size;
        if (next < pc || (!code64 && next > UINT32_MAX) ||
            !scalar_execute(env, &insn, code64, &next, SCALAR_PREFIX, NULL)) {
            break;
        }
        /* Give back edges to the normal JIT. Commit an exact budget before
         * attempting to resolve the next fetch. */
        bool backedge = next <= pc;
        pc = next;
        if ((left && !--left) || backedge) {
            break;
        }
    }
    env->eip = pc;
    uc->emu_counter = uc->emu_count - left;
    return pc == until || (uc->emu_count && !left);
}

static bool scalar_same_base(const X86ScalarInsn *a, const X86ScalarInsn *b)
{
    return a->src == b->src && a->indexed == b->indexed &&
           (!a->indexed || (a->index == b->index && a->scale == b->scale));
}

static bool scalar_same_operand(const X86ScalarInsn *a, const X86ScalarInsn *b)
{
    return scalar_same_base(a, b) && a->value == b->value &&
           scalar_memory_width(a) == scalar_memory_width(b);
}

static bool scalar_writes_register(const X86ScalarInsn *op)
{
    /* The byte operations that store, and those with a constant where
     * the others name a register, write none either. */
    return op->op != SC_CMP && op->op != SC_TEST && op->op != SC_TEST_BYTE &&
           op->op != SC_STORE && op->op != SC_ALU_STORE &&
           !(op->op == SC_ALU_LOAD && op->arithmetic == SC_CMP) &&
           op->op != SC_TABLE_IMM && op->op != SC_STORE8 &&
           op->op != SC_ALU_STORE8 && op->op != SC_ALU_IMM8 &&
           op->op != SC_ONE_MEM8;
}

/* Source registers other than dst. Memory addresses are handled by
 * the operand check and passed to generated code separately. */
static unsigned scalar_sources(const X86ScalarInsn *op)
{
    if (op->op == SC_LEA) {
        return (1u << op->src) | (op->indexed ? 1u << op->index : 0);
    }
    if (op->op == SC_IMUL ||
        (!op->immediate && (op->op == SC_MOV ||
                            (op->op >= SC_ADD && op->op <= SC_XOR)))) {
        return 1u << op->src;
    }
    return 0;
}

/* Validate the exact end boundary before execution. All memory accesses
 * must use one expression with its original base and index. */
static QEMU_NOINLINE bool
scalar_prepare_short(X86ShortBlock *block, const uint8_t *code, bool code64,
                     unsigned capacity, uint64_t span, unsigned limit)
{
    unsigned offset = 0, count = 0, written = 0;

    block->length = 0;
    block->access = 0;
    block->first_live_flags = 0;
    unsigned max_count = limit ? limit : X86_SHORT_MAX_INSNS;
    while (offset < capacity && count < max_count) {
        X86ScalarInsn *op = &block->ops[count++];
        int size = x86_decode_scalar(code + offset, capacity - offset, code64, op);
        if (size <= 0) {
            return false;
        }
        unsigned access = scalar_memory_access(op);
        if (access) {
            unsigned inputs = (1u << op->src) |
                              (op->indexed ? 1u << op->index : 0);
            if ((written & inputs) ||
                (block->access &&
                 !scalar_same_operand(&block->ops[block->memory_index], op))) {
                return false;
            }
            block->memory_index = count - 1;
            block->access |= access;
        } else if (!scalar_register_op(op)) {
            return false;
        }
        if (scalar_writes_register(op)) {
            written |= 1u << op->dst;
        }
        /* Admitted register operations never consume an incoming flag
         * for their result. A full flags definition kills all earlier
         * definitions, including partial updates by INC and rotates. */
        if ((op->op >= SC_ADD && op->op <= SC_IMUL) ||
            op->op == SC_ALU_LOAD || op->op == SC_ALU_STORE ||
            (op->op >= SC_SHL && op->op <= SC_SAR &&
             (op->value & (op->wide ? 63 : 31)))) {
            block->first_live_flags = count - 1;
        }
        offset += size;
    }
    /* A page or cache boundary alone cannot end the run. */
    if (!count || (offset != span && count != limit)) {
        return false;
    }
    memcpy(block->bytes, code, offset);
    block->code64 = code64;
    block->count = count;
    block->length = offset;
#ifdef X86_SHORT_NATIVE
    block->entry = NULL;
    block->warmup = count > 1 ? X86_SHORT_COMPILE_AFTER : 0;
#endif
    return true;
}

static inline bool scalar_bytes_equal(const uint8_t *a, const uint8_t *b,
                                      unsigned length)
{
    /* Compare overlapping ends without loading beyond a page boundary. */
    if (length >= sizeof(uint64_t) && length <= 2 * sizeof(uint64_t)) {
        unsigned tail = length - sizeof(uint64_t);
        return ldq_he_p(a) == ldq_he_p(b) &&
               ldq_he_p(a + tail) == ldq_he_p(b + tail);
    }
    return !memcmp(a, b, length);
}

#ifdef X86_SHORT_NATIVE
/* Stop before the first live flag operation that cannot be emitted
 * exactly. Leave it and any following operations to scalar_execute. */
static QEMU_NOINLINE void scalar_compile_short(CPUState *cpu,
                                              X86ShortBlock *block)
{
    X86ShortPlan plan = { .cc = CC_OP_DYNAMIC };
    for (; plan.count < block->count; ++plan.count) {
        const X86ScalarInsn *op = &block->ops[plan.count];
        if (plan.count >= block->first_live_flags && op->op >= SC_ALU_LOAD) {
            if (plan.count != block->first_live_flags ||
                !(op->op == SC_ADD || op->op == SC_SUB || op->op == SC_OR ||
                  op->op == SC_AND || op->op == SC_XOR)) {
                break;
            }
            plan.cc = scalar_binary_cc(op->op, op->wide);
        }
        plan.used |= (1u << op->dst) | scalar_sources(op);
        if (scalar_writes_register(op)) {
            plan.written |= 1u << op->dst;
        }
    }
    if (plan.count > 1) {
        block->compiled = plan.count;
        block->entry = x86_compile_short(cpu, block, &plan);
    }
}

/* As for a translated block, the generated entry has no Clang type word. */
#if defined(__clang__)
__attribute__((no_sanitize("function")))
#endif
static inline void scalar_enter_short(X86ShortEntry entry, CPUX86State *env,
                                      void *resident)
{
    entry(env, resident);
}
#endif

/* Keep the interpreter off the path for a fully compiled block. The
 * same tail executes all instructions until a native entry is ready. */
static QEMU_NOINLINE target_ulong
scalar_short_tail(CPUX86State *env, const X86ShortBlock *block,
                  target_ulong until, unsigned i, void *resident)
{
    bool code64 = block->code64;

    for (; i < block->first_live_flags; ++i) {
        if (!scalar_execute(env, &block->ops[i], code64, &until,
                            SCALAR_DEAD_FLAGS, resident)) {
            g_assert_not_reached();
        }
    }
    for (; i < block->count; ++i) {
        if (!scalar_execute(env, &block->ops[i], code64, &until,
                            SCALAR_SHORT, resident)) {
            g_assert_not_reached();
        }
    }
    return until;
}

static QEMU_NOINLINE bool scalar_short(CPUState *cpu, const uint8_t *code,
                                       uint64_t pc, uint64_t until,
                                       unsigned limit, bool code64)
{
    CPUX86State *env = cpu->env_ptr;
    uint64_t span = until - pc;

    /* Fold page numbers and aligned offsets into the slot. Only an
     * exact byte match in the current code mode authorizes a hit. */
    uint32_t addr = pc;
    uint32_t key = addr ^ (addr >> X86_SHORT_CACHE_BITS) ^
                   (addr >> (TARGET_PAGE_BITS / 2)) ^
                   (addr >> TARGET_PAGE_BITS);
    X86ShortBlock *block =
        &X86_CPU(cpu)->short_blocks[key & (X86_SHORT_CACHE_SIZE - 1)];

    unsigned length = block->length;
    unsigned capacity = span;
    bool match = length == span;
    if (limit) {
        /* Explicit exits and instruction limits can change independently.
         * Stop at whichever is reached first, never just at the page end. */
        unsigned available = TARGET_PAGE_SIZE - (pc & ~TARGET_PAGE_MASK);
        uint64_t last = code64 ? UINT64_MAX : UINT32_MAX;
        capacity = MIN(MIN(available, X86_SHORT_MAX_BYTES), MIN(span, last - pc));
        match = length && length <= capacity && block->count <= limit &&
                (match || block->count == limit);
    }
    if (!match || block->code64 != code64 ||
        !scalar_bytes_equal(block->bytes, code, length)) {
        if (!limit && scalar_cached_loop(cpu, pc, until)) {
            return false;
        }
        if (!scalar_prepare_short(block, code, code64, capacity, span, limit)) {
            return false;
        }
        length = block->length;
    }
    until = pc + length;
    void *resident = NULL;
    if (block->access) {
        const X86ScalarInsn *mem = &block->ops[block->memory_index];
        unsigned width = scalar_memory_width(mem);
        target_ulong addr = scalar_address(env, mem, code64);
        if ((addr & ~TARGET_PAGE_MASK) > TARGET_PAGE_SIZE - width) {
            return false;
        }
        uintptr_t ptr = scalar_resident_ram(env, addr, block->access, true);
        /* Check host ranges so a writable alias cannot modify the bytes
         * of a later instruction in the decoded interval. */
        if (!ptr || ((block->access & X86_LOOP_WRITE) &&
                     (ptr - (uintptr_t)code < length ||
                      (uintptr_t)code - ptr < width))) {
            return false;
        }
        resident = (void *)ptr;
    }
    unsigned i = 0;
#ifdef X86_SHORT_NATIVE
    if (block->entry) {
        scalar_enter_short(block->entry, env, resident);
        i = block->compiled;
    } else if (block->warmup && !--block->warmup) {
        scalar_compile_short(cpu, block);
    }
#endif
    if (i < block->count) {
        until = scalar_short_tail(env, block, until, i, resident);
    }
    env->eip = until;
    if (limit) {
        cpu->uc->emu_counter = block->count;
    }
    return true;
}

/* Outside cpu_exec there is no exception target. Only exact, already
 * resident TLB hits are allowed. All misses, faults and retries use the
 * normal run loop, including instruction fetches spanning two pages. */
QEMU_ALIGNED(64) bool x86_resident_scalar(uc_engine *uc, uint64_t pc,
                                          uint64_t until, size_t count)
{
    bool step = count == 1;
    CPUState *cpu = uc->cpu;
    CPUX86State *env = cpu->env_ptr;
    bool code64 = (env->hflags & HF_CS64_MASK) != 0;
    unsigned available = TARGET_PAGE_SIZE - (pc & ~TARGET_PAGE_MASK);
    const X86ScalarInsn *insn;
    const uint8_t *code;
    target_ulong next;
    int size;

    if (!count && (until <= pc || until - pc > X86_SHORT_MAX_BYTES ||
                   until - pc > available || (!code64 && until > UINT32_MAX))) {
        return false;
    }
    bool flat = scalar_flat_memory(cpu, env);
    if (cpu->stopped || scalar_run_waits(cpu) || !scalar_cpu_mode(cpu, env) ||
        (!step && (!flat || count > X86_SHORT_MAX_INSNS))) {
        return false;
    }
    if (pc == until) {
        env->eip = pc;
        return true;
    }
    code = scalar_cached_code(env, pc, cpu_mmu_index(env, true), true);
    if (!code) {
        return false;
    }
    if (!step) {
        return scalar_short(cpu, code, pc, until, count, code64);
    }
    insn = scalar_decode_step(cpu, pc, code, available, code64,
                              &X86_CPU(cpu)->step_insn, &size);
    if (!insn || (unlikely(!flat) && !scalar_register_op(insn))) {
        return false;
    }
    next = pc + size;
    if (next < pc || (!code64 && next > UINT32_MAX)) {
        return false;
    }
    if (!scalar_execute(env, insn, code64, &next, SCALAR_STEP, NULL)) {
        return false;
    }
    env->eip = next;
    uc->emu_counter = 1;
    return true;
}

/* Direct chaining can reuse a TB across starts. Check the live execution
 * contract both at translation and before committing any iterations. */
static bool x86_loop_allowed(CPUX86State *env, const TranslationBlock *tb)
{
    CPUState *cpu = env_cpu(env);
    uc_engine *uc = cpu->uc;

    /* Data observers are represented in the exact read and write tags.
     * All other observers require the canonical block. */
    int data_hooks = uc->hooks_count[UC_HOOK_MEM_READ_IDX] +
                     uc->hooks_count[UC_HOOK_MEM_WRITE_IDX] +
                     uc->hooks_count[UC_HOOK_MEM_READ_AFTER_IDX] +
                     uc->hooks_count[UC_HOOK_MEM_WRITE_AFTER_IDX];
    uint32_t flags = tb_cflags(tb) & ~CF_CLUSTER_MASK;
    return flags == (uc->emu_count ? CF_UC_COUNT : 0) &&
           uc->nested_level == 1 && !uc->use_exits && !uc->count_hook &&
           uc->active_hook_entries == data_hooks && !uc->mapped_mmio_count &&
           !uc->snapshot_level && !uc->stop_request &&
           !cpu->interrupt_request && !cpu_loop_exit_requested(cpu) &&
           !((env->hflags ^ tb->flags) & HF_CS64_MASK) && scalar_mode(cpu, env);
}

static bool loop_sse2_enabled(const CPUX86State *env)
{
    return (env->features[FEAT_1_EDX] & CPUID_SSE2) &&
           (env->hflags & (HF_TS_MASK | HF_EM_MASK | HF_OSFXSR_MASK)) ==
               HF_OSFXSR_MASK;
}

/* Whether a loop that needs another window is left to its block for a while.
 * GOES_ON: because it has left the last one, TRIPS in front of its end. */
static bool scalar_loop_waits(X86LoopRecord *loop, bool goes_on, uint64_t trips)
{
    if (!goes_on) {
        loop->short_visits = 0;
        return false;
    }
    if (loop->trips - trips >= X86_LOOP_FEW_TRIPS) {
        loop->short_visits = 0;
        loop->last_waits = 0;
        return false;
    }
    if (++loop->short_visits < X86_LOOP_SHORT_VISITS && !loop->last_waits) {
        return false;
    }
    loop->last_waits = loop->last_waits
                           ? MIN(2 * loop->last_waits, X86_LOOP_WAIT_MOST)
                           : X86_LOOP_WAIT_FIRST;
    loop->waits = loop->last_waits;
    loop->short_visits = 0;
    loop->checked = 0; /* The next window does not follow this one. */
    return true;
}

/* Finds the window of the first access of a loop, and returns where that is in
 * the memory of the host, or zero if the block has to make this trip.
 *
 * Grow from the checked first address in both directions. Only guest
 * pages with consecutive host storage and the same fast permissions can
 * be combined. A watched page or an unfilled translation ends the range.
 * What is ahead comes first, and where the loop went the last time tells what
 * that is. A loop that goes on in the same direction has no use for the pages
 * behind it, but one that comes back, like an index into a ring, does. */
static QEMU_NOINLINE uintptr_t
scalar_loop_window(CPUX86State *env, const TranslationBlock *tb,
                   X86LoopRecord *loop, target_ulong addr, unsigned access)
{
    const uint64_t trips = X86_CPU(env_cpu(env))->loop_trips;
    const unsigned width = access >> X86_LOOP_WIDTH_SHIFT;
    const unsigned offset = addr & ~TARGET_PAGE_MASK;
    const target_ulong last =
        env->hflags & HF_CS64_MASK ? UINT64_MAX : UINT32_MAX;
    const unsigned cap = X86_LOOP_WINDOW_PAGES * TARGET_PAGE_SIZE;
    unsigned first = 0, end = TARGET_PAGE_SIZE;
    target_ulong start;
    unsigned bytes;
    uintptr_t host;
    bool goes_on, whole, down;
    int sides = 2;

    if (loop->tb != tb) {
        memset(loop, 0, sizeof(*loop));
        loop->tb = tb;
    }
    goes_on = loop->checked > loop->limit && trips < loop->trips;
    if (scalar_loop_waits(loop, goes_on, trips)) {
        return 0;
    }
    host = scalar_resident_ram(env, addr, access, false);
    if (!host && (access & X86_LOOP_WRITE)) {
        /* Translated code on the page leaves the rest of it to the loop. */
        host = scalar_code_page_ram(env, addr, access, &first, &end);
    }
    loop->trips = trips;
    if (!host || offset + width > end) {
        loop->checked = UINT64_MAX; /* as if it had left a window at once */
        return 0;
    }
    whole = !first && end == TARGET_PAGE_SIZE;
    if (goes_on) {
        down = addr < loop->start;
        sides = down == loop->down ? 1 : 2;
        loop->down = down;
    }
    start = (addr & TARGET_PAGE_MASK) + first;
    host -= offset - first;
    bytes = end - first;
    for (int side = 0; whole && side < sides; side++) {
        const bool below = side ? !loop->down : loop->down;

        while (bytes < cap) {
            if (below) {
                if (!start || host <= TARGET_PAGE_SIZE ||
                    scalar_resident_ram(env, start - TARGET_PAGE_SIZE, access,
                                        false) != host - TARGET_PAGE_SIZE) {
                    break;
                }
                start -= TARGET_PAGE_SIZE;
                host -= TARGET_PAGE_SIZE;
            } else if (start > last - bytes || host > UINTPTR_MAX - bytes ||
                       scalar_resident_ram(env, start + bytes, access, false) !=
                           host + bytes) {
                break;
            }
            bytes += TARGET_PAGE_SIZE;
        }
    }
    loop->start = start;
    loop->limit = bytes - width;
    loop->host = host;
    /* The next code that is translated on a page with code does not change
     * the TLB: what is free there has to be looked up each time. */
    loop->access = whole ? access : 0;
    loop->tlb_changes = env_tlb(env)->c.changes;
    return host;
}

/* Where the page of a loop that stays in one is in the memory of the host, for
 * an access at ADDR; or zero. */
static uintptr_t scalar_loop_page(CPUX86State *env, target_ulong addr,
                                  unsigned access)
{
    const unsigned width = access >> X86_LOOP_WIDTH_SHIFT;
    const unsigned offset = addr & ~TARGET_PAGE_MASK;
    uintptr_t ptr;

    if (offset > TARGET_PAGE_SIZE - width) {
        return 0;
    }
    ptr = scalar_resident_ram(env, addr, access, false);
    if (!ptr && (access & X86_LOOP_WRITE) && !(access & X86_LOOP_STACK)) {
        /* Translated code on the page leaves the rest of it to the loop. */
        unsigned first, end;

        ptr = scalar_code_page_ram(env, addr, access, &first, &end);
        if (ptr && offset + width > end) {
            return 0;
        }
    }
    if (ptr && (access & X86_LOOP_STACK)) {
        /* A leaf may reuse the CALL's return word only on a private stack.
         * Match the translation to its unaliased RAM allocation, with both
         * permissions and all stack slots on the same resident page. */
        uc_engine *uc = env->uc;
        MemoryRegion *mr = uc->memory_mapping(uc, addr);
        RAMBlock *ram = mr ? mr->ram_block : NULL;
        if (uc->active_hook_entries ||
            !(env->hflags & (HF_CS64_MASK | HF_SS32_MASK)) || !ram ||
            (ram->flags & RAM_PREALLOC) || ram->host_aliases ||
            ptr != (uintptr_t)ram->host + (addr - mr->addr)) {
            return 0;
        }
    }
    return ptr;
}

/* A direct RAM pointer is borrowed only until the first address outside
 * the validated range, a callback, or a return to TCG. */
uintptr_t x86_loop_enter(CPUX86State *env, const TranslationBlock *tb,
                         target_ulong addr, unsigned access)
{
    X86CPU *cpu = X86_CPU(env_cpu(env));
    unsigned width = access >> X86_LOOP_WIDTH_SHIFT;
    uintptr_t ptr = 1; /* for a loop that does not access memory */

    if (!x86_loop_allowed(env, tb) ||
        tb_covers_code(tb, env->uc->exits[0]) ||
        ((access & X86_LOOP_CMOV) &&
         !(env->features[FEAT_1_EDX] & CPUID_CMOV)) ||
        ((access & X86_LOOP_SSE2) && !loop_sse2_enabled(env))) {
        return 0;
    }
    if ((access & (X86_LOOP_INDEXED | X86_LOOP_TABLE)) == X86_LOOP_INDEXED) {
        X86LoopRecord *loop = &cpu->loops[x86_loop_record(tb)];

        /* A loop that is made over and over finds its window again. */
        if (likely(loop->tb == tb && loop->access == access &&
                   loop->tlb_changes == env_tlb(env)->c.changes &&
                   addr - loop->start <= loop->limit)) {
            loop->trips = cpu->loop_trips;
            ptr = loop->host;
        } else {
            ptr = scalar_loop_window(env, tb, loop, addr, access);
        }
    } else if (width) {
        ptr = scalar_loop_page(env, addr, access);
    }
    if (!ptr) {
        return 0;
    }
    /* The primary entry owns accounting. The optional table guard only
     * borrows a second checked page before that entry. */
    if ((tb_cflags(tb) & CF_UC_COUNT) && !(access & X86_LOOP_TABLE)) {
        /* Charge only whole iterations. Reserve one instruction and the
         * final iteration for the ordinary TB, including partial calls. */
        uc_engine *uc = env->uc;
        if (!tb->x86_loop_icount || uc->emu_counter >= uc->emu_count ||
            cpu->loop_trips <= 1) {
            return 0;
        }
        size_t left = uc->emu_count - uc->emu_counter;
        uint64_t allowed = MIN((left - 1) / tb->x86_loop_icount,
                               cpu->loop_trips - 1);
        if (!allowed) {
            return 0;
        }
        cpu->loop_trips = MIN(allowed, INT32_MAX);
    }
    if (access & X86_LOOP_KEEP_CARRY) {
        /* Even an unaligned RAM pointer needs all its bits. Keep carry
         * separate so a memory loop can preserve CF across DEC. */
        cpu->loop_carry = helper_cc_compute_c(env->cc_dst, env->cc_src,
                                              env->cc_src2, env->cc_op) & 1;
    }
    return ptr;
}

/* Check a single contiguous span before each iteration. Every address
 * must use the same entry registers and scale. Anchor the span at the
 * lowest displacement even when the first load is in the middle. */
static bool scalar_loop_span(X86ScalarLoop *loop, const X86ScalarInsn *op,
                             unsigned width, unsigned access)
{
    const X86ScalarInsn *mem = loop->memory;
    unsigned span = loop->access >> X86_LOOP_WIDTH_SHIFT;

    if ((loop->written & (1u << op->src)) ||
        (mem && !scalar_same_base(mem, op))) {
        return false;
    }
    if (!mem || (target_long)op->value < (target_long)mem->value) {
        target_ulong delta = mem ? mem->value - op->value : 0;
        if (delta > TARGET_PAGE_SIZE - span) {
            return false;
        }
        span = MAX(width, span + delta);
        loop->memory = op;
    } else {
        target_ulong delta = op->value - mem->value;
        if (delta > TARGET_PAGE_SIZE - width) {
            return false;
        }
        span = MAX(span, width + delta);
    }
    if (op->indexed) {
        if (loop->written & (1u << op->index)) {
            return false;
        }
        loop->used |= 1u << op->index;
        loop->access |= X86_LOOP_INDEXED;
    }
    loop->access &= (1u << X86_LOOP_WIDTH_SHIFT) - 1;
    loop->access |= (span << X86_LOOP_WIDTH_SHIFT) | access;
    return true;
}

static bool scalar_loop_memory(X86ScalarLoop *loop, const X86ScalarInsn *op)
{
    return scalar_loop_span(loop, op, scalar_memory_width(op),
                            scalar_memory_access(op));
}

/* Only linear loops with a final CMP can use an auxiliary table. Find
 * the last definition on this iteration, never infer a bound from the
 * current value in a guest register. */
static bool scalar_byte_index(const X86ScalarLoop *loop, unsigned i,
                              unsigned reg)
{
    while (i) {
        const X86ScalarInsn *op = &loop->ops[--i];
        if (op->op == SC_PACKED || !scalar_writes_register(op) ||
            op->dst != reg) {
            continue;
        }
        unsigned bits = op->wide ? 64 : 32;
        return op->op == SC_LOAD8 ||
               (op->op == SC_SHR && (op->value & (bits - 1)) >= bits - 8) ||
               ((op->op == SC_AND || op->op == SC_MOV) && op->immediate &&
                op->value <= UINT8_MAX);
    }
    return false;
}

/* A byte-bounded index can select any entry, including the last one.
 * Require the entire span, with all permissions, on one resident page.
 * The primary stream and table may alias: keep guest operation order. */
static bool scalar_loop_table(X86ScalarLoop *loop, unsigned i)
{
    const X86ScalarInsn *op = &loop->ops[i];
    unsigned span = (UINT8_MAX << op->scale) + scalar_memory_width(op);
    if (!loop->table_ops) {
        loop->table = *op;
        loop->table.indexed = false;
    }
    target_ulong off = op->value - loop->table.value;
    if (op->src != loop->table.src || off > TARGET_PAGE_SIZE - span) {
        return false;
    }
    span += off;
    if (span > (loop->table_access >> X86_LOOP_WIDTH_SHIFT)) {
        loop->table_access &= (1u << X86_LOOP_WIDTH_SHIFT) - 1;
        loop->table_access |= span << X86_LOOP_WIDTH_SHIFT;
    }
    loop->table_access |= X86_LOOP_TABLE | scalar_memory_access(op);
    loop->table_ops |= 1u << i;
    loop->used |= 1u << op->index;
    return true;
}

/* Two common orders for advancing an output cursor: store then
 * increment, or save a copy, increment and store through the copy.
 * The complete sequence must form a single optional arm. Reserve room
 * for every store, even if some branches skip it on this iteration. */
static bool scalar_loop_output(X86ScalarLoop *loop, unsigned i, bool code64)
{
    const X86ScalarInsn *store = &loop->ops[i];
    unsigned cursor = store->index;
    unsigned at;
    bool zext = false;

    if (i && loop->ops[i - 1].op == SC_JCC && i + 1 < loop->body &&
        (loop->joins & (1u << (i + 2)))) {
        at = i + 1;
    } else if (i >= 3 && loop->ops[i - 3].op == SC_JCC &&
               (loop->joins & (1u << (i + 1)))) {
        const X86ScalarInsn *copy = &loop->ops[i - 2];
        if (copy->op != SC_MOV || copy->immediate || copy->dst != cursor ||
            copy->src == cursor) {
            return false;
        }
        cursor = copy->src;
        zext = code64 && !copy->wide;
        at = i - 1;
    } else {
        return false;
    }
    const X86ScalarInsn *inc = &loop->ops[at];
    if (inc->dst != cursor || inc->wide != (code64 && !zext) ||
        !(inc->op == SC_INC ||
          (inc->op == SC_ADD && inc->immediate && inc->value == 1))) {
        return false;
    }
    unsigned width = scalar_memory_width(store);
    if (!loop->table_ops) {
        loop->table = *store;
        loop->table.index = cursor;
        loop->output_zext = zext;
        loop->table_access = X86_LOOP_TABLE | X86_LOOP_WRITE |
                             (width << X86_LOOP_WIDTH_SHIFT);
    } else {
        const X86ScalarInsn *out = &loop->table;
        if (out->src != store->src || out->index != cursor ||
            out->scale != store->scale || out->value != store->value ||
            scalar_memory_width(out) != width || loop->output_zext != zext) {
            return false;
        }
        loop->table_access += (1u << store->scale) << X86_LOOP_WIDTH_SHIFT;
    }
    loop->output_updates |= 1u << at;
    loop->table_ops |= 1u << i;
    return true;
}

/* The borrowed host pointer advances exactly once per store. No other
 * instruction may change its corresponding guest cursor. */
static bool scalar_output_consistent(const X86ScalarLoop *loop)
{
    for (unsigned i = 0; i < loop->body; ++i) {
        const X86ScalarInsn *op = &loop->ops[i];
        if (!(loop->output_updates & (1u << i)) && op->op != SC_JCC &&
            op->op != SC_PACKED && op->dst == loop->table.index &&
            scalar_writes_register(op)) {
            return false;
        }
    }
    return true;
}

/* DEC preserves carry. Track its last producer, including the zero-count
 * shift or rotation exception. No other flag is live across the loop latch. */
static bool scalar_writes_carry(const X86ScalarInsn *op)
{
    if (op->op >= SC_SHL && op->op <= SC_ROR) {
        return (op->value & (op->wide ? 63 : 31)) != 0;
    }
    return (op->op >= SC_ADD && op->op <= SC_IMUL) ||
           op->op == SC_ALU_LOAD || op->op == SC_ALU_STORE;
}

/* Only register forms of CMOVcc and legacy SSE2. Memory operands,
 * VEX/EVEX and instructions with other prefixes stay with TCG. */
static int decode_loop_op(const uint8_t *code, unsigned available, bool code64,
                          X86ScalarInsn *insn)
{
    static const uint8_t packed[256] = {
        [0xfc] = PACKED_PADDB, [0xfd] = PACKED_PADDW,
        [0xfe] = PACKED_PADDD, [0xd4] = PACKED_PADDQ,
        [0xf8] = PACKED_PSUBB, [0xf9] = PACKED_PSUBW,
        [0xfa] = PACKED_PSUBD, [0xfb] = PACKED_PSUBQ,
        [0xdb] = PACKED_PAND, [0xdf] = PACKED_PANDN,
        [0xeb] = PACKED_POR, [0xef] = PACKED_PXOR,
        [0xd5] = PACKED_PMULLW, [0x74] = PACKED_PCMPEQB,
        [0x75] = PACKED_PCMPEQW, [0x76] = PACKED_PCMPEQD,
        [0x64] = PACKED_PCMPGTB, [0x65] = PACKED_PCMPGTW,
        [0x66] = PACKED_PCMPGTD, [0xec] = PACKED_PADDSB,
        [0xed] = PACKED_PADDSW, [0xdc] = PACKED_PADDUB,
        [0xdd] = PACKED_PADDUW, [0xe8] = PACKED_PSUBSB,
        [0xe9] = PACKED_PSUBSW, [0xd8] = PACKED_PSUBUB,
        [0xd9] = PACKED_PSUBUW,
    };
    unsigned n = 1, rex = 0;

    if (!available || code[0] != 0x66) {
        unsigned start = available && code64 && (code[0] & 0xf0) == 0x40;
        if (available >= start + 3 && code[start] == 0x0f &&
            (code[start + 1] & 0xf0) == 0x40 && code[start + 2] >= 0xc0) {
            unsigned modrm = code[start + 2];
            rex = start ? code[0] : 0;
            *insn = (X86ScalarInsn){
                .op = SC_CMOV,
                .condition = code[start + 1] & X86_CONDITION_MASK,
                .wide = (rex & 8) != 0,
                .dst = ((modrm >> 3) & 7) | ((rex & 4) << 1),
                .src = (modrm & 7) | ((rex & 1) << 3),
            };
            return start + 3;
        }
        return decode_scalar(code, available, code64, insn, true);
    }
    if (code64 && n < available && (code[n] & 0xf0) == 0x40) {
        rex = code[n++];
    }
    if (available < n + 3 || code[n] != 0x0f || !packed[code[n + 1]] ||
        code[n + 2] < 0xc0) {
        return 0;
    }
    unsigned modrm = code[n + 2];
    *insn = (X86ScalarInsn){
        .op = SC_PACKED,
        .value = packed[code[n + 1]],
        .dst = ((modrm >> 3) & 7) | ((rex & 4) << 1),
        .src = (modrm & 7) | ((rex & 1) << 3),
    };
    return n + 3;
}

/* The memory operand whose ModR/M byte is at code[n]: a base with an
 * optional scaled index and displacement, which is what decode_scalar
 * takes. Returns the offset behind it, 0 for a form that stays with TCG
 * and -1 where the bytes run out. */
static int decode_loop_memory(const uint8_t *code, unsigned n,
                              unsigned available, unsigned rex,
                              X86ScalarInsn *insn)
{
    unsigned modrm, rm, bytes;

    if (n == available) {
        return -1;
    }
    modrm = code[n++];
    if (modrm >= 0xc0) {
        return 0;
    }
    rm = (modrm & 7) | ((rex & 1) << 3);
    if ((modrm & 7) == 4) {
        if (n == available) {
            return -1;
        }
        unsigned sib = code[n++];
        rm = (sib & 7) | ((rex & 1) << 3);
        insn->index = ((sib >> 3) & 7) | ((rex & 2) << 2);
        insn->indexed = insn->index != R_ESP;
        insn->scale = sib >> 6;
    }
    if (modrm < 0x40 && (rm & 7) == 5) {
        return 0;
    }
    insn->src = rm;
    bytes = modrm >= 0x80 ? 4 : modrm >= 0x40 ? 1 : 0;
    if (n + bytes > available) {
        return -1;
    }
    if (bytes) {
        insn->value = bytes == 1 ? (int8_t)code[n]
                                 : (int32_t)ldl_le_p(code + n);
    }
    return n + bytes;
}

/* Byte forms of MOV and of ADD, OR, AND, SUB and XOR, to a byte register
 * or to memory, from a byte register, a constant or memory, and of NOT,
 * NEG, INC and DEC and the shifts and rotates by a constant, of a byte
 * register or of memory. AH, CH, DH and BH stay with TCG, and so do ADC,
 * SBB, CMP, RCL and RCR. Returns as decode_scalar does. */
static int decode_loop_byte_op(const uint8_t *code, unsigned available,
                               bool code64, X86ScalarInsn *insn)
{
    unsigned n = 0, rex = 0, op, reg, rm;
    X86ScalarOp arithmetic;
    int end;

    if (available && code64 && (code[0] & 0xf0) == 0x40) {
        rex = code[n++];
    }
    if (n + 2 > available) {
        return 0;
    }
    op = code[n++];
    *insn = (X86ScalarInsn){ 0 };
    if (op < 0x38 && (op & 7) == 4) {
        /* op AL,imm8 */
        arithmetic = group1[op >> 3];
        if (arithmetic == SC_INVALID || arithmetic == SC_CMP) {
            return 0;
        }
        insn->op = SC_ALU8;
        insn->arithmetic = arithmetic;
        insn->dst = R_EAX;
        insn->immediate = true;
        insn->value = code[n];
        return n + 1;
    }
    if (op >= 0xb0 && op <= 0xb7) {
        /* MOV r8,imm8 */
        rm = (op & 7) | ((rex & 1) << 3);
        if (!rex && rm >= 4) {
            return 0;
        }
        insn->op = SC_ALU8;
        insn->arithmetic = SC_MOV;
        insn->dst = rm;
        insn->immediate = true;
        insn->value = code[n];
        return n + 1;
    }
    reg = ((code[n] >> 3) & 7) | ((rex & 4) << 1);
    rm = (code[n] & 7) | ((rex & 1) << 3);
    if (op == 0xc6) {
        /* MOV r/m8,imm8 */
        if (code[n] & 0x38) {
            return 0;
        }
        insn->arithmetic = SC_MOV;
        if (code[n] >= 0xc0) {
            if (!rex && rm >= 4) {
                return 0;
            }
            if (n + 2 > available) {
                return -1;
            }
            insn->op = SC_ALU8;
            insn->dst = rm;
            insn->immediate = true;
            insn->value = code[n + 1];
            return n + 2;
        }
        end = decode_loop_memory(code, n, available, rex, insn);
        if (end <= 0) {
            return end;
        }
        if ((unsigned)end == available) {
            return -1;
        }
        insn->op = SC_ALU_IMM8;
        insn->imm8 = code[end];
        return end + 1;
    }
    if (op == 0xf6 || op == 0xfe || op == 0xc0 || op == 0xd0) {
        const unsigned digit = (code[n] >> 3) & 7;
        const bool shift = op == 0xc0 || op == 0xd0;
        unsigned kind;

        /* The field these go in holds six bits. */
        QEMU_BUILD_BUG_ON(SC_NEG >= 64 || SC_ROR >= 64);
        if (shift) {
            kind = group2[digit];
        } else if (op == 0xf6) {
            kind = digit == 2 ? SC_NOT : digit == 3 ? SC_NEG : SC_INVALID;
        } else {
            kind = digit == 0 ? SC_INC : digit == 1 ? SC_DEC : SC_INVALID;
        }
        if (kind == SC_INVALID) {
            return 0;
        }
        insn->arithmetic = kind;
        if (code[n] >= 0xc0) {
            if (!rex && rm >= 4) {
                return 0;
            }
            insn->op = SC_ONE8;
            insn->dst = rm;
            end = n + 1;
        } else {
            end = decode_loop_memory(code, n, available, rex, insn);
            if (end <= 0) {
                return end;
            }
            insn->op = SC_ONE_MEM8;
        }
        if (shift) {
            unsigned count = 1;
            if (op == 0xc0) {
                if ((unsigned)end == available) {
                    return -1;
                }
                count = code[end++] & 31;
            }
            /* Up to seven the carry is the last bit that left the byte.
             * A count of zero writes no flag, and from eight on the
             * flags are not ones to take from the host. */
            if (count < 1 || count > 7) {
                return 0;
            }
            if (insn->op == SC_ONE8) {
                insn->value = count;
            } else {
                insn->imm8 = count;
            }
        }
        return end;
    }
    if (op == 0x80) {
        arithmetic = group1[(code[n] >> 3) & 7];
        if (arithmetic == SC_INVALID || arithmetic == SC_CMP) {
            return 0;
        }
        insn->arithmetic = arithmetic;
        if (code[n] >= 0xc0) {
            if (!rex && rm >= 4) {
                return 0;
            }
            if (n + 2 > available) {
                return -1;
            }
            insn->op = SC_ALU8;
            insn->dst = rm;
            insn->immediate = true;
            insn->value = code[n + 1];
            return n + 2;
        }
        end = decode_loop_memory(code, n, available, rex, insn);
        if (end <= 0) {
            return end;
        }
        if ((unsigned)end == available) {
            return -1;
        }
        insn->op = SC_ALU_IMM8;
        insn->imm8 = code[end];
        return end + 1;
    }
    if (op == 0x88 || op == 0x8a) {
        if (!rex && reg >= 4) {
            return 0;
        }
        if (code[n] >= 0xc0) {
            /* MOV r8,r8 in either encoding */
            if (!rex && rm >= 4) {
                return 0;
            }
            insn->op = SC_ALU8;
            insn->arithmetic = SC_MOV;
            insn->dst = op & 2 ? reg : rm;
            insn->src = op & 2 ? rm : reg;
            return n + 1;
        }
        insn->op = op == 0x88 ? SC_STORE8 : SC_LOAD8_LOW;
    } else if (op < 0x34 && (op & 5) == 0) {
        /* op r/m8,r8 and op r8,r/m8 */
        arithmetic = group1[op >> 3];
        if (arithmetic == SC_INVALID || arithmetic == SC_CMP ||
            (!rex && reg >= 4)) {
            return 0;
        }
        insn->arithmetic = arithmetic;
        if (code[n] >= 0xc0) {
            if (!rex && rm >= 4) {
                return 0;
            }
            insn->op = SC_ALU8;
            insn->dst = op & 2 ? reg : rm;
            insn->src = op & 2 ? rm : reg;
            return n + 1;
        }
        insn->op = op & 2 ? SC_ALU_LOAD8 : SC_ALU_STORE8;
    } else {
        return 0;
    }
    end = decode_loop_memory(code, n, available, rex, insn);
    if (end > 0) {
        insn->dst = reg;
    }
    return end;
}

/* A byte operation. */
static inline bool loop_byte_op(const X86ScalarInsn *op)
{
    return op->op >= SC_LOAD8_LOW && op->op <= SC_ONE8;
}

/* Whether one always writes the carry, as the host's instruction then
 * does: the arithmetic, NEG, and the shifts and rotates, whose count is
 * never zero. INC and DEC keep it, and NOT and MOV write no flag. */
static inline bool loop_byte_carry(const X86ScalarInsn *op)
{
    switch (op->op) {
    case SC_ALU_LOAD8:
    case SC_ALU_STORE8:
        return true;
    case SC_ALU_IMM8:
    case SC_ALU8:
        return op->arithmetic != SC_MOV;
    case SC_ONE_MEM8:
    case SC_ONE8:
        return op->arithmetic == SC_NEG ||
               (op->arithmetic >= SC_SHL && op->arithmetic <= SC_ROR);
    default:
        return false;
    }
}

static inline unsigned loop_byte_access(const X86ScalarInsn *op)
{
    switch (op->op) {
    case SC_LOAD8_LOW:
    case SC_ALU_LOAD8:
        return X86_LOOP_READ;
    case SC_STORE8:
        return X86_LOOP_WRITE;
    case SC_ALU_IMM8:
        return op->arithmetic == SC_MOV ? X86_LOOP_WRITE
                                        : X86_LOOP_READ | X86_LOOP_WRITE;
    case SC_ALU_STORE8:
    case SC_ONE_MEM8:
        return X86_LOOP_READ | X86_LOOP_WRITE;
    default:
        return 0;
    }
}

/* Register operations a loop body can hold beyond those the first pass
 * executes: the extensions, NOT, NEG, and the shifts and rotates by CL,
 * all with register operands. Everything else is decode_loop_op's. */
static int decode_loop_body_op(const uint8_t *code, unsigned available,
                               bool code64, X86ScalarInsn *insn)
{
    static const X86ScalarOp group3[8] = { [2] = SC_NOT, [3] = SC_NEG };
    static const X86ScalarOp by_cl[8] = {
        [0] = SC_ROL_CL, [1] = SC_ROR_CL, [4] = SC_SHL_CL, [5] = SC_SHR_CL,
        [7] = SC_SAR_CL,
    };
    unsigned n = 0, rex = 0;
    X86ScalarOp kind = SC_INVALID;

    if (available && code64 && (code[0] & 0xf0) == 0x40) {
        rex = code[n++];
    }
    if (n + 3 <= available && code[n] == 0x0f) {
        /* n is at the ModR/M byte behind a two-byte opcode */
        unsigned op = code[n + 1];
        n += 2;
        switch (op) {
        case 0xb6:
            kind = SC_MOVZX8;
            break;
        case 0xb7:
            kind = SC_MOVZX16;
            break;
        case 0xbe:
            kind = SC_MOVSX8;
            break;
        case 0xbf:
            kind = SC_MOVSX16;
            break;
        default:
            if ((op & 0xf0) == 0x90) {
                kind = SC_SETCC;
            }
            break;
        }
    } else if (n + 2 <= available) {
        unsigned op = code[n];
        n += 1;
        if (op == 0x63 && (rex & 8)) {
            kind = SC_MOVSXD;
        } else if (op == 0xf7 || op == 0xd3) {
            kind = (op == 0xf7 ? group3 : by_cl)[(code[n] >> 3) & 7];
        }
    }
    if (kind == SC_SETCC && code[n] >= 0xc0) {
        /* SETcc of a byte register other than AH to BH. */
        unsigned rm = (code[n] & 7) | ((rex & 1) << 3);
        if (rex || rm < 4) {
            *insn = (X86ScalarInsn){
                .op = SC_SETCC,
                .condition = code[n - 1] & X86_CONDITION_MASK,
                .dst = rm,
                .src = rm,
            };
            return n + 1;
        }
    } else if (kind != SC_INVALID && code[n] >= 0xc0) {
        unsigned modrm = code[n];
        unsigned reg = ((modrm >> 3) & 7) | ((rex & 4) << 1);
        unsigned rm = (modrm & 7) | ((rex & 1) << 3);
        bool byte_source = kind == SC_MOVZX8 || kind == SC_MOVSX8;

        /* Without a REX prefix the byte registers 4 to 7 are AH to BH. */
        if (!(byte_source && !rex && rm >= 4)) {
            *insn = (X86ScalarInsn){ .op = kind, .wide = (rex & 8) != 0 };
            if (kind <= SC_MOVSXD) {
                insn->dst = reg;
                insn->src = rm;
            } else {
                insn->dst = rm;
                insn->src = kind >= SC_SHL_CL ? R_ECX : rm;
            }
            return n + 1;
        }
    }
    int size = decode_loop_byte_op(code, available, code64, insn);
    return size ? size : decode_loop_op(code, available, code64, insn);
}

/* An operation decode_loop_body_op alone yields, that reads no flag. */
static inline bool loop_body_op(const X86ScalarInsn *op)
{
    return op->op >= SC_MOVZX8 && op->op <= SC_ROR_CL;
}

static bool scalar_loop_backedge(const X86ScalarInsn *op)
{
    if (op->op != SC_JCC) {
        return false;
    }
    switch (op->condition) {
    case X86_CONDITION_NE:
    case X86_CONDITION_B:
    case X86_CONDITION_A:
    case X86_CONDITION_L:
    case X86_CONDITION_G:
        return true;
    default:
        return false;
    }
}

static bool loop_comparison(const X86ScalarInsn *op)
{
    return op->op == SC_CMP ||
           ((op->op == SC_ALU_LOAD || op->op == SC_ALU_STORE) &&
            op->arithmetic == SC_CMP);
}

/* The operation a CMOV or SETcc at index i takes its flags from, or -1.
 * Between the two only operations may lie that leave the flags alone in
 * the guest and are one host instruction that does the same. The source
 * is one whose host instruction sets every flag a condition reads as the
 * guest's does: CMP, TEST and NEG, and ADD, SUB, AND, OR or XOR of two
 * registers. With a constant these can become INC, DEC, LEA or a zero
 * extension, and a constant copy XOR. A shift, a rotate or a multiplication
 * leaves flags undefined that the host's core types fill in differently. */
static int loop_flag_source(const X86ScalarLoop *loop, unsigned i)
{
    while (i) {
        const X86ScalarInsn *op = &loop->ops[--i];
        switch (op->op) {
        case SC_MOV:
            if (op->immediate) {
                return -1;
            }
            break;
        case SC_LEA:
        case SC_CMOV:
        case SC_SETCC:
        case SC_MOVZX8:
        case SC_MOVZX16:
        case SC_MOVSX8:
        case SC_MOVSX16:
        case SC_MOVSXD:
        case SC_NOT:
            break;
        case SC_CMP:
        case SC_TEST:
        case SC_NEG:
            return i;
        case SC_ADD:
        case SC_SUB:
        case SC_AND:
        case SC_OR:
        case SC_XOR:
            return op->immediate ? -1 : (int)i;
        default:
            return loop_comparison(op) ? (int)i : -1;
        }
    }
    return -1;
}

static bool loop_select_op(const X86ScalarInsn *op)
{
    return scalar_register_op(op) && op->op != SC_CMP &&
           op->op != SC_TEST && op->op != SC_TEST_BYTE;
}

/* A compiler can compare a temporary (base + next counter) against
 * the limit. Accept LEA with a displacement or LEA followed by ADD.
 * Keep the temporary live for guest reads and the final lazy flags.
 * Only the trip calculation uses limit - base in place of the limit. */
static bool scalar_loop_bias(X86ScalarLoop *loop, X86ScalarInsn *lea,
                             X86ScalarInsn *update)
{
    X86ScalarInsn *cmp = update + 1;
    if (lea->op != SC_LEA || !lea->indexed || lea->scale ||
        lea->wide != update->wide || lea->dst == update->dst ||
        lea->dst != cmp->dst ||
        (update->op == SC_ADD && !update->immediate)) {
        return false;
    }
    if (lea->src == update->dst) {
        lea->src = lea->index;
        lea->index = update->dst;
    }
    if (lea->index != update->dst) {
        return false;
    }
    target_ulong delta = lea->value;
    if (lea + 1 != update) {
        const X86ScalarInsn *add = lea + 1;
        if (add + 1 != update || add->op != SC_ADD || !add->immediate ||
            add->dst != lea->dst || add->wide != lea->wide) {
            return false;
        }
        delta += add->value;
    }
    if (delta != (update->op == SC_INC ? 1 : update->value)) {
        return false;
    }
    cmp->dst = update->dst;
    loop->bias = lea;
    return true;
}

/* A rotated loop ends in Jcc header / optional operations / JMP header.
 * Both paths must name exactly the same earlier latch. Decode it backwards
 * in layout only: read forward from that address to our entry, on this
 * executable page. Its fall-through keeps iterating. The ordinary TB
 * handles the last iteration and the actual exit target. */
static unsigned scalar_loop_rotated(X86ScalarLoop *loop, unsigned n,
                                    const uint8_t *code, unsigned available,
                                    bool code64)
{
    const X86ScalarInsn *branch = &loop->ops[n - 1];
    target_ulong before = -branch->value - loop->extent;
    if (!before || before > UINT8_MAX || before > TARGET_PAGE_SIZE - available ||
        !loop_comparison(branch - 1)) {
        return 0;
    }
    unsigned arm = n;
    for (;;) {
        if (n + 3 > X86_LOOP_MAX_INSNS || loop->extent >= available) {
            return 0;
        }
        X86ScalarInsn *op = &loop->ops[n];
        int size = decode_loop_op(code + loop->extent,
                                  available - loop->extent, code64, op);
        if (size <= 0 || op->op == SC_JCC) {
            return 0;
        }
        loop->extent += size;
        if (op->op == SC_JMP) {
            if (n == arm || op->value + loop->extent + before != 0) {
                return 0;
            }
            break;
        }
        ++n;
    }
    loop->before = before;
    loop->joins |= 1u << n;
    unsigned header = n;
    unsigned remaining = before;
    while (remaining && n < X86_LOOP_MAX_INSNS) {
        int size = decode_loop_op(code - remaining, remaining, code64,
                                  &loop->ops[n]);
        if (size <= 0) {
            return 0;
        }
        remaining -= size;
        ++n;
    }
    if (remaining || n < header + 3) {
        return 0;
    }
    X86ScalarInsn *update = &loop->ops[n - 3];
    X86ScalarInsn *exit = update + 2;
    if ((update->op != SC_ADD && update->op != SC_INC) ||
        update[1].op != SC_CMP || exit->op != SC_JCC ||
        exit->condition != X86_CONDITION_E ||
        (n > header + 3 &&
         !scalar_loop_bias(loop, &loop->ops[header], update))) {
        return 0;
    }
    /* Normalize JE exit / fall-through body to JNE body. */
    exit->condition = X86_CONDITION_NE;
    exit->value = -(target_ulong)loop->extent;
    return n;
}

/* Extend a forward Jcc to a same-page latch. A single register update
 * can use CMOV. For disjoint longer arms, require a local CMP at each
 * branch and record the exact instruction at which both paths rejoin.
 * Reject nested skips, mid-instruction targets and jumps past the latch. */
static unsigned scalar_loop_tail(X86ScalarLoop *loop, unsigned n,
                                 const uint8_t *code, unsigned available,
                                 bool code64)
{
    unsigned pending = n - 1;
    const X86ScalarInsn *branch = &loop->ops[pending];
    const X86ScalarInsn *test = branch - 1;

    if (branch->op != SC_JCC || !branch->value ||
        (!loop_comparison(test) && test->op != SC_TEST &&
         test->op != SC_TEST_BYTE)) {
        return n;
    }
    if (branch->value > available - loop->extent) {
        return branch->value + loop->extent == 0 ? n :
               scalar_loop_rotated(loop, n, code, available, code64);
    }
    unsigned target = loop->extent + branch->value;
    while (n < X86_LOOP_MAX_INSNS && loop->extent < available) {
        X86ScalarInsn *op = &loop->ops[n];
        int size = decode_loop_op(code + loop->extent,
                                  available - loop->extent, code64, op);
        if (size <= 0 || op->op == SC_JMP) {
            return 0;
        }
        loop->extent += size;
        ++n;
        if (pending) {
            if (op->op == SC_JCC || loop->extent > target) {
                return 0;
            }
            if (loop->extent == target) {
                if (!loop->joins && n == pending + 2 && loop_select_op(op) &&
                    (test->op == SC_CMP || test->op == SC_TEST ||
                     test->op == SC_TEST_BYTE)) {
                    loop->select = pending;
                } else if (loop_comparison(test)) {
                    loop->joins |= 1u << n;
                } else {
                    return 0;
                }
                pending = 0;
            }
        } else if (op->op == SC_JCC) {
            if (scalar_loop_backedge(op) && op->value + loop->extent == 0) {
                return n;
            }
            test = op - 1;
            if (loop->select || !loop_comparison(test) ||
                (loop->joins & (1u << (n - 1))) || !op->value) {
                return 0;
            }
            if (op->value > available - loop->extent) {
                return scalar_loop_rotated(loop, n, code, available, code64);
            }
            pending = n - 1;
            target = loop->extent + op->value;
        }
    }
    return 0;
}

/* The matching PUSH still writes the stack. Forward its source only if
 * the register has not been modified since that store. */
static void scalar_forward_pop(X86ScalarInsn *ops, unsigned n, bool code64)
{
    X86ScalarInsn *pop = &ops[n];
    unsigned changed = 0;

    while (n) {
        const X86ScalarInsn *prev = &ops[--n];
        if (prev->op == SC_PUSH && prev->value == pop->value) {
            /* A 32-bit self-copy still needs to clear high bits. Keep the
             * ordinary stack load in that case. */
            if ((code64 || pop->dst != prev->dst) &&
                !(changed & (1u << prev->dst))) {
                pop->op = SC_MOV;
                pop->src = prev->dst;
                pop->wide = code64;
            }
            return;
        }
        if (prev->op != SC_PUSH && scalar_writes_register(prev)) {
            changed |= 1u << prev->dst;
        }
    }
}

/* Extend one direct call to a straight-line leaf on the same page. The
 * return word is at depth one. Explicit pushes and pops may not cross it,
 * and no other memory or SP operands are admitted by the planner. */
static unsigned scalar_loop_call(X86ScalarLoop *loop, unsigned n,
                                 const uint8_t *code, unsigned available,
                                 bool code64, unsigned *span)
{
    unsigned slot = code64 ? 8 : 4;
    unsigned depth = slot, frame = slot;
    unsigned rel = ldl_le_p(code + loop->extent - 4);
    if (rel >= available - loop->extent) {
        return 0;
    }
    unsigned leaf = loop->extent + rel;
    unsigned offset = leaf;
    while (n < X86_LOOP_MAX_INSNS && offset < available) {
        X86ScalarInsn *op = &loop->ops[n];
        uint8_t byte = code[offset];
        if (byte == 0xc3) { /* near RET */
            if (depth != slot) {
                return 0;
            }
            *span = offset + 1;
            break;
        }
        if ((byte & 0xf0) == 0x50) {
            bool pop = byte & 8;
            if (pop && depth == slot) {
                return 0;
            }
            if (!pop) {
                depth += slot;
                frame = MAX(frame, depth);
            }
            *op = (X86ScalarInsn){
                .op = pop ? SC_POP : SC_PUSH, .dst = byte & 7, .value = depth,
            };
            if (pop) {
                scalar_forward_pop(loop->ops, n, code64);
                depth -= slot;
            }
            ++offset;
        } else {
            int size = decode_loop_op(code + offset, available - offset,
                                      code64, op);
            if (size <= 0) {
                return 0;
            }
            offset += size;
        }
        ++n;
    }
    if (!*span) {
        return 0;
    }
    loop->stack = (X86ScalarInsn){
        .src = R_ESP, .value = -(target_ulong)frame, .wide = code64,
    };
    loop->access = X86_LOOP_STACK | X86_LOOP_READ | X86_LOOP_WRITE |
                   (frame << X86_LOOP_WIDTH_SHIFT);
    /* The continuation must close the loop before reaching the leaf. */
    while (n < X86_LOOP_MAX_INSNS && loop->extent < leaf) {
        X86ScalarInsn *op = &loop->ops[n];
        int size = decode_loop_op(code + loop->extent, leaf - loop->extent,
                                  code64, op);
        if (size <= 0) {
            return 0;
        }
        loop->extent += size;
        ++n;
        if (scalar_loop_backedge(op)) {
            return n;
        }
    }
    return 0;
}

/* A JNE after CMP can count in bytes or groups of elements. Move a
 * positive power-of-two update up to the compare only when every intervening
 * operation is independent of it, except for an address we can rebase.
 * The compare kills all preceding flags. Do not cross a flag consumer. */
static bool scalar_loop_stride(X86ScalarLoop *loop, bool code64)
{
    X86ScalarInsn *limit = &loop->ops[loop->body];
    unsigned at = loop->body;
    X86ScalarInsn *update;

    while (at) {
        update = &loop->ops[--at];
        if ((update->op == SC_INC ||
             (update->op == SC_ADD && update->immediate)) &&
            (update->dst == limit->dst ||
             (!limit->immediate && update->dst == limit->src))) {
            break;
        }
    }
    if (!at || update->wide != limit->wide ||
        (loop->joins && at + 1 != loop->body)) {
        return false;
    }
    target_ulong stride = update->op == SC_INC ? 1 : update->value;
    if (!stride || stride > INT32_MAX || (stride & (stride - 1))) {
        return false;
    }
    unsigned reg = update->dst;
    for (unsigned i = at + 1; i < loop->body; ++i) {
        X86ScalarInsn *op = &loop->ops[i];
        if ((op->op != SC_TABLE_IMM && op->dst == reg) ||
            ((loop_body_op(op) ? 1u << op->src : scalar_sources(op)) &
             (1u << reg))) {
            return false;
        }
        if (scalar_memory_access(op)) {
            unsigned factor = (op->src == reg);
            if (op->indexed && op->index == reg) {
                factor += 1u << op->scale;
            }
            if (factor) {
                /* A dword update in long mode clears the high half.
                 * That wrap cannot be folded into a 64-bit address. */
                target_ulong disp = op->value + stride * factor;
                if (code64 != update->wide ||
                    disp != (target_ulong)(int32_t)disp) {
                    return false;
                }
                op->value = disp;
            }
        } else if (!scalar_register_op(op) && !loop_body_op(op)) {
            return false;
        }
    }
    if (reg != limit->dst) {
        loop->reversed = true;
        limit->src = limit->dst;
        limit->dst = reg;
    }
    X86ScalarInsn saved = *update;
    --loop->body;
    memmove(update, update + 1, (loop->body - at) * sizeof(*update));
    loop->ops[loop->body] = saved;
    loop->stride_shift = ctz32(stride);
    return true;
}

/* The flags of an INC or DEC on top of others: like those of one that knows C,
 * and has it in CC_SRC. */
void x86_settle_flags(CPUX86State *env)
{
    env->cc_src = helper_cc_compute_c(env->cc_dst, env->cc_src, env->cc_src2,
                                      env->cc_op);
    env->cc_dst = env->cc_inc;
    env->cc_op >>= X86_CC_OP_INC_SHIFT;
}

/* Decode exactly the register operations and terminal jump selected by
 * the regular translator. A direct jump may lead to a shared dispatcher. */
bool x86_plan_register_link(CPUState *cpu, const TranslationBlock *tb,
                            X86RegisterLink *link)
{
    CPUX86State *env = cpu->env_ptr;
    bool code64 = (tb->flags & HF_CS64_MASK) != 0;
    unsigned offset = 0;
    unsigned available = TARGET_PAGE_SIZE - (tb->pc & ~TARGET_PAGE_MASK);
    const uint8_t *code;

    if (tb->icount < 2 || !tb->size ||
        tb->icount - 1 > X86_LOOP_MAX_INSNS || tb->size > available ||
        tb->pc > (code64 ? UINT64_MAX : UINT32_MAX) - tb->size ||
        tb->cs_base || (tb_cflags(tb) & ~CF_CLUSTER_MASK) ||
        tb_covers_code(tb, cpu->uc->exits[0]) || !x86_loop_allowed(env, tb)) {
        return false;
    }
    code = scalar_cached_code(env, tb->pc, cpu_mmu_index(env, true), false);
    if (!code) {
        return false;
    }
    link->read = link->written = 0;
    link->save_flags = false;
    link->cc = CC_OP_DYNAMIC;
    link->count = tb->icount - 1;
    link->last_binary = link->count;
    link->input_cc = CC_OP_DYNAMIC;
    link->write_source = false;
    for (unsigned i = 0; i < link->count; ++i) {
        X86ScalarInsn *op = &link->ops[i];
        int size = decode_loop_op(code + offset, tb->size - offset, code64, op);
        if (size <= 0) {
            return false;
        }
        offset += size;
        unsigned input;
        switch (op->op) {
        case SC_MOV:
        case SC_LEA:
            input = scalar_sources(op);
            break;
        case SC_BSWAP:
            input = 1u << op->dst;
            break;
        case SC_ADD:
        case SC_SUB:
        case SC_XOR:
        case SC_OR:
        case SC_AND:
            link->cc = scalar_binary_cc(op->op, op->wide);
            link->last_binary = link->last_flags = i;
            input = (1u << op->dst) | scalar_sources(op);
            break;
        case SC_INC:
        case SC_DEC:
            link->cc = (op->op == SC_INC ? CC_OP_INCL : CC_OP_DECL) +
                       op->wide;
            link->last_flags = i;
            input = 1u << op->dst;
            break;
        case SC_CMOV:
            /* The host producer must immediately precede this consumer.
             * INC/DEC preserve guest carry, not the host's incoming CF. */
            if (!i || link->cc == CC_OP_DYNAMIC || link->last_flags != i - 1 ||
                link->cc == CC_OP_LOGICL || link->cc == CC_OP_LOGICQ ||
                !(env->features[FEAT_1_EDX] & CPUID_CMOV) ||
                (op->condition & ~1) == X86_CONDITION_B ||
                (op->condition | 1) == X86_CONDITION_A) {
                return false;
            }
            input = (1u << op->dst) | (1u << op->src);
            break;
        default:
            return false;
        }
        link->read |= input & ~link->written;
        link->written |= 1u << op->dst;
    }
    if (tb->x86_dispatch_reg) {
        X86ScalarInsn branch;
        unsigned left = tb->size - offset;
        if (x86_decode_scalar(code + offset, left, code64, &branch) != left ||
            !left || branch.op != SC_JMP) {
            return false;
        }
        link->dispatch_pc = tb->pc + tb->size + branch.value;
        if (!code64) {
            link->dispatch_pc = (uint32_t)link->dispatch_pc;
        }
        /* The exit guard must name the dispatcher the translator chose. */
        if (link->dispatch_pc != cpu->uc->tcg_ctx->x86_dispatch_pc) {
            return false;
        }
        link->target = tb->x86_dispatch_reg - 1;
    } else {
        unsigned rex = 0;
        if (code64 && offset < tb->size && (code[offset] & 0xf0) == 0x40) {
            rex = code[offset++];
        }
        if (offset + 2 != tb->size || code[offset] != 0xff ||
            (code[offset + 1] & 0xf8) != 0xe0) {
            return false;
        }
        link->target = (code[offset + 1] & 7) | ((rex & 1) << 3);
    }
    link->read |= (1u << link->target) & ~link->written;
    /* Specialize for a common incoming carry representation. The
     * emitter checks the actual tag before reusing CC_SRC. */
    if (link->cc != CC_OP_DYNAMIC) {
        if (link->last_binary != link->count) {
            X86ScalarOp kind = link->ops[link->last_binary].op;
            /* Either save the input of the final ADD/SUB, or just
             * its carry if a later INC/DEC produces the live flags. */
            link->write_source = link->last_binary != link->last_flags ||
                                 kind == SC_ADD || kind == SC_SUB;
        } else if (env->cc_op > X86_CC_OP_MASK) {
            link->input_cc = env->cc_op >> X86_CC_OP_INC_SHIFT;
        } else if (env->cc_op >= CC_OP_INCB && env->cc_op <= CC_OP_DECQ) {
            link->input_cc = env->cc_op;
        } else if (env->cc_op == CC_OP_ADDL || env->cc_op == CC_OP_ADDQ ||
                   env->cc_op == CC_OP_SUBL || env->cc_op == CC_OP_SUBQ ||
                   env->cc_op == CC_OP_CMPL || env->cc_op == CC_OP_CMPQ ||
                   env->cc_op == CC_OP_LOGICL || env->cc_op == CC_OP_LOGICQ) {
            link->input_cc = env->cc_op;
            link->write_source = true;
        } else {
            link->input_cc = link->cc;
        }
        /* Later writes can replace the result without changing flags. */
        for (unsigned i = link->last_flags + 1; i < link->count; ++i) {
            if (link->ops[i].dst == link->ops[link->last_flags].dst) {
                link->save_flags = true;
                break;
            }
        }
    }
    return true;
}

static inline bool scalar_countdown_clear(const X86ScalarInsn *op)
{
    return (op->op == SC_SUB || op->op == SC_XOR) && !op->immediate &&
           op->dst == op->src;
}

/* Dword writes zero-extend even for a net zero change. Retain the
 * write mask and reject destinations that change width. */
static bool scalar_countdown_regs(X86CountdownRegs *regs,
                                  const X86ScalarInsn *ops, unsigned n,
                                  const X86ScalarInsn *counter)
{
    unsigned updated = 0, changing;

    for (unsigned i = 0; i < n; ++i) {
        const X86ScalarInsn *op = &ops[i];
        unsigned mask;
        bool clear = scalar_countdown_clear(op);

        /* Some other operations use dst for a constant. Check the
         * operation before using dst as a register number. */
        if (op->op != SC_INC && op->op != SC_DEC && op->op != SC_LEA &&
            op->op != SC_ADD && op->op != SC_SUB && !clear) {
            return false;
        }
        mask = 1u << op->dst;
        /* Only a CMP latch includes the counter update itself. */
        if ((op != counter && op->dst == counter->dst) ||
            ((regs->written & mask) && !!(regs->wide & mask) != op->wide)) {
            return false;
        }
        if (op->op == SC_LEA && (op->indexed || op->dst != op->src)) {
            return false;
        }
        if (clear) {
            /* A cleared destination can have other clears, but no
             * additions, doublings or other writes in this run. */
            if ((regs->written & mask) && !(regs->cleared & mask)) {
                return false;
            }
            regs->cleared |= mask;
        } else if (regs->cleared & mask) {
            return false;
        } else if (op->op == SC_ADD && !op->immediate && op->dst == op->src) {
            /* Any other use of this value needs the intermediate sums. */
            if (regs->doubled != op->dst &&
                (regs->doubled >= 0 || (regs->written & mask))) {
                return false;
            }
            regs->doubled = op->dst;
        } else if (op->dst == regs->doubled) {
            return false;
        } else if ((op->op == SC_ADD || op->op == SC_SUB) && !op->immediate) {
            int prev = regs->source[op->dst];

            if (prev >= 0 && prev != op->src) {
                return false;
            }
            regs->source[op->dst] = op->src;
            regs->inputs |= 1u << op->src;
            if (op->wide) {
                regs->wide_inputs |= 1u << op->src;
            }
        }
        if ((updated & mask) || (op->op != SC_INC && op->op != SC_DEC)) {
            regs->nonunit |= mask;
        }
        updated |= mask;
        regs->written |= mask;
        if (op->wide) {
            regs->wide |= mask;
        }
    }
    if ((regs->inputs & regs->cleared) ||
        (regs->doubled >= 0 && (regs->inputs & (1u << regs->doubled)))) {
        return false;
    }

    /* The backend has room for one sum of a changing source. That
     * source must itself advance independently of all registers. */
    changing = regs->inputs & (regs->written | (1u << counter->dst));
    regs->progression = -1;
    regs->check_range = false;
    if (!changing) {
        return true;
    }
    regs->progression = ctz32(changing);
    if ((changing & (changing - 1)) || regs->source[regs->progression] >= 0) {
        return false;
    }
    if (regs->wide_inputs & changing) {
        if (regs->progression == counter->dst && !(regs->written & changing)) {
            return counter->wide;
        }
        if (!(regs->wide & changing)) {
            /* Prove at entry that no dword update truncates the source
             * of a wide read. Only unit steps have a range guard. */
            if (regs->nonunit & changing) {
                return false;
            }
            regs->check_range = true;
        }
    }
    return true;
}

static void scalar_accumulate(X86CountdownRun *run,
                              const X86ScalarInsn *ops, unsigned n)
{
    const X86ScalarInsn *counter = &run->counter;

    for (unsigned i = 0; i < n; ++i) {
        const X86ScalarInsn *op = &ops[i];
        target_ulong change =
            op->op == SC_INC || op->op == SC_DEC ? 1 : op->value;
        bool clear = scalar_countdown_clear(op);
        bool carry = clear || op->op == SC_ADD || op->op == SC_SUB;

        if (clear) {
            change = 0;
        } else if (carry && !op->immediate) {
            run->factor[op->dst] += op->op == SC_ADD ? 1 : -1;
            /* Include source advances since the start of this pass. */
            change = op->src == counter->dst ? -(target_ulong)run->steps
                                             : run->delta[op->src];
        }
        if (op->op == SC_DEC || op->op == SC_SUB) {
            change = -change;
        }
        if (carry) {
            run->carry = *op;
            run->carry_step = run->steps;
            run->after_carry = 0;
            run->after_source = 0;
        } else if (op->dst == run->carry.dst) {
            run->after_carry += change;
        } else if (op->dst == run->carry.src) {
            run->after_source += change;
        }
        run->delta[op->dst] += change;
    }
}

static void scalar_begin_sum(X86CountdownRun *run,
                             const X86ScalarInsn *counter)
{
    *run = (X86CountdownRun){ .counter = *counter,
                              .regs = { .doubled = -1 } };
    memset(run->regs.source, -1, sizeof(run->regs.source));
}

/* The normalized increment is the last update before a CMP. Include
 * it in the sum, so a read of the counter sees its value at entry to
 * each iteration. The comparison supersedes every arithmetic flag. */
static void scalar_plan_countup(X86ScalarLoop *loop)
{
    unsigned n = loop->body + 1;
    const X86ScalarInsn *counter = &loop->ops[loop->body];
    X86CountdownRun *run = &loop->run;

    scalar_begin_sum(run, counter);
    if (!scalar_countdown_regs(&run->regs, loop->ops, n, counter)) {
        return;
    }
    scalar_accumulate(run, loop->ops, n);
    run->steps = 1;
    run->insns = loop->icount;
}

/* All latches must test the same counter. The caller checks that the
 * live counter covers a whole pass before applying the combined updates. */
static bool scalar_countdown_step(X86CountdownRun *run,
                                  const X86ScalarInsn *ops, unsigned n)
{
    const X86ScalarInsn *counter = &run->counter;
    const X86ScalarInsn *latch = &ops[n - 2];
    X86CountdownRegs regs = run->regs;

    if (ops[n - 1].op != SC_JCC || ops[n - 1].condition != X86_CONDITION_NE ||
        latch->op != counter->op || latch->dst != counter->dst ||
        latch->wide != counter->wide ||
        (latch->op == SC_SUB && (!latch->immediate || latch->value != 1)) ||
        !scalar_countdown_regs(&regs, ops, n - 2, counter)) {
        return false;
    }
    run->regs = regs;
    scalar_accumulate(run, ops, n - 2);
    ++run->steps;
    run->insns += n;
    return true;
}

/* Follow only strictly increasing taken targets within the current code
 * page. Stop before any unrecognized successor. The last JNE selects a
 * real guest PC, which can also be the start of the run. */
static bool scalar_countdown_run(X86ScalarLoop *loop, unsigned n,
                                 const uint8_t *code, unsigned available,
                                 bool code64, target_ulong pc)
{
    X86CountdownRun *run = &loop->run;
    X86ScalarInsn *ops = loop->ops;
    unsigned offset = loop->extent;
    target_ulong limit = code64 ? UINT64_MAX : UINT32_MAX;

    if (pc > limit - available) {
        return false;
    }
    scalar_begin_sum(run, &ops[n - 2]);
    while (n >= 2 && n <= TCG_MAX_INSNS - run->insns &&
           scalar_countdown_step(run, ops, n)) {
        target_ulong disp = ops[n - 1].value;
        loop->extent = offset;
        run->next = (pc + offset + disp) & limit;
        if (disp >= available - offset) {
            break;
        }
        offset += disp;
        n = 0;
        while (offset < available && n < X86_LOOP_MAX_INSNS) {
            int size = decode_loop_op(code + offset, available - offset,
                                      code64, &ops[n]);
            if (size <= 0) {
                n = 0;
                break;
            }
            offset += size;
            if (ops[n++].op == SC_JCC) {
                break;
            }
        }
    }
    return run->steps > 1 || (run->steps && run->next == pc);
}

/* Whether a body operation writes an arithmetic flag. */
static bool loop_writes_flags(const X86ScalarInsn *op)
{
    switch (op->op) {
    case SC_MOV:
    case SC_LEA:
    case SC_BSWAP:
    case SC_LOAD8:
    case SC_LOAD16:
    case SC_LOAD:
    case SC_STORE:
    case SC_CMOV:
    case SC_SETCC:
    case SC_MOVZX8:
    case SC_MOVZX16:
    case SC_MOVSX8:
    case SC_MOVSX16:
    case SC_MOVSXD:
    case SC_NOT:
    case SC_PACKED:
    case SC_LOAD8_LOW:
    case SC_STORE8:
        return false;
    case SC_ALU_IMM8:
    case SC_ALU8:
        return op->arithmetic != SC_MOV;
    case SC_ONE_MEM8:
    case SC_ONE8:
        return op->arithmetic != SC_NOT;
    case SC_SHL:
    case SC_SHR:
    case SC_SAR:
    case SC_ROL:
    case SC_ROR:
        return (op->value & (op->wide ? 63 : 31)) != 0;
    default:
        return true;
    }
}

/* The LOOP instruction writes no flag, so behind a trip the flags are
 * those of the body: of its last operation that writes any, together
 * with the carry where that operation keeps it. They have to be at hand
 * wherever the host loop is left. That is so for a body that writes no
 * flag, and for one whose last such operation is INC or DEC of a
 * register, ADD or SUB of a register and a constant, or AND, OR or XOR
 * of a register, with the register as that operation left it. Returns
 * false for any other body, which stays with the translator. */
static bool loop_flagless_flags(X86ScalarLoop *loop)
{
    const X86ScalarInsn *from;
    int last = -1;

    for (unsigned i = 0; i < loop->body; ++i) {
        if (loop_writes_flags(&loop->ops[i])) {
            last = i;
        }
    }
    loop->flags_from = last;
    if (last < 0) {
        return true;
    }
    from = &loop->ops[last];
    switch (from->op) {
    case SC_INC:
    case SC_DEC:
    case SC_AND:
    case SC_OR:
    case SC_XOR:
        break;
    case SC_ADD:
    case SC_SUB:
        if (!from->immediate) {
            return false;
        }
        break;
    default:
        return false;
    }
    for (unsigned i = last + 1; i < loop->body; ++i) {
        const X86ScalarInsn *op = &loop->ops[i];
        /* Of what can follow, only these have no register in dst. */
        if (op->op != SC_STORE8 && op->op != SC_PACKED &&
            scalar_writes_register(op) && op->dst == from->dst) {
            return false;
        }
    }
    return true;
}

/* Recognize a complete, single-page counter loop. The canonical TB
 * remains the fallback for every rejected entry. */
bool x86_plan_loop(CPUState *cpu, const TranslationBlock *tb,
                   const X86CodePart *part, X86ScalarLoop *loop)
{
    CPUX86State *env = cpu->env_ptr;
    bool code64 = (tb->flags & HF_CS64_MASK) != 0;
    const target_ulong pc = part->pc;
    const unsigned size = part->size;
    unsigned n = part->insns, offset = 0, span = 0;
    unsigned available = TARGET_PAGE_SIZE - (pc & ~TARGET_PAGE_MASK);
    bool call = false, flagless = false;
    const uint8_t *code;
    X86ScalarInsn *counter, *branch;

    if (!n || (n == 1 && size != 5) || n > X86_LOOP_MAX_INSNS || !size ||
        tb->cs_base || size > available ||
        pc > (code64 ? UINT64_MAX : UINT32_MAX) - size ||
        cpu->uc->exits[0] - pc < size || !x86_loop_allowed(env, tb)) {
        return false;
    }
    code = scalar_cached_code(env, pc, cpu_mmu_index(env, true), false);
    if (!code) {
        return false;
    }
    for (unsigned i = 0; i < n; ++i) {
        if (i + 1 == n && size - offset == 5 && code[offset] == 0xe8) {
            call = true;
            n = i;
            offset = size;
            break;
        }
        if (i + 1 == n && i && n < X86_LOOP_MAX_INSNS &&
            size - offset == 2 && code[offset] == 0xe2) {
            /* LOOP: the count register goes down by one with no flag
             * written, and the branch is taken until it is zero. The
             * instruction becomes a decrement and a branch here, and the
             * flags behind it are seen to below. */
            loop->ops[i] = (X86ScalarInsn){
                .op = SC_DEC, .dst = R_ECX, .wide = code64,
            };
            loop->ops[i + 1] = (X86ScalarInsn){
                .op = SC_JCC, .condition = X86_CONDITION_NE,
                .value = (target_long)(int8_t)code[offset + 1],
            };
            flagless = true;
            n = i + 2;
            offset = size;
            break;
        }
        int length = decode_loop_body_op(code + offset, size - offset, code64,
                                         &loop->ops[i]);
        if (length <= 0) {
            return false;
        }
        offset += length;
    }
    if (offset != size) {
        return false;
    }
    loop->extent = offset;
    loop->before = 0;
    loop->run.steps = 0;
    loop->limit = NULL;
    loop->bias = NULL;
    loop->select = 0;
    loop->joins = 0;
    loop->access = 0;
    if (call) {
        if (cpu->uc->active_hook_entries) {
            return false;
        }
        n = scalar_loop_call(loop, n, code, available, code64, &span);
    } else if (!flagless && n >= 2) {
        const X86ScalarInsn *last = &loop->ops[n - 1];
        if (!(tb_cflags(tb) & CF_UC_COUNT) && !cpu->uc->active_hook_entries &&
            last->op == SC_JCC && last->condition == X86_CONDITION_NE &&
            (last->value < available - offset || last->value + offset == 0) &&
            (loop->ops[n - 2].op == SC_DEC || loop->ops[n - 2].op == SC_SUB)) {
            bool self = last->value + offset == 0;
            if (scalar_countdown_run(loop, n, code, available, code64, pc)) {
                return true;
            }
            /* Following a forward branch reused the instruction buffer.
             * A rejected self-loop is intact for the general planner. */
            if (!self) {
                return false;
            }
        }
        n = scalar_loop_tail(loop, n, code, available, code64);
    }
    if (n < 3) {
        return false;
    }
    branch = &loop->ops[n - 1];
    if (!scalar_loop_backedge(branch) || branch->value + loop->extent != 0) {
        return false;
    }
    /* Invalidation and live stop checks include the entire callee while
     * the public TB size and instruction count still end at the CALL. */
    loop->extent = MAX(span, loop->extent);
    if (pc > (code64 ? UINT64_MAX : UINT32_MAX) - loop->extent) {
        return false;
    }
    /* Each decoded operation costs one instruction. A balanced leaf
     * also executes the CALL and RET omitted from the operation array. */
    loop->icount = n + (call ? 2 : 0) - flagless;
    loop->body = n - 2;
    loop->condition = branch->condition;
    loop->reversed = false;
    loop->stride_shift = 0;
    counter = &loop->ops[loop->body];
    if (counter->op == SC_CMP && loop->body > 1) {
        /* Normalize CMP limit,counter + JA/JG to counter < limit.
         * Keep the original operand order for restoring lazy flags. */
        if (loop->condition == X86_CONDITION_A ||
            loop->condition == X86_CONDITION_G) {
            if (counter->immediate) {
                return false;
            }
            loop->reversed = true;
            uint8_t reg = counter->dst;
            counter->dst = counter->src;
            counter->src = reg;
            loop->condition = loop->condition == X86_CONDITION_A ?
                              X86_CONDITION_B : X86_CONDITION_L;
        }
        loop->limit = counter;
        if (loop->condition == X86_CONDITION_NE && !loop->select && !call) {
            if (!scalar_loop_stride(loop, code64)) {
                return false;
            }
            counter = &loop->ops[loop->body];
        } else {
            counter = &loop->ops[--loop->body];
            if (counter->dst != loop->limit->dst ||
                counter->wide != loop->limit->wide ||
                !(counter->op == SC_INC ||
                  (counter->op == SC_ADD && counter->immediate &&
                   counter->value == 1))) {
                return false;
            }
        }
    } else {
        bool sub = counter->op == SC_SUB && counter->immediate &&
                   counter->value == 1;
        /* JA consumes CF, which DEC preserves from the loop body. */
        if ((!sub && counter->op != SC_DEC) ||
            !(loop->condition == X86_CONDITION_NE ||
              loop->condition == X86_CONDITION_G ||
              (sub && loop->condition == X86_CONDITION_A))) {
            return false;
        }
    }
    if (loop->select && loop->select + 1 >= loop->body) {
        return false;
    }
    /* A branch must never skip the counter update or the final CMP.
     * Variable instruction costs stay with the counted translator. */
    if (loop->joins && (!loop->limit || loop->select || call ||
                        (tb_cflags(tb) & CF_UC_COUNT) ||
                        (loop->joins >> (loop->body + 1)))) {
        return false;
    }

    loop->used = 0;
    loop->written = 0;
    loop->vectors = 0;
    loop->vector_writes = 0;
    loop->carry = -1;
    loop->count_cl = false;
    loop->carry_kept = 0;
    loop->flag_sources = 0;
    loop->flagless = flagless;
    loop->flags_from = -1;
    loop->memory = call ? &loop->stack : NULL;
    loop->table_ops = 0;
    loop->table_access = 0;
    loop->output_updates = 0;
    loop->output_zext = false;
    for (unsigned i = 0; i < loop->body; ++i) {
        X86ScalarInsn *op = &loop->ops[i];
        if ((loop->select && i == loop->select) ||
            (loop->joins && op->op == SC_JCC)) {
            continue;
        }
        if (op->op == SC_ADC || op->op == SC_SBB) {
            /* No other incoming edge may bypass the carry definition. */
            if (!loop->limit || loop->select || call || !i ||
                !loop_comparison(op - 1) ||
                (loop->joins & (1u << i))) {
                return false;
            }
            loop->used |= 1u << op->dst;
            loop->written |= 1u << op->dst;
            continue;
        }
        if (op->op == SC_CMOV || op->op == SC_SETCC) {
            /* Use the host's flags directly. The latch writes the flags
             * anew, and what a DEC keeps of them is the carry, which is
             * saved behind its last writer as in any other body. */
            int source = loop_flag_source(loop, i);
            if (loop->select || loop->joins || call || source < 0 ||
                (op->op == SC_CMOV &&
                 !(env->features[FEAT_1_EDX] & CPUID_CMOV))) {
                return false;
            }
            loop->flag_sources |= 1u << source;
            loop->used |= (1u << op->dst) | (1u << op->src);
            loop->written |= 1u << op->dst;
            if (op->op == SC_CMOV) {
                loop->access |= X86_LOOP_CMOV;
            }
            continue;
        }
        if (op->op == SC_PACKED) {
            loop->vectors |= (1u << op->dst) | (1u << op->src);
            loop->vector_writes |= 1u << op->dst;
            loop->access |= X86_LOOP_SSE2;
            continue;
        }
        if (op->op == SC_PUSH || op->op == SC_POP) {
            loop->used |= 1u << op->dst;
            if (op->op == SC_POP) {
                loop->written |= 1u << op->dst;
            }
            continue;
        }
        if (loop_byte_op(op)) {
            unsigned access = loop_byte_access(op);
            if (call || loop->select || loop->joins ||
                (access && !scalar_loop_span(loop, op, 1, access))) {
                return false;
            }
            if (op->op != SC_ALU_IMM8 && op->op != SC_ONE_MEM8) {
                /* The others name a byte register in dst. */
                loop->used |= 1u << op->dst;
                if (op->op == SC_ALU8 && !op->immediate) {
                    loop->used |= 1u << op->src;
                }
                if (op->op != SC_STORE8 && op->op != SC_ALU_STORE8) {
                    loop->written |= 1u << op->dst;
                }
            }
            if (loop_byte_carry(op)) {
                /* The host's byte instruction sets CF as the guest's. */
                loop->carry = i;
            }
            continue;
        }
        if (loop_body_op(op)) {
            /* None of these is a leaf's operation, and a conditional
             * region keeps to what it had. */
            if (call || loop->select || loop->joins) {
                return false;
            }
            loop->used |= (1u << op->dst) | (1u << op->src);
            loop->written |= 1u << op->dst;
            if (op->op >= SC_SHL_CL) {
                loop->count_cl = true;
                loop->carry_kept |= 1u << i;
            } else if (op->op == SC_NEG) {
                /* CF is set unless the operand was zero, on the host
                 * as in the guest. */
                loop->carry = i;
            }
            continue;
        }
        if (scalar_memory_access(op)) {
            if (call) {
                return false;
            }
            if (loop->joins && loop->memory && op->op == SC_STORE &&
                op->indexed && !scalar_same_base(loop->memory, op)) {
                if (!scalar_loop_output(loop, i, code64)) {
                    return false;
                }
            } else if (loop->limit && !loop->select && !loop->joins &&
                       op->indexed && scalar_byte_index(loop, i, op->index)) {
                if (!scalar_loop_table(loop, i)) {
                    return false;
                }
                if (op->op == SC_TABLE_IMM) {
                    continue;
                }
            } else if (op->op == SC_TABLE_IMM ||
                       !scalar_loop_memory(loop, op)) {
                return false;
            }
        } else if (!scalar_register_op(op)) {
            return false;
        }
        loop->used |= (1u << op->dst) | scalar_sources(op);
        if (scalar_writes_register(op)) {
            loop->written |= 1u << op->dst;
        }
        if (scalar_writes_carry(op)) {
            loop->carry = i;
        }
    }
    /* Only linear iterations have a constant instruction cost. A failed
     * RAM window check spills before any operation of the next iteration. */
    if ((tb_cflags(tb) & CF_UC_COUNT) && loop->select) {
        return false;
    }
    if (flagless && !loop_flagless_flags(loop)) {
        return false;
    }
    /* A shift or rotate by CL writes the carry unless its count is zero.
     * In front of a DEC, which keeps the carry, each one behind the last
     * instruction that always writes it passes the saved carry on: the
     * host instruction gets it as its carry in and gives its own back. */
    if (counter->op != SC_DEC) {
        loop->carry_kept = 0;
    } else if (loop->carry >= 0) {
        loop->carry_kept &= ~((2u << loop->carry) - 1);
    }
    /* A conditional result must not supply the carry for DEC. */
    if ((loop->written & (1u << counter->dst)) ||
        (loop->vectors && !loop_sse2_enabled(env)) ||
        (counter->op == SC_DEC && loop->select &&
         loop->carry <= (int)loop->select + 1)) {
        return false;
    }
    if (counter->op == SC_DEC && loop->carry < 0) {
        loop->access |= X86_LOOP_KEEP_CARRY;
    }
    loop->written |= 1u << counter->dst;
    if (loop->table_ops && (loop->written & (1u << loop->table.src))) {
        return false;
    }
    if (loop->output_updates && !scalar_output_consistent(loop)) {
        return false;
    }
    if (loop->memory && (loop->written & (1u << loop->memory->src))) {
        /* A changing base without a SIB index is itself the variable
         * component. Keep the original counter if it forms the address. */
        if (loop->memory->indexed) {
            return false;
        }
        loop->access |= X86_LOOP_INDEXED;
        loop->used |= 1u << loop->memory->src;
    }
    loop->reads_counter = loop->limit || (loop->used & (1u << counter->dst));
    loop->used |= 1u << counter->dst;
    if (call && (loop->used & (1u << R_ESP))) {
        return false;
    }
    if (loop->bias && (loop->written & (1u << loop->bias->src))) {
        return false;
    }
    if (loop->limit && !loop->limit->immediate &&
        (loop->written & (1u << loop->limit->src))) {
        return false;
    }
    if (loop->memory && cpu->uc->active_hook_entries) {
        /* Avoid emitting a guard that is already known to fail for a
         * watched operand. The runtime TLB check remains authoritative. */
        target_ulong addr = scalar_address(env, loop->memory, code64);
        if (((loop->access & X86_LOOP_READ) &&
             (HOOK_EXISTS_BOUNDED(cpu->uc, UC_HOOK_MEM_READ, addr) ||
              HOOK_EXISTS_BOUNDED(cpu->uc, UC_HOOK_MEM_READ_AFTER, addr))) ||
            ((loop->access & X86_LOOP_WRITE) &&
             (HOOK_EXISTS_BOUNDED(cpu->uc, UC_HOOK_MEM_WRITE, addr) ||
              HOOK_EXISTS_BOUNDED(cpu->uc, UC_HOOK_MEM_WRITE_AFTER, addr)))) {
            return false;
        }
    }
    if (counter->op == SC_SUB || loop->limit) {
        loop->carry = -1;
    }
    /* Behind a LOOP latch the carry is wanted where an INC or DEC, which
     * keeps it, is the last to write the flags, and nowhere else. */
    if (flagless && (loop->flags_from < 0 ||
                     (loop->ops[loop->flags_from].op != SC_INC &&
                      loop->ops[loop->flags_from].op != SC_DEC))) {
        loop->carry = -1;
        loop->access &= ~X86_LOOP_KEEP_CARRY;
    }
    if (loop->limit && !loop->bias && !loop->before && !loop->access &&
        !loop->joins && !loop->select && !call && !flagless &&
        !(tb_cflags(tb) & CF_UC_COUNT) && !cpu->uc->active_hook_entries) {
        scalar_plan_countup(loop);
    }
    return true;
}

/* Whether the loop that begins right behind HEAD goes through HEAD at the end
 * of each turn, and is one that the host can make. */
bool x86_plan_head(CPUState *cpu, const TranslationBlock *tb,
                   const X86CodePart *head)
{
    CPUX86State *env = cpu->env_ptr;
    const bool code64 = (tb->flags & HF_CS64_MASK) != 0;
    X86CodePart body = {head->pc + head->size, 0, 0};
    const unsigned available =
        TARGET_PAGE_SIZE - (body.pc & ~TARGET_PAGE_MASK);
    X86ScalarLoop loop;
    const uint8_t *code;
    int length;

    if ((head->pc ^ body.pc) & TARGET_PAGE_MASK) {
        return false;
    }
    code = scalar_cached_code(env, body.pc, cpu_mmu_index(env, true), false);
    if (!code) {
        return false;
    }
    do {
        if (body.insns == X86_LOOP_MAX_INSNS || body.size >= available) {
            return false;
        }
        length = decode_loop_op(code + body.size, available - body.size, code64,
                                &loop.ops[0]);
        if (length <= 0) {
            return false;
        }
        body.size += length;
        body.insns++;
    } while (loop.ops[0].op != SC_JCC);
    return x86_plan_loop(cpu, tb, &body, &loop) && loop.before == head->size;
}
