/* Modified by NeverD contributors, 2026-12-29: canonical page crossings, stores
 * into code, and callback flags on faults and first device accesses.
 * Check for translated code before trapping a first write. Clear the
 * marked TLB slots in a single pass. */
/*
 *  Common CPU TLB handling
 *
 *  Copyright (c) 2003 Fabrice Bellard
 *  Modified by NeverD contributors, 2026-12-22: RAM and observer page tags,
 *  protection callbacks, the IT state around memory hooks and the alignment
 *  of split stores.
 *  Modified by NeverD contributors, 2026-12-23: the alignment of split
 *  stores on aligned-only targets.
 *  Modified by NeverD contributors, 2026-12-24: a hook that gives the run a
 *  new PC ends the access. A store that fails inside an x86 helper leaves
 *  with the state of its instruction.
 *  Modified by NeverD contributors, 2026-12-25: what is inlined into the
 *  helpers of loads and stores is stated. A store beside the code of its
 *  page does not go through the slow path. A C helper reaches plain RAM
 *  directly. An access that fails, or in front of which a hook stops the
 *  run, leaves the instruction to be executed again, on every target.
 *  Modified by NeverD contributors, 2026-12-26: uc_fetch_again; what a cache
 *  request keeps in front of a look-up. A table starts with two slots on x86.
 *  A write hook is told of the bytes that are stored.
 *  Modified by NeverD contributors, 2026-12-27: the last page of the address
 *  space, mapped by the hook of an access; the whole physical address of a
 *  translation; pages whose parts have protections of their own; a flush of a
 *  page whatever the tag of its address; accesses that two pages of plain RAM
 *  share; tables that grow between flushes; the rest of an access whose device
 *  has gone; C helpers do not write to the pages of a snapshot; a short way to
 *  devices; the vectors of x86 at once; blocks in a large page that is
 *  flushed.
 *  Modified by NeverD contributors, 2026-12-28: loads and stores that two
 *  pages share take the bytes of a page at once; a load that a store at the
 *  same address follows has its pages looked up for the store; probes of plain
 *  memory, and where a store may go directly; what drops the pages that
 *  generated code remembers.
 *  Modified by NeverD contributors, 2026-12-29: who asks for the copy of a
 *  page; slow accesses look into the table first; the host's memory of a page
 *  of code for the translators; the runs of pages that lie side by side in the
 *  host's memory, too; the slow paths ask whether the run stops.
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

#include "qemu/osdep.h"
#include "qemu-common.h"
#include "cpu.h"
#include "exec/exec-all.h"
#include "exec/memory.h"
#include "exec/cpu_ldst.h"
#include "exec/cputlb.h"
#include "exec/memory-internal.h"
#include "exec/ram_addr.h"
#include "exec/ramlist.h"
#include "tcg/tcg.h"
#include "exec/helper-proto.h"
#include "qemu/atomic.h"
#include "qemu/atomic128.h"
#include "translate-all.h"
#include "exec/cpu-common.h"
#include "trace/mem.h"

#include <uc_priv.h>
#include "exec/uc_live_state.h"
#ifdef TARGET_I386
#include "scalar.h"
#endif
#ifdef TCG_TARGET_SSE_SLOW_PATH
#include <emmintrin.h>
#endif

#include <glib_compat.h>

/* DEBUG defines, enable DEBUG_TLB_LOG to log to the CPU_LOG_MMU target */
/* #define DEBUG_TLB */
/* #define DEBUG_TLB_LOG */

#ifdef DEBUG_TLB
# define DEBUG_TLB_GATE 1
# ifdef DEBUG_TLB_LOG
#  define DEBUG_TLB_LOG_GATE 1
# else
#  define DEBUG_TLB_LOG_GATE 0
# endif
#else
# define DEBUG_TLB_GATE 0
# define DEBUG_TLB_LOG_GATE 0
#endif

#if 0
#define assert_cpu_is_self(cpu) do {                              \
        if (DEBUG_TLB_GATE) {                                     \
            g_assert(!(cpu)->created || qemu_cpu_is_self(cpu));   \
        }                                                         \
    } while (0)
#endif

/* run_on_cpu_data.target_ptr should always be big enough for a
 * target_ulong even on 32 bit builds */
QEMU_BUILD_BUG_ON(sizeof(target_ulong) > sizeof(run_on_cpu_data));

/* We currently can't handle more than 16 bits in the MMUIDX bitmask.
 */
QEMU_BUILD_BUG_ON(NB_MMU_MODES > 16);

QEMU_BUILD_BUG_ON(offsetof(ArchCPU, env) % UC_CPU_STATE_ALIGNMENT);
#define ALL_MMUIDX_BITS ((1 << NB_MMU_MODES) - 1)

/* What a table starts with on x86. An access that reaches into the next page
 * is looked up by its first byte, and the page of its last byte is compared
 * with the entry there. In a table of one it would take the entry of the next
 * page for its own. Two pages in a row have different slots of two. */
#define TLB_INITIAL_ENTRIES 2

static inline size_t tlb_n_entries(CPUTLBDescFast *fast)
{
    return (fast->mask >> CPU_TLB_ENTRY_BITS) + 1;
}

static inline size_t sizeof_tlb(CPUTLBDescFast *fast)
{
    return fast->mask + (1 << CPU_TLB_ENTRY_BITS);
}

/* The slots that are in use are marked, so that going over all entries costs
 * what the program has used, however large the table is. In a table with more
 * slots than there are marks, a mark is for several of them. */
static inline unsigned tlb_mark_shift(size_t n)
{
    return unlikely(n >> CPU_TLB_MARK_BITS > 1) ? ctz64(n) - CPU_TLB_MARK_BITS
                                                : 0;
}

/* The bytes that hold the marks of N slots. */
static inline size_t tlb_marks_size(size_t n)
{
    return DIV_ROUND_UP(n >> tlb_mark_shift(n), 64) * sizeof(uint64_t);
}

/* A table of N slots, its iotlb and the marks of its slots lie in one piece of
 * memory; NULL if there is none. An entry is a cache line of the host: if the
 * table began in the middle of one, each look-up could need two. */
static void *tlb_new_storage(size_t n)
{
    return g_try_malloc(n * (sizeof(CPUTLBEntry) + sizeof(CPUIOTLBEntry)) +
                        tlb_marks_size(n) + sizeof(CPUTLBEntry) - 1);
}

/* Makes a table of N slots of STORAGE. No slot is marked yet, and to clear the
 * entries is left to the caller. */
static void tlb_set_storage(CPUTLBDesc *desc, CPUTLBDescFast *fast,
                            void *storage, size_t n)
{
    desc->storage = storage;
    fast->table =
        (CPUTLBEntry *)QEMU_ALIGN_PTR_UP(storage, sizeof(CPUTLBEntry));
    desc->iotlb = (CPUIOTLBEntry *)&fast->table[n];
    desc->used = (uint64_t *)&desc->iotlb[n];
    memset(desc->used, 0, tlb_marks_size(n));
}

static inline void tlb_mark_slot(CPUTLBDesc *desc, CPUTLBDescFast *fast,
                                 size_t slot)
{
    const size_t mark = slot >> tlb_mark_shift(tlb_n_entries(fast));

    desc->used[mark / 64] |= 1ULL << (mark % 64);
}

/* Go over the slots that are marked: returns how many there are at *SLOT,
 * which is moved to the first ones from there on, or 0 behind the last. */
static size_t tlb_next_used(const CPUTLBDesc *desc, CPUTLBDescFast *fast,
                            size_t *slot)
{
    const size_t n = tlb_n_entries(fast);
    const unsigned shift = tlb_mark_shift(n);
    const size_t n_marks = n >> shift;
    size_t mark = *slot >> shift;

    while (mark < n_marks) {
        const uint64_t rest = desc->used[mark / 64] >> (mark % 64);

        if (rest) {
            *slot = (mark + ctz64(rest)) << shift;
            return (size_t)1 << shift;
        }
        mark = (mark / 64 + 1) * 64;
    }
    return 0;
}

static void tlb_clear_used(CPUTLBDesc *desc, CPUTLBDescFast *fast)
{
    const size_t n = tlb_n_entries(fast);
    const unsigned shift = tlb_mark_shift(n);
    const size_t span = (size_t)1 << shift;
    const size_t words = tlb_marks_size(n) / sizeof(*desc->used);
    size_t i;

    /* A mark stands for SPAN adjacent slots. Clear dense groups in one
     * operation and visit only the set bits in the others. */
    for (i = 0; i < words; ++i) {
        uint64_t marks = desc->used[i];
        const size_t slot = i * 64 * span;

        if (!marks) {
            continue;
        }
        desc->used[i] = 0;
        if (ctpop64(marks) > 16) {
            memset(&fast->table[slot], -1,
                   MIN(n - slot, 64 * span) * sizeof(CPUTLBEntry));
            continue;
        }
        do {
            const size_t at = slot + ctz64(marks) * span;

            memset(&fast->table[at], -1, span * sizeof(CPUTLBEntry));
            marks &= marks - 1;
        } while (marks);
    }
}

static void tlb_window_reset(CPUTLBDesc *desc, int64_t ns,
                             size_t max_entries)
{
    desc->window_begin_ns = ns;
    desc->window_max_entries = max_entries;
}

/**
 * tlb_mmu_resize_locked() - perform TLB resize bookkeeping; resize if necessary
 * @desc: The CPUTLBDesc portion of the TLB
 * @fast: The CPUTLBDescFast portion of the same TLB
 *
 * Called with tlb_lock_held.
 *
 * We have two main constraints when resizing a TLB: (1) this is done
 * on a TLB flush only, which means we do not control how
 * frequently the resizing can occur (what a program needs that does not
 * flush its TLB, tlb_make_room sees); (2) we don't have access to the guest's
 * future scheduling decisions, and therefore have to decide the magnitude of
 * the resize based on past observations.
 *
 * In general, a memory-hungry process can benefit greatly from an appropriately
 * sized TLB, since a guest TLB miss is very expensive. This doesn't mean that
 * we just have to make the TLB as large as possible; while an oversized TLB
 * results in minimal TLB miss rates, it also takes longer to be flushed
 * (flushes can be _very_ frequent), and the reduced locality can also hurt
 * performance.
 *
 * To achieve near-optimal performance for all kinds of workloads, we:
 *
 * 1. Aggressively increase the size of the TLB when the use rate of the
 * TLB being flushed is high, since it is likely that in the near future this
 * memory-hungry process will execute again, and its memory hungriness will
 * probably be similar.
 *
 * 2. Slowly reduce the size of the TLB as the use rate declines over a
 * reasonably large time window. The rationale is that if in such a time window
 * we have not observed a high TLB use rate, it is likely that we won't observe
 * it in the near future. In that case, once a time window expires we downsize
 * the TLB to match the maximum use rate observed in the window.
 *
 * 3. Try to keep the maximum use rate in a time window in the 30-70% range,
 * since in that range performance is likely near-optimal. Recall that the TLB
 * is direct mapped, so we want the use rate to be low (or at least not too
 * high), since otherwise we are likely to have a significant amount of
 * conflict misses.
 */
static void tlb_mmu_resize_locked(struct uc_struct *uc, CPUTLBDesc *desc, CPUTLBDescFast *fast,
                                  int64_t now)
{
    size_t old_size = tlb_n_entries(fast);
    size_t rate;
    size_t new_size = old_size;
    int64_t window_len_ms = 100;
    int64_t window_len_ns = window_len_ms * 1000 * 1000;
    bool window_expired = now > desc->window_begin_ns + window_len_ns;
    void *storage;

    if (desc->n_used_entries > desc->window_max_entries) {
        desc->window_max_entries = desc->n_used_entries;
    }
    rate = desc->window_max_entries * 100 / old_size;

    if (rate > 70) {
        new_size = MIN(old_size << 1, 1ULL << CPU_TLB_DYN_MAX_BITS);
    } else if (rate < 30 && window_expired) {
        size_t ceil = pow2ceil(desc->window_max_entries);
        size_t expected_rate = desc->window_max_entries * 100 / ceil;

        /*
         * Avoid undersizing when the max number of entries seen is just below
         * a pow2. For instance, if max_entries == 1025, the expected use rate
         * would be 1025/2048==50%. However, if max_entries == 1023, we'd get
         * 1023/1024==99.9% use rate, so we'd likely end up doubling the size
         * later. Thus, make sure that the expected use rate remains below 70%.
         * (and since we double the size, that means the lowest rate we'd
         * expect to get is 35%, which is still in the 30-70% range where
         * we consider that the size is appropriate.)
         */
        if (expected_rate > 70) {
            ceil *= 2;
        }
        new_size = MAX(ceil, 1 << CPU_TLB_DYN_MIN_BITS);
    }

    if (new_size == old_size) {
        if (window_expired) {
            tlb_window_reset(desc, now, desc->n_used_entries);
        }
        return;
    }

    g_free(desc->storage);

    tlb_window_reset(desc, now, 0);
    /* desc->n_used_entries is cleared by the caller */

    /*
     * If the allocation fails, try smaller sizes. We just freed some
     * memory, so going back to half of new_size has a good chance of working.
     * Increased memory pressure elsewhere in the system might cause the
     * allocation to fail though, so we progressively reduce the allocation
     * size, aborting if we cannot even allocate the smallest TLB we support.
     */
    while ((storage = tlb_new_storage(new_size)) == NULL) {
        if (new_size == (1 << CPU_TLB_DYN_MIN_BITS)) {
            fprintf(stderr, "%s: %s.\n", __func__, strerror(errno));
            abort();    // FIXME: do not abort
        }
        new_size = MAX(new_size >> 1, 1 << CPU_TLB_DYN_MIN_BITS);
    }
    fast->mask = (new_size - 1) << CPU_TLB_ENTRY_BITS;
    tlb_set_storage(desc, fast, storage, new_size);
    memset(fast->table, -1, sizeof_tlb(fast));
}

static void tlb_mmu_flush_locked(CPUTLBDesc *desc, CPUTLBDescFast *fast)
{
    tlb_clear_used(desc, fast);
    desc->n_used_entries = 0;
    desc->n_evicted = 0;
    desc->n_victim_hits = 0;
    desc->n_peeks = 0;
    desc->large_page_addr = -1;
    desc->large_page_mask = -1;
    /* Nothing is in the victim table that has not been evicted. */
    if (desc->vindex) {
        desc->vindex = 0;
        memset(desc->vtable, -1, sizeof(desc->vtable));
    }
}

#ifdef TCG_TARGET_HAS_RECENT_PAGES
#define RUN_STEPS 16      /* pages on each side that the first look can add */
#define RUN_LOOKS 4       /* looks with twice as many each time */
#define RUN_PATIENCE 1024 /* misses between two of them, at most */
#define WALK_PATIENCE 64  /* new pages that none of the walks takes */

/* Whether an access goes to PAGE at once, and by this addend. */
static inline bool tlb_goes_to(const CPUTLBEntry *entry, bool store,
                               target_ulong page, uint64_t addend)
{
    return (store ? tlb_addr_write(entry) : entry->addr_read) == page &&
           entry->addend == addend;
}

/* Puts OTHER into RUN if nothing is missing between the two. */
static bool run_takes(CPUTLBRun *run, const CPUTLBRun *other)
{
    const uint64_t first = MIN(run->start, other->start);
    const uint64_t last = MAX(run->start + run->bytes - 1,
                              other->start + other->bytes - 1);

    if (other->bytes == 0 || other->addend != run->addend ||
        last - first >= run->bytes + other->bytes) {
        return false;
    }
    run->start = first;
    run->bytes = last - first + 1;
    return true;
}

/* LENGTH bytes from the address FROM on leave the run, and those pages that
 * lie behind them or, if these are more, in front of them. */
static bool run_loses(struct uc_struct *uc, CPUTLBRun *run, uint64_t from,
                      uint64_t length)
{
    const uint64_t at = from - run->start;
    uint64_t front, back;

    if (at >= run->bytes && -at >= length) {
        return false;
    }
    front = at < run->bytes ? at & (int64_t)TARGET_PAGE_MASK : 0;
    back = (run->bytes - MIN(run->bytes, at + length)) &
           (int64_t)TARGET_PAGE_MASK;
    if (front < back) {
        run->start += run->bytes - back;
        front = back;
    }
    run->bytes = front;
    return true;
}

/* A place has lost pages. They often come back, and then it is time to look
 * for a run again: at once, or if it holds none at the second one of them. */
static void place_starts(CPUTLBPlace *place)
{
    place->alone = place->room ? 1 : 2;
    place->armed = 1;
}

/* The LENGTH bytes from FROM on, an address of the guest or if HOST is true one
 * of the host, are no such memory any more. Or they are the page that has got
 * the entry NOW: then nothing changes for those who go there just like it. */
static void tlb_forget_run(CPUArchState *env, int mmu_idx, bool store,
                           uint64_t from, uint64_t length, bool host,
                           const CPUTLBEntry *now)
{
    CPUTLBRuns *runs = &env_tlb(env)->runs[mmu_idx];
    CPUTLBPlace *place = env_tlb(env)->places[runs->bank - 1].place[store];
    CPUTLBRun *run = runs->run[store], held;
    int i;

    for (i = 0; i < TLB_RUNS; i++, run++) {
        if (run->bytes &&
            !(now && tlb_goes_to(now, store, from, run->addend))) {
            run_loses(env->uc, run, host ? from - run->addend : from, length);
        }
    }
    for (i = 0; i < runs->used[store]; i++, place++) {
        /* It holds whole pages, and ROOM is not a whole page less: this is all
         * that has to be asked for a page. */
        if (!host && from - place->start >= place->room) {
            continue;
        }
        if (place->room &&
            !(now && tlb_goes_to(now, store, from, place->addend))) {
            held.start = place->start;
            held.bytes = place->room + place->behind;
            if (run_loses(env->uc, &held, host ? from - place->addend : from,
                          length)) {
                place->start = held.start;
                place->room = held.bytes ? held.bytes - place->behind : 0;
                place_starts(place);
            }
        }
    }
}

/* The page behind the run, or the one in front of it, if it belongs to it */
static bool run_takes_page(CPUArchState *env, int mmu_idx, bool store,
                           CPUTLBRun *run, bool front, bool *fresh)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    const target_ulong page =
        front ? run->start - TARGET_PAGE_SIZE : run->start + run->bytes;
    CPUTLBEntry *entry = tlb_entry(env, mmu_idx, page);

    /* No run goes on from the last address to the first one. */
    if ((front ? (target_ulong)run->start : page) == 0 ||
        !tlb_goes_to(entry, store, page, run->addend)) {
        return false;
    }
    if (front) {
        run->start = page;
    }
    run->bytes += TARGET_PAGE_SIZE;
    if (!(entry->in_run & 1 << store)) {
        entry->in_run |= 1 << store;
        *fresh = true;
    }
    return true;
}

/* The pages between the run and the next one behind it, or in front of it, that
 * goes to the same part of the host's memory */
static uint64_t run_gap(const CPUTLBRun *known, const CPUTLBRun *run,
                        bool front, struct uc_struct *uc)
{
    uint64_t gap = UINT64_MAX;
    int i;

    for (i = 0; i < TLB_RUNS; i++, known++) {
        if (known->bytes && known->addend == run->addend) {
            gap = MIN(gap, front ? run->start - known->start - known->bytes
                                 : known->start - run->start - run->bytes);
        }
    }
    return gap / TARGET_PAGE_SIZE;
}

/* The place at offset AT has gone on to a page next to its own ones. */
static void tlb_place_walks(CPUTLBWalks *walks, bool store, uint32_t at)
{
    const uint32_t mark = at % sizeof(CPUTLBPlaces) / sizeof(CPUTLBPlace) %
                              TLB_PLACES + 1;
    uint32_t others;

    walks->in_vain = 0;
    for (others = walks->last[store]; others; others >>= 8) {
        if ((others & 0xff) == mark) {
            return;
        }
    }
    walks->last[store] = walks->last[store] << 8 | mark;
}

/* Generated code has found a page in the table that is in none of the runs, and
 * has put it into the place at offset AT. It may belong to one, though. */
void tlb_page_alone(CPUArchState *env, uint32_t at, uint32_t mmu_idx)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    const bool store =
        at % sizeof(CPUTLBPlaces) >= offsetof(CPUTLBPlaces, place[1]);
    CPUTLBPlace *place = (void *)((char *)env_tlb(env)->places + at);
    CPUTLBRuns *runs = &env_tlb(env)->runs[mmu_idx];
    CPUTLBRun *known = runs->run[store];
    CPUTLBRun run = {place->start, TARGET_PAGE_SIZE, place->addend};
    const unsigned reach = RUN_STEPS << runs->looks[store];
    const uint32_t number = place->start >> TARGET_PAGE_BITS;
    /* one page with each miss since the last look, or less */
    const bool close_by = number - place->looked + place->armed <=
                          place->armed * 2;
    unsigned steps[2] = {reach, reach};
    bool fresh = false, more;
    uint64_t gap;
    int i;

    if (runs->looks[store] < RUN_LOOKS) {
        runs->looks[store]++;
    }
    do {
        more = false;
        for (i = 0; i < TLB_RUNS; i++) {
            if (run_takes(&run, &known[i])) {
                known[i].bytes = 0;
                more = true;
            }
        }
        for (i = 0; i < 2; i++) {
            for (gap = run_gap(known, &run, i, env->uc);
                 gap && steps[i] &&
                 run_takes_page(env, mmu_idx, store, &run, i, &fresh); gap--) {
                steps[i]--;
                more = true;
            }
        }
    } while (more);

    /* Pages that lie far apart, or more runs in turn than there is room for:
     * less and less of that. */
    place->armed = fresh && close_by ? 1 : MIN(place->armed * 2, RUN_PATIENCE);
    place->alone = place->armed;
    place->looked = number;
    if (run.bytes == TARGET_PAGE_SIZE) {
        return;
    }
    place->start = run.start;
    place->room = run.bytes - place->behind;
    tlb_place_walks(&env_tlb(env)->walks[mmu_idx], store, at);
    for (i = 0; i < TLB_RUNS && known[i].bytes; i++) {}
    if (i == TLB_RUNS) {
        i = runs->next[store];
        runs->next[store] = (i + 1) % TLB_RUNS;
    }
    known[i] = run;
}

/* PAGE has got the entry NOW. As programs that go through memory ask for one
 * new page after the other, a place that holds the pages in front of it or
 * behind it takes it as well, if it has gone on like that before. The list of
 * the runs does not know that yet. */
static void tlb_page_comes(CPUArchState *env, int mmu_idx, target_ulong page,
                           CPUTLBEntry *now)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    CPUTLBRuns *runs = &env_tlb(env)->runs[mmu_idx];
    CPUTLBWalks *walks = &env_tlb(env)->walks[mmu_idx];
    CPUTLBPlace *place = env_tlb(env)->places[runs->bank - 1].place[0];
    const uint64_t size = TARGET_PAGE_SIZE;
    uint32_t last;
    int store;

    /* Nothing goes on from the last address to the first one. */
    if ((uint64_t)page + size <= size) {
        return;
    }
    walks->in_vain++;
    for (store = 0; store < 2; store++, place += TLB_PLACES) {
        if ((store ? tlb_addr_write(now) : now->addr_read) != page) {
            continue;
        }
        for (last = walks->last[store]; last; last >>= 8) {
            CPUTLBPlace *walk = &place[(last & 0xff) - 1];
            const uint64_t at = page - walk->start;

            if ((at == walk->room + walk->behind || at == -size) &&
                walk->addend == now->addend && walk->room) {
                walk->start = MIN(walk->start, page);
                walk->room += size;
                walks->in_vain = 0;
                now->taken |= 1 << store;
            }
        }
    }
    if (walks->in_vain == WALK_PATIENCE) {
        memset(walks, 0, sizeof(*walks));
    }
}
#endif

/* All entries of the table go or can have got another meaning, and with them
 * what generated code has found there. */
static void tlb_forget_places(CPUArchState *env, int mmu_idx)
{
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    CPUTLBRuns *runs = &env_tlb(env)->runs[mmu_idx];
    int store, i;

    if (runs->held == 0) {
        return;
    }
    runs->held = 0;
    memset(runs->looks, 0, sizeof(runs->looks));
    memset(runs->run, 0, sizeof(runs->run));
    for (store = 0; store < 2; store++) {
        CPUTLBPlace *place = env_tlb(env)->places[runs->bank - 1].place[store];

        for (i = 0; i < runs->used[store]; i++, place++) {
            if (place->room) {
                place->room = 0;
                place_starts(place);
            }
        }
    }
#endif
}

/* The same for the entry of one page, and for those of the HOLDERS who have it:
 * bit 0 is about loads, bit 1 about stores. NOW is its new one, or NULL. */
static inline void tlb_forget_page(CPUArchState *env, int mmu_idx,
                                   target_ulong page, unsigned holders,
                                   const CPUTLBEntry *now)
{
#ifdef TCG_TARGET_HAS_RECENT_PAGES
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif

    if (env_tlb(env)->runs[mmu_idx].held == 0) {
        return;
    }
    if (holders & 1) {
        tlb_forget_run(env, mmu_idx, false, page, TARGET_PAGE_SIZE, false, now);
    }
    if (holders & 2) {
        tlb_forget_run(env, mmu_idx, true, page, TARGET_PAGE_SIZE, false, now);
    }
#endif
}

/* Who may hold pages that had the slot of ENTRY before */
static inline unsigned tlb_holds_others(const CPUTLBEntry *entry)
{
    return entry->others == UINT8_MAX ? 0 : entry->others;
}

/* PAGE has got the entry NOW, and those are its HOLDERS from before. */
static inline void tlb_page_enters(CPUArchState *env, int mmu_idx,
                                   target_ulong page, CPUTLBEntry *now,
                                   unsigned holders)
{
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    const CPUTLB *tlb = env_tlb(env);

    if (tlb->runs[mmu_idx].held) {
        if (holders) {
            tlb_forget_page(env, mmu_idx, page, holders, now);
        }
        if (tlb->walks[mmu_idx].last[0] | tlb->walks[mmu_idx].last[1]) {
            tlb_page_comes(env, mmu_idx, page, now);
        }
    }
#endif
}

/* The same for stores to memory of the host that has to be watched now. */
static inline void tlb_forget_stores(CPUArchState *env, int mmu_idx,
                                     uintptr_t start, uintptr_t length)
{
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    if (env_tlb(env)->runs[mmu_idx].held) {
        tlb_forget_run(env, mmu_idx, true, start, length, true, NULL);
    }
#endif
}

static void tlb_flush_one_mmuidx_locked(CPUArchState *env, int mmu_idx,
                                        int64_t now)
{
    CPUTLBDesc *desc = &env_tlb(env)->d[mmu_idx];
    CPUTLBDescFast *fast = &env_tlb(env)->f[mmu_idx];

    env_tlb(env)->c.changes++;
    tlb_forget_places(env, mmu_idx);
    /* The initial table has no useful occupancy history yet. */
    if (tlb_n_entries(fast) > TLB_INITIAL_ENTRIES) {
        tlb_mmu_resize_locked(env->uc, desc, fast, now);
    }
    tlb_mmu_flush_locked(desc, fast);
}

static void tlb_mmu_init(CPUTLBDesc *desc, CPUTLBDescFast *fast, int64_t now)
{
    size_t n_entries = 1 << CPU_TLB_DYN_DEFAULT_BITS;

    tlb_window_reset(desc, now, 0);
    desc->n_used_entries = 0;
#ifdef TARGET_I386
    /* Reserve normal capacity, but initialize only the first slots until
     * another translation needs this MMU mode. Both generated and
     * interpreted lookups use the mask to determine the visible slots. */
    fast->mask = (TLB_INITIAL_ENTRIES - 1) << CPU_TLB_ENTRY_BITS;
#else
    fast->mask = (n_entries - 1) << CPU_TLB_ENTRY_BITS;
#endif
    tlb_set_storage(desc, fast, qemu_oom_check(tlb_new_storage(n_entries)),
                    n_entries);
    memset(fast->table, -1, sizeof_tlb(fast));
    memset(desc->vtable, -1, sizeof(desc->vtable));
    desc->vindex = 0;
    tlb_mmu_flush_locked(desc, fast);
}

static inline void tlb_n_used_entries_inc(CPUArchState *env, uintptr_t mmu_idx)
{
    env_tlb(env)->d[mmu_idx].n_used_entries++;
}

static inline void tlb_n_used_entries_dec(CPUArchState *env, uintptr_t mmu_idx)
{
    env_tlb(env)->d[mmu_idx].n_used_entries--;
}

static void refresh_tlb_hooks(struct uc_struct *uc);

void tlb_init(CPUState *cpu)
{
    CPUArchState *env = cpu->env_ptr;
    int64_t now = get_clock_realtime();
    int i;

    cpu->uc->refresh_tlb_hooks = refresh_tlb_hooks;
    /* All tlbs are initialized flushed. */
    env_tlb(env)->c.dirty = 0;

    for (i = 0; i < NB_MMU_MODES; i++) {
        tlb_mmu_init(&env_tlb(env)->d[i], &env_tlb(env)->f[i], now);
    }
}

/* flush_all_helper: run fn across all cpus
 *
 * If the wait flag is set then the src cpu's helper will be queued as
 * "safe" work and the loop exited creating a synchronisation point
 * where all queued work will be finished before execution starts
 * again.
 */
static void flush_all_helper(CPUState *src, run_on_cpu_func fn,
                             run_on_cpu_data d)
{
#if 0
    CPUState *cpu;

    CPU_FOREACH(cpu) {
        if (cpu != src) {
            // async_run_on_cpu(cpu, fn, d);
            fn(cpu, d);
        }
    }
#endif
}

static void tlb_flush_by_mmuidx_async_work(CPUState *cpu, run_on_cpu_data data)
{
    CPUArchState *env = cpu->env_ptr;
    uint16_t asked = data.host_int;
    uint16_t all_dirty, work, to_clean;
    int64_t now;

    all_dirty = env_tlb(env)->c.dirty;
    to_clean = asked & all_dirty;
    /* Only resizing an active TLB needs a window timestamp. */
    now = to_clean ? get_clock_realtime() : 0;
    all_dirty &= ~to_clean;
    env_tlb(env)->c.dirty = all_dirty;

    for (work = to_clean; work != 0; work &= work - 1) {
        int mmu_idx = ctz32(work);
        tlb_flush_one_mmuidx_locked(env, mmu_idx, now);
    }

    /* Memory setup can flush several times before any code has been
     * emitted. Only the TLB itself can contain entries at that point. */
    if (cpu->uc->tcg_ctx->code_gen_prologue) {
        cpu_tb_jmp_cache_clear(cpu);
#ifdef TARGET_I386
        x86_unlink_pages(cpu);
#endif
    }

    if (to_clean == ALL_MMUIDX_BITS) {
        env_tlb(env)->c.full_flush_count = env_tlb(env)->c.full_flush_count + 1;
    } else {
        env_tlb(env)->c.part_flush_count = env_tlb(env)->c.part_flush_count + ctpop16(to_clean);
        if (to_clean != asked) {
            env_tlb(env)->c.elide_flush_count = env_tlb(env)->c.elide_flush_count + ctpop16(asked & ~to_clean);
        }
    }
}

void tlb_flush_by_mmuidx(CPUState *cpu, uint16_t idxmap)
{
    //if (cpu->created && !qemu_cpu_is_self(cpu)) {
    //    tlb_flush_by_mmuidx_async_work(cpu, RUN_ON_CPU_HOST_INT(idxmap));
    //} else {
        tlb_flush_by_mmuidx_async_work(cpu, RUN_ON_CPU_HOST_INT(idxmap));
    //}
}

void tlb_flush(CPUState *cpu)
{
    tlb_flush_by_mmuidx(cpu, ALL_MMUIDX_BITS);
}

void tlb_flush_by_mmuidx_all_cpus(CPUState *src_cpu, uint16_t idxmap)
{
    const run_on_cpu_func fn = tlb_flush_by_mmuidx_async_work;

    flush_all_helper(src_cpu, fn, RUN_ON_CPU_HOST_INT(idxmap));
    fn(src_cpu, RUN_ON_CPU_HOST_INT(idxmap));
}

void tlb_flush_all_cpus(CPUState *src_cpu)
{
    tlb_flush_by_mmuidx_all_cpus(src_cpu, ALL_MMUIDX_BITS);
}

void tlb_flush_by_mmuidx_all_cpus_synced(CPUState *src_cpu, uint16_t idxmap)
{
    const run_on_cpu_func fn = tlb_flush_by_mmuidx_async_work;

    flush_all_helper(src_cpu, fn, RUN_ON_CPU_HOST_INT(idxmap));
    fn(src_cpu, RUN_ON_CPU_HOST_INT(idxmap));
}

void tlb_flush_all_cpus_synced(CPUState *src_cpu)
{
    tlb_flush_by_mmuidx_all_cpus_synced(src_cpu, ALL_MMUIDX_BITS);
}

static inline bool tlb_hit_page_anyprot(struct uc_struct *uc, CPUTLBEntry *tlb_entry,
                                        target_ulong page)
{
    return tlb_hit_page(uc, tlb_entry->addr_read, page) ||
           tlb_hit_page(uc, tlb_addr_write(tlb_entry), page) ||
           tlb_hit_page(uc, tlb_entry->addr_code, page);
}

/**
 * tlb_entry_is_empty - return true if the entry is not in use
 * @te: pointer to CPUTLBEntry
 */
static inline bool tlb_entry_is_empty(const CPUTLBEntry *te)
{
    return te->addr_read == -1 && te->addr_write == -1 && te->addr_code == -1;
}

/* The page of an entry that is in use, with the flags of one kind of access. */
static inline target_ulong tlb_entry_tag(const CPUTLBEntry *entry)
{
    return entry->addr_read != -1    ? entry->addr_read
           : entry->addr_write != -1 ? entry->addr_write
                                     : entry->addr_code;
}

/* Hooks are inclusive physical-address ranges. The fast path compares a
 * virtual page tag, so classify its backing page here, not at translation
 * time. The helper still checks the exact starting byte of each access. */
static bool hook_on_page(const struct list *hooks, hwaddr first, hwaddr last)
{
    const struct list_item *item;

    for (item = hooks->head; item; item = item->next) {
        const struct hook *hook = item->data;
        if (!hook->to_delete &&
            (hook->begin > hook->end ||
             (hook->begin <= last && hook->end >= first))) {
            return true;
        }
    }
    return false;
}

static void set_hook_tags(struct uc_struct *uc, CPUTLBEntry *entry)
{
    hwaddr first = entry->paddr;
    hwaddr last = first | (TARGET_PAGE_SIZE - 1);

    if (entry->hook_slow & PAGE_READ) {
        entry->addr_read &= ~TLB_FORCE_SLOW;
    }
    if (entry->hook_slow & PAGE_WRITE) {
        entry->addr_write &= ~TLB_FORCE_SLOW;
    }
    entry->hook_slow = 0;

    if (!(entry->addr_read & (TLB_FORCE_SLOW | TLB_MMIO)) &&
        (hook_on_page(&uc->hook[UC_HOOK_MEM_READ_IDX], first, last) ||
         hook_on_page(&uc->hook[UC_HOOK_MEM_READ_AFTER_IDX], first, last))) {
        entry->addr_read |= TLB_FORCE_SLOW;
        entry->hook_slow |= PAGE_READ;
    }
    if (!(entry->addr_write & (TLB_FORCE_SLOW | TLB_MMIO)) &&
        (hook_on_page(&uc->hook[UC_HOOK_MEM_WRITE_IDX], first, last) ||
         hook_on_page(&uc->hook[UC_HOOK_MEM_WRITE_AFTER_IDX], first, last))) {
        entry->addr_write |= TLB_FORCE_SLOW;
        entry->hook_slow |= PAGE_WRITE;
    }
}

/* Keep virtual translations (and user TLB-fill callbacks) intact when
 * changing observers, including entries currently in the victim cache. */
static void refresh_tlb_hooks(struct uc_struct *uc)
{
    CPUArchState *env = uc->cpu->env_ptr;
    CPUTLB *tlb = env_tlb(env);
    unsigned mask;

    tlb->c.changes++;
    for (mask = tlb->c.dirty; mask; mask &= mask - 1) {
        int idx = ctz32(mask);
        CPUTLBDescFast *fast = &tlb->f[idx];
        size_t slot, n, i;

        tlb_forget_places(env, idx);
        for (slot = 0; (n = tlb_next_used(&tlb->d[idx], fast, &slot)) != 0;
             slot += n) {
            for (i = slot; i < slot + n; ++i) {
                if (!tlb_entry_is_empty(&fast->table[i])) {
                    set_hook_tags(uc, &fast->table[i]);
                }
            }
        }
        for (i = 0; i < CPU_VTLB_SIZE; ++i) {
            CPUTLBEntry *entry = &tlb->d[idx].vtable[i];
            if (!tlb_entry_is_empty(entry)) {
                set_hook_tags(uc, entry);
            }
        }
    }
}

/* Called with tlb_c.lock held */
static inline bool tlb_flush_entry_locked(struct uc_struct *uc, CPUTLBEntry *tlb_entry,
                                          target_ulong page)
{
    if (tlb_hit_page_anyprot(uc, tlb_entry, page)) {
        const uint8_t others = tlb_entry->others;

        memset(tlb_entry, -1, sizeof(*tlb_entry));
        tlb_entry->others = others;
        return true;
    }
    return false;
}

/* The slots of the victim table that may have PAGE, slot N as bit 8 * N + 7:
 * those with its byte in CPUTLBDesc.victims. Another page seldom has the same,
 * so mostly there is no such slot when the page is not there. */
static inline uint64_t tlb_victim_slots(struct uc_struct *uc,
                                        const CPUTLBDesc *desc,
                                        target_ulong page)
{
    const uint64_t ones = 0x0101010101010101;
    const uint64_t differ =
        desc->victims ^ ((page >> TARGET_PAGE_BITS) & 0xff) * ones;

    if (desc->vindex == 0) {
        return 0; /* Nothing has been evicted since the last flush. */
    }
    /* Each byte that is zero, and at times one above it that is not. That does
     * no harm: the tags of the slots are compared as well. */
    return (differ - ones) & ~differ & ones << 7;
}

/* Slot VIDX of the victim table gets the page of ENTRY. */
static inline void tlb_note_victim(struct uc_struct *uc, CPUTLBDesc *desc,
                                   size_t vidx, const CPUTLBEntry *entry)
{
    const target_ulong page = tlb_entry_tag(entry) >> TARGET_PAGE_BITS;
    const uint64_t differ = (desc->victims >> 8 * vidx ^ page) & 0xff;

    desc->victims ^= differ << 8 * vidx;
}

/* Called with tlb_c.lock held */
static inline void tlb_flush_vtlb_page_locked(CPUArchState *env, int mmu_idx,
                                              target_ulong page)
{
    CPUTLBDesc *d = &env_tlb(env)->d[mmu_idx];
    uint64_t slots;

    // assert_cpu_is_self(env_cpu(env));
    for (slots = tlb_victim_slots(env->uc, d, page); slots;
         slots &= slots - 1) {
        CPUTLBEntry *entry = &d->vtable[ctz64(slots) / 8];

        /* One tag tells: those that are in use are of the same page. */
        if (tlb_hit_page(env->uc, tlb_entry_tag(entry), page)) {
            memset(entry, -1, sizeof(*entry));
            tlb_n_used_entries_dec(env, mmu_idx);
        }
    }
}

/* Returns whether that was a part of a large page, of which nothing stays. */
static bool tlb_flush_page_locked(CPUArchState *env, int midx,
                                  target_ulong page)
{
    target_ulong lp_addr = env_tlb(env)->d[midx].large_page_addr;
    target_ulong lp_mask = env_tlb(env)->d[midx].large_page_mask;
    CPUTLBEntry *entry = tlb_entry(env, midx, page);
    unsigned holders = tlb_holds_others(entry);

    env_tlb(env)->c.changes++;
    /* Check if we need to flush due to large pages.  */
    if ((page & lp_mask) == lp_addr) {
        tlb_flush_one_mmuidx_locked(env, midx, get_clock_realtime());
        return true;
    }
    if (tlb_hit_page_anyprot(env->uc, entry, page)) {
        holders |= entry->taken | entry->in_run;
    }
    if (holders) {
        tlb_forget_page(env, midx, page, holders, NULL);
    }
    if (tlb_flush_entry_locked(env->uc, entry, page)) {
        tlb_n_used_entries_dec(env, midx);
    }
    tlb_flush_vtlb_page_locked(env, midx, page);
    return false;
}

/* Blocks are found by virtual address: those of all the pages that a flush
 * has removed must be looked up again. */
static void tlb_flush_jmp_cache(CPUState *cpu, target_ulong addr, bool large)
{
    if (large) {
        cpu_tb_jmp_cache_clear(cpu);
#ifdef TARGET_I386
        x86_unlink_pages(cpu);
#endif
    } else {
        tb_flush_jmp_cache(cpu, addr);
    }
}

/**
 * tlb_flush_page_by_mmuidx_async_0:
 * @cpu: cpu on which to flush
 * @addr: page of virtual address to flush
 * @idxmap: set of mmu_idx to flush
 *
 * Helper for tlb_flush_page_by_mmuidx and friends, flush one page
 * at @addr from the tlbs indicated by @idxmap from @cpu.
 */
static void tlb_flush_page_by_mmuidx_async_0(CPUState *cpu,
                                             target_ulong addr,
                                             uint16_t idxmap)
{
    CPUArchState *env = cpu->env_ptr;
    bool large = false;

    /* A mode that has got no page since all of it was flushed has none. */
    for (idxmap &= env_tlb(env)->c.dirty; idxmap; idxmap &= idxmap - 1) {
        large |= tlb_flush_page_locked(env, ctz32(idxmap), addr);
    }

    tlb_flush_jmp_cache(cpu, addr, large);
}

/**
 * tlb_flush_page_by_mmuidx_async_1:
 * @cpu: cpu on which to flush
 * @data: encoded addr + idxmap
 *
 * Helper for tlb_flush_page_by_mmuidx and friends, called through
 * async_run_on_cpu.  The idxmap parameter is encoded in the page
 * offset of the target_ptr field.  This limits the set of mmu_idx
 * that can be passed via this method.
 */
static void tlb_flush_page_by_mmuidx_async_1(CPUState *cpu,
                                             run_on_cpu_data data)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = cpu->uc;
#endif
    target_ulong addr_and_idxmap = (target_ulong) data.target_ptr;
    target_ulong addr = addr_and_idxmap & TARGET_PAGE_MASK;
    uint16_t idxmap = addr_and_idxmap & ~TARGET_PAGE_MASK;

    tlb_flush_page_by_mmuidx_async_0(cpu, addr, idxmap);
}

typedef struct {
    target_ulong addr;
    uint16_t idxmap;
} TLBFlushPageByMMUIdxData;

/**
 * tlb_flush_page_by_mmuidx_async_2:
 * @cpu: cpu on which to flush
 * @data: allocated addr + idxmap
 *
 * Helper for tlb_flush_page_by_mmuidx and friends, called through
 * async_run_on_cpu.  The addr+idxmap parameters are stored in a
 * TLBFlushPageByMMUIdxData structure that has been allocated
 * specifically for this helper.  Free the structure when done.
 */
static void tlb_flush_page_by_mmuidx_async_2(CPUState *cpu,
                                             run_on_cpu_data data)
{
    TLBFlushPageByMMUIdxData *d = data.host_ptr;

    tlb_flush_page_by_mmuidx_async_0(cpu, d->addr, d->idxmap);
    g_free(d);
}

void tlb_flush_page_by_mmuidx(CPUState *cpu, target_ulong addr, uint16_t idxmap)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = cpu->uc;
#endif

    /* This should already be page aligned */
    addr &= TARGET_PAGE_MASK;

    // if (qemu_cpu_is_self(cpu)) {
        tlb_flush_page_by_mmuidx_async_0(cpu, addr, idxmap);
    //}
#if 0
    else if (idxmap < TARGET_PAGE_SIZE) {
        /*
         * Most targets have only a few mmu_idx.  In the case where
         * we can stuff idxmap into the low TARGET_PAGE_BITS, avoid
         * allocating memory for this operation.
         */
        tlb_flush_page_by_mmuidx_async_1(cpu, RUN_ON_CPU_TARGET_PTR(addr | idxmap));
    } else {
        TLBFlushPageByMMUIdxData *d = g_new(TLBFlushPageByMMUIdxData, 1);

        /* Otherwise allocate a structure, freed by the worker.  */
        d->addr = addr;
        d->idxmap = idxmap;
        tlb_flush_page_by_mmuidx_async_2(cpu, RUN_ON_CPU_HOST_PTR(d));
    }
#endif
}

void tlb_flush_page(CPUState *cpu, target_ulong addr)
{
    tlb_flush_page_by_mmuidx(cpu, addr, ALL_MMUIDX_BITS);
}

static bool tlb_flush_entry_bits_locked(struct uc_struct *uc,
                                        CPUTLBEntry *entry, target_ulong page,
                                        target_ulong mask)
{
    /* An entry that is not in use has other low bits than a page. */
    if (tlb_hit_page(uc, entry->addr_read & (mask | ~TARGET_PAGE_MASK), page) ||
        tlb_hit_page(uc, tlb_addr_write(entry) & (mask | ~TARGET_PAGE_MASK),
                     page) ||
        tlb_hit_page(uc, entry->addr_code & (mask | ~TARGET_PAGE_MASK), page)) {
        memset(entry, -1, sizeof(*entry));
        return true;
    }
    return false;
}

void tlb_flush_page_bits_by_mmuidx(CPUState *cpu, target_ulong addr,
                                   uint16_t idxmap, unsigned bits)
{
    CPUArchState *env = cpu->env_ptr;
    struct uc_struct *uc = cpu->uc;
    target_ulong mask, page;
    bool large = false;
    int mmu_idx, k;

    if (bits >= TARGET_LONG_BITS) {
        tlb_flush_page_by_mmuidx(cpu, addr, idxmap);
        return;
    }
    env_tlb(env)->c.changes++;
    mask = ((target_ulong)1 << bits) - 1;
    page = addr & TARGET_PAGE_MASK & mask;
    for (mmu_idx = 0; mmu_idx < NB_MMU_MODES; mmu_idx++) {
        CPUTLBDesc *d = &env_tlb(env)->d[mmu_idx];

        if (!((idxmap >> mmu_idx) & 1)) {
            continue;
        }
        tlb_forget_places(env, mmu_idx);
        /* The tag is no part of a page's place in the table. */
        if (((page ^ d->large_page_addr) & d->large_page_mask & mask) == 0) {
            tlb_flush_one_mmuidx_locked(env, mmu_idx, get_clock_realtime());
            large = true;
            continue;
        }
        if (tlb_flush_entry_bits_locked(uc, tlb_entry(env, mmu_idx, page), page,
                                        mask)) {
            tlb_n_used_entries_dec(env, mmu_idx);
        }
        for (k = 0; k < CPU_VTLB_SIZE; k++) {
            if (tlb_flush_entry_bits_locked(uc, &d->vtable[k], page, mask)) {
                tlb_n_used_entries_dec(env, mmu_idx);
            }
        }
    }
    tlb_flush_jmp_cache(cpu, addr, large);
}

void tlb_flush_page_by_mmuidx_all_cpus(CPUState *src_cpu, target_ulong addr,
                                       uint16_t idxmap)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = src_cpu->uc;
#endif

    /* This should already be page aligned */
    addr &= TARGET_PAGE_MASK;

    /*
     * Allocate memory to hold addr+idxmap only when needed.
     * See tlb_flush_page_by_mmuidx for details.
     */
    if (idxmap < TARGET_PAGE_SIZE) {
        flush_all_helper(src_cpu, tlb_flush_page_by_mmuidx_async_1,
                         RUN_ON_CPU_TARGET_PTR(addr | idxmap));
    } else {
#if 0
        CPUState *dst_cpu;

        /* Allocate a separate data block for each destination cpu.  */
        CPU_FOREACH(dst_cpu) {
            if (dst_cpu != src_cpu) {
                TLBFlushPageByMMUIdxData *d
                    = g_new(TLBFlushPageByMMUIdxData, 1);

                d->addr = addr;
                d->idxmap = idxmap;
                tlb_flush_page_by_mmuidx_async_2(dst_cpu, RUN_ON_CPU_HOST_PTR(d));
            }
        }
#endif
    }

    tlb_flush_page_by_mmuidx_async_0(src_cpu, addr, idxmap);
}

void tlb_flush_page_all_cpus(CPUState *src, target_ulong addr)
{
    tlb_flush_page_by_mmuidx_all_cpus(src, addr, ALL_MMUIDX_BITS);
}

void tlb_flush_page_by_mmuidx_all_cpus_synced(CPUState *src_cpu,
                                              target_ulong addr,
                                              uint16_t idxmap)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = src_cpu->uc;
#endif

    /* This should already be page aligned */
    addr &= TARGET_PAGE_MASK;

    /*
     * Allocate memory to hold addr+idxmap only when needed.
     * See tlb_flush_page_by_mmuidx for details.
     */
    if (idxmap < TARGET_PAGE_SIZE) {
        flush_all_helper(src_cpu, tlb_flush_page_by_mmuidx_async_1,
                         RUN_ON_CPU_TARGET_PTR(addr | idxmap));
        tlb_flush_page_by_mmuidx_async_1(src_cpu, RUN_ON_CPU_TARGET_PTR(addr | idxmap));
    } else {
        //CPUState *dst_cpu;
        TLBFlushPageByMMUIdxData *d;

#if 0
        /* Allocate a separate data block for each destination cpu.  */
        CPU_FOREACH(dst_cpu) {
            if (dst_cpu != src_cpu) {
                d = g_new(TLBFlushPageByMMUIdxData, 1);
                d->addr = addr;
                d->idxmap = idxmap;
                tlb_flush_page_by_mmuidx_async_2(dst_cpu, RUN_ON_CPU_HOST_PTR(d));
            }
        }
#endif

        d = g_new(TLBFlushPageByMMUIdxData, 1);
        d->addr = addr;
        d->idxmap = idxmap;
        tlb_flush_page_by_mmuidx_async_2(src_cpu, RUN_ON_CPU_HOST_PTR(d));
    }
}

void tlb_flush_page_all_cpus_synced(CPUState *src, target_ulong addr)
{
    tlb_flush_page_by_mmuidx_all_cpus_synced(src, addr, ALL_MMUIDX_BITS);
}

/* Detect writes to newly translated RAM via any virtual mapping. */
void tlb_protect_code(struct uc_struct *uc, ram_addr_t ram_addr)
{
    /* A writable alias can have a different virtual page, MMU index or
     * execute permission. Re-arm all translations of the backing page
     * once, when the first TB is linked, including observer-tagged ones. */
    uintptr_t host = (uintptr_t)qemu_map_ram_ptr(uc, NULL, ram_addr);
    tlb_reset_dirty(uc->cpu, host, TARGET_PAGE_SIZE);
}

/* update the TLB so that writes in physical page 'phys_addr' are no longer
   tested for self modifying code */
void tlb_unprotect_code(struct uc_struct *uc, ram_addr_t ram_addr)
{
    cpu_physical_memory_set_dirty_flag(ram_addr, DIRTY_MEMORY_CODE);
}


/*
 * Dirty write flag handling
 *
 * When the TCG code writes to a location it looks up the address in
 * the TLB and uses that data to compute the final address. If any of
 * the lower bits of the address are set then the slow path is forced.
 * There are a number of reasons to do this but for normal RAM the
 * most usual is detecting writes to code regions which may invalidate
 * generated code.
 *
 * Called with tlb_c.lock held.
 */
static void tlb_reset_dirty_range_locked(struct uc_struct *uc, CPUTLBEntry *tlb_entry,
                                         uintptr_t start, uintptr_t length)
{
    target_ulong addr = tlb_entry->addr_write;

    if (!(addr & (TLB_INVALID_MASK | TLB_MMIO | TLB_NOTDIRTY))) {
        uintptr_t host = (uintptr_t)(addr & TARGET_PAGE_MASK) + tlb_entry->addend;
        if (host - start < length || start - host < TARGET_PAGE_SIZE) {
            tlb_entry->addr_write |= TLB_NOTDIRTY;
        }
    }
}

/*
 * Called with tlb_c.lock held.
 * Called only from the vCPU context, i.e. the TLB's owner thread.
 */
static inline void copy_tlb_helper_locked(CPUTLBEntry *d, const CPUTLBEntry *s)
{
    *d = *s;
}

/* Mark writes to the host range without evicting guest translations. */
void tlb_reset_dirty(CPUState *cpu, uintptr_t start, uintptr_t length)
{
    struct uc_struct *uc = cpu->uc;
    CPUArchState *env = cpu->env_ptr;
    CPUTLB *tlb = env_tlb(env);
    unsigned mask;

    tlb->c.changes++;
    for (mask = tlb->c.dirty; mask; mask &= mask - 1) {
        int idx = ctz32(mask);
        CPUTLBDescFast *fast = &tlb->f[idx];
        size_t slot, n, i;

        tlb_forget_stores(env, idx, start, length);
        for (slot = 0; (n = tlb_next_used(&tlb->d[idx], fast, &slot)) != 0;
             slot += n) {
            for (i = slot; i < slot + n; ++i) {
                tlb_reset_dirty_range_locked(uc, &fast->table[i], start,
                                             length);
            }
        }
        for (i = 0; i < CPU_VTLB_SIZE; ++i) {
            tlb_reset_dirty_range_locked(uc, &tlb->d[idx].vtable[i],
                                         start, length);
        }
    }
}

/* Our TLB does not support large pages, so remember the area covered by
   large pages and trigger a full TLB flush if these are invalidated.  */
static void tlb_add_large_page(CPUArchState *env, int mmu_idx,
                               target_ulong vaddr, target_ulong size)
{
    target_ulong lp_addr = env_tlb(env)->d[mmu_idx].large_page_addr;
    target_ulong lp_mask = ~(size - 1);

    if (lp_addr == (target_ulong)-1) {
        /* No previous large page.  */
        lp_addr = vaddr;
    } else {
        /* Extend the existing region to include the new page.
           This is a compromise between unnecessary flushes and
           the cost of maintaining a full variable size TLB.  */
        lp_mask &= env_tlb(env)->d[mmu_idx].large_page_mask;
        while (((lp_addr ^ vaddr) & lp_mask) != 0) {
            lp_mask <<= 1;
        }
    }
    env_tlb(env)->d[mmu_idx].large_page_addr = lp_addr & lp_mask;
    env_tlb(env)->d[mmu_idx].large_page_mask = lp_mask;
}

#ifdef TARGET_I386
/* The first mapping may already be executable, observed or a virtual
 * alias. Move its exact tags and I/O metadata to the normal direct-map
 * slot without a new translation or a second user fill callback. */
static void tlb_expand_initial(CPUArchState *env, int mmu_idx)
{
    CPUTLBDescFast *fast = &env_tlb(env)->f[mmu_idx];
    CPUTLBDesc *desc = &env_tlb(env)->d[mmu_idx];
    CPUTLBEntry *table = fast->table;
    size_t capacity = 1 << CPU_TLB_DYN_DEFAULT_BITS;
    unsigned from = 0;

    while (tlb_entry_is_empty(&table[from])) {
        if (++from == TLB_INITIAL_ENTRIES) {
            return;
        }
    }
    const CPUTLBEntry *first = &table[from];
    memset(table + TLB_INITIAL_ENTRIES, -1,
           (capacity - TLB_INITIAL_ENTRIES) * sizeof(*table));
    fast->mask = (capacity - 1) << CPU_TLB_ENTRY_BITS;
    unsigned slot = tlb_index(env, mmu_idx, tlb_entry_tag(first));
    memset(desc->used, 0, tlb_marks_size(capacity));
    tlb_mark_slot(desc, fast, slot);
    if (slot != from) {
        copy_tlb_helper_locked(&table[slot], first);
        desc->iotlb[slot] = desc->iotlb[from];
        memset(&table[from], -1, sizeof(*table));
    }
}
#endif

/* A table that is too small grows up to these sizes between two flushes:
 * because the program uses more pages than it has slots for, or because two
 * pages share a slot. A page has 64 bytes in it, and 16 in the iotlb. */
#define TLB_GROWS_TO_BITS MIN(16, CPU_TLB_DYN_MAX_BITS)
#define TLB_PARTS_PAGES_BITS MIN(14, CPU_TLB_DYN_MAX_BITS)

/* Gives the table N slots, more than it has, and what it holds the new ones.
 * Nothing is translated again, and no callback is asked. */
static void tlb_grow(CPUArchState *env, int mmu_idx, size_t n)
{
    CPUTLBDesc *desc = &env_tlb(env)->d[mmu_idx];
    CPUTLBDescFast *fast = &env_tlb(env)->f[mmu_idx];
    CPUTLBDescFast old = *fast;
    const CPUIOTLBEntry *old_iotlb = desc->iotlb;
    void *old_storage = desc->storage;
    void *storage = tlb_new_storage(n);
    size_t i;

    if (!storage) {
        desc->n_evicted = 0; /* The program goes on with what there is. */
        return;
    }
    fast->mask = (n - 1) << CPU_TLB_ENTRY_BITS;
    tlb_set_storage(desc, fast, storage, n);
    memset(fast->table, -1, sizeof_tlb(fast));
    for (i = 0; i < tlb_n_entries(&old); i++) {
        const CPUTLBEntry *entry = &old.table[i];

        if (!tlb_entry_is_empty(entry)) {
            const size_t slot = tlb_index(env, mmu_idx, tlb_entry_tag(entry));

            copy_tlb_helper_locked(&fast->table[slot], entry);
            desc->iotlb[slot] = old_iotlb[i];
            tlb_mark_slot(desc, fast, slot);
        }
    }
    g_free(old_storage);
    desc->n_evicted = 0;
    desc->n_victim_hits = 0;
    desc->n_peeks = 0;
    /* Pages without an entry may find an empty slot now. */
    tlb_forget_places(env, mmu_idx);
}

/* Lets the table grow until PAGE has a slot of its own and the page that has
 * the slot now another, if it does not get too large for that and COST, in
 * accesses to the victim table, was as much as the new table will be. */
static void tlb_part_pages(CPUArchState *env, int mmu_idx, target_ulong page,
                           size_t cost)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    const CPUTLBEntry *entry = tlb_entry(env, mmu_idx, page);
    int bits;

    if (tlb_entry_is_empty(entry)) {
        return;
    }
    bits = ctz64((uint64_t)(page ^ tlb_entry_tag(entry)) >> TARGET_PAGE_BITS);
    if (bits < TLB_PARTS_PAGES_BITS && cost >= (size_t)1 << bits >> 1) {
        tlb_grow(env, mmu_idx, (size_t)2 << bits);
    }
}

/* PAGE needs the slot of another page. When this has happened as often as
 * there are slots, the table is too small for what the program uses. The new
 * one costs less than the look-ups that led to it, so a program that never
 * comes back to a page loses little. */
static void tlb_make_room(CPUArchState *env, int mmu_idx, target_ulong page)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    CPUTLBDesc *desc = &env_tlb(env)->d[mmu_idx];
    const size_t n = tlb_n_entries(&env_tlb(env)->f[mmu_idx]);
    const size_t most = (size_t)1 << TLB_GROWS_TO_BITS;

    if (++desc->n_evicted < n || n >= most) {
        return;
    }
    if (desc->n_used_entries >= n / 4) {
        tlb_grow(env, mmu_idx, MIN(4 * n, most));
    } else {
        tlb_part_pages(env, mmu_idx, page, 4 * desc->n_evicted);
    }
}

/* A page can be executable without holding translated code. The first
 * translation protects existing entries. Keep trapping writes to aliases,
 * snapshots and ranges that cover two backing pages. */
static inline bool first_write_needs_check(uc_engine *uc,
                                           const MemoryRegion *mr,
                                           ram_addr_t addr)
{
    if (mr->ram_block->host_aliases || uc_snapshot_holds(uc, mr)) {
        return true;
    }
    return (mr->perms & UC_PROT_EXEC) &&
           ((addr & (TARGET_PAGE_SIZE - 1)) || tb_page_has_code(uc, addr));
}

/* Add a new TLB entry. At most one entry for a given virtual address
 * is permitted. Only a single TARGET_PAGE_SIZE region is mapped, the
 * supplied size is only used by tlb_flush_page.
 *
 * Called from TCG-generated code, which is under an RCU read-side
 * critical section.
 */
void tlb_set_page_with_attrs(CPUState *cpu, target_ulong vaddr,
                             hwaddr paddr, MemTxAttrs attrs, int prot,
                             int mmu_idx, target_ulong size)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = cpu->uc;
#endif
    CPUArchState *env = cpu->env_ptr;
    CPUTLB *tlb = env_tlb(env);
    CPUTLBDesc *desc = &tlb->d[mmu_idx];
    MemoryRegionSection *section;
    unsigned int index;
    target_ulong address;
    target_ulong read_address;
    target_ulong write_address;
    uintptr_t addend;
    CPUTLBEntry *te;
    hwaddr iotlb, xlat, sz, paddr_page;
    target_ulong vaddr_page;
    int asidx = cpu_asidx_from_attrs(cpu, attrs);
    int wp_flags;
    bool is_ram;

    // assert_cpu_is_self(cpu);

    if (size <= TARGET_PAGE_SIZE) {
        sz = TARGET_PAGE_SIZE;
    } else {
        tlb_add_large_page(env, mmu_idx, vaddr, size);
        sz = size;
    }
    vaddr_page = vaddr & TARGET_PAGE_MASK;
    paddr_page = paddr & TARGET_PAGE_MASK;

    section = address_space_translate_for_iotlb(cpu, asidx, paddr_page,
                                                &xlat, &sz, attrs, &prot);
    assert(sz >= TARGET_PAGE_SIZE);

    address = vaddr_page;
    if (size < TARGET_PAGE_SIZE) {
        /* Repeat the MMU check and TLB fill on every access.  */
        address |= TLB_INVALID_MASK;
    }
    if (attrs.byte_swap) {
        address |= TLB_BSWAP;
    }

    is_ram = memory_region_is_ram(section->mr);
    // is_romd = memory_region_is_romd(section->mr);

    if (is_ram) {
        /* RAM and ROMD both have associated host memory. */
        addend = (uintptr_t)memory_region_get_ram_ptr(section->mr) + xlat;
    } else {
        /* I/O does not; force the host address to NULL. */
        addend = 0;
    }

    write_address = address;
    if (is_ram) {
        iotlb = memory_region_get_ram_addr(section->mr) + xlat;
        if (prot & PAGE_WRITE) {
            if (section->readonly) {
                write_address |= TLB_FORCE_SLOW;
            } else if (first_write_needs_check(cpu->uc, section->mr, iotlb) &&
                       cpu_physical_memory_is_clean(iotlb)) {
                write_address |= TLB_NOTDIRTY;
            }
        }
    } else {
        /* I/O or ROMD */
        iotlb = memory_region_section_get_iotlb(cpu, section) + xlat;
        /*
         * Writes to romd devices must go through MMIO to enable write.
         * Reads to romd devices go through the ram_ptr found above,
         * but of course reads to I/O must go through MMIO.
         */
        write_address |= TLB_MMIO;
        //if (!is_romd) {
            address = write_address;
        //}
    }

    read_address = address;
    if (!(section->mr->perms & UC_PROT_READ)) {
        read_address |= TLB_FORCE_SLOW;
    }
    if (!(section->mr->perms & UC_PROT_WRITE)) {
        write_address |= TLB_FORCE_SLOW;
    }

    wp_flags = cpu_watchpoint_address_matches(cpu, vaddr_page,
                                              TARGET_PAGE_SIZE);

#ifdef TARGET_I386
    if (unlikely(tlb_n_entries(&tlb->f[mmu_idx]) == TLB_INITIAL_ENTRIES)) {
        tlb_expand_initial(env, mmu_idx);
    }
#endif
    index = tlb_index(env, mmu_idx, vaddr_page);
    te = tlb_entry(env, mmu_idx, vaddr_page);

    /* Note that the tlb is no longer clean.  */
    tlb->c.dirty |= 1 << mmu_idx;

    /* Make sure there's no cached translation for the new page.  */
    tlb_flush_vtlb_page_locked(env, mmu_idx, vaddr_page);

    /* Who has taken the page from its entry, who holds others that had this
     * slot, and who may hold the page: here for one whose entry is there and
     * changes. */
    unsigned taken = te->taken | te->in_run, others = tlb_holds_others(te);
    unsigned holders = taken | others;

    /*
     * Only evict the old entry to the victim tlb if it's for a
     * different page; otherwise just overwrite the stale data. That is
     * also so if the entry was good for one access only, TLB_INVALID_MASK.
     */
    if (!tlb_entry_is_empty(te) &&
        ((tlb_entry_tag(te) ^ vaddr_page) & TARGET_PAGE_MASK)) {
        tlb_make_room(env, mmu_idx, vaddr_page);
        index = tlb_index(env, mmu_idx, vaddr_page);
        te = tlb_entry(env, mmu_idx, vaddr_page);
        taken = 0;
        holders = others = tlb_holds_others(te);
        if (!tlb_entry_is_empty(te)) {
            unsigned vidx = desc->vindex % CPU_VTLB_SIZE;
            CPUTLBEntry *tv = &desc->vtable[vidx];

            desc->vindex = vidx + 1;

            /* Evict the old entry into the victim tlb.  */
            if (tlb_entry_is_empty(tv)) {
                tlb_n_used_entries_inc(env, mmu_idx);
            }
            tlb_note_victim(env->uc, desc, vidx, te);
            copy_tlb_helper_locked(tv, te);
            desc->viotlb[vidx] = desc->iotlb[index];
            others |= te->taken | te->in_run;
        }
    }
    if (tlb_entry_is_empty(te)) {
        taken = 0;
        holders = others;
        tlb_n_used_entries_inc(env, mmu_idx);
        tlb_mark_slot(desc, &tlb->f[mmu_idx], index);
    } else {
        tlb->c.changes++;
    }

    /* refill the tlb */
    /*
     * At this point iotlb contains a physical section number in the lower
     * TARGET_PAGE_BITS, and either
     *  + the ram_addr_t of the page base of the target RAM (RAM)
     *  + the offset within section->mr of the page base (I/O, ROMD)
     * We subtract the vaddr_page (which is page aligned and thus won't
     * disturb the low bits) to give an offset which can be added to the
     * (non-page-aligned) vaddr of the eventual memory access to get
     * the MemoryRegion offset for the access. Note that the vaddr we
     * subtract here is that of the page base, and not the same as the
     * vaddr we add back in io_readx()/io_writex()/get_page_addr_code().
     */
    desc->iotlb[index].addr = iotlb - vaddr_page;
    desc->iotlb[index].attrs = attrs;

    /* Now calculate the new entry, in its place: a copy of it would wait for
     * the parts that it is made of. */
    te->addend = addend - vaddr_page;
    te->paddr = paddr_page;
    if (prot & PAGE_READ) {
        if (wp_flags & BP_MEM_READ) {
            read_address |= TLB_WATCHPOINT;
        }
        te->addr_read = read_address;
    } else {
        te->addr_read = -1;
    }

    if (prot & PAGE_EXEC) {
        /* A non-faulting instruction probe may only expose executable RAM.
         * The normal fetch helper still reports the precise access error. */
        if (is_ram && !(section->mr->perms & UC_PROT_EXEC)) {
            address |= TLB_FORCE_SLOW;
        }
        te->addr_code = address;
    } else {
        te->addr_code = -1;
    }

    if (prot & PAGE_WRITE) {
        if (prot & PAGE_WRITE_INV) {
            write_address |= TLB_INVALID_MASK;
        }
        if (wp_flags & BP_MEM_WRITE) {
            write_address |= TLB_WATCHPOINT;
        }
        te->addr_write = write_address;
    } else {
        te->addr_write = -1;
    }

    te->hook_slow = 0;
    te->in_run = 0;
    te->taken = taken;
    te->others = others;
    if (cpu->uc->hook_mask & UC_MEMORY_HOOKS) {
        set_hook_tags(cpu->uc, te);
    }
    tlb_page_enters(env, mmu_idx, vaddr_page, te, holders);

    if (!(prot & (PAGE_READ | PAGE_WRITE | PAGE_EXEC))) {
        /* No access will find it. Only the one under way looks at it, for
         * the physical address where nothing is mapped. */
        tlb_n_used_entries_dec(env, mmu_idx);
    }
}

/* Add a new TLB entry, but without specifying the memory
 * transaction attributes to be used.
 */
void tlb_set_page(CPUState *cpu, target_ulong vaddr,
                  hwaddr paddr, int prot,
                  int mmu_idx, target_ulong size)
{
    tlb_set_page_with_attrs(cpu, vaddr, paddr, MEMTXATTRS_UNSPECIFIED,
                            prot, mmu_idx, size);
}

/*
 * Note: tlb_fill() can trigger a resize of the TLB. This means that all of the
 * caller's prior references to the TLB table (e.g. CPUTLBEntry pointers) must
 * be discarded and looked up again (e.g. via tlb_entry()).
 */
static void tlb_fill(CPUState *cpu, target_ulong addr, int size,
                     MMUAccessType access_type, int mmu_idx, uintptr_t retaddr)
{
    CPUClass *cc = CPU_GET_CLASS(cpu);
#ifndef NDEBUG
    bool ok;

    /*
     * This is not a probe, so only valid return is success; failure
     * should result in exception + longjmp to the cpu loop.
     */
    ok = cc->tlb_fill(cpu, addr, size, access_type, mmu_idx, false, retaddr);
    assert(ok);
#else
    cc->tlb_fill(cpu, addr, size, access_type, mmu_idx, false, retaddr);
#endif
}

/* The copy is large on some targets, and a guest that cannot refuse needs
 * none. */
static QEMU_NOINLINE void request_keeps_env(CPUArchState *env)
{
    struct uc_requested_fill *request = env->uc->requested_fill;

    if (uc_fill_is_for_request(env) && uc_guest_can_refuse_code(env)) {
        if (!request->env) {
            request->env = g_malloc(UC_REQUEST_ENV_SIZE);
        }
        memcpy(request->env, env, UC_REQUEST_ENV_SIZE);
    }
}

/* Comes in front of each fill of the TLB for code. */
static inline void before_code_fill(CPUArchState *env)
{
    if (unlikely(env->uc->requested_fill)) {
        request_keeps_env(env);
    }
}

/* Guest state is restored for the callbacks of an access once. That
 * also rewrites the live state uc_live_state.h describes, such as ARM's
 * IT state. An access that continues after its hooks gives the code its
 * own live state back, and later hooks of the same access see the
 * instruction's again. */
typedef struct HookSync {
    bool done;
#ifdef UC_HAS_LIVE_STATE
    UCLiveState code;
    UCLiveState insn;
#endif
} HookSync;

static inline QEMU_ALWAYS_INLINE void
hook_sync(uc_engine *uc, CPUArchState *env, uintptr_t retaddr, HookSync *sync,
          bool cached)
{
    if (!sync->done && !uc->skip_sync_pc_on_exit && retaddr) {
#ifdef UC_HAS_LIVE_STATE
        uc_live_state_save(env, &sync->code);
#endif
        if (!cached || !restore_cached_opc(uc->tcg_ctx, env, retaddr)) {
            cpu_restore_state(uc->cpu, retaddr, false);
        }
        sync->done = true;
#ifdef UC_HAS_LIVE_STATE
        uc_live_state_save(env, &sync->insn);
    } else if (sync->done) {
        uc_live_state_load(env, &sync->insn);
#endif
    }
}

/* A new observer invalidates the calling block, which can still be
 * running. Check before the access, even for an after hook. */
static inline void first_observer(uc_engine *uc, uintptr_t retaddr,
                                  bool restored)
{
#ifdef UC_HAS_LAZY_FLAGS
    if (unlikely(uc->callbacks_added) && retaddr &&
        !uc->skip_sync_pc_on_exit && uc_has_memory_callbacks(uc)) {
        leave_to_begin_again(uc, retaddr, restored);
    }
#endif
}

/* A hook gave the run a new PC: leave the block now, as the generated
 * code's exit check would, before the access or the block writes anything
 * over the state the hook set. */
QEMU_NORETURN QEMU_NOINLINE void leave_for_new_pc(uc_engine *uc,
                                                  uintptr_t retaddr)
{
    if (uc->nested_level == 1) {
        /* Only the outermost run owns the executable buffer. */
        tb_exec_unlock(uc);
    }
    uc->cpu->tcg_exit_req = 0;
#ifdef TARGET_I386
    if (uc->emu_count > 1 && !uc->count_hook) {
        x86_refund_redirect(uc->cpu, retaddr);
    }
#endif
    uc->skip_sync_pc_on_exit = false;
    tb_note_exit(uc->cpu, retaddr);
    cpu_loop_exit(uc->cpu);
}

/* A callback installed a memory observer or replaced the flags. A block
 * translated for such callbacks already takes its flags from the CPU.
 * A code hook on this instruction has the same effect. Neither needs
 * a restart, which would repeat the hook.
 *
 * Otherwise begin at this instruction with the new flags and count it
 * once. A caller that has already restored the state for an address
 * fault or TLB fill must not restore over the callback's changes. */
QEMU_NOINLINE void leave_to_begin_again(uc_engine *uc, uintptr_t retaddr,
                                        bool restored)
{
    const TranslationBlock *tb = tcg_tb_lookup(uc->tcg_ctx, retaddr);
    bool charged = true;

    if (!tb || uc->skip_sync_pc_on_exit) {
        return;
    }
#ifdef UC_HAS_LAZY_FLAGS
    if (tb->unwatched) {
        struct hook *hook;
        HOOK_FOREACH_VAR_DECLARE;

        if (!restored) {
            cpu_restore_state(uc->cpu, retaddr, false);
        }
        /* A code hook installed by this callback was not in the
         * translation. Its presence alone cannot make flags dynamic. */
        HOOK_FOREACH(uc, hook, UC_HOOK_CODE) {
            if (hook->code_epoch <= tb->made_at &&
                HOOK_BOUND_CHECK(hook, uc->get_pc(uc))) {
                return;
            }
        }
    }
    /* A nested run can still return to an unwatched block. */
    if (uc->nested_level == 1) {
        uc->callbacks_added = false;
    }
    if (!tb->unwatched) {
        return;
    }
#endif
#ifdef TARGET_I386
    charged = uc->count_hook || (tb_cflags(tb) & CF_UC_COUNT);
#endif
    if (uc->emu_count && charged) {
        uc->emu_counter--;
    }
    leave_for_new_pc(uc, retaddr);
}

/* A stop is asked for: whether the run leaves in front of the access, whose
 * hooks are being called, and leaves the instruction to the run that comes
 * next. It has done nothing that it would not do again, for any access of it
 * may fault. Behind the access it may have, and the stop is left to the
 * check that follows. So it is where the PC alone does not say how to go on.
 * An access that is made is told to every hook. */
static QEMU_NOINLINE bool stop_leaves(uc_engine *uc, CPUArchState *env,
                                      bool may_stop)
{
    const unsigned state = uc->cpu->uc_insn_state;

    return may_stop && state != UC_INSN_COMPLETES &&
           state != UC_INSN_CHANGED &&
           !(state == UC_INSN_IN_HELPER && uc->cpu->uc_helper_changed) &&
           !uc_mid_sequence(env);
}

QEMU_NOINLINE void leave_at_hook(uc_engine *uc, CPUArchState *env,
                                 bool may_stop, uintptr_t retaddr)
{
    if (uc->cpu->uc_insn_state == UC_INSN_COMPLETES) {
        return;
    }
    if (!cpu_loop_exit_requested(uc->cpu)) {
        if (!uc->stop_request) {
            return;
        }
        /* Another thread has set the request, and not yet raised the flag
         * that ends the run: leaving without it would come back for the
         * same access. */
        break_translation_loop(uc);
    }
    if (uc->skip_sync_pc_on_exit) {
        leave_for_new_pc(uc, retaddr);
    }
    /* Not at the look-up of a block, which is a fetch itself. */
    if (uc_fetch_waits(uc) && (retaddr || uc->interpreting) &&
        uc->cpu->uc_insn_state != UC_INSN_FETCHED &&
        stop_leaves(uc, env, may_stop)) {
        uc_fetch_again(uc, retaddr, UC_FETCH_STATE);
    }
    if (uc->stop_request && stop_leaves(uc, env, may_stop)) {
        if (uc->nested_level == 1) {
            tb_exec_unlock(uc);
        }
        uc->cpu->tcg_exit_req = 0;
        tb_note_exit(uc->cpu, retaddr);
        cpu_loop_exit(uc->cpu);
    }
}

/* Call when the access continues after its hooks. It does not when a hook
 * gives the run a new PC, which is a request to quit the block, or stops
 * it. Every hooked access comes by here: the requests are read with one
 * load, and the address of SYNC stays in the caller, which would get a
 * stack canary otherwise. */
static inline QEMU_ALWAYS_INLINE void
hook_resume(uc_engine *uc, CPUArchState *env, const HookSync *sync,
            bool access_done, uintptr_t retaddr)
{
    if (unlikely(uc_requests(uc))) {
        leave_at_hook(uc, env,
                      !access_done && (sync->done || uc->interpreting),
                      retaddr);
    }
#ifdef UC_HAS_LIVE_STATE
    if (sync->done) {
        uc_live_state_load(env, &sync->code);
    }
#endif
}

/* An access that cannot be made ends the run in front of its instruction. A
 * load must not write its register, a store must not let the instruction
 * change what it changes after it, and a C helper must not go on to its next
 * access. A PC that a callback has written stays. Outside a run, where the
 * API writes a segment register, the caller looks at the error. */
static QEMU_NOINLINE void access_fails(uc_engine *uc, uc_err error,
                                       hwaddr addr, uintptr_t retaddr,
                                       const HookSync *sync)
{
    uc->invalid_addr = addr;
    uc->invalid_error = error;
    if (uc->nested_level > 0 && !uc->cpu->stopped) {
        uc_exit_failed_access(uc, retaddr, sync->done);
    }
}

/* Memory that is not mapped, or that refuses the access: ask the event
 * hooks, until one of them says that it has dealt with it. The access then
 * goes on, and the block with it, unless the hook gave the run a new PC. */
static QEMU_NOINLINE bool event_handled(uc_engine *uc, uc_hook_idx index,
                                        uc_mem_type type, hwaddr addr,
                                        int size, int64_t value,
                                        uintptr_t retaddr, HookSync *sync)
{
    CPUArchState *env = uc->cpu->env_ptr;
    struct list_item *item;
    UCLazyFlags flags;
    bool called = false;
    bool handled = false;

    for (item = uc->hook[index].head; item; item = item->next) {
        struct hook *hook = item->data;

        if (!HOOK_BOUND_CHECK(hook, addr)) {
            continue;
        }
        hook_sync(uc, env, retaddr, sync, false);
        if (!called) {
            uc_lazy_flags_save(env, &flags);
            called = true;
        }
        JIT_CALLBACK_GUARD_VAR(handled, ((uc_cb_eventmem_t)hook->callback)(
                                            uc, type, addr, size, value,
                                            hook->user_data));
        if (handled) {
            break;
        }
    }
    if (handled) {
        uc->invalid_error = UC_ERR_OK;
        if (uc_lazy_flags_resume(env, &flags) && retaddr) {
            leave_to_begin_again(uc, retaddr, true);
        } else {
            first_observer(uc, retaddr, true);
        }
        hook_resume(uc, env, sync, false, retaddr);
    }
    return handled;
}

/* A device is not asked twice: a C helper that has accessed one goes on to
 * its end before a stop that waits. */
static inline void device_accessed(CPUState *cpu)
{
    if (cpu->uc_insn_state == UC_INSN_IN_HELPER) {
        cpu->uc_helper_changed = true;
    }
}

/* HALF: whether only the first 4 bytes of 8 were read, see MEMTX_HALF. */
static inline QEMU_ALWAYS_INLINE uint64_t
io_readx(CPUArchState *env, CPUIOTLBEntry *iotlbentry, int mmu_idx,
         target_ulong addr, uintptr_t retaddr, MMUAccessType access_type,
         MemOp op, bool *half)
{
    CPUState *cpu = env_cpu(env);
    struct uc_struct *uc = cpu->uc;
    hwaddr mr_offset;
    MemoryRegionSection *section;
    MemoryRegion *mr;
    uint64_t val;
    MemTxResult r;
    HookSync sync = {false};

    section = iotlb_to_section(cpu, iotlbentry->addr, iotlbentry->attrs);
    mr = section->mr;
    mr_offset = (iotlbentry->addr & TARGET_PAGE_MASK) + addr;
    cpu->mem_io_pc = retaddr;

    first_observer(uc, retaddr, false);
    hook_sync(uc, env, retaddr, &sync, true);
    r = memory_region_dispatch_read(uc, mr, mr_offset, &val, op, iotlbentry->attrs);
    device_accessed(cpu);
    hook_resume(uc, env, &sync, true, retaddr);
    if (r != MEMTX_OK) {
#if 0
        hwaddr physaddr = mr_offset +
            section->offset_within_address_space -
            section->offset_within_region;

        cpu_transaction_failed(cpu, physaddr, addr, memop_size(op), access_type,
                               mmu_idx, iotlbentry->attrs, r, retaddr);
#endif
    }

    *half = r & MEMTX_HALF;
    return val;
}

/* Returns whether only the first 4 bytes of 8 were written. */
static inline QEMU_ALWAYS_INLINE bool
io_writex(CPUArchState *env, CPUIOTLBEntry *iotlbentry, int mmu_idx,
          uint64_t val, target_ulong addr, uintptr_t retaddr, MemOp op)
{
    CPUState *cpu = env_cpu(env);
    struct uc_struct *uc = env->uc;
    hwaddr mr_offset;
    MemoryRegionSection *section;
    MemoryRegion *mr;
    MemTxResult r;
    HookSync sync = {false};

    section = iotlb_to_section(cpu, iotlbentry->addr, iotlbentry->attrs);
    mr = section->mr;
    mr_offset = (iotlbentry->addr & TARGET_PAGE_MASK) + addr;
    cpu->mem_io_pc = retaddr;

    first_observer(uc, retaddr, false);
    hook_sync(uc, env, retaddr, &sync, true);
    r = memory_region_dispatch_write(uc, mr, mr_offset, val, op, iotlbentry->attrs);
    device_accessed(cpu);
    hook_resume(uc, env, &sync, true, retaddr);
    if (r != MEMTX_OK) {
#if 0
        hwaddr physaddr = mr_offset +
            section->offset_within_address_space -
            section->offset_within_region;

        cpu_transaction_failed(cpu, physaddr, addr, memop_size(op),
                               MMU_DATA_STORE, mmu_idx, iotlbentry->attrs, r,
                               retaddr);
#endif
    }
    return r & MEMTX_HALF;
}

static inline target_ulong tlb_read_ofs(const CPUTLBEntry *entry, size_t ofs)
{
#if TCG_OVERSIZED_GUEST
    return *(target_ulong *)((uintptr_t)entry + ofs);
#else
    return *(target_ulong *)((uintptr_t)entry + ofs);
#endif
}

#define TLB_SWAP(type, a, b)                                                   \
    do {                                                                       \
        const type old = (a);                                                  \
        (a) = (b);                                                             \
        (b) = old;                                                             \
    } while (0)

/* Entry VIDX of the victim table and the one at INDEX change places, field by
 * field: a copy of an entry would lie on the stack. */
static inline void tlb_swap_victim(struct uc_struct *uc, CPUTLBDesc *desc,
                                   CPUTLBDescFast *fast, size_t index,
                                   size_t vidx)
{
    CPUTLBEntry *entry = &fast->table[index], *victim = &desc->vtable[vidx];
    unsigned others = tlb_holds_others(entry);

    if (tlb_entry_is_empty(entry)) {
        tlb_mark_slot(desc, fast, index);
    } else {
        others |= entry->taken | entry->in_run;
    }
    tlb_note_victim(uc, desc, vidx, entry);
    TLB_SWAP(target_ulong, entry->addr_read, victim->addr_read);
    TLB_SWAP(target_ulong, entry->addr_write, victim->addr_write);
    TLB_SWAP(target_ulong, entry->addr_code, victim->addr_code);
    TLB_SWAP(hwaddr, entry->paddr, victim->paddr);
    TLB_SWAP(uintptr_t, entry->addend, victim->addend);
    TLB_SWAP(uint8_t, entry->hook_slow, victim->hook_slow);
    TLB_SWAP(CPUIOTLBEntry, desc->iotlb[index], desc->viotlb[vidx]);
    /* These are about all pages that have had the slot, and so about both. */
    entry->others = others;
    entry->taken = entry->in_run = 0;
}

/* The slot of the victim table, one of SLOTS, that has PAGE for the kind of
 * access whose tag is at TAG_OFS, or CPU_VTLB_SIZE. */
static inline size_t tlb_find_victim(struct uc_struct *uc,
                                     const CPUTLBDesc *desc, uint64_t slots,
                                     target_ulong page, size_t tag_ofs)
{
    for (; slots; slots &= slots - 1) {
        const size_t vidx = ctz64(slots) / 8;

        /* The helper handles any slow tags after the swap. Match the
         * page just as in the primary TLB so observers do not trigger
         * additional user translation callbacks. */
        if (tlb_hit_page(uc, tlb_read_ofs(&desc->vtable[vidx], tag_ofs),
                         page)) {
            return vidx;
        }
    }
    return CPU_VTLB_SIZE;
}

#ifdef TARGET_I386
/* The interpreter has found PAGE in slot VIDX of the victim table once more. It
 * leaves the entry there, which costs it an eighth of what a helper needs; so
 * the table grows later than it does for a helper, but it grows until PAGE and
 * the page that has its slot can both have one. Returns the entry of PAGE. */
CPUTLBEntry *x86_part_peeked(CPUX86State *env, int mmu_idx, target_ulong page,
                             size_t vidx)
{
    CPUTLBDesc *desc = &env_tlb(env)->d[mmu_idx];

    tlb_part_pages(env, mmu_idx, page, desc->n_peeks / 8);
    if (desc->n_peeks != 0) {
        return &desc->vtable[vidx]; /* The table is what it was. */
    }
    tlb_swap_victim(env->uc, desc, &env_tlb(env)->f[mmu_idx],
                    tlb_index(env, mmu_idx, page), vidx);
    return tlb_entry(env, mmu_idx, page);
}
#endif

/* Return true if ADDR is present in the victim tlb, and has been copied
   back to the main tlb.  */
static bool victim_tlb_hit(CPUArchState *env, size_t mmu_idx, size_t index,
                           size_t elt_ofs, target_ulong page)
{
    CPUTLBDesc *desc = &env_tlb(env)->d[mmu_idx];
    const size_t vidx = tlb_find_victim(
        env->uc, desc, tlb_victim_slots(env->uc, desc, page), page, elt_ofs);

    // assert_cpu_is_self(env_cpu(env));
    if (vidx == CPU_VTLB_SIZE) {
        return false;
    }
    /* Found entry in victim tlb, swap tlb and iotlb.  */
    tlb_swap_victim(env->uc, desc, &env_tlb(env)->f[mmu_idx], index, vidx);
    return true;
}

/* Macro to call the above, with local variables from the use context.  */
#define VICTIM_TLB_HIT(TY, ADDR) \
  victim_tlb_hit(env, mmu_idx, index, offsetof(CPUTLBEntry, TY), \
                 (ADDR) & TARGET_PAGE_MASK)

/*
 * Return a ram_addr_t for the virtual address for execution.
 *
 * Return -1 if we can't translate and execute from an entire page
 * of RAM.  This will force us to execute by loading and translating
 * one insn at a time, without caching.
 *
 * NOTE: This function will trigger an exception if the page is
 * not executable.
 */
tb_page_addr_t get_page_addr_code_hostp(CPUArchState *env, target_ulong addr,
                                        void **hostp)
{
    struct uc_struct *uc = env->uc;
    uintptr_t mmu_idx = cpu_mmu_index(env, true);
    uintptr_t index = tlb_index(env, mmu_idx, addr);
    CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    void *p;

    if (unlikely(!tlb_hit(uc, entry->addr_code, addr))) {
        if (!VICTIM_TLB_HIT(addr_code, addr)) {
            before_code_fill(env);
            tlb_fill(env_cpu(env), addr, 0, MMU_INST_FETCH, mmu_idx, 0);
            index = tlb_index(env, mmu_idx, addr);
            entry = tlb_entry(env, mmu_idx, addr);

            if (unlikely(entry->addr_code & TLB_INVALID_MASK)) {
                /*
                 * The MMU protection covers a smaller range than a target
                 * page, so we must redo the MMU check for every insn.
                 */
                return -1;
            }
        }
        assert(tlb_hit(uc, entry->addr_code, addr));
    }

    if (unlikely(entry->addr_code & TLB_MMIO)) {
        /* The region is not backed by RAM.  */
        if (hostp) {
            *hostp = NULL;
        }
        return -1;
    }

    p = (void *)((uintptr_t)addr + entry->addend);
    if (hostp) {
        *hostp = p;
    }
    /* The IOTLB identifies this mapping even when two physical pages
     * share a host pointer. Reverse lookup by pointer is ambiguous. */
    return env_tlb(env)->d[mmu_idx].iotlb[index].addr + addr;
}

tb_page_addr_t get_page_addr_code(CPUArchState *env, target_ulong addr)
{
    return get_page_addr_code_hostp(env, addr, NULL);
}

static bool invalidate_ram_write(struct uc_struct *uc, ram_addr_t addr,
                                 unsigned size, uintptr_t retaddr)
{
    struct page_collection *pages = page_collection_lock(uc, addr, addr + size);
    bool has_code = tb_invalidate_phys_page_fast(uc, pages, addr, size, retaddr);
    page_collection_unlock(pages);
    return has_code;
}

/* Only aliased external RAM needs this walk. A naturally aligned store can
 * straddle two executable pages in another mapping of the same bytes. */
static void invalidate_host_aliases(struct uc_struct *uc, RAMBlock *source,
                                    uintptr_t host, unsigned size,
                                    uintptr_t retaddr)
{
    RAMBlock *other;

    RAMBLOCK_FOREACH(other) {
        ram_addr_t addr;
        if (other == source || !(other->flags & RAM_PREALLOC) ||
            !(other->mr->perms & UC_PROT_EXEC)) {
            continue;
        }
        unsigned left = ramblock_host_overlap(other, host, size, &addr);
        while (left) {
            unsigned remaining = TARGET_PAGE_SIZE - (addr & ~TARGET_PAGE_MASK);
            unsigned chunk = MIN(left, remaining);
            invalidate_ram_write(uc, addr, chunk, retaddr);
            addr += chunk;
            left -= chunk;
        }
    }
}

static void notdirty_write(CPUState *cpu, vaddr mem_vaddr, unsigned size,
                           CPUIOTLBEntry *iotlbentry, uintptr_t retaddr,
                           CPUTLBEntry *tlbe, int mmu_idx)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = cpu->uc;
#endif
    ram_addr_t ram_addr = mem_vaddr + iotlbentry->addr;
    hwaddr paddr = tlbe->paddr | (mem_vaddr & ~TARGET_PAGE_MASK);
    MemoryRegion *mr = cpu->uc->memory_mapping(cpu->uc, paddr);

    bool has_code = mr && (mr->perms & UC_PROT_EXEC) &&
                    invalidate_ram_write(cpu->uc, ram_addr, size, retaddr);
    if (mr && mr->ram_block && mr->ram_block->host_aliases) {
        invalidate_host_aliases(cpu->uc, mr->ram_block,
                                (uintptr_t)mem_vaddr + tlbe->addend,
                                size, retaddr);
        /* Other bytes on this page can alias a different code page. */
        return;
    }
    if (has_code) {
        return;
    }

    /* Only this translation was checked. Other MMU modes can map this
     * virtual address to unrelated RAM. Preserve independent slow tags. */
    if (mr && !uc_snapshot_holds(cpu->uc, mr)) {
        tlbe->addr_write &= ~TLB_NOTDIRTY;
#ifdef TCG_TARGET_HAS_RECENT_PAGES
        CPUArchState *env = cpu->env_ptr;

        if (env_tlb(env)->runs[mmu_idx].held) {
            tlb_page_comes(env, mmu_idx, mem_vaddr & TARGET_PAGE_MASK, tlbe);
        }
#endif
    }
}

static bool access_preflight(CPUArchState *env, target_ulong addr,
                             size_t size, uint64_t val, uintptr_t mmu_idx,
                             uintptr_t retaddr, MMUAccessType access,
                             bool prepare_write);

/*
 * Probe for whether the specified guest access is permitted. If it is not
 * permitted then an exception will be taken in the same way as if this
 * were a real access (and we will not return).
 * If the size is 0 or the page requires I/O access, returns NULL; otherwise,
 * returns the address of the host page similar to tlb_vaddr_to_host().
 */
void *probe_access(CPUArchState *env, target_ulong addr, int size,
                   MMUAccessType access_type, int mmu_idx, uintptr_t retaddr)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    uintptr_t index = tlb_index(env, mmu_idx, addr);
    CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    target_ulong tlb_addr;
    size_t elt_ofs = 0;
    int wp_access = 0;

#ifdef _MSC_VER
    g_assert(((target_ulong)0 - (addr | TARGET_PAGE_MASK)) >= size);
#else
    g_assert(-(addr | TARGET_PAGE_MASK) >= size);
#endif

    env_cpu(env)->tlb_fill_memop = 0;
    switch (access_type) {
    case MMU_DATA_LOAD:
        elt_ofs = offsetof(CPUTLBEntry, addr_read);
        wp_access = BP_MEM_READ;
        break;
    case MMU_DATA_STORE:
        elt_ofs = offsetof(CPUTLBEntry, addr_write);
        wp_access = BP_MEM_WRITE;
        break;
    case MMU_INST_FETCH:
        elt_ofs = offsetof(CPUTLBEntry, addr_code);
        wp_access = BP_MEM_READ;
        break;
    default:
        g_assert_not_reached();
    }
    tlb_addr = tlb_read_ofs(entry, elt_ofs);

    if (unlikely(!tlb_hit(env->uc, tlb_addr, addr))) {
        if (!victim_tlb_hit(env, mmu_idx, index, elt_ofs,
                            addr & TARGET_PAGE_MASK)) {
            tlb_fill(env_cpu(env), addr, size, access_type, mmu_idx, retaddr);
            /* TLB resize via tlb_fill may have moved the entry. */
            index = tlb_index(env, mmu_idx, addr);
            entry = tlb_entry(env, mmu_idx, addr);
        }
        tlb_addr = tlb_read_ofs(entry, elt_ofs);
    }

    if (!size) {
        return NULL;
    }

    if (unlikely(tlb_addr & TLB_FLAGS_MASK)) {
        CPUIOTLBEntry *iotlbentry = &env_tlb(env)->d[mmu_idx].iotlb[index];

        /* Reject I/O access, or other required slow-path.  */
        if (tlb_addr & (TLB_MMIO | TLB_BSWAP | TLB_FORCE_SLOW)) {
            /* Unicorn: so are memory that is not mapped and memory that
             * refuses the access. They fail here, before the helper that
             * probes has changed anything, as any other fault does. */
            if (access_type != MMU_INST_FETCH) {
                access_preflight(env, addr, size, 0, mmu_idx, retaddr,
                                 access_type, false);
            }
            return NULL;
        }

        /* Handle watchpoints.  */
        if (tlb_addr & TLB_WATCHPOINT) {
            cpu_check_watchpoint(env_cpu(env), addr, size,
                                 iotlbentry->attrs, wp_access, retaddr);
        }

        /* Handle clean RAM pages.  */
        if (tlb_addr & TLB_NOTDIRTY) {
            /* Unicorn: the first store to a page that a snapshot holds makes
             * a copy of it, which the store helpers see to. */
            if (uc_snapshot_holds(
                    env->uc, env->uc->memory_mapping(env->uc, entry->paddr))) {
                return NULL;
            }
            notdirty_write(env_cpu(env), addr, size, iotlbentry, retaddr, entry,
                           mmu_idx);
        }
    }

    return (void *)((uintptr_t)addr + entry->addend);
}

bool tlb_vaddr_to_paddr(CPUArchState *env, abi_ptr addr,
                        MMUAccessType access_type, int mmu_idx, hwaddr *paddr)
{
    struct uc_struct *uc = env->uc;
    CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    target_ulong tlb_addr, page;
    size_t elt_ofs = 0;

    switch (access_type) {
    case MMU_DATA_LOAD:
        elt_ofs = offsetof(CPUTLBEntry, addr_read);
        break;
    case MMU_DATA_STORE:
        elt_ofs = offsetof(CPUTLBEntry, addr_write);
        break;
    case MMU_INST_FETCH:
        elt_ofs = offsetof(CPUTLBEntry, addr_code);
        break;
    default:
        g_assert_not_reached();
    }

    page = addr & TARGET_PAGE_MASK;
    tlb_addr = tlb_read_ofs(entry, elt_ofs);

    if (!tlb_hit_page(uc, tlb_addr, page)) {
        uintptr_t index = tlb_index(env, mmu_idx, addr);

        if (!victim_tlb_hit(env, mmu_idx, index, elt_ofs, page)) {
            CPUState *cs = env_cpu(env);
            CPUClass *cc = CPU_GET_CLASS(cs);

            if (!cc->tlb_fill(cs, addr, 0, access_type, mmu_idx, true, 0)) {
                /* Non-faulting page table read failed.  */
                return false;
            }

            /* TLB resize via tlb_fill may have moved the entry.  */
            entry = tlb_entry(env, mmu_idx, addr);
        }
        tlb_addr = tlb_read_ofs(entry, elt_ofs);
    }

    *paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
    return true;
}

void *tlb_vaddr_to_host(CPUArchState *env, abi_ptr addr,
                        MMUAccessType access_type, int mmu_idx)
{
    struct uc_struct *uc = env->uc;
    CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    target_ulong tlb_addr, page;
    size_t elt_ofs = 0;

    switch (access_type) {
    case MMU_DATA_LOAD:
        elt_ofs = offsetof(CPUTLBEntry, addr_read);
        break;
    case MMU_DATA_STORE:
        elt_ofs = offsetof(CPUTLBEntry, addr_write);
        break;
    case MMU_INST_FETCH:
        elt_ofs = offsetof(CPUTLBEntry, addr_code);
        break;
    default:
        g_assert_not_reached();
    }

    page = addr & TARGET_PAGE_MASK;
    tlb_addr = tlb_read_ofs(entry, elt_ofs);

    if (!tlb_hit_page(uc, tlb_addr, page)) {
        uintptr_t index = tlb_index(env, mmu_idx, addr);

        if (!victim_tlb_hit(env, mmu_idx, index, elt_ofs, page)) {
            CPUState *cs = env_cpu(env);
            CPUClass *cc = CPU_GET_CLASS(cs);

            if (!cc->tlb_fill(cs, addr, 0, access_type, mmu_idx, true, 0)) {
                /* Non-faulting page table read failed.  */
                return NULL;
            }

            /* TLB resize via tlb_fill may have moved the entry.  */
            entry = tlb_entry(env, mmu_idx, addr);
        }
        tlb_addr = tlb_read_ofs(entry, elt_ofs);
    }

    if (tlb_addr & ~TARGET_PAGE_MASK) {
        /* IO access */
        return NULL;
    }

    return (void *)((uintptr_t)addr + entry->addend);
}

/* Probe for a read-modify-write atomic operation.  Do not allow unaligned
 * operations, or io operations to proceed.  Return the host address.  */
static QEMU_NOINLINE void *
atomic_mmu_lookup(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi,
                  uintptr_t retaddr)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    size_t mmu_idx = get_mmuidx(oi);
    uintptr_t index = tlb_index(env, mmu_idx, addr);
    CPUTLBEntry *tlbe = tlb_entry(env, mmu_idx, addr);
    target_ulong tlb_addr = tlb_addr_write(tlbe);
    MemOp mop = get_memop(oi);
    int a_bits = get_alignment_bits(mop);
    int s_bits = mop & MO_SIZE;
    void *hostaddr;

    env_cpu(env)->tlb_fill_memop = mop;
    /* Adjust the given return address.  */
    retaddr -= GETPC_ADJ;

    /* Enforce guest required alignment.  */
    if (unlikely(a_bits > 0 && (addr & ((1 << a_bits) - 1)))) {
        /* ??? Maybe indicate atomic op to cpu_unaligned_access */
        cpu_unaligned_access(env_cpu(env), addr, MMU_DATA_STORE,
                             mmu_idx, retaddr);
    }

    /* Enforce qemu required alignment.  */
    if (unlikely(addr & ((1 << s_bits) - 1))) {
        /* We get here if guest alignment was not requested,
           or was not enforced by cpu_unaligned_access above.
           We might widen the access and emulate, but for now
           mark an exception and exit the cpu loop.  */
        goto stop_the_world;
    }

    /* Check TLB entry and enforce page permissions.  */
    if (!tlb_hit(env->uc, tlb_addr, addr)) {
        if (!VICTIM_TLB_HIT(addr_write, addr)) {
            tlb_fill(env_cpu(env), addr, 1 << s_bits, MMU_DATA_STORE,
                     mmu_idx, retaddr);
            index = tlb_index(env, mmu_idx, addr);
            tlbe = tlb_entry(env, mmu_idx, addr);
        }
        tlb_addr = tlb_addr_write(tlbe) & ~TLB_INVALID_MASK;
    }

    /* Notice an IO access or a needs-MMU-lookup access */
    if (unlikely(tlb_addr & (TLB_MMIO | TLB_FORCE_SLOW))) {
        /* There's really nothing that can be done to
           support this apart from stop-the-world.  */
        goto stop_the_world;
    }

    /* Let the guest notice RMW on a write-only page.  */
    if (unlikely(tlbe->addr_read != (tlb_addr & ~TLB_NOTDIRTY))) {
        tlb_fill(env_cpu(env), addr, 1 << s_bits, MMU_DATA_LOAD,
                 mmu_idx, retaddr);
        /* Since we don't support reads and writes to different addresses,
           and we do have the proper page loaded for write, this shouldn't
           ever return.  But just in case, handle via stop-the-world.  */
        goto stop_the_world;
    }

    if (unlikely(tlb_addr & TLB_NOTDIRTY) &&
        uc_snapshot_holds(env->uc,
                          env->uc->memory_mapping(env->uc, tlbe->paddr))) {
        access_preflight(env, addr, 1 << s_bits, 0, mmu_idx, retaddr,
                         MMU_DATA_STORE, true);
        index = tlb_index(env, mmu_idx, addr);
        tlbe = tlb_entry(env, mmu_idx, addr);
        tlb_addr = tlb_addr_write(tlbe);
    }
    hostaddr = (void *)((uintptr_t)addr + tlbe->addend);

    if (unlikely(tlb_addr & TLB_NOTDIRTY)) {
        notdirty_write(env_cpu(env), addr, 1 << s_bits,
                       &env_tlb(env)->d[mmu_idx].iotlb[index], retaddr, tlbe,
                       mmu_idx);
    }

    return hostaddr;

 stop_the_world:
    cpu_loop_exit_atomic(env_cpu(env), retaddr);
}

/*
 * Load Helpers
 *
 * We support two different access types. SOFTMMU_CODE_ACCESS is
 * specifically for reading instructions from system memory. It is
 * called by the translation loop and in some helpers where the code
 * is disassembled. It shouldn't be called directly by guest code.
 */

typedef uint64_t FullLoadHelper(CPUArchState *env, target_ulong addr,
                                TCGMemOpIdx oi, uintptr_t retaddr);

static inline uint64_t
load_memop(const void *haddr, MemOp op)
{
    switch (op) {
    case MO_UB:
        return ldub_p(haddr);
    case MO_BEUW:
        return lduw_be_p(haddr);
    case MO_LEUW:
        return lduw_le_p(haddr);
    case MO_BEUL:
        return (uint32_t)ldl_be_p(haddr);
    case MO_LEUL:
        return (uint32_t)ldl_le_p(haddr);
    case MO_BEQ:
        return ldq_be_p(haddr);
    case MO_LEQ:
        return ldq_le_p(haddr);
    default:
        // qemu_build_not_reached();
        return 0;
    }
}

/* Synchronize guest state once per access, even when both before and
 * after observers are installed. Hook removal is deferred during a run. */
static inline QEMU_ALWAYS_INLINE bool
notify_memory(uc_engine *uc, uc_hook_idx index, uc_mem_type type, hwaddr addr,
              int size, int64_t value, uintptr_t retaddr, HookSync *sync)
{
    const bool done = index == UC_HOOK_MEM_READ_AFTER_IDX ||
                      index == UC_HOOK_MEM_WRITE_AFTER_IDX;
    struct list_item *item;
    bool called = false;

    for (item = uc->hook[index].head; item; item = item->next) {
        struct hook *hook = item->data;
        if (!HOOK_BOUND_CHECK(hook, addr)) {
            continue;
        }
        hook_sync(uc, uc->cpu->env_ptr, retaddr, sync, true);
        called = true;
        /* The run leaves in front of an access that is not made: no hook
         * is told of it from here on. */
        if (unlikely(uc->stop_request) &&
            stop_leaves(uc, uc->cpu->env_ptr,
                        !done && (sync->done || uc->interpreting))) {
            break;
        }
        JIT_CALLBACK_GUARD(((uc_cb_hookmem_t)hook->callback)(
            uc, type, addr, size, value, hook->user_data));
    }
    if (called) {
        hook_resume(uc, uc->cpu->env_ptr, sync, done, retaddr);
    }
    return called;
}

/* A split access reports only its full width. A newly added observer
 * must check the running block before a read or write can commit. */
static inline bool observer_check_needed(const uc_engine *uc)
{
#ifdef UC_HAS_LAZY_FLAGS
    uint32_t pending;

    QEMU_BUILD_BUG_ON(offsetof(uc_engine, callbacks_added) !=
                      offsetof(uc_engine, size_recur_mem) + sizeof(uint16_t));
    memcpy(&pending, (const char *)uc + offsetof(uc_engine, size_recur_mem),
           sizeof(pending));
    return pending != 0;
#else
    return uc->size_recur_mem != 0;
#endif
}

/* A hook-only tag is a checked RAM translation. Keep permissions,
 * watchpoints, code traps, split accesses and devices on the slow path. */
static inline bool observed_ram(uc_engine *uc, const CPUTLBEntry *entry,
                                target_ulong addr, size_t size, int access)
{
    target_ulong tag = access == PAGE_READ ? entry->addr_read : entry->addr_write;
    (void)uc; /* Targets with variable page sizes read the mask from uc. */
    return (entry->hook_slow & access) &&
           tag == ((addr & TARGET_PAGE_MASK) | TLB_FORCE_SLOW) &&
           (addr & ~TARGET_PAGE_MASK) <= TARGET_PAGE_SIZE - size;
}

typedef struct MemoryNotification {
    bool called;
    HookSync sync;
} MemoryNotification;

static inline void store_memop(void *haddr, uint64_t val, MemOp op);

static uint64_t full_ldl_code(CPUArchState *env, target_ulong addr,
                              TCGMemOpIdx oi, uintptr_t retaddr);

/* A device is asked for 4 bytes at a time. Its callback may take memory away,
 * the device as well. The other half of an access of 8 bytes, at ADDR, goes to
 * what is there now: these are accesses of their own, except that nobody is
 * told of them. */
static inline TCGMemOpIdx half_of(TCGMemOpIdx oi)
{
    const MemOp op = get_memop(oi) & ~(MO_SIZE | MO_AMASK | MO_SPAN_MASK);

    return make_memop_idx(op | MO_32 | MO_UNALN, get_mmuidx(oi));
}

static uint64_t load_other_half(CPUArchState *env, target_ulong addr,
                                TCGMemOpIdx oi, uintptr_t retaddr, MemOp op,
                                bool code_read)
{
    struct uc_struct *uc = env->uc;
    const int old_size = uc->size_recur_mem;
    uint64_t half;

    uc->size_recur_mem = 8;
    if (code_read) {
        half = full_ldl_code(env, addr, half_of(oi), retaddr);
    } else if (memop_big_endian(op)) {
        half = helper_be_ldul_mmu(env, addr, half_of(oi), retaddr);
    } else {
        half = helper_le_ldul_mmu(env, addr, half_of(oi), retaddr);
    }
    uc->size_recur_mem = old_size;
    return half;
}

static void store_other_half(CPUArchState *env, target_ulong addr,
                             uint32_t half, TCGMemOpIdx oi, uintptr_t retaddr,
                             MemOp op)
{
    struct uc_struct *uc = env->uc;
    const int old_size = uc->size_recur_mem;

    uc->size_recur_mem = 8;
    if (memop_big_endian(op)) {
        helper_be_stl_mmu(env, addr, half, half_of(oi), retaddr);
    } else {
        helper_le_stl_mmu(env, addr, half, half_of(oi), retaddr);
    }
    uc->size_recur_mem = old_size;
}

/* Whether an access goes to a device and nobody else is told of it: that its
 * page is one of a device is all that the tag says, so it may be accessed this
 * way. Hooks on devices are not in the tags. A device takes accesses at
 * multiples of their size. */
static inline QEMU_ALWAYS_INLINE bool device_alone(CPUArchState *env,
                                                   target_ulong addr,
                                                   TCGMemOpIdx oi, MemOp op,
                                                   bool write)
{
    struct uc_struct *uc = env->uc;
    const CPUTLBEntry *entry = tlb_entry(env, get_mmuidx(oi), addr);
    const target_ulong tag = write ? tlb_addr_write(entry) : entry->addr_read;

    if ((tag ^ TLB_MMIO) != (addr & TARGET_PAGE_MASK) ||
        (addr & (memop_size(op) - 1))) {
        return false;
    }
    if (write) {
        return !HOOK_EXISTS(uc, UC_HOOK_MEM_WRITE) || uc->size_recur_mem;
    }
    return (!HOOK_EXISTS(uc, UC_HOOK_MEM_READ) &&
            !HOOK_EXISTS(uc, UC_HOOK_MEM_READ_AFTER)) ||
           uc->size_recur_mem;
}

static QEMU_NOINLINE uint64_t load_from_device(CPUArchState *env,
                                               target_ulong addr,
                                               TCGMemOpIdx oi,
                                               uintptr_t retaddr, MemOp op)
{
    const uintptr_t mmu_idx = get_mmuidx(oi);
    CPUIOTLBEntry *iotlb =
        &env_tlb(env)->d[mmu_idx].iotlb[tlb_index(env, mmu_idx, addr)];
    bool half;
    uint64_t val =
        io_readx(env, iotlb, mmu_idx, addr, retaddr, MMU_DATA_LOAD, op, &half);

    if (unlikely(half)) {
        val = deposit64(val, memop_big_endian(op) ? 0 : 32, 32,
                        load_other_half(env, addr + 4, oi, retaddr, op, false));
    }
    return val;
}

static QEMU_NOINLINE void store_to_device(CPUArchState *env, target_ulong addr,
                                          uint64_t val, TCGMemOpIdx oi,
                                          uintptr_t retaddr, MemOp op)
{
    const uintptr_t mmu_idx = get_mmuidx(oi);
    CPUIOTLBEntry *iotlb =
        &env_tlb(env)->d[mmu_idx].iotlb[tlb_index(env, mmu_idx, addr)];

    if (unlikely(io_writex(env, iotlb, mmu_idx, val, addr, retaddr, op))) {
        store_other_half(env, addr + 4, memop_big_endian(op) ? val : val >> 32,
                         oi, retaddr, op);
    }
}

/* What only some operations ask of an access that is told: an alignment, and
 * on x86, of the load of an instruction that stores there as well, a page that
 * can be written (see x86_operand_for_store). */
static inline bool observed_as_asked(CPUArchState *env,
                                     const CPUTLBEntry *entry,
                                     target_ulong addr, MemOp mop, bool write)
{
    if (addr & ((1u << get_alignment_bits(mop)) - 1)) {
        return false;
    }
#ifdef TARGET_X86_64
    return write || !(mop & MO_RMW) || (entry->hook_slow & PAGE_WRITE) ||
           tlb_hit(env->uc, tlb_addr_write(entry), addr);
#else
    return true;
#endif
}

/* Keep resident data accesses out of the fault, split and device handlers.
 * If the callback changed the mapping, retry there with the notification
 * state intact. No TLB entry or host pointer survives a callback. */
static inline QEMU_ALWAYS_INLINE bool
access_observed_ram(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi,
                    uintptr_t retaddr, MemOp op, bool write, uint64_t *val,
                    MemoryNotification *state)
{
    uc_engine *uc = env->uc;
    unsigned mmu = get_mmuidx(oi);
    CPUTLBEntry *entry = tlb_entry(env, mmu, addr);
    unsigned size = memop_size(op);
    int access = write ? PAGE_WRITE : PAGE_READ;
    const MemOp mop = get_memop(oi);
    hwaddr paddr;
    void *host;

    if (observer_check_needed(uc) || (write && uc->snapshot_level) ||
        ((mop & (MO_AMASK | MO_RMW)) &&
         !observed_as_asked(env, entry, addr, mop, write)) ||
        !observed_ram(uc, entry, addr, size, access)) {
        return false;
    }

    paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
    state->called = notify_memory(
        uc, write ? UC_HOOK_MEM_WRITE_IDX : UC_HOOK_MEM_READ_IDX,
        write ? UC_MEM_WRITE : UC_MEM_READ, paddr, size, *val, retaddr,
        &state->sync);
    if (state->called) {
        entry = tlb_entry(env, mmu, addr);
        if ((write && uc->snapshot_level) ||
            !observed_ram(uc, entry, addr, size, access)) {
            return false;
        }
        paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
    }
    host = (void *)((uintptr_t)addr + entry->addend);
    if (write) {
        store_memop(host, *val, op);
    } else {
        *val = load_memop(host, op);
    }
    notify_memory(
        uc, write ? UC_HOOK_MEM_WRITE_AFTER_IDX : UC_HOOK_MEM_READ_AFTER_IDX,
        write ? UC_MEM_WRITE_AFTER : UC_MEM_READ_AFTER, paddr, size, *val,
        retaddr, &state->sync);
    return true;
}

/* A protection callback may change permissions, which flushes the TLB,
 * or replace the mapping. Refresh this access's entry and report whether
 * its live tag still covers the address. */
static inline bool live_tag_hit(CPUArchState *env, uintptr_t mmu_idx,
                                target_ulong addr, bool code_read,
                                uintptr_t *index, CPUTLBEntry **entry,
                                target_ulong *tlb_addr)
{
    *index = tlb_index(env, mmu_idx, addr);
    *entry = tlb_entry(env, mmu_idx, addr);
    *tlb_addr = code_read ? (*entry)->addr_code : (*entry)->addr_read;
    return tlb_hit(env->uc, *tlb_addr, addr);
}

#ifdef TARGET_PROTECTS_SUBPAGES
/* Whether the page of ADDR, whose entry has just been filled for an access or
 * found, is protected in parts: the entry holds for that access only. */
static inline bool page_in_parts(CPUArchState *env, uintptr_t mmu_idx,
                                 target_ulong addr, size_t tlb_off)
{
    return tlb_read_ofs(tlb_entry(env, mmu_idx, addr), tlb_off) &
           TLB_INVALID_MASK;
}

/* Whether an access that is not aligned, to a page that has just been looked
 * up for its first byte, reaches a part of a page with a protection of its
 * own. This looks up the next page if the access reaches it. */
static bool reaches_parts(CPUArchState *env, target_ulong addr, size_t size,
                          MMUAccessType access_type, uintptr_t mmu_idx,
                          size_t tlb_off, uintptr_t retaddr)
{
    struct uc_struct *uc = env->uc;
    const target_ulong next = (addr + size - 1) & TARGET_PAGE_MASK;
    uintptr_t index;

    if (page_in_parts(env, mmu_idx, addr, tlb_off)) {
        return true;
    }
    if (next == (addr & TARGET_PAGE_MASK)) {
        return false;
    }
    index = tlb_index(env, mmu_idx, next);
    if (tlb_hit(uc, tlb_read_ofs(tlb_entry(env, mmu_idx, next), tlb_off),
                next) ||
        victim_tlb_hit(env, mmu_idx, index, tlb_off, next)) {
        return false;
    }
    tlb_fill(env_cpu(env), next, addr + size - next, access_type, mmu_idx,
             retaddr);
    return page_in_parts(env, mmu_idx, next, tlb_off);
}

/* The same for the page of code that has just been fetched. */
bool uc_code_in_parts(CPUArchState *env, target_ulong pc)
{
    return page_in_parts(env, cpu_mmu_index(env, true), pc,
                         offsetof(CPUTLBEntry, addr_code));
}

/* Whether the longest instruction at PC, or what is on the page of it, may be
 * fetched. */
bool uc_code_goes_on(CPUArchState *env, target_ulong pc)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    CPUState *cs = env_cpu(env);
    CPUClass *cc = CPU_GET_CLASS(cs);
    const int mmu_idx = cpu_mmu_index(env, true);
    target_ulong at;

    for (at = pc; at < pc + 4; at += 2) {
        if ((at & TARGET_PAGE_MASK) != (pc & TARGET_PAGE_MASK)) {
            break;
        }
        if (!cc->tlb_fill(cs, at, 2, MMU_INST_FETCH, mmu_idx, true, 0)) {
            return false;
        }
    }
    return true;
}

static uint64_t full_ldub_mmu(CPUArchState *env, target_ulong addr,
                              TCGMemOpIdx oi, uintptr_t retaddr);

/* The bytes of such an access one by one: two aligned reads around it would
 * also be checked for bytes that it does not read. */
static uint64_t load_each_byte(CPUArchState *env, target_ulong addr,
                               TCGMemOpIdx oi, uintptr_t retaddr, MemOp op)
{
    struct uc_struct *uc = env->uc;
    const TCGMemOpIdx byte_oi = make_memop_idx(
        MO_UB | MO_UNALN | (get_memop(oi) & MO_RMW), get_mmuidx(oi));
    const size_t size = memop_size(op);
    const int old_size = uc->size_recur_mem;
    uint64_t res = 0;
    size_t i;

    uc->size_recur_mem = size;
    for (i = 0; i < size; i++) {
        const uint64_t byte = full_ldub_mmu(env, addr + i, byte_oi, retaddr);

        res |= byte << 8 * (memop_big_endian(op) ? size - 1 - i : i);
    }
    uc->size_recur_mem = old_size;
    return res;
}
#endif

/* An access that goes on in the next page, or that is the first part of an
 * operand of SPAN bytes that does, while both pages are plain RAM for it, see
 * plain_ram: nothing is to be asked, nobody to be told and no code to be
 * dropped. ADDENDS are those of the two pages. */
static inline QEMU_ALWAYS_INLINE bool
plain_pages(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi, unsigned span,
            bool write, uintptr_t addends[2])
{
    struct uc_struct *uc = env->uc;
    const uintptr_t mmu_idx = get_mmuidx(oi);
    const target_ulong page = addr & TARGET_PAGE_MASK;
    const target_ulong page2 = (addr + span - 1) & TARGET_PAGE_MASK;
    const CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    const CPUTLBEntry *entry2 = tlb_entry(env, mmu_idx, page2);

    (void)uc; /* Targets with variable page sizes read the mask from uc. */
    if ((write ? tlb_addr_write(entry) : entry->addr_read) != page ||
        (write ? tlb_addr_write(entry2) : entry2->addr_read) != page2) {
        return false;
    }
    addends[0] = entry->addend;
    addends[1] = entry2->addend;
    return true;
}

static inline bool leaves_page(struct uc_struct *uc, target_ulong addr,
                               unsigned size)
{
    (void)uc;
    return (addr & ~TARGET_PAGE_MASK) > TARGET_PAGE_SIZE - size;
}

#ifdef TARGET_X86_64
/* Whether the table has an entry through which ADDR can be written. */
static inline bool x86_store_tag_hit(CPUArchState *env, uintptr_t mmu_idx,
                                     target_ulong addr)
{
    return tlb_hit(env->uc, tlb_addr_write(tlb_entry(env, mmu_idx, addr)),
                   addr);
}
#endif

static inline QEMU_ALWAYS_INLINE bool
load_plain_pages(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi,
                 unsigned span, MemOp op, uint64_t *val)
{
    struct uc_struct *uc = env->uc;
    const unsigned size = memop_size(op);
    /* the bytes of the first page, 1 to 7 of them when the access leaves it */
    const unsigned first = TARGET_PAGE_SIZE - (addr & ~TARGET_PAGE_MASK);
    const target_ulong next = addr + first;
    uintptr_t addends[2];
    uint64_t bytes;

    if (!plain_pages(env, addr, oi, span, false, addends)) {
        return false;
    }
    if (get_memop(oi) & (MO_SPAN_MASK | MO_RMW)) {
#ifdef TARGET_X86_64
        if ((get_memop(oi) & MO_RMW) &&
            !(x86_store_tag_hit(env, get_mmuidx(oi), addr) &&
              x86_store_tag_hit(env, get_mmuidx(oi), addr + span - 1))) {
            return false; /* see x86_operand_for_store */
        }
#endif
        /* the first part of a wider operand, which need not leave the page */
        if (!leaves_page(uc, addr, size)) {
            *val = load_memop((void *)((uintptr_t)addr + addends[0]), op);
            return true;
        }
    }
    /* The last 8 bytes of the one page and the first 8 of the other make the
     * 8 bytes at ADDR. */
    bytes = ldq_le_p((void *)((uintptr_t)addr + addends[0] + first - 8)) >>
            (64 - first * 8);
    bytes |= ldq_le_p((void *)((uintptr_t)next + addends[1])) << first * 8;
    if (memop_big_endian(op)) {
        *val = bswap64(bytes) >> (64 - size * 8);
    } else {
        *val = bytes & MAKE_64BIT_MASK(0, size * 8);
    }
    return true;
}

/* The COUNT low bytes of VAL, up to 7, the lowest one first. */
static inline void store_low_bytes(void *host, uint64_t val, unsigned count)
{
    if (count & 4) {
        stl_le_p(host, val);
        host = (char *)host + 4;
        val >>= 32;
    }
    if (count & 2) {
        stw_le_p(host, val);
        host = (char *)host + 2;
        val >>= 16;
    }
    if (count & 1) {
        stb_p(host, val);
    }
}

static inline QEMU_ALWAYS_INLINE bool
store_plain_pages(CPUArchState *env, target_ulong addr, uint64_t val,
                  TCGMemOpIdx oi, unsigned span, MemOp op)
{
    struct uc_struct *uc = env->uc;
    const unsigned size = memop_size(op);
    const unsigned first = TARGET_PAGE_SIZE - (addr & ~TARGET_PAGE_MASK);
    const target_ulong next = addr + first;
    uintptr_t addends[2];

    if (!plain_pages(env, addr, oi, span, true, addends)) {
        return false;
    }
    if ((get_memop(oi) & MO_SPAN_MASK) && !leaves_page(uc, addr, size)) {
        store_memop((void *)((uintptr_t)addr + addends[0]), val, op);
        return true;
    }
    if (memop_big_endian(op)) {
        val = bswap64(val) >> (64 - size * 8);
    }
    store_low_bytes((void *)((uintptr_t)addr + addends[0]), val, first);
    store_low_bytes((void *)((uintptr_t)next + addends[1]), val >> first * 8,
                    size - first);
    return true;
}

/* Now and then the table grows until a page that has taken a slot and the one
 * that had it, now in slot VIDX of the victim table, have one each. Returns
 * HOST: with this at its end the function below needs no frame. */
static QEMU_NOINLINE void *tlb_part_victim(CPUArchState *env,
                                           const CPUTLBDescFast *fast,
                                           size_t vidx, void *host)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    const int mmu_idx = fast - env_tlb(env)->f;
    const CPUTLBDesc *desc = &env_tlb(env)->d[mmu_idx];
    const CPUTLBEntry *victim = &desc->vtable[vidx];

    if (!tlb_entry_is_empty(victim)) {
        tlb_part_pages(env, mmu_idx, tlb_entry_tag(victim) & TARGET_PAGE_MASK,
                       desc->n_victim_hits);
    }
    return host;
}

/* Look for the page of an access in SLOTS of the victim table; TAG_OFS says
 * which tag is that of the access. A page that is there takes the slot of the
 * one that has it. Returns where the access is in the memory of the host if the
 * page is plain RAM for it, see plain_ram, and NULL otherwise. */
static QEMU_NOINLINE void *host_of_victim(CPUArchState *env, target_ulong addr,
                                          CPUTLBDesc *desc,
                                          CPUTLBDescFast *fast, size_t tag_ofs,
                                          uint64_t slots)
{
    struct uc_struct *uc = env->uc;
    const target_ulong page = addr & TARGET_PAGE_MASK;
    const size_t vidx = tlb_find_victim(uc, desc, slots, page, tag_ofs);
    const size_t index =
        (page >> TARGET_PAGE_BITS) & (fast->mask >> CPU_TLB_ENTRY_BITS);
    const CPUTLBEntry *entry = &fast->table[index];
    void *host = NULL;

    if (vidx == CPU_VTLB_SIZE) {
        return NULL;
    }
    tlb_swap_victim(uc, desc, fast, index, vidx);
    if (tlb_read_ofs(entry, tag_ofs) == page) {
        host = (void *)((uintptr_t)addr + entry->addend);
    }
    if (unlikely(++desc->n_victim_hits % 64 == 0)) {
        return tlb_part_victim(env, fast, vidx, host);
    }
    return host;
}

/* The same for a page that is in none of the tables: it gets its entry. */
static QEMU_NOINLINE void *host_of_fill(CPUArchState *env, target_ulong addr,
                                        TCGMemOpIdx oi, size_t size,
                                        MMUAccessType access, size_t tag_ofs,
                                        uintptr_t retaddr)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    const uintptr_t mmu_idx = get_mmuidx(oi);
    const CPUTLBEntry *entry;

    env_cpu(env)->tlb_fill_memop = get_memop(oi);
    tlb_fill(env_cpu(env), addr, size, access, mmu_idx, retaddr);
    entry = tlb_entry(env, mmu_idx, addr);
    if (tlb_read_ofs(entry, tag_ofs) != (addr & TARGET_PAGE_MASK)) {
        return NULL;
    }
    return (void *)((uintptr_t)addr + entry->addend);
}

/* Where an access inside of one page, at an address that it may have, is in the
 * memory of the host, if the page is plain RAM for it, see plain_ram; NULL if
 * not. The table has the entry of the page then, and it is good for this
 * access, though perhaps for no other one, see TLB_INVALID_MASK. */
static inline QEMU_ALWAYS_INLINE void *
host_of_access(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi, MemOp op,
               MMUAccessType access, size_t tag_ofs, uintptr_t retaddr)
{
    struct uc_struct *uc = env->uc;
    const uintptr_t mmu_idx = get_mmuidx(oi);
    const CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    target_ulong tag = tlb_read_ofs(entry, tag_ofs);

    /* Every access to a device comes here, and finds its page. */
    if (!tlb_hit(uc, tag, addr)) {
        CPUTLBDesc *desc = &env_tlb(env)->d[mmu_idx];
        const uint64_t slots = tlb_victim_slots(uc, desc, addr);

        if (slots) {
            void *host = host_of_victim(
                env, addr, desc, &env_tlb(env)->f[mmu_idx], tag_ofs, slots);

            if (host) {
                return host;
            }
            entry = tlb_entry(env, mmu_idx, addr);
            tag = tlb_read_ofs(entry, tag_ofs);
        }
        if (!slots || !tlb_hit(uc, tag, addr)) {
            return host_of_fill(env, addr, oi, memop_size(op), access, tag_ofs,
                                retaddr);
        }
    }
    return tag == (addr & TARGET_PAGE_MASK)
               ? (void *)((uintptr_t)addr + entry->addend)
               : NULL;
}

#ifdef TARGET_X86_64
static bool x86_access_pages_ok(CPUArchState *env, target_ulong addr,
                                uint64_t val, TCGMemOpIdx oi, uintptr_t retaddr,
                                MemOp op, MMUAccessType access);

/* Before the load of an instruction that stores at the same address, up to
 * LAST: the processor translates such an operand for the store from the start,
 * one page after the other. A page that is not there or may not be written
 * raises the fault of a store, before anything is read or told to a hook. */
static void QEMU_NOINLINE x86_operand_for_store(CPUArchState *env,
                                                target_ulong addr,
                                                target_ulong last,
                                                TCGMemOpIdx oi,
                                                uintptr_t retaddr)
{
    const uintptr_t mmu_idx = get_mmuidx(oi);
    target_ulong at = addr;

    env_cpu(env)->tlb_fill_memop = get_memop(oi);
    for (;;) {
        if (!x86_store_tag_hit(env, mmu_idx, at) &&
            !victim_tlb_hit(env, mmu_idx, tlb_index(env, mmu_idx, at),
                            offsetof(CPUTLBEntry, addr_write),
                            at & TARGET_PAGE_MASK)) {
            tlb_fill(env_cpu(env), at, last - at + 1, MMU_DATA_STORE, mmu_idx,
                     retaddr);
        }
        if (((at ^ last) & TARGET_PAGE_MASK) == 0) {
            return;
        }
        at = last & TARGET_PAGE_MASK;
    }
}
#endif

/* What the helpers do about an access that reaches another page, before they
 * look at anything else. DONE when nothing is left of it: it has been made,
 * or x86 refuses it. The result comes back in registers, because a variable
 * whose address is taken costs every hooked load a check of the stack. */
typedef struct LoadAcross {
    uint64_t val;
    bool done;
} LoadAcross;

#ifdef TARGET_X86_64
/* The rest of the two functions below, for pages that are not plain memory. By
 * themselves they need no stack frame. */
static LoadAcross QEMU_NOINLINE x86_load_across_checked(CPUArchState *env,
                                                        target_ulong addr,
                                                        TCGMemOpIdx oi,
                                                        uintptr_t retaddr,
                                                        MemOp op)
{
    LoadAcross res = {0, false};

    if (get_memop(oi) & MO_RMW) {
        x86_operand_for_store(env, addr,
                              addr + (1u << memop_span_bits(get_memop(oi))) - 1,
                              oi, retaddr);
    }
    if (!x86_access_pages_ok(env, addr, 0, oi, retaddr, op, MMU_DATA_LOAD)) {
        /* Leave before the destination is written, as for any read that
         * faults in load_helper_slow. */
        if (env->uc->nested_level > 0 && !env->uc->cpu->stopped) {
            cpu_loop_exit_restore(env->uc->cpu, retaddr);
        }
        res.done = true;
    }
    return res;
}

static bool QEMU_NOINLINE x86_store_across_refused(CPUArchState *env,
                                                   target_ulong addr,
                                                   uint64_t val, TCGMemOpIdx oi,
                                                   uintptr_t retaddr, MemOp op)
{
    return !x86_access_pages_ok(env, addr, val, oi, retaddr, op,
                                MMU_DATA_STORE);
}
#endif

static LoadAcross QEMU_NOINLINE load_across(CPUArchState *env,
                                            target_ulong addr, TCGMemOpIdx oi,
                                            uintptr_t retaddr, MemOp op)
{
    LoadAcross res = {0, true};
#ifdef TARGET_X86_64
    const unsigned span = 1u << memop_span_bits(get_memop(oi));
#else
    const unsigned span = memop_size(op);
#endif

    oi &= UC_OI_ACCESS;
    if (load_plain_pages(env, addr, oi, span, op, &res.val)) {
        return res;
    }
#ifdef TARGET_X86_64
    return x86_load_across_checked(env, addr, oi, retaddr, op);
#else
    res.done = false;
    return res;
#endif
}

static bool QEMU_NOINLINE store_across(CPUArchState *env, target_ulong addr,
                                       uint64_t val, TCGMemOpIdx oi,
                                       uintptr_t retaddr, MemOp op)
{
    oi &= UC_OI_ACCESS;
#ifdef TARGET_X86_64
    if (store_plain_pages(env, addr, val, oi,
                          1u << memop_span_bits(get_memop(oi)), op)) {
        return true;
    }
    return x86_store_across_refused(env, addr, val, oi, retaddr, op);
#else
    return store_plain_pages(env, addr, val, oi, memop_size(op), op);
#endif
}

static QEMU_NOINLINE uint64_t load_helper_rest(
    CPUArchState *env, target_ulong addr, TCGMemOpIdx oi, uintptr_t retaddr,
    MemOp op, bool code_read, FullLoadHelper *full_load,
    MemoryNotification state, bool filled)
{
    uintptr_t mmu_idx = get_mmuidx(oi);
    uintptr_t index = tlb_index(env, mmu_idx, addr);
    CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    target_ulong tlb_addr = code_read ? entry->addr_code : entry->addr_read;
    hwaddr paddr;
    const size_t tlb_off = code_read ?
        offsetof(CPUTLBEntry, addr_code) : offsetof(CPUTLBEntry, addr_read);
    const MMUAccessType access_type =
        code_read ? MMU_INST_FETCH : MMU_DATA_LOAD;
    unsigned a_bits = get_alignment_bits(get_memop(oi));
    void *haddr;
    uint64_t res;
    size_t size = memop_size(op);
    int error_code;
    bool handled;
    struct uc_struct *uc = env->uc;
    MemoryRegion *mr;
    HookSync sync = state.sync;
    bool read_hook_called = state.called;
    bool hooked_ram;
    /* A protection callback that handled this access is not called again
     * when the access is retried with a refreshed entry. */
    bool prot_handled = false;

    env_cpu(env)->tlb_fill_memop = get_memop(oi);
    /* Handle CPU specific unaligned behaviour */
    if (addr & ((1 << a_bits) - 1)) {
        cpu_unaligned_access(env_cpu(env), addr, access_type,
                             mmu_idx, retaddr);
    }

 retry_read:
    /* If the TLB entry is for a different page, reload and try again.  */
    if (!filled && !tlb_hit(env->uc, tlb_addr, addr)) {
        if (!victim_tlb_hit(env, mmu_idx, index, tlb_off,
                            addr & TARGET_PAGE_MASK)) {
            if (code_read) {
                before_code_fill(env);
            }
            tlb_fill(env_cpu(env), addr, size,
                     access_type, mmu_idx, retaddr);
            index = tlb_index(env, mmu_idx, addr);
            entry = tlb_entry(env, mmu_idx, addr);
        }
        tlb_addr = code_read ? entry->addr_code : entry->addr_read;
        filled = true;
    }
    if (filled) {
        tlb_addr &= ~TLB_INVALID_MASK; /* It is good for this access. */
        filled = false;
    }

    paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
    hooked_ram = !code_read && observed_ram(uc, entry, addr, size, PAGE_READ);
    mr = hooked_ram ? NULL : uc->memory_mapping(uc, paddr);

    // memory might be still unmapped while reading or fetching
    if (!hooked_ram && mr == NULL) {
        handled = false;
        // if there is already an unhandled eror, skip callbacks.
        if (uc->invalid_error == UC_ERR_OK) {
            if (code_read) {
                // code fetching  
                error_code = UC_ERR_FETCH_UNMAPPED;
                handled = event_handled(uc, UC_HOOK_MEM_FETCH_UNMAPPED_IDX,
                                        UC_MEM_FETCH_UNMAPPED, paddr, size, 0,
                                        retaddr, &sync);
            } else {
                // data reading
                error_code = UC_ERR_READ_UNMAPPED;
                handled = event_handled(uc, UC_HOOK_MEM_READ_UNMAPPED_IDX,
                                        UC_MEM_READ_UNMAPPED, paddr, size, 0,
                                        retaddr, &sync);
            }
        } else {
            error_code = uc->invalid_error;
        }

        if (handled) {
            /* The callback has mapped the page, and nothing knows of it yet.
             * What was read of the entry before is no answer: without its
             * invalid bit, an empty one is that of the last page. */
            if (!live_tag_hit(env, mmu_idx, addr, code_read, &index, &entry,
                              &tlb_addr)) {
                if (!victim_tlb_hit(env, mmu_idx, index, tlb_off,
                                    addr & TARGET_PAGE_MASK)) {
                    if (code_read) {
                        before_code_fill(env);
                    }
                    tlb_fill(env_cpu(env), addr, size,
                             access_type, mmu_idx, retaddr);
                    index = tlb_index(env, mmu_idx, addr);
                    entry = tlb_entry(env, mmu_idx, addr);
                }
                tlb_addr = code_read ? entry->addr_code : entry->addr_read;
                tlb_addr &= ~TLB_INVALID_MASK;
            }
            paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
            mr = uc->memory_mapping(uc, paddr);
            if (mr == NULL) {
                access_fails(uc, UC_ERR_MAP, paddr, retaddr, &sync);
                return 0;
            }
        } else {
            access_fails(uc, error_code, paddr, retaddr, &sync);
            return 0;
        }
    }

    /* Report a split read only once. A callback may replace the TLB or
     * change permissions. Recheck the live tag before using the addend. */
    if (!code_read && !uc->size_recur_mem && !read_hook_called) {
        first_observer(uc, retaddr, sync.done);
        read_hook_called = notify_memory(uc, UC_HOOK_MEM_READ_IDX, UC_MEM_READ,
                                         paddr, size, 0, retaddr, &sync);
        if (read_hook_called) {
            entry = tlb_entry(env, mmu_idx, addr);
            if (!observed_ram(uc, entry, addr, size, PAGE_READ)) {
                index = tlb_index(env, mmu_idx, addr);
                tlb_addr = entry->addr_read;
                goto retry_read;
            }
            paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
            hooked_ram = true;
        }
    }
    if (hooked_ram) {
        haddr = (void *)((uintptr_t)addr + entry->addend);
        res = load_memop(haddr, op);
        goto _out;
    }

    if (!code_read) {
        // callback on non-readable memory
        if (!prot_handled && mr != NULL &&
            !(mr->perms & UC_PROT_READ)) {  //non-readable
            if (event_handled(uc, UC_HOOK_MEM_READ_PROT_IDX, UC_MEM_READ_PROT,
                              paddr, size, 0, retaddr, &sync)) {
                prot_handled = true;
                if (!live_tag_hit(env, mmu_idx, addr, code_read, &index,
                                  &entry, &tlb_addr)) {
                    goto retry_read;
                }
            } else {
                access_fails(uc, UC_ERR_READ_PROT, paddr, retaddr, &sync);
                return 0;
            }
        }
    } else {
        // code fetching
        // Unicorn: callback on fetch from NX
        if (!prot_handled && mr != NULL &&
            !(mr->perms & UC_PROT_EXEC)) {  // non-executable
            if (event_handled(uc, UC_HOOK_MEM_FETCH_PROT_IDX, UC_MEM_FETCH_PROT,
                              paddr, size, 0, retaddr, &sync)) {
                prot_handled = true;
                if (!live_tag_hit(env, mmu_idx, addr, code_read, &index,
                                  &entry, &tlb_addr)) {
                    goto retry_read;
                }
            } else {
                access_fails(uc, UC_ERR_FETCH_PROT, paddr, retaddr, &sync);
                return 0;
            }
        }
    }

#ifdef TARGET_PROTECTS_SUBPAGES
    if ((addr & (size - 1)) != 0 && !code_read) {
        if (reaches_parts(env, addr, size, access_type, mmu_idx, tlb_off,
                          retaddr)) {
            res = load_each_byte(env, addr, oi, retaddr, op);
            goto _out;
        }
        /* The page behind it has been looked up, the table may have grown. */
        index = tlb_index(env, mmu_idx, addr);
        entry = tlb_entry(env, mmu_idx, addr);
    }
#endif

    /* Handle anything that isn't just a straight memory access.  */
    if (entry->hook_slow & PAGE_READ) {
        tlb_addr &= ~TLB_FORCE_SLOW;
    }
    if (unlikely(tlb_addr & ~TARGET_PAGE_MASK)) {
        CPUIOTLBEntry *iotlbentry;
        bool need_swap;

        /* For anything that is unaligned, recurse through full_load.  */
        if ((addr & (size - 1)) != 0) {
            goto do_unaligned_access;
        }

        iotlbentry = &env_tlb(env)->d[mmu_idx].iotlb[index];

        /* Handle watchpoints.  */
        if (unlikely(tlb_addr & TLB_WATCHPOINT)) {
            /* On watchpoint hit, this will longjmp out.  */
            cpu_check_watchpoint(env_cpu(env), addr, size,
                                 iotlbentry->attrs, BP_MEM_READ, retaddr);
        }

        need_swap = size > 1 && (tlb_addr & TLB_BSWAP);

        /* Handle I/O access.  */
        if (likely(tlb_addr & TLB_MMIO)) {
            const MemOp page_op = op ^ (need_swap * MO_BSWAP);
            bool half;

            res = io_readx(env, iotlbentry, mmu_idx, addr, retaddr, access_type,
                           page_op, &half);
            if (unlikely(half)) {
                res = deposit64(
                    res, memop_big_endian(page_op) ? 0 : 32, 32,
                    load_other_half(env, addr + 4, oi, retaddr, op, code_read));
            }
            goto _out;
        }

        haddr = (void *)((uintptr_t)addr + entry->addend);

        /*
         * Keep these two load_memop separate to ensure that the compiler
         * is able to fold the entire function to a single instruction.
         * There is a build-time assert inside to remind you of this.  ;-)
         */
        if (unlikely(need_swap)) {
            res = load_memop(haddr, op ^ MO_BSWAP);
            goto _out;
        }
        res = load_memop(haddr, op);
        goto _out;
    }

    /* Handle slow unaligned access (it spans two pages or IO).  */
    if (size > 1
        && unlikely((addr & ~TARGET_PAGE_MASK) + size - 1
                    >= TARGET_PAGE_SIZE)) {
        target_ulong addr1, addr2;
        uint64_t r1, r2;
        unsigned shift;
        int old_size;
    do_unaligned_access:
        addr1 = addr & ~((target_ulong)size - 1);
        addr2 = addr1 + size;
        old_size = uc->size_recur_mem;
        uc->size_recur_mem = size;
        r1 = full_load(env, addr1, oi, retaddr);
        r2 = full_load(env, addr2, oi, retaddr);
        uc->size_recur_mem = old_size;
        shift = (addr & (size - 1)) * 8;

        if (memop_big_endian(op)) {
            /* Big-endian combine.  */
            res = (r1 << shift) | (r2 >> ((size * 8) - shift));
        } else {
            /* Little-endian combine.  */
            res = (r1 >> shift) | (r2 << ((size * 8) - shift));
        }
        res = res & MAKE_64BIT_MASK(0, size * 8);
        goto _out;
    }

    haddr = (void *)((uintptr_t)addr + entry->addend);
    res = load_memop(haddr, op);

_out:
    if (!code_read && !uc->size_recur_mem) {
        notify_memory(uc, UC_HOOK_MEM_READ_AFTER_IDX, UC_MEM_READ_AFTER,
                      paddr, size, res, retaddr, &sync);
    }
    return res;
}

/* Where the helpers send a load they did not finish. */
static QEMU_NOINLINE uint64_t
load_helper_slow(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi,
                 uintptr_t retaddr, MemOp op, bool code_read,
                 FullLoadHelper *full_load, MemoryNotification state)
{
    bool filled = false; /* The table has the entry of this access. */

    oi &= UC_OI_ACCESS;
    if (code_read || (addr & ((1u << get_alignment_bits(get_memop(oi))) - 1))) {
        /* neither of these */
    } else if (unlikely(leaves_page(env->uc, addr, memop_size(op)))) {
#ifndef TARGET_X86_64 /* It has asked, see x86_access_reaches_page. */
        const LoadAcross across = load_across(env, addr, oi, retaddr, op);

        if (across.done) {
            return across.val;
        }
#endif
    } else {
        const void *host;

#ifdef TARGET_X86_64
        if ((get_memop(oi) & MO_RMW) &&
            !x86_store_tag_hit(env, get_mmuidx(oi), addr)) {
            x86_operand_for_store(env, addr, addr + memop_size(op) - 1, oi,
                                  retaddr);
        }
#endif
        host = host_of_access(env, addr, oi, op, MMU_DATA_LOAD,
                              offsetof(CPUTLBEntry, addr_read), retaddr);

        if (host) {
            return load_memop(host, op);
        }
        if (device_alone(env, addr, oi, op, false)) {
            return load_from_device(env, addr, oi, retaddr, op);
        }
        filled = true;
    }
    return load_helper_rest(env, addr, oi, retaddr, op, code_read, full_load,
                            state, filled);
}

static bool validate_page(CPUArchState *env, target_ulong addr, size_t size,
                          uint64_t val, uintptr_t mmu_idx, uintptr_t retaddr,
                          HookSync *sync, MMUAccessType access,
                          bool prepare_write, uintptr_t *index_out,
                          CPUTLBEntry **entry_out, target_ulong *tlb_addr_out);

#ifdef TARGET_X86_64
/* An x86 access that reaches another page, by itself or as the first part
 * of a wider operand (MO_SPAN_*), checks its first page and then the next
 * before anything is read, written or reported to the memory hooks: an
 * access that faults on either page leaves memory and devices as they
 * were, as the processor makes such an access in one piece. */
static inline bool x86_access_reaches_page(target_ulong addr, TCGMemOpIdx oi,
                                           MemOp op)
{
    const MemOp mop = get_memop(oi);
    unsigned bits;

    /* No operand is wider than 64 bytes. */
    if (likely((addr & ~TARGET_PAGE_MASK) <= TARGET_PAGE_SIZE - 64)) {
        return false;
    }
    /* An access that breaks its alignment faults for that first, in the
     * slow path, before any page is looked at. */
    if (addr & ((1u << get_alignment_bits(mop)) - 1)) {
        return false;
    }
    /* The smaller accesses that complete a split access carry its
     * operation; their access was checked whole. */
    bits = (mop & MO_SIZE) == (op & MO_SIZE) ? memop_span_bits(mop) : 0;
    return bits != 0 &&
           (addr & ~TARGET_PAGE_MASK) + (1u << bits) - 1 >= TARGET_PAGE_SIZE;
}

static bool QEMU_NOINLINE x86_access_pages_ok(CPUArchState *env,
                                              target_ulong addr, uint64_t val,
                                              TCGMemOpIdx oi, uintptr_t retaddr,
                                              MemOp op, MMUAccessType access)
{
    const MemOp mop = get_memop(oi);
    const uintptr_t mmu_idx = get_mmuidx(oi);
    const size_t size = memop_size(op);
    const target_ulong last =
        addr + (((target_ulong)1 << memop_span_bits(mop)) - 1);
    const target_ulong page2 = last & TARGET_PAGE_MASK;
    const size_t size1 = MIN(size, (size_t)(page2 - addr));
    uintptr_t index;
    CPUTLBEntry *entry;
    target_ulong tlb_addr;
    HookSync sync = {0};
    CPUState *cpu = env_cpu(env);

    cpu->tlb_fill_memop = mop;
    /* A cached translation for the first page says nothing about the last
     * byte of the operand. Let the CPU raise #GP or #SS before checking the
     * permissions of that page, just as on a miss. A virtual TLB supplies
     * its own translations. */
    if (unlikely(!x86_canonical_value(env, last)) &&
        (env->hflags & HF_LMA_MASK) &&
        cpu->cc->tlb_fill == cpu->cc->tlb_fill_cpu) {
        tlb_fill(cpu, addr, last - addr + 1, access, mmu_idx, retaddr);
    }
    return validate_page(env, addr, last - addr + 1, val, mmu_idx, retaddr,
                         &sync, access, false, &index, &entry, &tlb_addr) &&
           validate_page(env, page2, last - page2 + 1,
                         size1 < size ? val >> (size1 * 8) : 0, mmu_idx,
                         retaddr, &sync, access, false, &index, &entry,
                         &tlb_addr);
}
#endif

/* What is inlined into the helpers of translated loads and stores is
 * stated in this file, with QEMU_ALWAYS_INLINE and QEMU_NOINLINE, and not
 * left to the compiler's budget for it. The file sits at the edge of that
 * budget: twice a few lines added elsewhere in it changed the choice for
 * the helper of a store with a memory hook, which went from 197 host
 * instructions to 205 and to 230 on a path the lines were not on. */
static inline QEMU_ALWAYS_INLINE uint64_t
load_helper(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi,
            uintptr_t retaddr, MemOp op, bool code_read,
            FullLoadHelper *full_load)
{
    MemoryNotification state = {0};
    uint64_t val = 0;
#ifdef TARGET_X86_64
    if (!code_read && unlikely(x86_access_reaches_page(addr, oi, op))) {
        const LoadAcross across = load_across(env, addr, oi, retaddr, op);

        if (across.done) {
            return across.val;
        }
    }
#endif
    if (!code_read &&
        access_observed_ram(env, addr, oi, retaddr, op, false, &val, &state)) {
        return val;
    }
    return load_helper_slow(env, addr, oi, retaddr, op, code_read, full_load,
                            state);
}

/*
 * For the benefit of TCG generated code, we want to avoid the
 * complication of ABI-specific return type promotion and always
 * return a value extended to the register size of the host. This is
 * tcg_target_long, except in the case of a 32-bit host and 64-bit
 * data, and for that we always have uint64_t.
 *
 * We don't bother with this widened value for SOFTMMU_CODE_ACCESS.
 */

/* Behind an access of generated code, whose slow path has only this: whether
 * a callback has asked for a stop. OI says how to ask, or not to ask here.
 * What is inlined into the helpers uses the rest of it only, and what is not
 * takes this part away: with two kinds of OI the compiler has one register
 * more to save around every hook. */
static inline QEMU_ALWAYS_INLINE void
ask_behind_access(CPUArchState *env, TCGMemOpIdx oi, uintptr_t retaddr)
{
    if (unlikely(cpu_loop_exit_requested(env_cpu(env))) &&
        oi >> UC_OI_ASK_SHIFT) {
        uc_ask(env, 0, (oi >> UC_OI_ASK_SHIFT) - 1, retaddr);
    }
}

static inline QEMU_ALWAYS_INLINE uint64_t
full_ldub_mmu(CPUArchState *env, target_ulong addr,
                              TCGMemOpIdx oi, uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_UB, false, full_ldub_mmu);
}

tcg_target_ulong helper_ret_ldub_mmu(CPUArchState *env, target_ulong addr,
                                     TCGMemOpIdx oi, uintptr_t retaddr)
{
    const uint64_t val = full_ldub_mmu(env, addr, oi, retaddr);

    ask_behind_access(env, oi, retaddr);
    return val;
}

static inline QEMU_ALWAYS_INLINE uint64_t
full_le_lduw_mmu(CPUArchState *env, target_ulong addr,
                                 TCGMemOpIdx oi, uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_LEUW, false,
                       full_le_lduw_mmu);
}

tcg_target_ulong helper_le_lduw_mmu(CPUArchState *env, target_ulong addr,
                                    TCGMemOpIdx oi, uintptr_t retaddr)
{
    const uint64_t val = full_le_lduw_mmu(env, addr, oi, retaddr);

    ask_behind_access(env, oi, retaddr);
    return val;
}

static inline QEMU_ALWAYS_INLINE uint64_t
full_be_lduw_mmu(CPUArchState *env, target_ulong addr,
                                 TCGMemOpIdx oi, uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_BEUW, false,
                       full_be_lduw_mmu);
}

tcg_target_ulong helper_be_lduw_mmu(CPUArchState *env, target_ulong addr,
                                    TCGMemOpIdx oi, uintptr_t retaddr)
{
    const uint64_t val = full_be_lduw_mmu(env, addr, oi, retaddr);

    ask_behind_access(env, oi, retaddr);
    return val;
}

static inline QEMU_ALWAYS_INLINE uint64_t
full_le_ldul_mmu(CPUArchState *env, target_ulong addr,
                                 TCGMemOpIdx oi, uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_LEUL, false,
                       full_le_ldul_mmu);
}

tcg_target_ulong helper_le_ldul_mmu(CPUArchState *env, target_ulong addr,
                                    TCGMemOpIdx oi, uintptr_t retaddr)
{
    const uint64_t val = full_le_ldul_mmu(env, addr, oi, retaddr);

    ask_behind_access(env, oi, retaddr);
    return val;
}

static inline QEMU_ALWAYS_INLINE uint64_t
full_be_ldul_mmu(CPUArchState *env, target_ulong addr,
                                 TCGMemOpIdx oi, uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_BEUL, false,
                       full_be_ldul_mmu);
}

tcg_target_ulong helper_be_ldul_mmu(CPUArchState *env, target_ulong addr,
                                    TCGMemOpIdx oi, uintptr_t retaddr)
{
    const uint64_t val = full_be_ldul_mmu(env, addr, oi, retaddr);

    ask_behind_access(env, oi, retaddr);
    return val;
}

static inline QEMU_ALWAYS_INLINE uint64_t
full_le_ldq_mmu(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi,
                uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_LEQ, false,
                       full_le_ldq_mmu);
}

uint64_t helper_le_ldq_mmu(CPUArchState *env, target_ulong addr,
                           TCGMemOpIdx oi, uintptr_t retaddr)
{
    const uint64_t val = full_le_ldq_mmu(env, addr, oi, retaddr);

    ask_behind_access(env, oi, retaddr);
    return val;
}

static inline QEMU_ALWAYS_INLINE uint64_t
full_be_ldq_mmu(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi,
                uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_BEQ, false,
                       full_be_ldq_mmu);
}

uint64_t helper_be_ldq_mmu(CPUArchState *env, target_ulong addr,
                           TCGMemOpIdx oi, uintptr_t retaddr)
{
    const uint64_t val = full_be_ldq_mmu(env, addr, oi, retaddr);

    ask_behind_access(env, oi, retaddr);
    return val;
}

/*
 * Provide signed versions of the load routines as well.  We can of course
 * avoid this for 64-bit data, or for 32-bit data on 32-bit host.
 */


tcg_target_ulong helper_ret_ldsb_mmu(CPUArchState *env, target_ulong addr,
                                     TCGMemOpIdx oi, uintptr_t retaddr)
{
    return (int8_t)helper_ret_ldub_mmu(env, addr, oi, retaddr);
}

tcg_target_ulong helper_le_ldsw_mmu(CPUArchState *env, target_ulong addr,
                                    TCGMemOpIdx oi, uintptr_t retaddr)
{
    return (int16_t)helper_le_lduw_mmu(env, addr, oi, retaddr);
}

tcg_target_ulong helper_be_ldsw_mmu(CPUArchState *env, target_ulong addr,
                                    TCGMemOpIdx oi, uintptr_t retaddr)
{
    return (int16_t)helper_be_lduw_mmu(env, addr, oi, retaddr);
}

tcg_target_ulong helper_le_ldsl_mmu(CPUArchState *env, target_ulong addr,
                                    TCGMemOpIdx oi, uintptr_t retaddr)
{
    return (int32_t)helper_le_ldul_mmu(env, addr, oi, retaddr);
}

tcg_target_ulong helper_be_ldsl_mmu(CPUArchState *env, target_ulong addr,
                                    TCGMemOpIdx oi, uintptr_t retaddr)
{
    return (int32_t)helper_be_ldul_mmu(env, addr, oi, retaddr);
}

/*
 * Load helpers for cpu_ldst.h.
 */

/* The access of a C helper to plain RAM, made as translated code makes
 * its own: the tag of the page in the TLB has no flag, so the page is
 * mapped, may be accessed this way, and has no hook or watchpoint on it,
 * and for a store it holds no translated code, is under no snapshot and
 * shares its storage with no other mapping. Returns the host address, or
 * NULL for an access that leaves the page, is not aligned as the memory
 * operation asks, or needs the slow path, which looks up the mapping of
 * the address, asks for its permissions and walks the hooks: about 300
 * host instructions for a load. */
static inline QEMU_ALWAYS_INLINE void *
plain_ram(CPUArchState *env, target_ulong addr, TCGMemOpIdx oi, unsigned size,
          bool write)
{
    struct uc_struct *uc = env->uc;
    const CPUTLBEntry *entry = tlb_entry(env, get_mmuidx(oi), addr);
    const target_ulong tag = write ? tlb_addr_write(entry) : entry->addr_read;

    (void)uc; /* Targets with variable page sizes read the mask from uc. */
    if (unlikely(tag != (addr & TARGET_PAGE_MASK) ||
                 (addr & ~TARGET_PAGE_MASK) > TARGET_PAGE_SIZE - size ||
                 (addr & ((1u << get_alignment_bits(get_memop(oi))) - 1)))) {
        return NULL;
    }
    return (void *)((uintptr_t)addr + entry->addend);
}

static inline QEMU_ALWAYS_INLINE uint64_t
cpu_load_helper(CPUArchState *env, abi_ptr addr, int mmu_idx,
                uintptr_t retaddr, MemOp op, FullLoadHelper *full_load)
{
    TCGMemOpIdx oi;
    void *host;

    op &= ~MO_SIGN;
    oi = make_memop_idx(op, mmu_idx);
    host = plain_ram(env, addr, oi, memop_size(op), false);
    if (likely(host)) {
        return load_memop(host, op);
    }
    return full_load(env, addr, oi, retaddr);
}

uint32_t cpu_ldub_mmuidx_ra(CPUArchState *env, abi_ptr addr,
                            int mmu_idx, uintptr_t ra)
{
    return cpu_load_helper(env, addr, mmu_idx, ra, MO_UB, full_ldub_mmu);
}

int cpu_ldsb_mmuidx_ra(CPUArchState *env, abi_ptr addr,
                       int mmu_idx, uintptr_t ra)
{
    return (int8_t)cpu_load_helper(env, addr, mmu_idx, ra, MO_SB,
                                   full_ldub_mmu);
}

uint32_t cpu_lduw_mmuidx_ra(CPUArchState *env, abi_ptr addr,
                            int mmu_idx, uintptr_t ra)
{
    return cpu_load_helper(env, addr, mmu_idx, ra, MO_TEUW,
                           MO_TE == MO_LE
                           ? full_le_lduw_mmu : full_be_lduw_mmu);
}

int cpu_ldsw_mmuidx_ra(CPUArchState *env, abi_ptr addr,
                       int mmu_idx, uintptr_t ra)
{
    return (int16_t)cpu_load_helper(env, addr, mmu_idx, ra, MO_TESW,
                                    MO_TE == MO_LE
                                    ? full_le_lduw_mmu : full_be_lduw_mmu);
}

uint32_t cpu_ldl_mmuidx_ra(CPUArchState *env, abi_ptr addr,
                           int mmu_idx, uintptr_t ra)
{
    return cpu_load_helper(env, addr, mmu_idx, ra, MO_TEUL,
                           MO_TE == MO_LE
                           ? full_le_ldul_mmu : full_be_ldul_mmu);
}

uint64_t cpu_ldq_mmuidx_ra(CPUArchState *env, abi_ptr addr,
                           int mmu_idx, uintptr_t ra)
{
    return cpu_load_helper(env, addr, mmu_idx, ra, MO_TEQ,
                           MO_TE == MO_LE
                           ? helper_le_ldq_mmu : helper_be_ldq_mmu);
}

/* A zero-extending load of size op, MO_UB, MO_TEUW, MO_TEUL or MO_TEQ,
 * whose memory operation also carries flags such as MO_STACK, which only
 * the slow path reads. */
uint64_t cpu_ld_flagged_mmuidx_ra(CPUArchState *env, abi_ptr addr, MemOp op,
                                  MemOp flags, int mmu_idx, uintptr_t ra)
{
    const TCGMemOpIdx oi = make_memop_idx(op | flags, mmu_idx);
    const void *host = plain_ram(env, addr, oi, memop_size(op), false);

    if (likely(host)) {
        return load_memop(host, op);
    }
    switch (op) {
    case MO_UB:
        return full_ldub_mmu(env, addr, oi, ra);
    case MO_TEUW:
        return MO_TE == MO_LE ? full_le_lduw_mmu(env, addr, oi, ra)
                              : full_be_lduw_mmu(env, addr, oi, ra);
    case MO_TEUL:
        return MO_TE == MO_LE ? full_le_ldul_mmu(env, addr, oi, ra)
                              : full_be_ldul_mmu(env, addr, oi, ra);
    case MO_TEQ:
        return MO_TE == MO_LE ? helper_le_ldq_mmu(env, addr, oi, ra)
                              : helper_be_ldq_mmu(env, addr, oi, ra);
    default:
        g_assert_not_reached();
    }
}

uint32_t cpu_ldub_data_ra(CPUArchState *env, target_ulong ptr,
                          uintptr_t retaddr)
{
    return cpu_ldub_mmuidx_ra(env, ptr, cpu_mmu_index(env, false), retaddr);
}

int cpu_ldsb_data_ra(CPUArchState *env, target_ulong ptr, uintptr_t retaddr)
{
    return cpu_ldsb_mmuidx_ra(env, ptr, cpu_mmu_index(env, false), retaddr);
}

uint32_t cpu_lduw_data_ra(CPUArchState *env, target_ulong ptr,
                          uintptr_t retaddr)
{
    return cpu_lduw_mmuidx_ra(env, ptr, cpu_mmu_index(env, false), retaddr);
}

int cpu_ldsw_data_ra(CPUArchState *env, target_ulong ptr, uintptr_t retaddr)
{
    return cpu_ldsw_mmuidx_ra(env, ptr, cpu_mmu_index(env, false), retaddr);
}

uint32_t cpu_ldl_data_ra(CPUArchState *env, target_ulong ptr, uintptr_t retaddr)
{
    return cpu_ldl_mmuidx_ra(env, ptr, cpu_mmu_index(env, false), retaddr);
}

uint64_t cpu_ldq_data_ra(CPUArchState *env, target_ulong ptr, uintptr_t retaddr)
{
    return cpu_ldq_mmuidx_ra(env, ptr, cpu_mmu_index(env, false), retaddr);
}

uint32_t cpu_ldub_data(CPUArchState *env, target_ulong ptr)
{
    return cpu_ldub_data_ra(env, ptr, 0);
}

int cpu_ldsb_data(CPUArchState *env, target_ulong ptr)
{
    return cpu_ldsb_data_ra(env, ptr, 0);
}

uint32_t cpu_lduw_data(CPUArchState *env, target_ulong ptr)
{
    return cpu_lduw_data_ra(env, ptr, 0);
}

int cpu_ldsw_data(CPUArchState *env, target_ulong ptr)
{
    return cpu_ldsw_data_ra(env, ptr, 0);
}

uint32_t cpu_ldl_data(CPUArchState *env, target_ulong ptr)
{
    return cpu_ldl_data_ra(env, ptr, 0);
}

uint64_t cpu_ldq_data(CPUArchState *env, target_ulong ptr)
{
    return cpu_ldq_data_ra(env, ptr, 0);
}

/*
 * Store Helpers
 */

static inline void
store_memop(void *haddr, uint64_t val, MemOp op)
{
    switch (op) {
    case MO_UB:
        stb_p(haddr, val);
        break;
    case MO_BEUW:
        stw_be_p(haddr, val);
        break;
    case MO_LEUW:
        stw_le_p(haddr, val);
        break;
    case MO_BEUL:
        stl_be_p(haddr, val);
        break;
    case MO_LEUL:
        stl_le_p(haddr, val);
        break;
    case MO_BEQ:
        stq_be_p(haddr, val);
        break;
    case MO_LEQ:
        stq_le_p(haddr, val);
        break;
    default:
        // qemu_build_not_reached();
        break;
    }
}

/*
 * Validate a page before an unaligned store starts modifying memory, or
 * before an instruction that must read all of an area or none of it does.
 * The ordinary slow path discovers invalid mappings one byte at a time,
 * which is too late once an access has crossed from a valid page into an
 * invalid one.  ACCESS is MMU_DATA_STORE or MMU_DATA_LOAD; only a store
 * that will be made, PREPARE_WRITE, copies a snapshot page.
 */
static bool validate_page(CPUArchState *env, target_ulong addr, size_t size,
                          uint64_t val, uintptr_t mmu_idx, uintptr_t retaddr,
                          HookSync *sync, MMUAccessType access,
                          bool prepare_write, uintptr_t *index_out,
                          CPUTLBEntry **entry_out, target_ulong *tlb_addr_out)
{
    struct uc_struct *uc = env->uc;
    const bool is_store = access == MMU_DATA_STORE;
    const size_t tlb_off = is_store ? offsetof(CPUTLBEntry, addr_write)
                                    : offsetof(CPUTLBEntry, addr_read);
    const int unmapped_hook = is_store ? UC_HOOK_MEM_WRITE_UNMAPPED_IDX
                                       : UC_HOOK_MEM_READ_UNMAPPED_IDX;
    const int prot_hook =
        is_store ? UC_HOOK_MEM_WRITE_PROT_IDX : UC_HOOK_MEM_READ_PROT_IDX;
    const uc_mem_type unmapped_type =
        is_store ? UC_MEM_WRITE_UNMAPPED : UC_MEM_READ_UNMAPPED;
    const uc_mem_type prot_type = is_store ? UC_MEM_WRITE_PROT : UC_MEM_READ_PROT;
    const uc_err unmapped_error =
        is_store ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
    const uc_err prot_error = is_store ? UC_ERR_WRITE_PROT : UC_ERR_READ_PROT;
    const int perm = is_store ? UC_PROT_WRITE : UC_PROT_READ;
    uintptr_t index = tlb_index(env, mmu_idx, addr);
    CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    target_ulong tlb_addr = tlb_read_ofs(entry, tlb_off);
    hwaddr paddr;
    MemoryRegion *mr;

    if (!tlb_hit(env->uc, tlb_addr, addr)) {
        if (!victim_tlb_hit(env, mmu_idx, index, tlb_off,
                            addr & TARGET_PAGE_MASK)) {
            tlb_fill(env_cpu(env), addr, size, access, mmu_idx,
                     retaddr);
            index = tlb_index(env, mmu_idx, addr);
            entry = tlb_entry(env, mmu_idx, addr);
        }
        tlb_addr = tlb_read_ofs(entry, tlb_off) & ~TLB_INVALID_MASK;
    }

    paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
    mr = uc->memory_mapping(uc, paddr);
    if (mr == NULL) {
        if (!event_handled(uc, unmapped_hook, unmapped_type, paddr, size, val,
                           retaddr, sync)) {
            access_fails(uc, unmapped_error, paddr, retaddr, sync);
            return false;
        }

        index = tlb_index(env, mmu_idx, addr);
        entry = tlb_entry(env, mmu_idx, addr);
        tlb_addr = tlb_read_ofs(entry, tlb_off);
        if (!tlb_hit(env->uc, tlb_addr, addr)) {
            if (!victim_tlb_hit(env, mmu_idx, index, tlb_off,
                                addr & TARGET_PAGE_MASK)) {
                tlb_fill(env_cpu(env), addr, size, access, mmu_idx,
                         retaddr);
                index = tlb_index(env, mmu_idx, addr);
                entry = tlb_entry(env, mmu_idx, addr);
            }
            tlb_addr = tlb_read_ofs(entry, tlb_off) & ~TLB_INVALID_MASK;
        }
        paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
        mr = uc->memory_mapping(uc, paddr);
        if (mr == NULL) {
            access_fails(uc, UC_ERR_MAP, paddr, retaddr, sync);
            return false;
        }
    }

    if (!(mr->perms & perm)) {
        if (!event_handled(uc, prot_hook, prot_type, paddr, size, val,
                           retaddr, sync)) {
            access_fails(uc, prot_error, paddr, retaddr, sync);
            return false;
        }

        index = tlb_index(env, mmu_idx, addr);
        entry = tlb_entry(env, mmu_idx, addr);
        tlb_addr = tlb_read_ofs(entry, tlb_off);
        if (!tlb_hit(env->uc, tlb_addr, addr)) {
            if (!victim_tlb_hit(env, mmu_idx, index, tlb_off,
                                addr & TARGET_PAGE_MASK)) {
                tlb_fill(env_cpu(env), addr, size, access, mmu_idx,
                         retaddr);
                index = tlb_index(env, mmu_idx, addr);
                entry = tlb_entry(env, mmu_idx, addr);
            }
            tlb_addr = tlb_read_ofs(entry, tlb_off) & ~TLB_INVALID_MASK;
        }
        paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
        mr = uc->memory_mapping(uc, paddr);
        if (mr == NULL || !(mr->perms & perm)) {
            access_fails(uc, prot_error, paddr, retaddr, sync);
            return false;
        }
    }

    if (prepare_write && uc_snapshot_holds(uc, mr)) {
        mr = memory_cow(uc, mr, paddr & TARGET_PAGE_MASK, TARGET_PAGE_SIZE,
                        retaddr);
        if (!mr) {
            access_fails(uc, UC_ERR_NOMEM, paddr, retaddr, sync);
            return false;
        }
        tlb_fill(env_cpu(env), addr, size, access, mmu_idx, retaddr);
        index = tlb_index(env, mmu_idx, addr);
        entry = tlb_entry(env, mmu_idx, addr);
        tlb_addr = tlb_read_ofs(entry, tlb_off);
    }

    *index_out = index;
    *entry_out = entry;
    *tlb_addr_out = tlb_addr;
    return true;
}

/* Share physical permissions and repair callbacks between actual stores and
 * permission probes. A probe must not dirty RAM, perform device I/O or report
 * an access to the memory hooks. */
static QEMU_NOINLINE bool access_preflight(CPUArchState *env,
                                           target_ulong addr, size_t size,
                                           uint64_t val, uintptr_t mmu_idx,
                                           uintptr_t retaddr,
                                           MMUAccessType access,
                                           bool prepare_write)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = env->uc;
#endif
    HookSync sync = {0};
    size_t consumed = 0;

    env_cpu(env)->tlb_fill_memop = 0;
    while (consumed < size) {
        const target_ulong part_addr = addr + consumed;
        const size_t page_left =
            TARGET_PAGE_SIZE - (part_addr & ~TARGET_PAGE_MASK);
        const size_t part_size = MIN(size - consumed, page_left);
        /* Only the first eight bytes carry a value for the hooks. */
        const uint64_t part_val =
            consumed < sizeof(val) ? val >> (consumed * 8) : 0;
        uintptr_t index;
        CPUTLBEntry *entry;
        target_ulong tlb_addr;

        if (!validate_page(env, part_addr, part_size, part_val, mmu_idx,
                           retaddr, &sync, access, prepare_write, &index,
                           &entry, &tlb_addr)) {
            return false;
        }
        if (prepare_write && unlikely(tlb_addr & TLB_WATCHPOINT)) {
            cpu_check_watchpoint(env_cpu(env), part_addr, part_size,
                                 env_tlb(env)->d[mmu_idx].iotlb[index].attrs,
                                 BP_MEM_WRITE, retaddr);
        }
        consumed += part_size;
    }
    return true;
}

#ifdef TARGET_X86_64
/* Whether SIZE bytes at ADDR lie in one or two pages that are plain RAM for the
 * access, see plain_pages: a probe of them has nothing to ask. */
static inline QEMU_ALWAYS_INLINE bool
x86_plain_operand(CPUArchState *env, target_ulong addr, size_t size,
                  uintptr_t mmu_idx, bool write)
{
    uintptr_t addends[2];

    return size <= TARGET_PAGE_SIZE &&
           plain_pages(env, addr, make_memop_idx(MO_8, mmu_idx), size, write,
                       addends);
}

/* Where a store of the SIZE bytes at ADDR may go directly: they lie in one page
 * of plain RAM. NULL when somebody is to be asked or told, or code is to be
 * dropped. */
void *x86_plain_store_host(CPUArchState *env, target_ulong addr, size_t size)
{
    const CPUTLBEntry *entry = tlb_entry(env, cpu_mmu_index(env, false), addr);

    if (unlikely(tlb_addr_write(entry) != (addr & TARGET_PAGE_MASK) ||
                 (addr & ~TARGET_PAGE_MASK) > TARGET_PAGE_SIZE - size)) {
        return NULL;
    }
    return (void *)((uintptr_t)addr + entry->addend);
}

/* Validate a complete x86 vector-store element before any lane is committed. */
bool x86_evex_store_preflight(CPUArchState *env, target_ulong addr, size_t size,
                              uint64_t val, uintptr_t retaddr)
{
    const uintptr_t mmu_idx = cpu_mmu_index(env, false);

    if (likely(x86_plain_operand(env, addr, size, mmu_idx, true))) {
        return true;
    }
    return access_preflight(env, addr, size, val, mmu_idx, retaddr,
                            MMU_DATA_STORE, true);
}

bool x86_probe_write(CPUArchState *env, target_ulong addr, size_t size,
                     uintptr_t retaddr)
{
    const uintptr_t mmu_idx = cpu_mmu_index(env, false);

    if (likely(x86_plain_operand(env, addr, size, mmu_idx, true))) {
        return true;
    }
    return access_preflight(env, addr, size, 0, mmu_idx, retaddr,
                            MMU_DATA_STORE, false);
}

bool x86_probe_read(CPUArchState *env, target_ulong addr, size_t size,
                    uintptr_t retaddr)
{
    const uintptr_t mmu_idx = cpu_mmu_index(env, false);

    if (likely(x86_plain_operand(env, addr, size, mmu_idx, false))) {
        return true;
    }
    return access_preflight(env, addr, size, 0, mmu_idx, retaddr, MMU_DATA_LOAD,
                            false);
}
#endif

/* A page with translated code on it takes every store through the slow
 * path, for the code under a store to be dropped. Most such stores touch
 * no code: data next to a routine, or a buffer that a decoder on the same
 * page fills. Once the page has its bitmap of code such a store is done
 * here. The tag of the page says the rest: the one slow flag stands for
 * code alone when no storage is mapped twice and no snapshot is held, an
 * observer or a page that refuses writes has a flag of its own, and
 * memory that is not mapped has no entry.
 *
 * This is asked at the start of the slow path and not in the helpers in
 * front of it. There it made a store with a memory hook, which never
 * comes here, longer: by four instructions when it was inlined, and by a
 * twentieth of its time on an E-core, in a build by Clang, when it was
 * called. */
static inline QEMU_ALWAYS_INLINE void *host_beside_code(CPUArchState *env,
                                                        target_ulong addr,
                                                        TCGMemOpIdx oi,
                                                        unsigned size)
{
    struct uc_struct *uc = env->uc;
    const uintptr_t mmu_idx = get_mmuidx(oi);
    const CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    const unsigned a_bits = get_alignment_bits(get_memop(oi));

    if (tlb_addr_write(entry) != ((addr & TARGET_PAGE_MASK) | TLB_NOTDIRTY) ||
        (addr & ((1u << a_bits) - 1)) || uc->snapshot_level ||
        uc->host_alias_pairs) {
        return NULL;
    }
    const uintptr_t index = tlb_index(env, mmu_idx, addr);
    const ram_addr_t ram_addr =
        addr + env_tlb(env)->d[mmu_idx].iotlb[index].addr;
    if (!tb_page_write_misses_code(uc, ram_addr, size)) {
        return NULL;
    }
    return (void *)((uintptr_t)addr + entry->addend);
}

static inline QEMU_ALWAYS_INLINE bool
store_beside_code(CPUArchState *env, target_ulong addr, uint64_t val,
                  TCGMemOpIdx oi, MemOp op)
{
    void *host = host_beside_code(env, addr, oi, memop_size(op));

    if (!host) {
        return false;
    }
    store_memop(host, val, op);
    return true;
}

#ifdef TCG_TARGET_SSE_SLOW_PATH
/* A vector of SIZE bytes, 16 or 32, in pieces of 16 as the CPU state has it. */
static inline void copy_vec(char *to, const char *from, unsigned size)
{
    memcpy(to, from, 16);
    if (size == 32) {
        memcpy(to + 16, from + 16, 16);
    }
}

/* What is left of a vector in one of two pages: N bytes, fewer than 32. */
static inline void store_vec_part(char *host, const char *vector, unsigned n)
{
    unsigned size;

    for (size = 16; size; size >>= 1) {
        if (n & size) {
            memcpy(host, vector, size);
            host += size;
            vector += size;
        }
    }
}

/* A vector that goes on in the next page. */
static QEMU_NOINLINE bool st_vec_across(CPUArchState *env, target_ulong addr,
                                        const char *vector, uint32_t oi,
                                        unsigned size)
{
    const unsigned first = TARGET_PAGE_SIZE - (addr & ~TARGET_PAGE_MASK);
    const target_ulong next = addr + first;
    uintptr_t addends[2];

    if (!plain_pages(env, addr, oi, size, true, addends)) {
        return false;
    }
    store_vec_part((char *)((uintptr_t)addr + addends[0]), vector, first);
    store_vec_part((char *)((uintptr_t)next + addends[1]), vector + first,
                   size - first);
    return true;
}

/* The 8 bytes at AT of a vector whose first FIRST bytes are at HOST and the
 * others at REST. */
static inline uint64_t ld_vec_word(const char *host, const char *rest,
                                   unsigned first, unsigned at)
{
    unsigned bits;

    if (at + 8 <= first) {
        return ldq_he_p(host + at);
    }
    if (at >= first) {
        return ldq_he_p(rest + at - first);
    }
    bits = (first - at) * 8;
    return ldq_he_p(host + first - 8) >> (64 - bits) | ldq_he_p(rest) << bits;
}

static QEMU_NOINLINE bool ld_vec_across(CPUArchState *env, target_ulong addr,
                                        char *vector, uint32_t oi,
                                        unsigned size)
{
    const unsigned first = TARGET_PAGE_SIZE - (addr & ~TARGET_PAGE_MASK);
    const target_ulong next = addr + first;
    const char *host, *rest;
    uintptr_t addends[2];
    unsigned i;

    if (!plain_pages(env, addr, oi, size, false, addends)) {
        return false;
    }
    host = (const char *)((uintptr_t)addr + addends[0]);
    rest = (const char *)((uintptr_t)next + addends[1]);
    for (i = 0; i < size; i += 16) {
        /* one store, see tcg_gen_x86_sse */
        _mm_storeu_si128((__m128i *)(vector + i),
                         _mm_set_epi64x(ld_vec_word(host, rest, first, i + 8),
                                        ld_vec_word(host, rest, first, i)));
    }
    return true;
}
#endif

static QEMU_NOINLINE void store_helper_rest(CPUArchState *env,
                                            target_ulong addr, uint64_t val,
                                            TCGMemOpIdx oi, uintptr_t retaddr,
                                            MemOp op, MemoryNotification state,
                                            bool filled)
{
    struct uc_struct *uc = env->uc;
    uintptr_t mmu_idx = get_mmuidx(oi);
    uintptr_t index = tlb_index(env, mmu_idx, addr);
    CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    target_ulong tlb_addr = tlb_addr_write(entry);
    hwaddr paddr;
    const size_t tlb_off = offsetof(CPUTLBEntry, addr_write);
    unsigned a_bits = get_alignment_bits(get_memop(oi));
    void *haddr;
    size_t size = memop_size(op);
    MemoryRegion *mr;
    HookSync sync = state.sync;
    bool write_hook_called = state.called;
    bool repaired = false;

    env_cpu(env)->tlb_fill_memop = get_memop(oi);
    /* Handle CPU specific unaligned behaviour */
    if (addr & ((1 << a_bits) - 1)) {
        cpu_unaligned_access(env_cpu(env), addr, MMU_DATA_STORE, mmu_idx,
                             retaddr);
    }

    /* If the TLB entry is for a different page, reload and try again.  */
    if (!filled && !tlb_hit(env->uc, tlb_addr, addr)) {
        if (!victim_tlb_hit(env, mmu_idx, index, tlb_off,
                            addr & TARGET_PAGE_MASK)) {
            tlb_fill(env_cpu(env), addr, size, MMU_DATA_STORE, mmu_idx,
                     retaddr);
            index = tlb_index(env, mmu_idx, addr);
            entry = tlb_entry(env, mmu_idx, addr);
        }
        tlb_addr = tlb_addr_write(entry);
    }
    tlb_addr &= ~TLB_INVALID_MASK; /* The entry is good for this access. */

observe_write:
    paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
    if (!uc->size_recur_mem && !write_hook_called) {
        first_observer(uc, retaddr, sync.done);
        write_hook_called = notify_memory(uc, UC_HOOK_MEM_WRITE_IDX,
                                          UC_MEM_WRITE, paddr, size, val,
                                          retaddr, &sync);
    }

    /* A write hook may change mappings, flush the TLB, or run nested
     * emulation that replaces this entry.  Do not use the pre-hook entry. */
    if (write_hook_called) {
        index = tlb_index(env, mmu_idx, addr);
        entry = tlb_entry(env, mmu_idx, addr);
        tlb_addr = tlb_addr_write(entry);
        if (!tlb_hit(env->uc, tlb_addr, addr)) {
            if (!victim_tlb_hit(env, mmu_idx, index, tlb_off,
                                addr & TARGET_PAGE_MASK)) {
                tlb_fill(env_cpu(env), addr, size, MMU_DATA_STORE, mmu_idx,
                         retaddr);
                index = tlb_index(env, mmu_idx, addr);
                entry = tlb_entry(env, mmu_idx, addr);
            }
            tlb_addr = tlb_addr_write(entry) & ~TLB_INVALID_MASK;
        }
        paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
    }
    if (!uc->snapshot_level &&
        observed_ram(uc, entry, addr, size, PAGE_WRITE)) {
        haddr = (void *)((uintptr_t)addr + entry->addend);
        store_memop(haddr, val, op);
        goto store_done;
    }
    mr = uc->memory_mapping(uc, paddr);

    // Unicorn: callback on invalid memory
    if (mr == NULL) {
        if (!event_handled(uc, UC_HOOK_MEM_WRITE_UNMAPPED_IDX,
                           UC_MEM_WRITE_UNMAPPED, paddr, size, val, retaddr,
                           &sync)) {
            access_fails(uc, UC_ERR_WRITE_UNMAPPED, paddr, retaddr, &sync);
            return;
        } else {
            /* As for a load. */
            index = tlb_index(env, mmu_idx, addr);
            entry = tlb_entry(env, mmu_idx, addr);
            tlb_addr = tlb_addr_write(entry);
            if (!tlb_hit(env->uc, tlb_addr, addr)) {
                if (!victim_tlb_hit(env, mmu_idx, index, tlb_off,
                                    addr & TARGET_PAGE_MASK)) {
                    tlb_fill(env_cpu(env), addr, size, MMU_DATA_STORE, mmu_idx,
                             retaddr);
                    index = tlb_index(env, mmu_idx, addr);
                    entry = tlb_entry(env, mmu_idx, addr);
                }
                tlb_addr = tlb_addr_write(entry) & ~TLB_INVALID_MASK;
            }
            paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
            mr = uc->memory_mapping(uc, paddr);
            if (mr == NULL) {
                access_fails(uc, UC_ERR_MAP, paddr, retaddr, &sync);
                return;
            }
            repaired = true;
        }
    }

    // Unicorn: callback on non-writable memory
    if (mr != NULL && !(mr->perms & UC_PROT_WRITE)) { // non-writable
        // printf("not writable memory???\n");
        if (event_handled(uc, UC_HOOK_MEM_WRITE_PROT_IDX, UC_MEM_WRITE_PROT,
                          paddr, size, val, retaddr, &sync)) {
            /* The handler is successful only after it repairs the mapping and
             * permissions.  It may also have flushed or replaced this entry. */
            index = tlb_index(env, mmu_idx, addr);
            entry = tlb_entry(env, mmu_idx, addr);
            tlb_addr = tlb_addr_write(entry);
            if (!tlb_hit(env->uc, tlb_addr, addr)) {
                if (!victim_tlb_hit(env, mmu_idx, index, tlb_off,
                                    addr & TARGET_PAGE_MASK)) {
                    tlb_fill(env_cpu(env), addr, size, MMU_DATA_STORE, mmu_idx,
                             retaddr);
                    index = tlb_index(env, mmu_idx, addr);
                    entry = tlb_entry(env, mmu_idx, addr);
                }
                tlb_addr = tlb_addr_write(entry) & ~TLB_INVALID_MASK;
            }
            paddr = entry->paddr | (addr & ~TARGET_PAGE_MASK);
            mr = uc->memory_mapping(uc, paddr);
            if (mr == NULL || !(mr->perms & UC_PROT_WRITE)) {
                access_fails(uc, UC_ERR_WRITE_PROT, paddr, retaddr, &sync);
                return;
            }
            repaired = true;
        } else {
            access_fails(uc, UC_ERR_WRITE_PROT, paddr, retaddr, &sync);
            return;
        }
    }

    /* A handler may have installed the first matching write hook while
     * repairing the mapping. Use the ordinary pre-store check. */
    if (repaired && !write_hook_called && !uc->size_recur_mem &&
        HOOK_EXISTS_BOUNDED(uc, UC_HOOK_MEM_WRITE, paddr)) {
        goto observe_write;
    }

    if (uc_snapshot_holds(uc, mr)) {
        mr = memory_cow(uc, mr, paddr & TARGET_PAGE_MASK, TARGET_PAGE_SIZE,
                        retaddr);
        if (!mr) {
            access_fails(uc, UC_ERR_NOMEM, paddr, retaddr, &sync);
            return;
        }
        /* refill tlb after CoW */
        tlb_fill(env_cpu(env), addr, size, MMU_DATA_STORE, mmu_idx, retaddr);
        index = tlb_index(env, mmu_idx, addr);
        entry = tlb_entry(env, mmu_idx, addr);
        tlb_addr = tlb_addr_write(entry);
    }

#ifdef TARGET_PROTECTS_SUBPAGES
    if ((addr & (size - 1)) != 0) {
        if (reaches_parts(env, addr, size, MMU_DATA_STORE, mmu_idx, tlb_off,
                          retaddr)) {
            size_t i;

            /* Nothing is stored if one of the bytes may not be. */
            for (i = 1; i < size; i++) {
                tlb_fill(env_cpu(env), addr + i, 1, MMU_DATA_STORE, mmu_idx,
                         retaddr);
            }
        }
        /* The page behind it has been looked up, the table may have grown. */
        index = tlb_index(env, mmu_idx, addr);
        entry = tlb_entry(env, mmu_idx, addr);
    }
#endif

    /* A data observer alone does not require splitting unaligned RAM
     * stores. Permission and dirty-page checks still apply. */
    if (entry->hook_slow & PAGE_WRITE) {
        tlb_addr &= ~TLB_FORCE_SLOW;
    }
    /* Handle anything that isn't just a straight memory access.  */
    if (unlikely(tlb_addr & ~TARGET_PAGE_MASK)) {
        CPUIOTLBEntry *iotlbentry;
        bool need_swap;

        /* For anything that is unaligned, recurse through byte stores.  */
        if ((addr & (size - 1)) != 0) {
            goto do_unaligned_access;
        }

        iotlbentry = &env_tlb(env)->d[mmu_idx].iotlb[index];

        /* Handle watchpoints.  */
        if (unlikely(tlb_addr & TLB_WATCHPOINT)) {
            /* On watchpoint hit, this will longjmp out.  */
            cpu_check_watchpoint(env_cpu(env), addr, size, iotlbentry->attrs,
                                 BP_MEM_WRITE, retaddr);
        }

        need_swap = size > 1 && (tlb_addr & TLB_BSWAP);

        /* Handle I/O access.  */
        if (tlb_addr & TLB_MMIO) {
            const MemOp page_op = op ^ (need_swap * MO_BSWAP);

            if (unlikely(io_writex(env, iotlbentry, mmu_idx, val, addr, retaddr,
                                   page_op))) {
                store_other_half(env, addr + 4,
                                 memop_big_endian(page_op) ? val : val >> 32,
                                 oi, retaddr, op);
            }
            return;
        }

        /* Ignore writes to a read-only RAM region after permission hooks. */
        if (unlikely((tlb_addr & TLB_FORCE_SLOW) && mr->readonly)) {
            return;
        }

        /* Handle clean RAM pages.  */
        if (tlb_addr & TLB_NOTDIRTY) {
            notdirty_write(env_cpu(env), addr, size, iotlbentry, retaddr,
                           entry, mmu_idx);
        }

        haddr = (void *)((uintptr_t)addr + entry->addend);

        /*
         * Keep these two store_memop separate to ensure that the compiler
         * is able to fold the entire function to a single instruction.
         * There is a build-time assert inside to remind you of this.  ;-)
         */
        if (unlikely(need_swap)) {
            store_memop(haddr, val, op ^ MO_BSWAP);
        } else {
            store_memop(haddr, val, op);
        }
        goto store_done;
    }

    /* Handle slow unaligned access (it spans two pages or IO).  */
    if (size > 1 &&
        unlikely((addr & ~TARGET_PAGE_MASK) + size - 1 >= TARGET_PAGE_SIZE)) {
        int i;
        uintptr_t index2;
        CPUTLBEntry *entry2;
        target_ulong page2, tlb_addr2;
        size_t size2;
        uint64_t val2;
        int old_size;

    do_unaligned_access:
        /*
         * Ensure the second page is in the TLB.  Note that the first page
         * is already guaranteed to be filled, and that the second page
         * cannot evict the first.
         */
        page2 = (addr + size - 1) & TARGET_PAGE_MASK;
        size2 = 0;
        tlb_addr2 = 0;
        /* A first-write trap can also split a store within one page.
         * In that case there is no second span or second value to shift. */
        if (page2 != (addr & TARGET_PAGE_MASK)) {
            size2 = (addr + size) & ~TARGET_PAGE_MASK;
            val2 = memop_big_endian(op) ? val : val >> ((size - size2) * 8);
            if (!validate_page(env, page2, size2, val2, mmu_idx, retaddr,
                               &sync, MMU_DATA_STORE, true, &index2, &entry2,
                               &tlb_addr2)) {
                return;
            }
        }

        /*
         * Handle watchpoints.  Since this may trap, all checks
         * must happen before any store.
         */
        if (unlikely(tlb_addr & TLB_WATCHPOINT)) {
            index = tlb_index(env, mmu_idx, addr);
            cpu_check_watchpoint(env_cpu(env), addr, size - size2,
                                 env_tlb(env)->d[mmu_idx].iotlb[index].attrs,
                                 BP_MEM_WRITE, retaddr);
        }
        if (unlikely(tlb_addr2 & TLB_WATCHPOINT)) {
            cpu_check_watchpoint(env_cpu(env), page2, size2,
                                 env_tlb(env)->d[mmu_idx].iotlb[index2].attrs,
                                 BP_MEM_WRITE, retaddr);
        }

#ifdef TARGET_I386
        /* A device may be followed by code on the next page. If this
         * store must restart, do it before the first device write. */
        if ((tlb_addr & TLB_MMIO) && (tlb_addr2 & TLB_NOTDIRTY)) {
            CPUIOTLBEntry *iotlb2 = &env_tlb(env)->d[mmu_idx].iotlb[index2];

            notdirty_write(env_cpu(env), page2, size2, iotlb2, retaddr,
                           entry2, mmu_idx);
        }
#endif
        /*
         * XXX: not efficient, but simple.
         * This loop must go in the forward direction to avoid issues
         * with self-modifying code in Windows 64-bit.
         */
        old_size = uc->size_recur_mem;
        uc->size_recur_mem = size;
        /* The alignment the operation asks for was checked above, for the
         * whole access: the byte stores must not check it again at their
         * own addresses, or a store aligned as asked but not to its size
         * (an ARM VSTR of a doubleword at a word boundary) would fault.
         * MO_UNALN is named: on TARGET_ALIGNED_ONLY targets an empty
         * alignment field means MO_ALIGN. */
        oi = make_memop_idx((get_memop(oi) & ~MO_AMASK) | MO_UNALN, mmu_idx);
        for (i = 0; i < size; ++i) {
            uint8_t val8;
            if (memop_big_endian(op)) {
                /* Big-endian extract.  */
                val8 = val >> (((size - 1) * 8) - (i * 8));
            } else {
                /* Little-endian extract.  */
                val8 = val >> (i * 8);
            }
            helper_ret_stb_mmu(env, addr + i, val8, oi, retaddr);
        }
        uc->size_recur_mem = old_size;
        goto store_done;
    }

    haddr = (void *)((uintptr_t)addr + entry->addend);
    store_memop(haddr, val, op);

store_done:
    /* Report recursive byte stores once, after the whole access. */
    if (!uc->size_recur_mem) {
        notify_memory(uc, UC_HOOK_MEM_WRITE_AFTER_IDX, UC_MEM_WRITE_AFTER,
                      paddr, size, val, retaddr, &sync);
    }
}


/* Where the helpers send a store they did not finish. The store beside
 * code is asked about here, in a function small enough to need next to
 * no frame, and every other store goes on to the rest. */
static QEMU_NOINLINE void
store_helper_slow(CPUArchState *env, target_ulong addr, uint64_t val,
                  TCGMemOpIdx oi, uintptr_t retaddr, MemOp op,
                  MemoryNotification state)
{
    const bool aligned =
        !(addr & ((1u << get_alignment_bits(get_memop(oi))) - 1));
    bool filled = false; /* The table has the entry of this access. */

    oi &= UC_OI_ACCESS;
    if (unlikely(leaves_page(env->uc, addr, memop_size(op)))) {
#ifndef TARGET_X86_64 /* It has asked, see x86_access_reaches_page. */
        if (aligned && store_across(env, addr, val, oi, retaddr, op)) {
            return;
        }
#endif
    } else if (store_beside_code(env, addr, val, oi, op)) {
        return;
    } else if (aligned) {
        void *host = host_of_access(env, addr, oi, op, MMU_DATA_STORE,
                                    offsetof(CPUTLBEntry, addr_write), retaddr);

        if (host) {
            store_memop(host, val, op);
            return;
        }
        if (device_alone(env, addr, oi, op, true)) {
            store_to_device(env, addr, val, oi, retaddr, op);
            return;
        }
        filled = true;
    }
    store_helper_rest(env, addr, val, oi, retaddr, op, state, filled);
}

static inline QEMU_ALWAYS_INLINE void
store_helper(CPUArchState *env, target_ulong addr, uint64_t val,
             TCGMemOpIdx oi, uintptr_t retaddr, MemOp op)
{
    MemoryNotification state = {0};

    /* The hooks are told of what is stored, which may be a part of VAL. */
    val &= MAKE_64BIT_MASK(0, memop_size(op) * 8);
#ifdef TARGET_X86_64
    if (unlikely(x86_access_reaches_page(addr, oi, op)) &&
        store_across(env, addr, val, oi, retaddr, op)) {
        return;
    }
#endif
    if (!access_observed_ram(env, addr, oi, retaddr, op, true, &val, &state)) {
        store_helper_slow(env, addr, val, oi, retaddr, op, state);
    }
}

void helper_ret_stb_mmu(CPUArchState *env, target_ulong addr, uint32_t val,
                        TCGMemOpIdx oi, uintptr_t retaddr)
{
    store_helper(env, addr, val, oi, retaddr, MO_UB);
    ask_behind_access(env, oi, retaddr);
}

void helper_le_stw_mmu(CPUArchState *env, target_ulong addr, uint32_t val,
                       TCGMemOpIdx oi, uintptr_t retaddr)
{
    store_helper(env, addr, val, oi, retaddr, MO_LEUW);
    ask_behind_access(env, oi, retaddr);
}

void helper_be_stw_mmu(CPUArchState *env, target_ulong addr, uint32_t val,
                       TCGMemOpIdx oi, uintptr_t retaddr)
{
    store_helper(env, addr, val, oi, retaddr, MO_BEUW);
    ask_behind_access(env, oi, retaddr);
}

void helper_le_stl_mmu(CPUArchState *env, target_ulong addr, uint32_t val,
                       TCGMemOpIdx oi, uintptr_t retaddr)
{
    store_helper(env, addr, val, oi, retaddr, MO_LEUL);
    ask_behind_access(env, oi, retaddr);
}

void helper_be_stl_mmu(CPUArchState *env, target_ulong addr, uint32_t val,
                       TCGMemOpIdx oi, uintptr_t retaddr)
{
    store_helper(env, addr, val, oi, retaddr, MO_BEUL);
    ask_behind_access(env, oi, retaddr);
}

void helper_le_stq_mmu(CPUArchState *env, target_ulong addr, uint64_t val,
                       TCGMemOpIdx oi, uintptr_t retaddr)
{
    store_helper(env, addr, val, oi, retaddr, MO_LEQ);
    ask_behind_access(env, oi, retaddr);
}

void helper_be_stq_mmu(CPUArchState *env, target_ulong addr, uint64_t val,
                       TCGMemOpIdx oi, uintptr_t retaddr)
{
    store_helper(env, addr, val, oi, retaddr, MO_BEQ);
    ask_behind_access(env, oi, retaddr);
}

#ifdef TCG_TARGET_SSE_SLOW_PATH
/* The first access of the parts of a vector, OI, looks at the whole width of
 * the operand: one that faults on its second page has read and written
 * nothing. */
static QEMU_NOINLINE void ld_vec_parts(CPUX86State *env, target_ulong addr,
                                       uint64_t vec, uint32_t oi, uintptr_t ra)
{
    const unsigned size = X86_VEC_SIZE(vec);
    const TCGMemOpIdx next = make_memop_idx(MO_LEQ, get_mmuidx(oi));
    uint64_t value[4];
    unsigned i;

    for (i = 0; i < size / 8; i++) {
        value[i] = helper_le_ldq_mmu(env, addr + i * 8, i ? next : oi, ra);
    }
    memcpy((char *)env + X86_VEC_OFS(vec), value, size);
}

static QEMU_NOINLINE void st_vec_parts(CPUX86State *env, target_ulong addr,
                                       uint64_t vec, uint32_t oi, uintptr_t ra)
{
    const unsigned size = X86_VEC_SIZE(vec);
    const TCGMemOpIdx next = make_memop_idx(MO_LEQ, get_mmuidx(oi));
    uint64_t value[4];
    unsigned i;

    memcpy(value, (char *)env + X86_VEC_OFS(vec), size);
    for (i = 0; i < size / 8; i++) {
        helper_le_stq_mmu(env, addr + i * 8, value[i], i ? next : oi, ra);
    }
}

/*
 * What tcg_gen_x86_ld_vec and tcg_gen_x86_st_vec do where the TLB does not have
 * the page, or not for all of the vector VEC of 16 or 32 bytes: they move it at
 * once, too, if it is in plain RAM for the access and on no code, and in parts
 * otherwise.
 */
static inline QEMU_ALWAYS_INLINE void
ld_vec_slow(CPUX86State *env, target_ulong addr, uint64_t vec, uint32_t oi,
            uintptr_t ra)
{
    const unsigned size = X86_VEC_SIZE(vec);
    char *vector = (char *)env + X86_VEC_OFS(vec);

    if (addr & ((1u << get_alignment_bits(get_memop(oi))) - 1)) {
        /* It must not be there. */
    } else if (unlikely(leaves_page(env->uc, addr, size))) {
        if (ld_vec_across(env, addr, vector, oi, size)) {
            return;
        }
    } else {
        const char *host = host_of_access(env, addr, oi, MO_LEQ, MMU_DATA_LOAD,
                                          offsetof(CPUTLBEntry, addr_read), ra);

        if (host) {
            copy_vec(vector, host, size);
            return;
        }
    }
    ld_vec_parts(env, addr, vec, oi, ra);
}

void x86_ld_vec_slow(CPUX86State *env, target_ulong addr, uint64_t vec,
                     uint32_t oi, uintptr_t ra)
{
    ld_vec_slow(env, addr, vec, oi & UC_OI_ACCESS, ra);
    ask_behind_access(env, oi, ra);
}

static inline QEMU_ALWAYS_INLINE void
st_vec_slow(CPUX86State *env, target_ulong addr, uint64_t vec, uint32_t oi,
            uintptr_t ra)
{
    const unsigned size = X86_VEC_SIZE(vec);
    const char *vector = (const char *)env + X86_VEC_OFS(vec);

    if (addr & ((1u << get_alignment_bits(get_memop(oi))) - 1)) {
        /* It must not be there. */
    } else if (unlikely(leaves_page(env->uc, addr, size))) {
        if (st_vec_across(env, addr, vector, oi, size)) {
            return;
        }
    } else {
        char *host = host_beside_code(env, addr, oi, size);

        if (!host) {
            host = host_of_access(env, addr, oi, MO_LEQ, MMU_DATA_STORE,
                                  offsetof(CPUTLBEntry, addr_write), ra);
        }
        if (host) {
            copy_vec(host, vector, size);
            return;
        }
    }
    st_vec_parts(env, addr, vec, oi, ra);
}

void x86_st_vec_slow(CPUX86State *env, target_ulong addr, uint64_t vec,
                     uint32_t oi, uintptr_t ra)
{
    st_vec_slow(env, addr, vec, oi & UC_OI_ACCESS, ra);
    ask_behind_access(env, oi, ra);
}
#endif

/*
 * Store Helpers for cpu_ldst.h
 */

static inline QEMU_ALWAYS_INLINE void
cpu_store_helper(CPUArchState *env, target_ulong addr, uint64_t val,
                 int mmu_idx, uintptr_t retaddr, MemOp op, MemOp flags)
{
    TCGMemOpIdx oi;
    void *host;

    oi = make_memop_idx(op | flags, mmu_idx);
    host = plain_ram(env, addr, oi, memop_size(op), true);
    if (likely(host)) {
        store_memop(host, val, op);
        uc_helper_changes(env);
        return;
    }
    store_helper(env, addr, val, oi, retaddr, op);
    uc_helper_changes(env);
}

void cpu_stb_mmuidx_ra(CPUArchState *env, target_ulong addr, uint32_t val,
                       int mmu_idx, uintptr_t retaddr)
{
    cpu_store_helper(env, addr, val, mmu_idx, retaddr, MO_UB, 0);
}

void cpu_stw_mmuidx_ra(CPUArchState *env, target_ulong addr, uint32_t val,
                       int mmu_idx, uintptr_t retaddr)
{
    cpu_store_helper(env, addr, val, mmu_idx, retaddr, MO_TEUW, 0);
}

void cpu_stl_mmuidx_ra(CPUArchState *env, target_ulong addr, uint32_t val,
                       int mmu_idx, uintptr_t retaddr)
{
    cpu_store_helper(env, addr, val, mmu_idx, retaddr, MO_TEUL, 0);
}

void cpu_stq_mmuidx_ra(CPUArchState *env, target_ulong addr, uint64_t val,
                       int mmu_idx, uintptr_t retaddr)
{
    cpu_store_helper(env, addr, val, mmu_idx, retaddr, MO_TEQ, 0);
}

/* A store of size and byte order op whose memory operation also carries
 * flags such as MO_STACK, which only the slow path reads. */
void cpu_st_flagged_mmuidx_ra(CPUArchState *env, target_ulong addr,
                              uint64_t val, MemOp op, MemOp flags,
                              int mmu_idx, uintptr_t retaddr)
{
    cpu_store_helper(env, addr, val, mmu_idx, retaddr, op, flags);
}

void cpu_stb_data_ra(CPUArchState *env, target_ulong ptr,
                     uint32_t val, uintptr_t retaddr)
{
    cpu_stb_mmuidx_ra(env, ptr, val, cpu_mmu_index(env, false), retaddr);
}

void cpu_stw_data_ra(CPUArchState *env, target_ulong ptr,
                     uint32_t val, uintptr_t retaddr)
{
    cpu_stw_mmuidx_ra(env, ptr, val, cpu_mmu_index(env, false), retaddr);
}

void cpu_stl_data_ra(CPUArchState *env, target_ulong ptr,
                     uint32_t val, uintptr_t retaddr)
{
    cpu_stl_mmuidx_ra(env, ptr, val, cpu_mmu_index(env, false), retaddr);
}

void cpu_stq_data_ra(CPUArchState *env, target_ulong ptr,
                     uint64_t val, uintptr_t retaddr)
{
    cpu_stq_mmuidx_ra(env, ptr, val, cpu_mmu_index(env, false), retaddr);
}

void cpu_stb_data(CPUArchState *env, target_ulong ptr, uint32_t val)
{
    cpu_stb_data_ra(env, ptr, val, 0);
}

void cpu_stw_data(CPUArchState *env, target_ulong ptr, uint32_t val)
{
    cpu_stw_data_ra(env, ptr, val, 0);
}

void cpu_stl_data(CPUArchState *env, target_ulong ptr, uint32_t val)
{
    cpu_stl_data_ra(env, ptr, val, 0);
}

void cpu_stq_data(CPUArchState *env, target_ulong ptr, uint64_t val)
{
    cpu_stq_data_ra(env, ptr, val, 0);
}

/* First set of helpers allows passing in of OI and RETADDR.  This makes
   them callable from other helpers.  */

#define EXTRA_ARGS     , TCGMemOpIdx oi, uintptr_t retaddr
#define ATOMIC_NAME(X) \
    HELPER(glue(glue(glue(atomic_ ## X, SUFFIX), END), _mmu))
#define ATOMIC_MMU_DECLS
#define ATOMIC_MMU_LOOKUP atomic_mmu_lookup(env, addr, oi, retaddr)
#define ATOMIC_MMU_CLEANUP
#define ATOMIC_MMU_IDX   get_mmuidx(oi)

#define DATA_SIZE 1
#include "atomic_template.h"

#define DATA_SIZE 2
#include "atomic_template.h"

#define DATA_SIZE 4
#include "atomic_template.h"

#ifdef CONFIG_ATOMIC64
#define DATA_SIZE 8
#include "atomic_template.h"
#endif

#if HAVE_CMPXCHG128 || HAVE_ATOMIC128
#define DATA_SIZE 16
#include "atomic_template.h"
#endif

/* Second set of helpers are directly callable from TCG as helpers.  */

#undef EXTRA_ARGS
#undef ATOMIC_NAME
#undef ATOMIC_MMU_LOOKUP
#define EXTRA_ARGS         , TCGMemOpIdx oi
#define ATOMIC_NAME(X)     HELPER(glue(glue(atomic_ ## X, SUFFIX), END))
#define ATOMIC_MMU_LOOKUP  atomic_mmu_lookup(env, addr, oi, GETPC())

#define DATA_SIZE 1
#include "atomic_template.h"

#define DATA_SIZE 2
#include "atomic_template.h"

#define DATA_SIZE 4
#include "atomic_template.h"

#ifdef CONFIG_ATOMIC64
#define DATA_SIZE 8
#include "atomic_template.h"
#endif
#undef ATOMIC_MMU_IDX

/* Code access functions.  */

static uint64_t full_ldub_code(CPUArchState *env, target_ulong addr,
                               TCGMemOpIdx oi, uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_8, true, full_ldub_code);
}

uint32_t cpu_ldub_code(CPUArchState *env, abi_ptr addr)
{
    TCGMemOpIdx oi = make_memop_idx(MO_UB, cpu_mmu_index(env, true));
    return full_ldub_code(env, addr, oi, 0);
}

static uint64_t full_lduw_code(CPUArchState *env, target_ulong addr,
                               TCGMemOpIdx oi, uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_TEUW, true, full_lduw_code);
}

uint32_t cpu_lduw_code(CPUArchState *env, abi_ptr addr)
{
    TCGMemOpIdx oi = make_memop_idx(MO_TEUW, cpu_mmu_index(env, true));
    return full_lduw_code(env, addr, oi, 0);
}

static uint64_t full_ldl_code(CPUArchState *env, target_ulong addr,
                              TCGMemOpIdx oi, uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_TEUL, true, full_ldl_code);
}

uint32_t cpu_ldl_code(CPUArchState *env, abi_ptr addr)
{
    TCGMemOpIdx oi = make_memop_idx(MO_TEUL, cpu_mmu_index(env, true));
    return full_ldl_code(env, addr, oi, 0);
}

static uint64_t full_ldq_code(CPUArchState *env, target_ulong addr,
                              TCGMemOpIdx oi, uintptr_t retaddr)
{
    return load_helper(env, addr, oi, retaddr, MO_TEQ, true, full_ldq_code);
}

uint64_t cpu_ldq_code(CPUArchState *env, abi_ptr addr)
{
    TCGMemOpIdx oi = make_memop_idx(MO_TEQ, cpu_mmu_index(env, true));
    return full_ldq_code(env, addr, oi, 0);
}

void translator_open_page(CPUArchState *env, target_ulong pc)
{
    struct uc_struct *uc = env->uc;
    TCGContext *s = uc->tcg_ctx;
    const target_ulong page = pc & TARGET_PAGE_MASK;
    const CPUTLBEntry *entry = tlb_entry(env, cpu_mmu_index(env, true), pc);

    if (entry->addr_code == page) {
        s->code_page.host = (const uint8_t *)((uintptr_t)page + entry->addend);
        s->code_page.addr = page;
        s->code_page.size = TARGET_PAGE_SIZE;
    }
}

/* As a translator does with the part of an instruction in one page. */
static void fetch_insn_part(CPUArchState *env, target_ulong addr)
{
    const int mmu_idx = cpu_mmu_index(env, true);
#ifdef TARGET_I386
    full_ldub_code(env, addr, make_memop_idx(MO_UB, mmu_idx), 0);
#else
#if defined(TARGET_M68K) || defined(TARGET_RISCV) || defined(TARGET_S390X) ||  \
    defined(TARGET_TRICORE)
    const bool halfwords = true;
#elif defined(TARGET_ARM)
    const bool halfwords = !is_a64(env) && env->thumb;
#elif defined(TARGET_MIPS)
    const bool halfwords = (env->hflags & MIPS_HFLAG_M16) ||
                           (env->insn_flags & ISA_NANOMIPS32);
#else
    const bool halfwords = false;
#endif
    if (halfwords) {
        full_lduw_code(env, addr, make_memop_idx(MO_TEUW, mmu_idx), 0);
    } else {
        full_ldl_code(env, addr, make_memop_idx(MO_TEUL, mmu_idx), 0);
    }
#endif
}

/* The request is dealt with, and so is the flag that was raised with it.
 * Another thread sets its request before it raises the flag. */
static void end_fetch_request(uc_engine *uc)
{
    CPUState *cpu = uc->cpu;

    uc->fetch_request = false;
    cpu->exit_request = 0;
    cpu->tcg_exit_req = 0;
    cpu->icount_decr_ptr->u16.high = cpu->interrupt_request ? -1 : 0;
    smp_mb();
    if (uc->stop_request) {
        break_translation_loop(uc);
    }
}

#ifdef TARGET_I386
/* For a step of the interpreter that nothing else can leave. */
static QEMU_NOINLINE bool fetch_again_caught(uc_engine *uc)
{
    if (!sigsetjmp(uc->jmp_bufs[uc->nested_level - 1], 0)) {
        return uc_fetch_again(uc, UC_NO_RETADDR, UC_FETCH_STATE);
    }
    break_translation_loop(uc);
    return false;
}
#endif

/* A callback has taken memory away, and the instruction that is about to be
 * executed may have been there. If it was, the fetch asks the hooks, and ends
 * the run in front of the instruction if none of them allows it. Otherwise
 * the block goes on: its hooks are told of an instruction once.
 *
 * What the callbacks of this fetch take away is for the next instruction. A
 * hook that lets one page at a time be executed would not get past one that
 * crosses into the next page. */
bool uc_fetch_again(struct uc_struct *uc, uintptr_t retaddr,
                    enum uc_fetched what)
{
    CPUState *cpu = uc->cpu;
    CPUArchState *env = cpu->env_ptr;
    const uint8_t state = cpu->uc_insn_state;
    const TranslationBlock *tb;
    HookSync sync = {false};
    target_ulong pc, cs_base;
    uint32_t flags;
    bool crosses;
#ifdef TARGET_I386
    const size_t counter = uc->emu_counter;

    if (retaddr == UC_NO_CATCH) {
        return fetch_again_caught(uc);
    }
#endif
    end_fetch_request(uc);
    if (what != UC_FETCH_STATE) {
        hook_sync(uc, env, retaddr, &sync, false);
    }
    cpu_get_tb_cpu_state(env, &pc, &cs_base, &flags);
    /* An instruction that reaches into the next page begins its block. */
    tb = tcg_tb_lookup(uc->tcg_ctx, retaddr);
    crosses = tb && pc == tb->pc &&
              ((pc + tb_code_span(tb) - 1) ^ pc) & TARGET_PAGE_MASK;
#ifdef TARGET_I386
    if (what != UC_FETCH_BLOCK && uc->emu_count > 1 && !uc->count_hook) {
        /* The charge for the rest of the block, if a hook leaves it. */
        x86_refund_redirect(cpu, retaddr);
    }
#endif
    cpu->uc_insn_state = UC_INSN_FETCHED;
    fetch_insn_part(env, pc);
#ifdef TARGET_I386
    crosses = tb ? crosses : x86_scalar_crosses_page(cpu, pc);
#endif
    if (crosses) {
        fetch_insn_part(env, (pc & TARGET_PAGE_MASK) + TARGET_PAGE_SIZE);
    }
    cpu->uc_insn_state = state;
#ifdef TARGET_I386
    uc->emu_counter = counter;
#endif
#ifdef UC_HAS_LIVE_STATE
    if (sync.done) {
        uc_live_state_load(env, &sync.code);
    }
#endif
    return true;
}
