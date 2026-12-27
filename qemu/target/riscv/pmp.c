/*
 * QEMU RISC-V PMP (Physical Memory Protection)
 *
 * Author: Daire McNamara, daire.mcnamara@emdalo.com
 *         Ivan Griffin, ivan.griffin@emdalo.com
 *
 * This provides a RISC-V Physical Memory Protection implementation
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2 or later, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <http://www.gnu.org/licenses/>.
 */
/* Modified by NeverD contributors, 2026-12-27: the rules of the privileged
   architecture for matching, locking and reserved values. */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "cpu.h"
#include "exec/exec-all.h"

/*
 * Accessor method to extract address matching type 'a field' from cfg reg
 */
static inline uint8_t pmp_get_a_field(uint8_t cfg)
{
    uint8_t a = cfg >> 3;
    return a & 0x3;
}

/*
 * Whether the configuration of an entry, and with it the entry, is locked. The
 * permissions of such an entry hold in M mode too.
 */
static inline bool pmp_is_locked(CPURISCVState *env, uint32_t pmp_index)
{
    return env->pmp_state.pmp[pmp_index].cfg_reg & PMP_LOCK;
}

/*
 * Whether the address register of an entry is locked: by the entry, or by the
 * next one if that is locked and its range begins at this address.
 */
static inline bool pmp_addr_is_locked(CPURISCVState *env, uint32_t pmp_index)
{
    if (pmp_is_locked(env, pmp_index)) {
        return true;
    }
    return pmp_index + 1 < MAX_RISCV_PMPS &&
           pmp_is_locked(env, pmp_index + 1) &&
           pmp_get_a_field(env->pmp_state.pmp[pmp_index + 1].cfg_reg) ==
               PMP_AMATCH_TOR;
}

/*
 * Convert the cfg/addr reg values of an entry into the bytes it matches. This
 * is called relatively infrequently whereas the check of an access is made
 * often, so optimise that one. Returns whether they are others now.
 */
static bool pmp_update_rule(CPURISCVState *env, uint32_t pmp_index)
{
    const pmp_entry_t *entry = &env->pmp_state.pmp[pmp_index];
    pmp_addr_t *rule = &env->pmp_state.addr[pmp_index];
    const pmp_addr_t old = *rule;
    /* The registers hold the bits from 2 on. */
    const hwaddr addr = (hwaddr)entry->addr_reg << 2;

    rule->sa = rule->ea = 0;
    rule->matches = true;
    switch (pmp_get_a_field(entry->cfg_reg)) {
    case PMP_AMATCH_TOR:
        if (pmp_index > 0) {
            rule->sa = (hwaddr)entry[-1].addr_reg << 2;
        }
        rule->ea = addr - 1;
        rule->matches = rule->sa < addr;
        break;
    case PMP_AMATCH_NA4:
        rule->sa = addr;
        rule->ea = addr + 3;
        break;
    case PMP_AMATCH_NAPOT:
        /* The ones at the end of the register say how large the range is:
         *   aaaa...aaa0   8-byte NAPOT range
         *   aaaa...aa01   16-byte NAPOT range
         *   aaaa...a011   32-byte NAPOT range
         *   ...
         *   1111...1111   2^(XLEN+3)-byte NAPOT range */
        rule->sa = (addr | 3) & ((addr | 3) + 1);
        rule->ea = (addr | 3) | ((addr | 3) + 1);
        break;
    default:
        rule->matches = false;
        break;
    }
    return rule->matches != old.matches ||
           (rule->matches && (rule->sa != old.sa || rule->ea != old.ea));
}

/*
 * Public Interface
 */

/*
 * What MODE may do with the bytes from ADDR to LAST, as PMP_READ, PMP_WRITE
 * and PMP_EXEC, which are the values of PAGE_READ, PAGE_WRITE and PAGE_EXEC.
 * The first entry that matches one of the bytes decides, and has to match all
 * of them.
 */
int pmp_access_prot(CPURISCVState *env, hwaddr addr, hwaddr last,
                    target_ulong mode)
{
    const pmp_table_t *pmp = &env->pmp_state;
    const int all = PMP_READ | PMP_WRITE | PMP_EXEC;
    int i;

    /* Without any entry S and U mode may do nothing, by the specification. A
     * guest that sets none up runs without this protection here. */
    if (pmp->num_rules == 0) {
        return all;
    }
    for (i = 0; i < MAX_RISCV_PMPS; i++) {
        const pmp_addr_t *rule = &pmp->addr[i];

        if (!rule->matches || last < rule->sa || addr > rule->ea) {
            continue;
        }
        if (addr < rule->sa || last > rule->ea) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "pmp violation - access is partially inside\n");
            return 0;
        }
        return mode == PRV_M && !pmp_is_locked(env, i)
                   ? all
                   : pmp->pmp[i].cfg_reg & all;
    }
    return mode == PRV_M ? all : 0;
}

/*
 * Whether the accesses to the page of ADDR get different answers: the first
 * entry that matches a part of it does not match all of it.
 */
bool pmp_splits_page(CPURISCVState *env, hwaddr addr)
{
    const pmp_table_t *pmp = &env->pmp_state;
    const hwaddr first = addr & TARGET_PAGE_MASK;
    const hwaddr last = first + TARGET_PAGE_SIZE - 1;
    int i;

    if (pmp->num_rules == 0) {
        return false;
    }
    for (i = 0; i < MAX_RISCV_PMPS; i++) {
        const pmp_addr_t *rule = &pmp->addr[i];

        if (rule->matches && last >= rule->sa && first <= rule->ea) {
            return first < rule->sa || last > rule->ea;
        }
    }
    return false;
}

/*
 * Handle a write to a pmpcfg CSR
 */
void pmpcfg_csr_write(CPURISCVState *env, uint32_t reg_index,
    target_ulong val)
{
    pmp_table_t *pmp = &env->pmp_state;
    /* A register of RV64 has eight fields, and there are only those with an
     * even number. */
    const uint32_t first = reg_index * 4;
    bool changed = false;
    int i;

    for (i = 0; i < sizeof(target_ulong); i++) {
        const uint32_t pmp_index = first + i;
        /* bits 5 and 6 are zero */
        uint8_t cfg = (val >> 8 * i) & (PMP_LOCK | PMP_AMATCH_NAPOT << 3 |
                                        PMP_EXEC | PMP_WRITE | PMP_READ);

        if (pmp_index >= MAX_RISCV_PMPS) {
            break;
        }
        if (pmp_is_locked(env, pmp_index)) {
            qemu_log_mask(LOG_GUEST_ERROR, "ignoring pmpcfg write - locked\n");
            continue;
        }
        if (!(cfg & PMP_READ)) {
            /* write only is reserved */
            cfg &= ~PMP_WRITE;
        }
        changed |= cfg != pmp->pmp[pmp_index].cfg_reg;
        pmp->pmp[pmp_index].cfg_reg = cfg;
        pmp_update_rule(env, pmp_index);
    }

    if (changed) {
        pmp->num_rules = 0;
        for (i = 0; i < MAX_RISCV_PMPS; i++) {
            pmp->num_rules +=
                pmp_get_a_field(pmp->pmp[i].cfg_reg) != PMP_AMATCH_OFF;
        }
        /* The entries of the TLB hold what was permitted. */
        tlb_flush(env_cpu(env));
    }
}

/*
 * Handle a read from a pmpcfg CSR
 */
target_ulong pmpcfg_csr_read(CPURISCVState *env, uint32_t reg_index)
{
    const uint32_t first = reg_index * 4;
    target_ulong val = 0;
    int i;

    for (i = 0; i < sizeof(target_ulong) && first + i < MAX_RISCV_PMPS; i++) {
        val |= (target_ulong)env->pmp_state.pmp[first + i].cfg_reg << (i * 8);
    }
    return val;
}

/*
 * Handle a write to a pmpaddr CSR
 */
void pmpaddr_csr_write(CPURISCVState *env, uint32_t addr_index,
    target_ulong val)
{
    bool changed;

    if (addr_index >= MAX_RISCV_PMPS) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "ignoring pmpaddr write - out of bounds\n");
        return;
    }
    if (pmp_addr_is_locked(env, addr_index)) {
        qemu_log_mask(LOG_GUEST_ERROR, "ignoring pmpaddr write - locked\n");
        return;
    }
#ifdef TARGET_RISCV64
    /* bits 2 to 55 of an address */
    val &= MAKE_64BIT_MASK(0, 54);
#endif
    env->pmp_state.pmp[addr_index].addr_reg = val;
    changed = pmp_update_rule(env, addr_index);
    if (addr_index + 1 < MAX_RISCV_PMPS) {
        /* whose range may begin here */
        changed |= pmp_update_rule(env, addr_index + 1);
    }
    if (changed) {
        tlb_flush(env_cpu(env));
    }
}

/*
 * Handle a read from a pmpaddr CSR
 */
target_ulong pmpaddr_csr_read(CPURISCVState *env, uint32_t addr_index)
{
    target_ulong val = 0;

    if (addr_index < MAX_RISCV_PMPS) {
        val = env->pmp_state.pmp[addr_index].addr_reg;
    } else {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "ignoring pmpaddr read - out of bounds\n");
    }

    return val;
}
