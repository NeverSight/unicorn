/*
 * Operands in memory that a helper addresses and checks part by part
 *
 * Copyright (c) 2026 NeverD contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

/*
 * Translated code hands a helper the linear address of an operand, and
 * checks accesses of its own against the segment. An operand of which a
 * helper needs parts, those that a mask selects or those that lie on both
 * sides of 64 KiB, is checked by the helper: translated code leaves the
 * offset and the segment in the CPU state (gen_pass_operand). The offset of
 * each part wraps with the address size. Without a segment to check, and
 * with addresses that do not wrap, the operand is one run of bytes from its
 * linear address.
 */
#ifndef X86_SEGMENTED_OPERAND_H
#define X86_SEGMENTED_OPERAND_H

typedef struct X86Operand {
    target_ulong ptr;
    uint32_t ea;
    uint32_t mask;
    int seg; /* -1: one run of bytes at ptr */
} X86Operand;

static inline X86Operand x86_operand(CPUX86State *env, target_ulong ptr)
{
    X86Operand operand = {ptr, 0, 0, -1};
    const uint32_t seg = env->operand_seg;

    if (seg & 1) {
        operand.seg = (seg >> 8) & 7;
        operand.mask = (seg & 0x10000) ? 0xffff : 0xffffffff;
        operand.ea = (uint32_t)env->operand_ea;
        env->operand_seg = 0;
    }
    return operand;
}

/* The linear address of the part that begins at OFFSET. */
static inline target_ulong
x86_operand_part(CPUX86State *env, const X86Operand *operand, unsigned offset)
{
    if (operand->seg < 0) {
        return operand->ptr + offset;
    }
    return (uint32_t)(env->segs[operand->seg].base +
                      ((operand->ea + offset) & operand->mask));
}

/* Whether the segment allows the access to a part. */
static inline bool x86_operand_allowed(CPUX86State *env,
                                       const X86Operand *operand,
                                       unsigned offset, unsigned size,
                                       bool write)
{
    const int kind = (!(env->cr[0] & CR0_PE_MASK) || (env->eflags & VM_MASK))
                         ? X86_SEG_REAL
                     : write ? X86_SEG_WRITE
                             : X86_SEG_READ;

    return operand->seg < 0 ||
           x86_seg_bounds_allow(&env->seg_bounds[operand->seg][kind],
                                (operand->ea + offset) & operand->mask, size);
}

static inline void QEMU_NORETURN x86_operand_fault(CPUX86State *env,
                                                   const X86Operand *operand,
                                                   uintptr_t ra)
{
    raise_exception_err_ra(
        env, operand->seg == R_SS ? EXCP0C_STACK : EXCP0D_GPF, 0, ra);
}

#endif
