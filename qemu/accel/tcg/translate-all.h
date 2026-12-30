/*
 *  Translated block handling
 *
 *  Copyright (c) 2003 Fabrice Bellard
 *  Modified by NeverD contributors, 2026-12-19: cached callback state.
 *  Modified by NeverD contributors, 2026-12-25: restore_cached_opc is always
 *  inlined; whether a write is known to miss the code of its page.
 *  Modified by NeverD contributors, 2026-12-29: identify the part of an
 *  extended block interrupted by a memory access and query translated
 *  pages. Check the running block after a callback.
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
#ifndef TRANSLATE_ALL_H
#define TRANSLATE_ALL_H

#include "exec/exec-all.h"
#include "tcg/tcg.h"

/* A nonlocal exit can interrupt an extended TB before its last part.
 * The first branch beyond the interrupted instruction identifies the
 * part to report as the predecessor of the next generated block. */
static inline void tb_note_exit(CPUState *cpu, uintptr_t retaddr)
{
#ifdef TARGET_I386
    TCGContext *s = cpu->uc->tcg_ctx;
    uintptr_t left = tcg_tb_from_offset(s, cpu->last_tb_offset);
    TranslationBlock *tb = (void *)(left & ~TB_EXIT_MASK);
    uintptr_t at;
    unsigned i;

    if (!tb || !retaddr || !tb->nb_side_exits) {
        return;
    }
    at = retaddr - GETPC_ADJ - (uintptr_t)tb->tc.ptr;
    for (i = 0; i < tb->nb_side_exits; i++) {
        if (at < tb->side_exits[i].next_offset) {
            cpu->last_tb_offset =
                tcg_tb_offset(s, (uintptr_t)tb | (TB_EXIT_SIDE + i));
            return;
        }
    }
#endif
}

/* Keep two adjacent entries per set. A load and a store in a tight loop
 * can have identical hashes after a small change to generated code. */
static inline TCGRestoreEntry *restore_set(TCGContext *s, uintptr_t pc)
{
    QEMU_BUILD_BUG_ON(TCG_RESTORE_CACHE_SIZE < 2 ||
                      (TCG_RESTORE_CACHE_SIZE & (TCG_RESTORE_CACHE_SIZE - 1)));
    return &s->restore_cache[((pc >> 2) ^ (pc >> 8)) &
                             (TCG_RESTORE_CACHE_SIZE - 2)];
}

/* Only memory and instruction observers can reuse a decoded boundary.
 * Faults and restarts always need the exact instruction index. */
static inline QEMU_ALWAYS_INLINE bool
restore_cached_opc(TCGContext *s, CPUArchState *env, uintptr_t pc)
{
    const TCGRestoreEntry *entry = restore_set(s, pc);
    if (entry->host_pc != pc) {
        ++entry;
    }
    if (entry->host_pc != pc || !entry->tb ||
        (tb_cflags(entry->tb) & CF_INVALID)) {
        return false;
    }
    restore_state_to_opc(env, entry->tb, entry->data);
    return true;
}

/* translate-all.c */
#ifdef TARGET_I386
void x86_refund_redirect(CPUState *cpu, uintptr_t host_pc);
bool x86_retry_changed_code(CPUState *cpu, const TranslationBlock *tb,
                            uintptr_t host_pc, bool completed);
#endif
struct page_collection *page_collection_lock(struct uc_struct *uc, tb_page_addr_t start,
                                             tb_page_addr_t end);
void page_collection_unlock(struct page_collection *set);
const uint8_t *ram_page_or_null(struct uc_struct *uc, ram_addr_t addr);
bool tb_page_has_code(struct uc_struct *uc, tb_page_addr_t addr);
bool tb_page_write_misses_code(struct uc_struct *uc, tb_page_addr_t start,
                               unsigned len);
/* False only if the page has no translated code to protect. */
bool tb_invalidate_phys_page_fast(struct uc_struct *uc, struct page_collection *pages,
                                  tb_page_addr_t start, int len,
                                  uintptr_t retaddr);
void tb_invalidate_phys_page_range(struct uc_struct *uc, tb_page_addr_t start, tb_page_addr_t end);
void tb_invalidate_phys_range(struct uc_struct *uc, ram_addr_t start, ram_addr_t end);
void tb_check_watchpoint(CPUState *cpu, uintptr_t retaddr);

#endif /* TRANSLATE_ALL_H */
