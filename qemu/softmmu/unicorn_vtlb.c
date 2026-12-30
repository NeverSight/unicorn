/* Modified by NeverD contributors, 2026-12-30: share identity translations
 * between loads and stores. */
/* Modified by NeverD contributors, 2026-12-29: callback flags on faults and
 * fills that install memory observers or replace code. */
/* Modified by NeverD contributors, 2026-12-22: live state around TLB fill
 * callbacks. */
/* Modified by NeverD contributors, 2026-12-25: a stop or a new PC from a TLB
 * fill callback leaves in front of the access. */
#include <stdint.h>
#include "qemu/osdep.h"
#include "qemu-common.h"
#include "exec/exec-all.h"
#include "uc_priv.h"
#include "exec/uc_live_state.h"

#include <stdio.h>

/* Record the failed translation before leaving the current block. */
static void raise_mmu_exception(CPUState *cs, target_ulong address,
                                int rw, uintptr_t retaddr, bool synced)
{
    switch (rw) {
    case MMU_DATA_LOAD:
        cs->uc->invalid_error = UC_ERR_MMU_READ;
        break;
    case MMU_DATA_STORE:
        cs->uc->invalid_error = UC_ERR_MMU_WRITE;
        break;
    case MMU_INST_FETCH:
        cs->uc->invalid_error = UC_ERR_MMU_FETCH;
        break;
    default:
        cs->uc->invalid_error = UC_ERR_MMU_READ;
    }
    cs->uc->invalid_addr = address;
    uc_exit_failed_access(cs->uc, retaddr, synced);
}

static uc_mem_type rw_to_mem_type(int rw)
{
    switch (rw) {
    case MMU_DATA_LOAD:
        return UC_MEM_READ;
    case MMU_DATA_STORE:
        return UC_MEM_WRITE;
    case MMU_INST_FETCH:
        return UC_MEM_FETCH;
    default:
        return UC_MEM_READ;
    }
}

static int perms_to_prot(int perms)
{
    int ret = 0;
    if (perms & UC_PROT_READ) {
        ret |= PAGE_READ;
    }
    if (perms & UC_PROT_WRITE) {
        ret |= PAGE_WRITE;
    }
    if (perms & UC_PROT_EXEC) {
        ret |= PAGE_EXEC;
    }
    return ret;
}

bool unicorn_fill_tlb(CPUState *cs, vaddr address, int size,
                      MMUAccessType rw, int mmu_idx,
                      bool probe, uintptr_t retaddr)
{
    bool handled = false;
    bool ret = false;
    struct uc_struct *uc = cs->uc;
    CPUArchState *env = cs->env_ptr;
    UCLiveState live = {0};
    UCLazyFlags flags;
    uc_tlb_entry e;
    struct hook *hook;
    HOOK_FOREACH_VAR_DECLARE;

    HOOK_FOREACH(uc, hook, UC_HOOK_TLB_FILL) {
        if (hook->to_delete) {
            continue;
        }
        if (!HOOK_BOUND_CHECK(hook, address)) {
            continue;
        }
        /* Only a matching callback needs the current guest PC. A plain fill
         * continues in the same translation block with its live CPU state.
         */
        if (!handled) {
            uc_live_state_save(env, &live);
            cpu_restore_state(cs, retaddr, false);
            uc_lazy_flags_save(env, &flags);
            handled = true;
        }
        JIT_CALLBACK_GUARD_VAR(ret, ((uc_cb_tlbevent_t)hook->callback)(uc, address & TARGET_PAGE_MASK, rw_to_mem_type(rw), &e, hook->user_data));
        if (ret) {
            break;
        }
    }

    if (handled && !ret) {
        goto tlb_miss;
    }

    if (!handled) {
        e.paddr = address & TARGET_PAGE_MASK;
        switch (rw) {
        case MMU_DATA_LOAD:
        case MMU_DATA_STORE:
            /* Without a provider the address is the same in both directions.
             * tlb_set_page still checks each permission on the physical page.
             * With any provider keep the single-access fallback, as a later
             * access on this page may be in its range. */
            if (uc->hook_mask & UC_HOOK_BIT(TLB_FILL)) {
                e.perms = rw == MMU_DATA_LOAD ? UC_PROT_READ : UC_PROT_WRITE;
            } else {
                e.perms = UC_PROT_READ | UC_PROT_WRITE;
            }
            break;
        case MMU_INST_FETCH:
            e.perms = UC_PROT_EXEC;
            break;
        default:
            e.perms = 0;
            break;
        }
    }

    switch (rw) {
    case MMU_DATA_LOAD:
        ret = e.perms & UC_PROT_READ;
        break;
    case MMU_DATA_STORE:
        ret = e.perms & UC_PROT_WRITE;
        break;
    case MMU_INST_FETCH:
        ret = e.perms & UC_PROT_EXEC;
        break;
    default:
        ret = false;
        break;
    }

    if (ret) {
        bool again =
            handled && uc_lazy_flags_resume(env, &flags) && retaddr;

        if (handled && retaddr && uc_fetch_waits(uc)) {
            /* First, for it may drop the entry that is made here. */
            again |= leave_at_hook(uc, env, true, retaddr);
        }
        tlb_set_page(cs, address & TARGET_PAGE_MASK, e.paddr & TARGET_PAGE_MASK, perms_to_prot(e.perms), mmu_idx, TARGET_PAGE_SIZE);
        if (again) {
            leave_to_begin_again(uc, retaddr, true);
        }
        if (handled) {
            /* Without RETADDR it is the look-up of the next block, or an
             * access that no instruction of the guest makes. */
            if (retaddr || (rw == MMU_INST_FETCH && !probe)) {
                leave_at_hook(uc, env, true, retaddr);
            }
            /* The access continues in its block, which keeps its live state
             * (see uc_live_state.h) until it ends. */
            uc_live_state_load(env, &live);
        }
        return true;
    }

tlb_miss:
    if (probe) {
        return false;
    }
    raise_mmu_exception(cs, address, rw, retaddr, handled && retaddr);
    return false;
}
