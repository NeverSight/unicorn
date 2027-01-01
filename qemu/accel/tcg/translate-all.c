/* Modified by NeverD contributors, 2026-12-29: stores into the executing block
 * and flags written by newly installed memory callbacks. Check for code on
 * a data TLB fill and for edits to the running block after callbacks. */
/*
 *  Host code generation
 *
 *  Copyright (c) 2003 Fabrice Bellard
 *  Modified by NeverD contributors, 2026-12-22: RAM protection, exit
 *  invalidation, code from devices and blocks a code fetch abandons.
 *  Modified by NeverD contributors, 2026-12-24: the lookup for an
 *  invalidation between runs leaves nothing in the guest; a block request
 *  clears the jump cache it finds raw; the bytes of a page that hold no
 *  translated code, for x86 loops; a write to a page with code keeps the
 *  descriptor it found; an x86 block with the halt of a run in it
 *  outlives other runs.
 *  Modified by NeverD contributors, 2026-12-25: whether a write is known
 *  to miss the code of its page; uc_ctl_flush_tb keeps the blocks whose
 *  code is unchanged; what a callback does to the translated code leaves
 *  the blocks of the runs around it in place; a cache request makes the
 *  block that a run would begin with.
 *  Modified by NeverD contributors, 2026-12-26: a counted run charges each
 *  attempt at an instruction that faults, and a retry of its own once; a
 *  cache request leaves the function that fills the TLB in place.
 *  Modified by NeverD contributors, 2026-12-27: MSVC links blocks like others;
 *  the links to the blocks of a page that has been copied.
 *  Modified by NeverD contributors, 2026-12-28: every block has the same
 *  cluster; the second page of an x86 block, and requests behind the limit of
 *  its segment; which access of generated code remembers its page where.
 *  Modified by NeverD contributors, 2026-12-29: blocks that run go over to the
 *  copy of their page; a block that is dropped while it runs; whether a hook
 *  is told of all accesses, and blocks whose accesses change their way;
 *  indirect branches that are linked; blocks with exits from the middle, their
 *  parts, and pages whose code the program changes; a jump into a loop.
 *  Modified by NeverD contributors, 2027-01-01: preserve JIT permissions
 *  while removing dropped blocks from their pages.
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
#include "qemu/units.h"
#include "qemu-common.h"

#define NO_CPU_IO_DEFS
#include "cpu.h"
#include "exec/exec-all.h"
#include "tcg/tcg.h"
#include "exec/ram_addr.h"

#include "exec/cputlb.h"
#include "exec/tb-hash.h"
#include "exec/uc_live_state.h"
#include "translate-all.h"
#include "qemu/bitmap.h"
#include "qemu/timer.h"
#include "sysemu/cpus.h"
#include "sysemu/tcg.h"
#include "uc_priv.h"

static bool tb_exec_is_locked(struct uc_struct*);
static void tb_exec_change(struct uc_struct*, bool locked);

/* #define DEBUG_TB_INVALIDATE */
/* #define DEBUG_TB_FLUSH */
/* make various TB consistency checks */
/* #define DEBUG_TB_CHECK */

#ifdef DEBUG_TB_INVALIDATE
#define DEBUG_TB_INVALIDATE_GATE 1
#else
#define DEBUG_TB_INVALIDATE_GATE 0
#endif

#ifdef DEBUG_TB_FLUSH
#define DEBUG_TB_FLUSH_GATE 1
#else
#define DEBUG_TB_FLUSH_GATE 0
#endif

/* TB consistency checks only implemented for usermode emulation.  */
#undef DEBUG_TB_CHECK

#ifdef DEBUG_TB_CHECK
#define DEBUG_TB_CHECK_GATE 1
#else
#define DEBUG_TB_CHECK_GATE 0
#endif

/* Access to the various translations structures need to be serialised via locks
 * for consistency.
 * In user-mode emulation access to the memory related structures are protected
 * with mmap_lock.
 * In !user-mode we use per-page locks.
 */
#define assert_memory_lock()

#define SMC_BITMAP_USE_THRESHOLD 10

typedef struct PageDesc {
    /* list of TBs intersecting this ram page */
    uintptr_t first_tb;
    /* in order to optimize self modifying code, we count the number
       of lookups we do to a given page to use a bitmap */
    unsigned long *code_bitmap;
    unsigned int code_write_count;
#ifdef TARGET_HAS_PRECISE_SMC
    /* The stores of the guest that dropped blocks, each soon behind the one
     * before, and where the buffer of the code was at the last of them. */
    unsigned int code_changes;
    uintptr_t code_changed_at;
#endif
} PageDesc;

#ifdef TARGET_HAS_PRECISE_SMC
/* So many changes of its code make a page one whose code changes. Two that
 * are further apart, in bytes of generated code, have nothing to do with each
 * other. */
#define CODE_CHANGES_MANY 4
#define CODE_CHANGES_NEAR (16 * KiB)
#endif

/**
 * struct page_entry - page descriptor entry
 * @pd:     pointer to the &struct PageDesc of the page this entry represents
 * @index:  page index of the page
 * @locked: whether the page is locked
 *
 * This struct helps us keep track of the locked state of a page, without
 * bloating &struct PageDesc.
 *
 * A page lock protects accesses to all fields of &struct PageDesc.
 *
 * See also: &struct page_collection.
 */
struct page_entry {
    PageDesc *pd;
    tb_page_addr_t index;
    bool locked;
};

/**
 * struct page_collection - tracks a set of pages (i.e. &struct page_entry's)
 * @tree:   Binary search tree (BST) of the pages, with key == page index
 * @max:    Pointer to the page in @tree with the highest page index
 *
 * To avoid deadlock we lock pages in ascending order of page index.
 * When operating on a set of pages, we need to keep track of them so that
 * we can lock them in order and also unlock them later. For this we collect
 * pages (i.e. &struct page_entry's) in a binary search @tree. Given that the
 * @tree implementation we use does not provide an O(1) operation to obtain the
 * highest-ranked element, we use @max to keep track of the inserted page
 * with the highest index. This is valuable because if a page is not in
 * the tree and its index is higher than @max's, then we can lock it
 * without breaking the locking order rule.
 *
 * Note on naming: 'struct page_set' would be shorter, but we already have a few
 * page_set_*() helpers, so page_collection is used instead to avoid confusion.
 *
 * See also: page_collection_lock().
 */
struct page_collection {
    GTree *tree;
    struct page_entry *max;
};

/* list iterators for lists of tagged pointers in TranslationBlock */
#define TB_FOR_EACH_TAGGED(head, tb, n, field)                          \
    for (n = (head) & 1, tb = (TranslationBlock *)((head) & ~1);        \
         tb; tb = (TranslationBlock *)tb->field[n], n = (uintptr_t)tb & 1, \
             tb = (TranslationBlock *)((uintptr_t)tb & ~1))

#define PAGE_FOR_EACH_TB(pagedesc, tb, n)                       \
    TB_FOR_EACH_TAGGED((pagedesc)->first_tb, tb, n, page_next)

/* The jumps to a block: here a tag is the number of an exit. */
#define TB_FOR_EACH_JMP(head_tb, tb, n)                                 \
    for (uintptr_t next_jmp = (head_tb)->jmp_list_head;                 \
         n = next_jmp & TB_EXIT_MASK,                                   \
         tb = (TranslationBlock *)(next_jmp & ~(uintptr_t)TB_EXIT_MASK); \
         next_jmp = *tb_jmp_list_next(tb, n))

/* In system mode we want L1_MAP to be based on ram offsets,
   while in user mode we want it to be based on virtual addresses.  */
#if HOST_LONG_BITS < TARGET_PHYS_ADDR_SPACE_BITS
# define L1_MAP_ADDR_SPACE_BITS  HOST_LONG_BITS
#else
# define L1_MAP_ADDR_SPACE_BITS  TARGET_PHYS_ADDR_SPACE_BITS
#endif

/* Size of the L2 (and L3, etc) page tables. Use smaller nodes for
 * sparse x86 code, reducing both zero-fill and full-cache flush work.
 * The radix depth is still derived from the physical address width. */
#ifdef TARGET_I386
#define V_L2_BITS 6
#else
#define V_L2_BITS 10
#endif
#define V_L2_SIZE (1 << V_L2_BITS)

/* Make sure all possible CPU event bits fit in tb->trace_vcpu_dstate */
QEMU_BUILD_BUG_ON(CPU_TRACE_DSTATE_MAX_EVENTS >
                  sizeof_field(TranslationBlock, trace_vcpu_dstate)
                  * BITS_PER_BYTE);

/* The bottom level has pointers to PageDesc, and is indexed by
 * anything from 4 to (V_L2_BITS + 3) bits, depending on target page size.
 */
#define V_L1_MIN_BITS 4
#define V_L1_MAX_BITS (V_L2_BITS + 3)

static void page_table_config_init(struct uc_struct *uc)
{
    uint32_t v_l1_bits;

    assert(TARGET_PAGE_BITS);
    /* The bits remaining after N lower levels of page tables.  */
    v_l1_bits = (L1_MAP_ADDR_SPACE_BITS - TARGET_PAGE_BITS) % V_L2_BITS;
    if (v_l1_bits < V_L1_MIN_BITS) {
        v_l1_bits += V_L2_BITS;
    }

    uc->v_l1_size = 1 << v_l1_bits;
    uc->v_l1_shift = L1_MAP_ADDR_SPACE_BITS - TARGET_PAGE_BITS - v_l1_bits;
    uc->v_l2_levels = uc->v_l1_shift / V_L2_BITS - 1;

    assert(v_l1_bits <= V_L1_MAX_BITS);
    assert(uc->v_l1_shift % V_L2_BITS == 0);
    assert(uc->v_l2_levels >= 0);
}

/* Encode VAL as a signed leb128 sequence at P.
   Return P incremented past the encoded value.  */
static uint8_t *encode_sleb128(uint8_t *p, target_long val)
{
    int more, byte;

    do {
        byte = val & 0x7f;
        val >>= 7;
        more = !((val == 0 && (byte & 0x40) == 0)
                 || (val == -1 && (byte & 0x40) != 0));
        if (more) {
            byte |= 0x80;
        }
        *p++ = byte;
    } while (more);

    return p;
}

/* Decode a signed leb128 sequence at *PP; increment *PP past the
   decoded value.  Return the decoded value.  */
static target_long decode_sleb128(uint8_t **pp)
{
    uint8_t *p = *pp;
    target_long val = 0;
    int byte, shift = 0;

    do {
        byte = *p++;
        val |= (target_ulong)(byte & 0x7f) << shift;
        shift += 7;
    } while (byte & 0x80);
    if (shift < TARGET_LONG_BITS && (byte & 0x40)) {
#ifdef _MSC_VER
        val |= ((target_ulong)0 - 1) << shift;
#else
        val |= -(target_ulong)1 << shift;
#endif
    }

    *pp = p;
    return val;
}

/* Encode the data collected about the instructions while compiling TB.
   Place the data at BLOCK, and return the number of bytes consumed.

   The logical table consists of TARGET_INSN_START_WORDS target_ulong's,
   which come from the target's insn_start data, followed by a uintptr_t
   which comes from the host pc of the end of the code implementing the insn.

   Each line of the table is encoded as sleb128 deltas from the previous
   line.  The seed for the first line is { tb->pc, 0..., tb->tc.ptr }.
   That is, the first column is seeded with the guest pc, the last column
   with the host pc, and the middle columns with zeros.  */

static int encode_search(struct uc_struct *uc, TranslationBlock *tb, uint8_t *block)
{
    TCGContext *tcg_ctx = uc->tcg_ctx;
    uint8_t *highwater = tcg_ctx->code_gen_highwater;
    uint8_t *p = block;
    int i, j, n;

    for (i = 0, n = tb->icount; i < n; ++i) {
        target_ulong prev;

        for (j = 0; j < TARGET_INSN_START_WORDS; ++j) {
            if (i == 0) {
                prev = (j == 0 ? tb->pc : 0);
            } else {
                prev = tcg_ctx->gen_insn_data[i - 1][j];
            }
            p = encode_sleb128(p, tcg_ctx->gen_insn_data[i][j] - prev);
        }
        prev = (i == 0 ? 0 : tcg_ctx->gen_insn_end_off[i - 1]);
        p = encode_sleb128(p, tcg_ctx->gen_insn_end_off[i] - prev);

        /* Test for (pending) buffer overflow.  The assumption is that any
           one row beginning below the high water mark cannot overrun
           the buffer completely.  Thus we can test for overflow after
           encoding a row without having to check during encoding.  */
        if (unlikely(p > highwater)) {
            return -1;
        }
    }

    return p - block;
}

/* Return the guest instruction containing this generated return
 * address. A redirect only needs its index, not a state restore. */
static int tb_find_insn_end(const TranslationBlock *tb, uintptr_t searched_pc,
                            target_ulong *data, uintptr_t *end)
{
    uintptr_t host_pc = (uintptr_t)tb->tc.ptr;
    uint8_t *p = (uint8_t *)tb->tc.ptr + tb->tc.size;
    int i, j, num_insns = tb->icount;

    searched_pc -= GETPC_ADJ;

    if (searched_pc < host_pc) {
        return -1;
    }

    /* Reconstruct the stored insn data while looking for the point at
       which the end of the insn exceeds the searched_pc.  */
    for (i = 0; i < num_insns; ++i) {
        for (j = 0; j < TARGET_INSN_START_WORDS; ++j) {
            data[j] += decode_sleb128(&p);
        }
        host_pc += decode_sleb128(&p);
        if (host_pc > searched_pc) {
            if (end) {
                /* Compare against unadjusted return addresses later. */
                *end = host_pc + GETPC_ADJ;
            }
            return i;
        }
    }
    return -1;
}

static int tb_search_insn(const TranslationBlock *tb, uintptr_t searched_pc,
                          target_ulong *data)
{
    return tb_find_insn_end(tb, searched_pc, data, NULL);
}

#ifdef TCG_TARGET_HAS_RECENT_PAGES
/*
 * Which access asks which place for its page (CPUTLBPlace). The accesses that
 * begin with the same registers share one: they mostly stay in the memory that
 * these point to. A block for which that is wrong changes over. The places
 * report when they have missed PLACE_PART times, and after PLACE_REPORTS of
 * these the misses have cost as much as a translation: then the block that has
 * sent the last one is translated again, and leaves all those places that have
 * reported from it lately.
 *
 *  - Its accesses there get places of their own, one for those that begin with
 *    the same address. The registers may point to several things in turn, each
 *    of which stays where it is. The turns are counted at the new places.
 *  - Those that find other pages again and again, as in a hash table, ask the
 *    table at once, and so do those of a device or of a page that somebody
 *    watches: no place ever has it. The others stay where they are, and after
 *    PLACE_COUNTED turns the counting ends: the block is translated again.
 *
 * All of this is about speed only; an instruction is known by its address.
 */
#define PLACES_SHARED 40
#define PLACE_PART 512   /* misses of a place until it reports them */
#define PLACE_TRIAL 128  /* the same for one whose turns are counted */
#define PLACE_REPORTS 8  /* so many cost as much as a translation */
#define PLACE_PATIENCE (PLACE_PART * PLACE_REPORTS)
#define PLACE_TURNS 12   /* a miss in fewer turns is worse than the table */
#define PLACE_COUNTED (1 << 16) /* to count these costs as much as a translation
                                 */
#define PLACE_MARKS 512  /* at first; this has to be a power of two */
#define PLACE_MARKS_MOST 16384

enum {
    PLACE_FREE,
    PLACE_SHARED,
    PLACE_TRIED, /* its turns are counted */
    PLACE_KEPT,
    PLACE_LEFT, /* free, as soon as the block has been translated again */
};

typedef struct TLBPlaceMark {
    uint64_t pc;
    uint32_t place; /* its offset, or TLB_PLACE_NONE for the table */
    uint8_t rows;   /* 1 + bank and direction; 0: this mark is free */
} TLBPlaceMark;

typedef struct TLBPlaceRow {
    uint32_t key[PLACES_SHARED];
    uint8_t place_of_key[PLACES_SHARED];
    uint32_t patience[TLB_PLACES];
    uint8_t state[TLB_PLACES];
    uint8_t trials[TLB_PLACES];
    uint8_t keys, used, next;
} TLBPlaceRow;

struct TLBPlaceUse {
    TLBPlaceRow row[TLB_PLACE_BANKS][2];
    TLBPlaceMark *mark; /* made for the first change */
    unsigned banks, marks, most_marks;
    /* The last reports: the block, and the offset of the place */
    struct {
        uint64_t pc;
        uint32_t place;
    } report[PLACE_REPORTS * 2];
    unsigned reports, next_report;
    /* The block that is translated again. Its accesses at a place FROM that it
     * leaves are told apart by the value that their registers have. */
    struct {
        uint64_t pc, size;
        unsigned groups;
        struct {
            uint32_t from, value, place;
        } group[16];
    } change;
};

static TLBPlaceMark *place_mark(struct TLBPlaceUse *use, uint64_t pc,
                                unsigned rows)
{
    unsigned i = ((uint32_t)(pc ^ pc >> 32) * 2654435761U >> 16) &
                 (use->most_marks - 1);

    QEMU_BUILD_BUG_ON(PLACE_MARKS_MOST > 1 << 16);
    while (use->mark[i].rows &&
           (use->mark[i].pc != pc || use->mark[i].rows != rows)) {
        i = (i + 1) & (use->most_marks - 1);
    }
    return &use->mark[i];
}

/* Room for more marks. A quarter of it always stays free. */
static void place_marks_grow(struct TLBPlaceUse *use)
{
    TLBPlaceMark *const old = use->mark;
    const unsigned n = use->most_marks;
    unsigned i;

    use->most_marks = n ? n * 2 : PLACE_MARKS;
    use->mark = g_new0(TLBPlaceMark, use->most_marks);
    for (i = 0; i < n; i++) {
        if (old[i].rows) {
            *place_mark(use, old[i].pc, old[i].rows) = old[i];
        }
    }
    g_free(old);
}

/* The number of the place at offset AT in its row */
static unsigned place_number(uint32_t at)
{
    return at % sizeof(CPUTLBPlaces) / sizeof(CPUTLBPlace) % TLB_PLACES;
}

/* How many misses the place N waits for */
static void place_waits(CPUArchState *env, int bank, bool store, unsigned n,
                        uint32_t misses)
{
    CPUTLBPlace *place = &env_tlb(env)->places[bank].place[store][n];

    env->uc->tcg_ctx->place_use->row[bank][store].patience[n] = misses;
    place->left = misses;
    place->turns = PLACE_COUNTED;
}

/* A place that nobody has: its offset. Without one the places of single
 * blocks are given to another one as well, in turns. */
static uint32_t place_take(CPUArchState *env, int mmu_idx, bool store,
                           uint8_t state)
{
    CPUTLB *tlb = env_tlb(env);
    CPUTLBRuns *runs = &tlb->runs[mmu_idx];
    const int bank = runs->bank - 1;
    CPUTLBPlace *place = tlb->places[bank].place[store];
    TLBPlaceRow *row = &env->uc->tcg_ctx->place_use->row[bank][store];
    unsigned n, i;

    for (n = 0; n < row->used && row->state[n] != PLACE_FREE; n++) {}
    if (n == TLB_PLACES) {
        for (i = 0; i < TLB_PLACES; i++) {
            n = row->next++ % TLB_PLACES;
            if (row->state[n] != PLACE_SHARED) {
                break;
            }
        }
    } else if (n == row->used) {
        row->used++;
        if (n == runs->used[store]) {
            runs->used[store]++;
            memset(&place[n], 0, sizeof(*place));
            place[n].behind = 7;
            place[n].alone = place[n].armed = 1;
        }
    }
    row->state[n] = state;
    row->trials[n] = 0;
    place_waits(env, bank, store, n,
                state == PLACE_SHARED ? PLACE_PART : PLACE_TRIAL);
    return (char *)&place[n] - (char *)tlb->places;
}

/* The block is translated again: where its access goes that was at the place
 * AT. The address begins with the VALUE-th content of its registers. */
static uint32_t place_again(CPUArchState *env, int mmu_idx, bool store,
                            uint32_t at, uint32_t value)
{
    struct TLBPlaceUse *use = env->uc->tcg_ctx->place_use;
    const int bank = at / sizeof(CPUTLBPlaces);
    TLBPlaceRow *row = &use->row[bank][store];
    const unsigned n = place_number(at);
    const CPUTLBPlace *place = &env_tlb(env)->places[bank].place[store][n];
    const uint32_t misses = row->patience[n] - place->left;
    unsigned i;

    switch (row->state[n]) {
    case PLACE_TRIED:
        if ((PLACE_COUNTED - place->turns) / PLACE_TURNS >=
            MAX(misses, PLACE_TRIAL)) {
            row->state[n] = PLACE_KEPT;
            place_waits(env, bank, store, n, PLACE_PATIENCE << 4);
            return at;
        }
        if (misses < PLACE_TRIAL) {
            return at;
        }
        row->state[n] = PLACE_LEFT;
        /* fall through */
    case PLACE_LEFT:
        return TLB_PLACE_NONE;
    case PLACE_KEPT:
        return at;
    default:
        for (i = 0; use->report[i].place != at ||
                    use->report[i].pc != use->change.pc; i++) {
            if (i == ARRAY_SIZE(use->report) - 1) {
                return at; /* It is the right one here, or not a bad one. */
            }
        }
        for (i = 0; i < use->change.groups; i++) {
            if (use->change.group[i].from == at &&
                use->change.group[i].value == value) {
                return use->change.group[i].place;
            }
        }
        if (i < ARRAY_SIZE(use->change.group)) {
            use->change.group[i].from = at;
            use->change.group[i].value = value;
            at = place_take(env, mmu_idx, store, PLACE_TRIED);
            use->change.group[i].place = at;
            use->change.groups++;
        }
        return at;
    }
}

/* Whether a hook is told of all loads, or of all stores: then no page is one
 * that a place can have. */
static bool all_are_told(const struct uc_struct *uc, bool store)
{
    const struct list_item *item[2];
    int i;

    if (!(uc->hook_mask & UC_MEMORY_HOOKS)) {
        return false;
    }
    item[0] = uc->hook[store ? UC_HOOK_MEM_WRITE_IDX
                             : UC_HOOK_MEM_READ_IDX].head;
    item[1] = uc->hook[store ? UC_HOOK_MEM_WRITE_AFTER_IDX
                             : UC_HOOK_MEM_READ_AFTER_IDX].head;
    for (i = 0; i < 2; i++) {
        for (; item[i]; item[i] = item[i]->next) {
            const struct hook *hook = item[i]->data;

            if (!hook->to_delete && hook->span == UINT64_MAX) {
                return true;
            }
        }
    }
    return false;
}

/*
 * The place that an access of generated code asks for its page: the offset
 * from the first one, or TLB_PLACE_NONE if it asks the table at once. KEY
 * stands for the registers that the address is made of, VALUE for what they
 * hold, PC is the address of the instruction. The access has BEHIND bytes
 * behind its first one. *COUNTS: it counts its turns.
 */
uint32_t tlb_place_for(CPUArchState *env, int mmu_idx, bool store,
                       uint32_t behind, uint32_t key, uint32_t value,
                       uint64_t pc, bool *counts)
{
    CPUTLB *tlb = env_tlb(env);
    TCGContext *s = env->uc->tcg_ctx;
    struct TLBPlaceUse *use = s->place_use;
    TLBPlaceMark *mark = NULL;
    CPUTLBPlace *place;
    TLBPlaceRow *row;
    unsigned i, rows;
    uint32_t at;
    int bank;

    *counts = false;
    if (s->told[store]) {
        return TLB_PLACE_NONE;
    }
    if (use == NULL) {
        use = s->place_use = g_new0(struct TLBPlaceUse, 1);
    }
    if (tlb->runs[mmu_idx].bank == 0) {
        if (use->banks == TLB_PLACE_BANKS) {
            return TLB_PLACE_NONE;
        }
        tlb->runs[mmu_idx].bank = TLB_PLACE_BANKS - use->banks++;
    }
    bank = tlb->runs[mmu_idx].bank - 1;
    row = &use->row[bank][store];
    rows = 1 + bank * 2 + store;

    if (use->mark) {
        mark = place_mark(use, pc, rows);
    }
    if (mark && mark->rows) {
        at = mark->place;
    } else {
        for (i = 0; i < row->keys && row->key[i] != key; i++) {}
        if (i == PLACES_SHARED) {
            i = (key ^ key >> 12) % PLACES_SHARED;
        } else if (i == row->keys) {
            row->key[i] = key;
            row->place_of_key[i] =
                place_number(place_take(env, mmu_idx, store, PLACE_SHARED));
            row->keys++;
        }
        at = (char *)&tlb->places[bank].place[store][row->place_of_key[i]] -
             (char *)tlb->places;
    }
    if (pc - use->change.pc < use->change.size && at != TLB_PLACE_NONE &&
        (mark->rows || use->marks < use->most_marks * 3 / 4)) {
        const uint32_t now = place_again(env, mmu_idx, store, at, value);

        if (now != at) {
            use->marks += mark->rows == 0;
            mark->pc = pc;
            mark->rows = rows;
            mark->place = at = now;
        }
    }
    if (at != TLB_PLACE_NONE) {
        place = &tlb->places[bank].place[store][place_number(at)];
        if (place->behind < behind) {
            /* The older code that asks here can go on to do so. */
            place->behind = behind;
            place->room = 0;
        }
        *counts = row->state[place_number(at)] == PLACE_TRIED;
    }
    return at;
}

/* The accesses of TB get other places, see place_again(). */
static void place_change(TCGContext *s, TranslationBlock *tb)
{
    struct TLBPlaceUse *use = s->place_use;
    unsigned i, j;

    if (use->marks >= use->most_marks / 2 &&
        use->most_marks < PLACE_MARKS_MOST) {
        place_marks_grow(use);
    }
    if (use->marks >= use->most_marks * 3 / 4) {
        return;
    }
    for (i = 0; i < TLB_PLACE_BANKS * 2; i++) {
        TLBPlaceRow *r = &use->row[i / 2][i % 2];

        for (j = 0; j < r->used; j++) {
            if (r->state[j] == PLACE_LEFT) {
                r->state[j] = PLACE_FREE;
            }
        }
    }
    use->change.pc = tb->pc;
    use->change.size = tb->size;
    use->change.groups = 0;
    tb_phys_invalidate(s, tb, -1);
}

/* Hooks would be told of a block that is translated again. */
static bool places_may_change(const struct uc_struct *uc)
{
    return !(uc->hook_mask &
             (UC_HOOK_BIT(EDGE_GENERATED) | UC_HOOK_BIT(TCG_OPCODE)));
}

/* Generated code has counted PLACE_COUNTED turns at a place. FROM[4] is the
 * return address of its call, in front of the jump back into the block. */
void tlb_place_counted(CPUArchState *env, uint32_t at, const uintptr_t *from)
{
    TCGContext *s = env->uc->tcg_ctx;
    const uintptr_t back = from[4] + 5 + ldl_he_p((void *)(from[4] + 1));
    TranslationBlock *tb = tcg_tb_lookup(s, back);

    if (tb && !(tb_cflags(tb) & CF_INVALID) && places_may_change(env->uc)) {
        place_change(s, tb);
    }
}

/* Generated code has missed many a page at the place at offset AT, or has met
 * pages there that are not plain. FROM is the return address of its call on
 * the stack, in front of the jump back into the block; or that of
 * tcg_out_find_page_saved(), and the other behind the three registers that it
 * has saved. */
void tlb_place_missed(CPUArchState *env, uint32_t at, const uintptr_t *from)
{
    struct uc_struct *uc = env->uc;
    TCGContext *s = uc->tcg_ctx;
    struct TLBPlaceUse *use = s->place_use;
    const unsigned n = place_number(at);
    const int bank = at / sizeof(CPUTLBPlaces);
    const bool store =
        at % sizeof(CPUTLBPlaces) >= offsetof(CPUTLBPlaces, place[1]);
    TLBPlaceRow *row = &use->row[bank][store];
    CPUTLBPlace *place = &env_tlb(env)->places[bank].place[store][n];
    const uint32_t misses = row->patience[n];
    const bool saved = from[0] - (uintptr_t)s->find_page[store][1] < 32;
    const uintptr_t retaddr = from[saved ? 4 : 0];
    const uintptr_t found = retaddr + 6 + ldl_he_p((void *)(retaddr + 2));
    TranslationBlock *tb = tcg_tb_lookup(s, found);
    bool bad = false;
    unsigned i;

    if (tb == NULL || !places_may_change(uc)) {
        place_waits(env, bank, store, n, PLACE_PATIENCE);
        return;
    }
    if (row->state[n] == PLACE_KEPT) {
        /* It was right to give them this place, but times change. */
        row->state[n] = PLACE_TRIED;
        place_waits(env, bank, store, n, PLACE_TRIAL);
    } else if (row->state[n] != PLACE_TRIED) {
        bad = true;
        place_waits(env, bank, store, n, PLACE_PART);
    } else if ((PLACE_COUNTED - place->turns) / PLACE_TURNS < misses) {
        bad = true;
        row->patience[n] += PLACE_TRIAL;
        place->left = PLACE_TRIAL;
    } else {
        row->trials[n] = MIN(row->trials[n] + 1, 15);
        place_waits(env, bank, store, n, PLACE_PATIENCE << row->trials[n]);
        if (row->trials[n] == 1) {
            /* The counting costs less than a translation so far. */
            return;
        }
        row->state[n] = PLACE_KEPT;
    }
    if (bad) {
        i = use->next_report++ % ARRAY_SIZE(use->report);
        use->report[i].pc = tb->pc;
        use->report[i].place = at;
    }
    if ((tb_cflags(tb) & CF_INVALID) ||
        (bad && ++use->reports < PLACE_REPORTS)) {
        return;
    }
    use->reports = 0;
    place_change(s, tb);
}

void tlb_places_free(TCGContext *s)
{
    if (s->place_use) {
        g_free(s->place_use->mark);
        g_free(s->place_use);
    }
}

/* The block at PC has been translated. */
static void place_change_ends(TCGContext *s, uint64_t pc)
{
    if (s->place_use && s->place_use->change.pc == pc) {
        s->place_use->change.size = 0;
    }
}
#endif

#ifdef TARGET_I386
/* Whether the instruction at host_pc addresses its memory operand through
 * SS, as its restore data records. Restores no state. */
bool x86_insn_stack_operand(CPUState *cpu, uintptr_t host_pc)
{
    TranslationBlock *tb = tcg_tb_lookup(cpu->uc->tcg_ctx, host_pc);
    target_ulong data[TARGET_INSN_START_WORDS];

    if (!tb) {
        return false;
    }
    data[0] = tb->pc;
    for (int i = 1; i < TARGET_INSN_START_WORDS; i++) {
        data[i] = 0;
    }
    return tb_search_insn(tb, host_pc, data) >= 0 &&
           (data[1] & X86_INSN_STACK_OPERAND);
}

void x86_refund_redirect(CPUState *cpu, uintptr_t host_pc)
{
    TranslationBlock *tb = tcg_tb_lookup(cpu->uc->tcg_ctx, host_pc);
    if (tb && (tb_cflags(tb) & CF_UC_COUNT)) {
        target_ulong data[TARGET_INSN_START_WORDS] = { tb->pc };
        int i = tb_search_insn(tb, host_pc, data);
        if (i >= 0) {
            /* A probe that changes PC consumes its own instruction,
             * unlike a precise retry of a self-modifying store. */
            cpu->uc->emu_counter -= tb->icount - i - 1;
        }
    }
}
#endif

/* The cpu state corresponding to 'searched_pc' is restored.
 * When reset_icount is true, current TB will be interrupted and
 * icount should be recalculated.
 */
static int cpu_restore_state_from_tb(CPUState *cpu, TranslationBlock *tb,
                                     uintptr_t searched_pc, bool reset_icount)
{
    target_ulong data[TARGET_INSN_START_WORDS] = { tb->pc };
    CPUArchState *env = cpu->env_ptr;
    int i = tb_search_insn(tb, searched_pc, data);
    int num_insns = tb->icount;
    if (i < 0) {
        return -1;
    }
    if (reset_icount) {
        tb_note_exit(cpu, searched_pc);
    }
    if (reset_icount && (tb_cflags(tb) & CF_USE_ICOUNT)) {
        /* Reset the cycle counter to the start of the block
           and shift if to the number of actually executed instructions */
        cpu_neg(cpu)->icount_decr.u16.low += num_insns - i;
    }
    if (reset_icount && (tb_cflags(tb) & CF_UC_COUNT)) {
        /* The block has been charged as a whole: refund what is behind
         * instruction i. The attempt at it counts, as with a count hook, or
         * a run would not end whose callback lets a fault be repeated. */
        cpu->uc->emu_counter -= num_insns - i - 1;
#ifdef TARGET_I386
        /* A store leaving at its successor's exit check has not
         * attempted that successor yet. */
        if (uc_smc_pending(cpu->uc) && searched_pc >= cpu->uc->smc_end &&
            !cpu->uc->invalid_error) {
            cpu->uc->emu_counter--;
        }
#endif
    }
    if (!reset_icount && !(tb_cflags(tb) & (CF_NOCACHE | CF_INVALID))) {
        uintptr_t retaddr = searched_pc;
        TCGRestoreEntry *entry = restore_set(cpu->uc->tcg_ctx, retaddr);
        /* Move entries only on a miss. Both ways retain the full host PC
         * and use the same TB validity check and flush lifetime. */
        if (entry->host_pc != retaddr) {
            entry[1] = entry[0];
        }
        entry->host_pc = retaddr;
        entry->tb = tb;
        memcpy(entry->data, data, sizeof(data));
    }
    restore_state_to_opc(env, tb, data);

    return 0;
}

/* The instruction is to be executed again, alone, for the engine's own
 * reasons: it counts once. */
static void restore_state_to_retry(CPUState *cpu, TranslationBlock *tb,
                                   uintptr_t retaddr)
{
    cpu_restore_state_from_tb(cpu, tb, retaddr, true);
    if (tb_cflags(tb) & (CF_UC_COUNT | CF_UC_COUNT_HOOK)) {
        cpu->uc->emu_counter--;
    }
}

bool cpu_restore_state(CPUState *cpu, uintptr_t host_pc, bool will_exit)
{
    TCGContext *tcg_ctx = cpu->uc->tcg_ctx;
    TranslationBlock *tb;
    bool r = false;
    uintptr_t check_offset;
    struct uc_struct *uc = cpu->uc;

    /* The host_pc has to be in the region of current code buffer. If
     * it is not we will not be able to resolve it here. The two cases
     * where host_pc will not be correct are:
     *
     *  - fault during translation (instruction fetch)
     *  - fault from helper (not using GETPC() macro)
     *
     * Either way we need return early as we can't resolve it here.
     *
     * We are using unsigned arithmetic so if host_pc <
     * tcg_init_ctx.code_gen_buffer check_offset will wrap to way
     * above the code_gen_buffer_size
     */
    check_offset = host_pc - (uintptr_t) uc->tcg_ctx->code_gen_buffer;

    if (check_offset < uc->tcg_ctx->code_gen_buffer_size) {
        if (!will_exit && restore_cached_opc(tcg_ctx, cpu->env_ptr, host_pc)) {
            return true;
        }
        tb = tcg_tb_lookup(tcg_ctx, host_pc);
        if (tb) {
            cpu_restore_state_from_tb(cpu, tb, host_pc, will_exit);
            if (tb_cflags(tb) & CF_NOCACHE) {
                /* one-shot translation, invalidate it immediately */
                tb_phys_invalidate(tcg_ctx, tb, -1);
                tcg_tb_remove(tcg_ctx, tb);
            }
            r = true;
        }
    }

    return r;
}

static void page_init(struct uc_struct *uc)
{
    page_size_init(uc);
    page_table_config_init(uc);
}

static PageDesc *page_find_alloc(struct uc_struct *uc, tb_page_addr_t index, int alloc)
{
    PageDesc *pd;
    void **lp;
    int i;

    /* A scalar-only engine has no translated pages. A probe before the
     * first insertion should neither allocate nor walk the root. */
    if (unlikely(!uc->l1_map)) {
        if (!alloc) {
            return NULL;
        }
        uc->l1_map = g_new0(void *, uc->v_l1_size);
    }
    lp = uc->l1_map + ((index >> uc->v_l1_shift) & (uc->v_l1_size - 1));

    /* Level 2..N-1.  */
    for (i = uc->v_l2_levels; i > 0; i--) {
        void **p = *lp;

        if (p == NULL) {
            void *existing;

            if (!alloc) {
                return NULL;
            }
            p = g_new0(void *, V_L2_SIZE);
            existing = *lp;
            if (*lp == NULL) {
                *lp = p;
            }
            if (unlikely(existing)) {
                g_free(p);
                p = existing;
            }
        }

        lp = p + ((index >> (i * V_L2_BITS)) & (V_L2_SIZE - 1));
    }

    pd = *lp;
    if (pd == NULL) {
        void *existing;

        if (!alloc) {
            return NULL;
        }
        pd = g_new0(PageDesc, V_L2_SIZE);
        existing = *lp;
        if (*lp == NULL) {
            *lp = pd;
        }
        if (unlikely(existing)) {
            g_free(pd);
            pd = existing;
        }
    }

    return pd + (index & (V_L2_SIZE - 1));
}

static inline PageDesc *page_find(struct uc_struct *uc, tb_page_addr_t index)
{
    return page_find_alloc(uc, index, 0);
}

/* A data TLB fill may precede the first translation of this page.
 * tb_page_add() protects all its existing translations at that point. */
bool tb_page_has_code(struct uc_struct *uc, tb_page_addr_t addr)
{
    const PageDesc *p = page_find(uc, addr >> TARGET_PAGE_BITS);

    return p && p->first_tb;
}

#ifdef TARGET_HAS_PRECISE_SMC
/* A store of the guest has dropped a block that has code on the page P. */
static void page_code_changed(struct uc_struct *uc, PageDesc *p)
{
    const uintptr_t now = (uintptr_t)uc->tcg_ctx->code_gen_ptr;

    if (now - p->code_changed_at > CODE_CHANGES_NEAR) {
        p->code_changes = 0;
    }
    p->code_changes++;
    p->code_changed_at = now;
}

/* Whether the guest changes the code on the page of ADDR again and again. The
 * blocks that it runs meanwhile end at their first branch: the longer ones
 * have more that can change, and take longer to make again. */
static bool page_code_changes(struct uc_struct *uc, tb_page_addr_t addr)
{
    const PageDesc *p = page_find(uc, addr >> TARGET_PAGE_BITS);

    return p && p->code_changes >= CODE_CHANGES_MANY &&
           (uintptr_t)uc->tcg_ctx->code_gen_ptr - p->code_changed_at <=
               CODE_CHANGES_NEAR;
}
#endif

static void page_lock_pair(struct uc_struct *uc, PageDesc **ret_p1, tb_page_addr_t phys1,
                           PageDesc **ret_p2, tb_page_addr_t phys2, int alloc);

#ifdef CONFIG_DEBUG_TCG

static void ht_pages_locked_debug_init(void)
{
    if (ht_pages_locked_debug) {
        return;
    }
    ht_pages_locked_debug = g_hash_table_new(NULL, NULL);
}

static bool page_is_locked(const PageDesc *pd)
{
    PageDesc *found;

    ht_pages_locked_debug_init();
    found = g_hash_table_lookup(ht_pages_locked_debug, pd);
    return !!found;
}

static void page_lock__debug(PageDesc *pd)
{
    ht_pages_locked_debug_init();
    g_assert(!page_is_locked(pd));
    g_hash_table_insert(ht_pages_locked_debug, pd, pd);
}

static void page_unlock__debug(const PageDesc *pd)
{
    bool removed;

    ht_pages_locked_debug_init();
    g_assert(page_is_locked(pd));
    removed = g_hash_table_remove(ht_pages_locked_debug, pd);
    g_assert(removed);
}

static void
do_assert_page_locked(const PageDesc *pd, const char *file, int line)
{
    if (unlikely(!page_is_locked(pd))) {
        // error_report("assert_page_lock: PageDesc %p not locked @ %s:%d",
        //              pd, file, line);
        abort();    // unreachable in unicorn.
    }
}

#define assert_page_locked(pd) do_assert_page_locked(pd, __FILE__, __LINE__)

void assert_no_pages_locked(void)
{
    ht_pages_locked_debug_init();
    g_assert(g_hash_table_size(ht_pages_locked_debug) == 0);
}

#else /* !CONFIG_DEBUG_TCG */

#define assert_page_locked(pd)

static inline void page_lock__debug(const PageDesc *pd)
{
}

static inline void page_unlock__debug(const PageDesc *pd)
{
}

#endif /* CONFIG_DEBUG_TCG */

static inline void page_lock(PageDesc *pd)
{
    page_lock__debug(pd);
}

static inline void page_unlock(PageDesc *pd)
{
    page_unlock__debug(pd);
}

/* lock the page(s) of a TB in the correct acquisition order */
static inline void page_lock_tb(struct uc_struct *uc, const TranslationBlock *tb)
{
    page_lock_pair(uc, NULL, tb->page_addr[0], NULL, tb->page_addr[1], 0);
}

static inline void page_unlock_tb(struct uc_struct *uc, const TranslationBlock *tb)
{
    PageDesc *p1 = page_find(uc, tb->page_addr[0] >> TARGET_PAGE_BITS);

    page_unlock(p1);
    if (unlikely(tb->page_addr[1] != -1)) {
        PageDesc *p2 = page_find(uc, tb->page_addr[1] >> TARGET_PAGE_BITS);

        if (p2 != p1) {
            page_unlock(p2);
        }
    }
}

#if 0
static inline struct page_entry *
page_entry_new(PageDesc *pd, tb_page_addr_t index)
{
    struct page_entry *pe = g_malloc(sizeof(*pe));

    pe->index = index;
    pe->pd = pd;
    // pe->locked = false;
    return pe;
}

static void page_entry_destroy(gpointer p)
{
    struct page_entry *pe = p;

    // g_assert(pe->locked);
    page_unlock(pe->pd);
    g_free(pe);
}

/* returns false on success */
static bool page_entry_trylock(struct page_entry *pe)
{
    bool busy;

    busy = qemu_spin_trylock(&pe->pd->lock);
    if (!busy) {
        g_assert(!pe->locked);
        pe->locked = true;
        page_lock__debug(pe->pd);
    }
    return busy;
}

static void do_page_entry_lock(struct page_entry *pe)
{
    page_lock(pe->pd);
    g_assert(!pe->locked);
    pe->locked = true;
}

static gboolean page_entry_lock(gpointer key, gpointer value, gpointer data)
{
    struct page_entry *pe = value;

    do_page_entry_lock(pe);
    return FALSE;
}

static gboolean page_entry_unlock(gpointer key, gpointer value, gpointer data)
{
    struct page_entry *pe = value;

    if (pe->locked) {
        pe->locked = false;
        page_unlock(pe->pd);
    }
    return FALSE;
}

/*
 * Trylock a page, and if successful, add the page to a collection.
 * Returns true ("busy") if the page could not be locked; false otherwise.
 */
static bool page_trylock_add(struct uc_struct *uc, struct page_collection *set, tb_page_addr_t addr)
{
    tb_page_addr_t index = addr >> TARGET_PAGE_BITS;
    struct page_entry *pe;
    PageDesc *pd;

    pe = g_tree_lookup(set->tree, &index);
    if (pe) {
        return false;
    }

    pd = page_find(uc, index);
    if (pd == NULL) {
        return false;
    }

    pe = page_entry_new(pd, index);
    g_tree_insert(set->tree, &pe->index, pe);

    /*
     * If this is either (1) the first insertion or (2) a page whose index
     * is higher than any other so far, just lock the page and move on.
     */
    if (set->max == NULL || pe->index > set->max->index) {
        set->max = pe;
        do_page_entry_lock(pe);
        return false;
    }
    /*
     * Try to acquire out-of-order lock; if busy, return busy so that we acquire
     * locks in order.
     */
    return page_entry_trylock(pe);
}

static gint tb_page_addr_cmp(gconstpointer ap, gconstpointer bp, gpointer udata)
{
    tb_page_addr_t a = *(const tb_page_addr_t *)ap;
    tb_page_addr_t b = *(const tb_page_addr_t *)bp;

    if (a == b) {
        return 0;
    } else if (a < b) {
        return -1;
    }
    return 1;
}
#endif

/*
 * Lock a range of pages ([@start,@end[) as well as the pages of all
 * intersecting TBs.
 * Locking order: acquire locks in ascending order of page index.
 */
struct page_collection *
page_collection_lock(struct uc_struct *uc, tb_page_addr_t start, tb_page_addr_t end)
{
#if 0
    struct page_collection *set = g_malloc(sizeof(*set));
    tb_page_addr_t index;
    PageDesc *pd;

    start >>= TARGET_PAGE_BITS;
    end   >>= TARGET_PAGE_BITS;
    g_assert(start <= end);

    set->tree = g_tree_new_full(tb_page_addr_cmp, NULL, NULL,
                                page_entry_destroy);
    set->max = NULL;
    assert_no_pages_locked();

 retry:
    g_tree_foreach(set->tree, page_entry_lock, NULL);

    for (index = start; index <= end; index++) {
        TranslationBlock *tb;
        int n;

        pd = page_find(uc, index);
        if (pd == NULL) {
            continue;
        }
        if (page_trylock_add(uc, set, index << TARGET_PAGE_BITS)) {
            g_tree_foreach(set->tree, page_entry_unlock, NULL);
            goto retry;
        }
        assert_page_locked(pd);
        PAGE_FOR_EACH_TB(pd, tb, n) {
            if (page_trylock_add(uc, set, tb->page_addr[0]) ||
                (tb->page_addr[1] != -1 &&
                 page_trylock_add(uc, set, tb->page_addr[1]))) {
                /* drop all locks, and reacquire in order */
                g_tree_foreach(set->tree, page_entry_unlock, NULL);
                goto retry;
            }
        }
    }
    return set;
#else
    return NULL;
#endif
}

void page_collection_unlock(struct page_collection *set)
{
#if 0
    /* entries are unlocked and freed via page_entry_destroy */
    g_tree_destroy(set->tree);
    g_free(set);
#endif
}

static void page_lock_pair(struct uc_struct *uc, PageDesc **ret_p1, tb_page_addr_t phys1,
                           PageDesc **ret_p2, tb_page_addr_t phys2, int alloc)
{
    PageDesc *p1, *p2;
    tb_page_addr_t page1;
    tb_page_addr_t page2;

    assert_memory_lock();
    g_assert(phys1 != -1);

    page1 = phys1 >> TARGET_PAGE_BITS;
    page2 = phys2 >> TARGET_PAGE_BITS;

    p1 = page_find_alloc(uc, page1, alloc);
    if (ret_p1) {
        *ret_p1 = p1;
    }
    if (likely(phys2 == -1)) {
        page_lock(p1);
        return;
    } else if (page1 == page2) {
        page_lock(p1);
        if (ret_p2) {
            *ret_p2 = p1;
        }
        return;
    }
    p2 = page_find_alloc(uc, page2, alloc);
    if (ret_p2) {
        *ret_p2 = p2;
    }
    if (page1 < page2) {
        page_lock(p1);
        page_lock(p2);
    } else {
        page_lock(p2);
        page_lock(p1);
    }
}

/* Minimum size of the code gen buffer.  This number is randomly chosen,
   but not so small that we can't have a fair number of TB's live.  */
#define MIN_CODE_GEN_BUFFER_SIZE     (1 * MiB)

/* Maximum size of the code gen buffer we'd like to use.  Unless otherwise
   indicated, this is constrained by the range of direct branches on the
   host cpu, as used by the TCG implementation of goto_tb.  */
#if defined(__x86_64__)
# define MAX_CODE_GEN_BUFFER_SIZE  (2 * GiB)
#elif defined(__sparc__)
# define MAX_CODE_GEN_BUFFER_SIZE  (2 * GiB)
#elif defined(__powerpc64__)
# define MAX_CODE_GEN_BUFFER_SIZE  (2 * GiB)
#elif defined(__powerpc__)
# define MAX_CODE_GEN_BUFFER_SIZE  (32 * MiB)
#elif defined(__aarch64__)
# define MAX_CODE_GEN_BUFFER_SIZE  (2 * GiB)
#elif defined(__s390x__)
  /* We have a +- 4GB range on the branches; leave some slop.  */
# define MAX_CODE_GEN_BUFFER_SIZE  (3 * GiB)
#elif defined(__mips__)
  /* We have a 256MB branch region, but leave room to make sure the
     main executable is also within that region.  */
# define MAX_CODE_GEN_BUFFER_SIZE  (128 * MiB)
#else
# define MAX_CODE_GEN_BUFFER_SIZE  ((size_t)-1)
#endif

#if TCG_TARGET_REG_BITS == 32
#define DEFAULT_CODE_GEN_BUFFER_SIZE_1 (32 * MiB)
#else /* TCG_TARGET_REG_BITS == 64 */
/*
 * We expect most system emulation to run one or two guests per host.
 * Users running large scale system emulation may want to tweak their
 * runtime setup via the tb-size control on the command line.
 */
#define DEFAULT_CODE_GEN_BUFFER_SIZE_1 (1 * GiB)
#endif

#define DEFAULT_CODE_GEN_BUFFER_SIZE \
  (DEFAULT_CODE_GEN_BUFFER_SIZE_1 < MAX_CODE_GEN_BUFFER_SIZE \
   ? DEFAULT_CODE_GEN_BUFFER_SIZE_1 : MAX_CODE_GEN_BUFFER_SIZE)

static inline size_t size_code_gen_buffer(size_t tb_size)
{
    /* Size the buffer.  */
    if (tb_size == 0) {
        tb_size = DEFAULT_CODE_GEN_BUFFER_SIZE;
    }
    if (tb_size < MIN_CODE_GEN_BUFFER_SIZE) {
        tb_size = MIN_CODE_GEN_BUFFER_SIZE;
    }
    if (tb_size > MAX_CODE_GEN_BUFFER_SIZE) {
        tb_size = MAX_CODE_GEN_BUFFER_SIZE;
    }
    return tb_size;
}

#ifdef __mips__
/* In order to use J and JAL within the code_gen_buffer, we require
   that the buffer not cross a 256MB boundary.  */
static inline bool cross_256mb(void *addr, size_t size)
{
    return ((uintptr_t)addr ^ ((uintptr_t)addr + size)) & ~0x0ffffffful;
}

/* We weren't able to allocate a buffer without crossing that boundary,
   so make do with the larger portion of the buffer that doesn't cross.
   Returns the new base of the buffer, and adjusts code_gen_buffer_size.  */
static inline void *split_cross_256mb(TCGContext *tcg_ctx, void *buf1, size_t size1)
{
    void *buf2 = (void *)(((uintptr_t)buf1 + size1) & ~0x0ffffffful);
    size_t size2 = buf1 + size1 - buf2;

    size1 = buf2 - buf1;
    if (size1 < size2) {
        size1 = size2;
        buf1 = buf2;
    }

    tcg_ctx->code_gen_buffer_size = size1;
    return buf1;
}
#endif

#ifdef USE_STATIC_CODE_GEN_BUFFER
static uint8_t static_code_gen_buffer[DEFAULT_CODE_GEN_BUFFER_SIZE]
    __attribute__((aligned(CODE_GEN_ALIGN)));

static inline void *alloc_code_gen_buffer(struct uc_struct *uc)
{
    TCGContext *tcg_ctx = uc->tcg_ctx;
    void *buf = static_code_gen_buffer;
    void *end = static_code_gen_buffer + sizeof(static_code_gen_buffer);
    size_t size;

    /* page-align the beginning and end of the buffer */
    buf = QEMU_ALIGN_PTR_UP(buf, uc->qemu_real_host_page_size);
    end = QEMU_ALIGN_PTR_DOWN(end, uc->qemu_real_host_page_size);

    size = end - buf;

    /* Honor a command-line option limiting the size of the buffer.  */
    if (size > tcg_ctx->code_gen_buffer_size) {
        size = QEMU_ALIGN_DOWN(tcg_ctx->code_gen_buffer_size,
                               uc->qemu_real_host_page_size);
    }
    tcg_ctx->code_gen_buffer_size = size;

#ifdef __mips__
    if (cross_256mb(buf, size)) {
        buf = split_cross_256mb(tcg_ctx, buf, size);
        size = tcg_ctx->code_gen_buffer_size;
    }
#endif

    if (qemu_mprotect_rwx(buf, size)) {
        abort();
    }

    return buf;
}
#elif defined(_WIN32)
#ifdef WIN32_ENABLE_VEH
#define COMMIT_COUNT (1024) // Commit 4MB per exception
#define CLOSURE_SIZE (4096)

#ifdef _WIN64
static LONG code_gen_buffer_handler(PEXCEPTION_POINTERS ptr, struct uc_struct *uc)
#else
/*
The first two DWORD or smaller arguments that are found in the argument list
from left to right are passed in ECX and EDX registers; all other arguments
are passed on the stack from right to left.
*/
static LONG __fastcall code_gen_buffer_handler(PEXCEPTION_POINTERS ptr, struct uc_struct* uc)
#endif
{
    PEXCEPTION_RECORD record = ptr->ExceptionRecord;
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        uint8_t* base = (uint8_t*)(record->ExceptionInformation[1]);
        uint8_t* left = uc->tcg_ctx->initial_buffer;
        uint8_t* right = left + uc->tcg_ctx->initial_buffer_size;
        if (left && base >= left && base < right) {
            // It's our region
            uint8_t* base_end = base + COMMIT_COUNT * 4096;
            uint32_t size = COMMIT_COUNT * 4096;
            if (base_end >= right) {
                size = right - base;
                // whoops, we are almost run out of memory! Commit all instead
            }
            if (VirtualAlloc(base, size, MEM_COMMIT, PAGE_EXECUTE_READWRITE)) {
                return EXCEPTION_CONTINUE_EXECUTION;
            } else {
                return EXCEPTION_CONTINUE_SEARCH;
            }
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static inline void may_remove_handler(struct uc_struct *uc) {
    if (uc->seh_closure) {
        if (uc->seh_handle) {
            RemoveVectoredExceptionHandler(uc->seh_handle);
        }
        VirtualFree(uc->seh_closure, 0, MEM_RELEASE);
    }
}
#endif // WIN32_ENABLE_VEH

static inline void *alloc_code_gen_buffer(struct uc_struct *uc)
{
    TCGContext *tcg_ctx = uc->tcg_ctx;
    size_t size = tcg_ctx->code_gen_buffer_size;
#ifdef WIN32_ENABLE_VEH
    uint8_t *closure, *data;
    uint8_t *ptr;
    void* handler = code_gen_buffer_handler;

    if (uc->prealloc) {
        // Commit the whole buffer upfront so no lazy-commit exception handler
        // is needed. Required for safe concurrent use of multiple uc instances.
        return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    }

    may_remove_handler(uc);

    // Naive trampoline implementation
    closure = VirtualAlloc(NULL, CLOSURE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!closure) {
        return NULL;
    }
    uc->seh_closure = closure;
    data = closure + CLOSURE_SIZE /2;
    
#ifdef _WIN64
    ptr = closure;
    *ptr = 0x48; // REX.w
    ptr += 1;
    *ptr = 0xb8; // mov rax
    ptr += 1;
    memcpy(ptr, &data, 8); // mov rax, &data
    ptr += 8;
    // ; rax = &data
    // mov [rax], rdx ; save rdx
    // mov rdx, [rax+0x8] ; move uc pointer to 2nd arg
    // sub rsp, 0x10; reserve 2 slots as ms fastcall requires
    // call [rax + 0x10] ; go to handler
    const char tramp[] = "\x48\x89\x10\x48\x8b\x50\x08\x48\x83\xec\x10\xff\x50\x10";
    memcpy(ptr, (void*)tramp, sizeof(tramp) - 1); // Note last zero!
    ptr += sizeof(tramp) - 1;
    *ptr = 0x48; // REX.w
    ptr += 1;
    *ptr = 0xba; // mov rdx
    ptr += 1;
    memcpy(ptr, &data, 8); // mov rdx, &data
    ptr += 8;
    // ; rdx = &data
    // add rsp, 0x10 ; clean stack
    // mov rdx, [rdx] ; restore rdx
    // ret
    const char tramp2[] = "\x48\x83\xc4\x10\x48\x8b\x12\xc3";
    memcpy(ptr, (void*)tramp2, sizeof(tramp2) - 1);

    memcpy(data + 0x8,  (void*)&uc, 8);
    memcpy(data + 0x10, (void*)&handler, 8);
#else
    ptr = closure;
    *ptr = 0xb8; // mov eax
    ptr += 1;
    memcpy(ptr, (void*)&data, 4); // mov eax, &data
    ptr += 4;
    // ; eax = &data
    // mov [eax], edx; save edx
    // mov [eax+0x4], ecx; save ecx
    // mov ecx, [esp+4]; get ptr to exception because of cdecl
    // mov edx, [eax+0x8]; get ptr to uc
    // call [eax + 0xC]; get ptr to our handler, it's fastcall so we don't clean stac
    const char tramp[] = "\x89\x10\x89\x48\x04\x8b\x4c\x24\x04\x8b\x50\x08\xff\x50\x0c";
    memcpy(ptr, (void*)tramp, sizeof(tramp) - 1);
    ptr += sizeof(tramp) - 1;
    *ptr = 0xb9; // mov ecx
    ptr += 1;
    memcpy(ptr, (void*)&data, 4); // mov ecx, &data
    ptr += 4;

    // mov edx, [ecx] ; restore edx
    // mov ecx, [ecx+4] ; restore ecx
    // ret 4
    const char tramp2[] = "\x8b\x11\x8b\x49\x04\xc2\x04\x00";
    memcpy(ptr, (void*)tramp2, sizeof(tramp2) - 1);

    memcpy(data + 0x8,  (void*)&uc, 4);
    memcpy(data + 0xC, (void*)&handler, 4);
#endif

    uc->seh_handle = AddVectoredExceptionHandler(1, (PVECTORED_EXCEPTION_HANDLER)closure);
    if (!uc->seh_handle) {
        VirtualFree(uc->seh_closure, 0, MEM_RELEASE);
        uc->seh_closure = NULL;
        return NULL;
    }

    return VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
    // The VEH lazy-commit path is compiled out: always commit upfront.
    return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#endif // WIN32_ENABLE_VEH
}
void free_code_gen_buffer(struct uc_struct *uc)
{
    TCGContext *tcg_ctx = uc->tcg_ctx;
    if (tcg_ctx->initial_buffer) {
#ifdef WIN32_ENABLE_VEH
        may_remove_handler(uc);
#endif
        VirtualFree(tcg_ctx->initial_buffer, 0, MEM_RELEASE);
    }
}
#else
#ifdef __linux__
/* Keep one released buffer for the next engine of this target, so a short
 * engine lifetime skips mapping, unmapping and first-touch faults. At most
 * SPARE_CODE_RESIDENT bytes of it stay populated while it is unused. */
#define SPARE_CODE_RESIDENT (1 * MiB)
static struct {
    int lock;
    bool guarded;
    void *buf;
    size_t size;
} spare_code;

static void spare_code_lock(void)
{
    while (__atomic_exchange_n(&spare_code.lock, 1, __ATOMIC_ACQUIRE)) {
    }
}

static void spare_code_unlock(void)
{
    __atomic_store_n(&spare_code.lock, 0, __ATOMIC_RELEASE);
}
#endif

void free_code_gen_buffer(struct uc_struct *uc)
{
    TCGContext *tcg_ctx = uc->tcg_ctx;
    void *buf = tcg_ctx->initial_buffer;
    size_t size = tcg_ctx->initial_buffer_size;

    if (!buf) {
        return;
    }
#ifdef __linux__
    if (size > SPARE_CODE_RESIDENT) {
        /* A flush rewinds code_gen_ptr below pages it already touched. */
        size_t used = (char *)tcg_ctx->code_gen_ptr - (char *)buf;
        if (used > SPARE_CODE_RESIDENT || tcg_ctx->tb_ctx.tb_flush_count) {
            madvise((char *)buf + SPARE_CODE_RESIDENT,
                    size - SPARE_CODE_RESIDENT, MADV_DONTNEED);
        }
        spare_code_lock();
        void *old = spare_code.buf;
        size_t old_size = spare_code.size;
        spare_code.buf = buf;
        spare_code.size = size;
        spare_code.guarded = tcg_ctx->code_gen_guarded;
        spare_code_unlock();
        buf = old;
        size = old_size;
        if (!buf) {
            return;
        }
    }
#endif
    if (munmap(buf, size)) {
        perror("fail code_gen_buffer");
    }
}

static inline void *alloc_code_gen_buffer(struct uc_struct *uc)
{
    TCGContext *tcg_ctx = uc->tcg_ctx;
    int prot = PROT_WRITE | PROT_READ | PROT_EXEC;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    size_t size = tcg_ctx->code_gen_buffer_size;
    void *buf;
#ifdef USE_MAP_JIT
    flags |= MAP_JIT;
#endif
#ifdef __linux__
    spare_code_lock();
    if (spare_code.buf && spare_code.size == size) {
        buf = spare_code.buf;
        tcg_ctx->code_gen_guarded = spare_code.guarded;
        spare_code.buf = NULL;
        spare_code_unlock();
        return buf;
    }
    spare_code_unlock();
#endif
    tcg_ctx->code_gen_guarded = false;
    buf = mmap(NULL, size, prot, flags, -1, 0);
    if (buf == MAP_FAILED) {
        return NULL;
    }

#ifdef __mips__
    if (cross_256mb(buf, size)) {
        /*
         * Try again, with the original still mapped, to avoid re-acquiring
         * the same 256mb crossing.
         */
        size_t size2;
        void *buf2 = mmap(NULL, size, prot, flags, -1, 0);
        switch ((int)(buf2 != MAP_FAILED)) {
        case 1:
            if (!cross_256mb(buf2, size)) {
                /* Success!  Use the new buffer.  */
                munmap(buf, size);
                break;
            }
            /* Failure.  Work with what we had.  */
            munmap(buf2, size);
            /* fallthru */
        default:
            /* Split the original buffer.  Free the smaller half.  */
            buf2 = split_cross_256mb(tcg_ctx, buf, size);
            size2 = tcg_ctx->code_gen_buffer_size;
            if (buf == buf2) {
                munmap(buf + size2, size - size2);
            } else {
                munmap(buf, size - size2);
            }
            size = size2;
            break;
        }
        buf = buf2;
    }
#endif

    return buf;
}
#endif /* USE_STATIC_CODE_GEN_BUFFER, WIN32, POSIX */

static bool code_gen_alloc(TCGContext *tcg_ctx)
{
    /* Leave page size to the host. Explicitly requesting transparent
     * huge pages can stall a checked step on synchronous compaction when
     * code generation first touches a new part of the buffer. */
    tcg_ctx->code_gen_buffer = alloc_code_gen_buffer(tcg_ctx->uc);
    if (!tcg_ctx->code_gen_buffer) {
        return false;
    }
    tcg_ctx->initial_buffer = tcg_ctx->code_gen_buffer;
    tcg_ctx->initial_buffer_size = tcg_ctx->code_gen_buffer_size;
    return true;
}

#ifdef TARGET_I386
/* Either a native prefix or a regular TB can be the first producer of
 * host code. Failure leaves the scalar engine ready to run or retry. */
bool x86_init_codegen(TCGContext *s)
{
    if (!s->code_gen_buffer && !code_gen_alloc(s)) {
        return false;
    }
    tcg_prologue_init(s);
    CPU_GET_CLASS(s->uc->cpu)->tcg_initialize(s->uc);
    tcg_region_init(s);
    return true;
}
#endif

static bool tb_cmp(struct uc_struct *uc, const void *ap, const void *bp)
{
    const TranslationBlock *a = ap;
    const TranslationBlock *b = bp;

    return a->pc == b->pc &&
        a->cs_base == b->cs_base &&
        a->flags == b->flags &&
        (tb_cflags(a) & CF_HASH_MASK) == (tb_cflags(b) & CF_HASH_MASK) &&
        a->trace_vcpu_dstate == b->trace_vcpu_dstate &&
        a->page_addr[0] == b->page_addr[0] &&
        a->page_addr[1] == b->page_addr[1];
}

static void tb_htable_init(struct uc_struct *uc)
{
    unsigned int mode = QHT_MODE_AUTO_RESIZE;

    qht_init(&uc->tcg_ctx->tb_ctx.htable, tb_cmp, CODE_GEN_HTABLE_INITIAL,
             CODE_GEN_HTABLE_SIZE, mode);
}


/* The most host code uc_ctl_flush_tb keeps. A full flush starts the buffer
 * over, and a caller that flushes in front of every run counts on that for
 * its memory: past this the flush is a full one. */
#define UC_KEPT_CODE_MAX (8 * MiB)

static void uc_tb_flush(struct uc_struct *uc) {
    tb_exec_unlock(uc);
    tb_flush(uc->cpu);
    tb_exec_lock(uc);
}

/* Whether the CPU's state that a translator looks at, where it looks at any
 * beside a block's flags, is what it was for the last block or flush. When
 * it is not, a flush drops the blocks made before. */
static void note_translator_state(struct uc_struct *uc)
{
#ifdef UC_TRANSLATOR_STATE_WORDS
    uint32_t words[UC_TRANSLATOR_STATE_WORDS];

    QEMU_BUILD_BUG_ON(sizeof(words) > sizeof(uc->translator_state));
    cpu_translator_state(uc->cpu->env_ptr, words);
    if (memcmp(words, uc->translator_state, sizeof(words))) {
        memcpy(uc->translator_state, words, sizeof(words));
        uc->tb_state_epoch = uc_next_epoch(uc);
    }
#endif
}

/* uc_ctl_flush_tb. What it promises is that the next run executes the code
 * that memory holds, whoever wrote it there. Translating a block takes
 * thousands of times as long as comparing the bytes it was made from, and
 * most callers flush in front of every run to be safe, with nothing
 * changed. So the blocks are kept here, and tb_htable_lookup has each one
 * compared with memory before it runs again. With a hook on translation
 * itself the blocks are dropped: its caller waits for them to be made. */
static void uc_tb_recheck(struct uc_struct *uc)
{
    TCGContext *s = uc->tcg_ctx;
    const bool made_again =
        uc->hook_mask & (UC_HOOK_BIT(EDGE_GENERATED) |
                         UC_HOOK_BIT(TCG_OPCODE) | UC_HOOK_BIT(TLB_FILL));

    if (!tcg_nb_tbs(s)) {
        return;
    }
    if (!uc->nested_level &&
        (made_again || tcg_code_size(s) > UC_KEPT_CODE_MAX ||
         uc->tb_epoch == UINT32_MAX)) {
        struct hook *hook;
        HOOK_FOREACH_VAR_DECLARE;

        uc_tb_flush(uc);
        /* All surviving code hooks predate the new blocks. */
        HOOK_FOREACH(uc, hook, UC_HOOK_CODE) {
            hook->code_epoch = 0;
        }
        uc->tb_epoch = uc->tb_flush_epoch = uc->tb_state_epoch = 0;
        return;
    }
    note_translator_state(uc);
    if (made_again) {
        /* A callback asks: the block it returns to must stay where it is.
         * Each block made before is dropped when it is looked up. */
        uc->tb_state_epoch = uc_next_epoch(uc);
    }
    cpu_tb_jmp_cache_clear(uc->cpu);
    uc->tb_flush_epoch = uc_next_epoch(uc);
}

static void invalidate_phys_range(struct uc_struct *uc, ram_addr_t start,
                                  ram_addr_t end, uint64_t exit_pc);

/* The RAM address of the code at a virtual address, for an invalidation
 * between runs. The guest must not see that lookup: a walk of its page
 * tables would leave the fault address and the fault's state behind when
 * the page is not there for the CPU's current mode, and an accessed bit
 * when it is. So a TLB entry answers if there is one, and otherwise the
 * CPU's translation for debuggers, which changes nothing and fills
 * nothing. False where there is no RAM, or no translation. */
static bool quiet_code_addr(struct uc_struct *uc, target_ulong addr,
                            tb_page_addr_t *ram_addr)
{
    CPUState *cpu = uc->cpu;
    CPUArchState *env = cpu->env_ptr;
    uintptr_t mmu_idx = cpu_mmu_index(env, true);
    uintptr_t index = tlb_index(env, mmu_idx, addr);
    CPUTLBEntry *entry = tlb_entry(env, mmu_idx, addr);
    MemTxAttrs attrs;
    MemoryRegion *mr;
    hwaddr phys, xlat, len = 1;

    if (tlb_hit(uc, entry->addr_code, addr)) {
        if (entry->addr_code & TLB_MMIO) {
            return false;
        }
        *ram_addr = env_tlb(env)->d[mmu_idx].iotlb[index].addr + addr;
        return true;
    }
    phys = cpu_get_phys_page_attrs_debug(cpu, addr & TARGET_PAGE_MASK, &attrs);
    if (phys == -1) {
        return false;
    }
    phys += addr & ~TARGET_PAGE_MASK;
    mr = address_space_translate(
        cpu_get_address_space(cpu, cpu_asidx_from_attrs(cpu, attrs)), phys,
        &xlat, &len, false, attrs);
    if (!memory_region_is_ram(mr)) {
        return false;
    }
    *ram_addr = memory_region_get_ram_addr(mr) + xlat;
    return true;
}

static void invalidate_virtual_range(struct uc_struct *uc, uint64_t start_addr,
                                     size_t len, uint64_t exit_pc)
{
    tb_page_addr_t start, end;
    uint64_t invalid_addr = uc->invalid_addr;
    int invalid_error = uc->invalid_error;

    if (uc->cpu->cc->tlb_fill == uc->cpu->cc->tlb_fill_cpu &&
        (uc->cpu->cc->get_phys_page_attrs_debug ||
         uc->cpu->cc->get_phys_page_debug)) {
        /* The CPU's own translation, where it has one for debuggers. */
        if (!quiet_code_addr(uc, start_addr, &start)) {
            return;
        }
        start &= (target_ulong)(-1);
    } else {
        const uint8_t insn_state = uc->cpu->uc_insn_state;

        /* The caller's own TLB decides, and may refuse. What its hook asks
         * for is for the run, and waits. */
        uc->nested_level++;
        uc->cpu->uc_insn_state = UC_INSN_COMPLETES;
        if (sigsetjmp(uc->jmp_bufs[uc->nested_level - 1], 0) != 0) {
            // We a get cpu fault in get_page_addr_code, ignore it.
            uc->invalid_addr = invalid_addr;
            uc->invalid_error = invalid_error;
            uc->nested_level--;
            uc->cpu->uc_insn_state = insn_state;
            cpu_publish_run(uc->cpu);
            return;
        }

        // GPA to ram addr
        // https://raw.githubusercontent.com/android/platform_external_qemu/master/docs/QEMU-MEMORY-MANAGEMENT.TXT
        // start_addr : GPA
        // start (returned): ram addr
        // (GPA -> HVA via memory_region_get_ram_addr(mr) + GPA + block->host,
        // GVA -> GPA via tlb & softmmu
        // HVA -> HPA via host mmu)
        start = get_page_addr_code(uc->cpu->env_ptr, start_addr) & (target_ulong)(-1);

        uc->cpu->uc_insn_state = insn_state;
        uc->nested_level--;
        /* A run in a callback of that level left the end of the level. */
        cpu_publish_run(uc->cpu);

        if (start == -1) {
            uc->invalid_addr = invalid_addr;
            uc->invalid_error = invalid_error;
            return;
        }
    }

    // For 32bit target.
    end = (start + len) & (target_ulong)(-1);

    // We get a wrap?
    if (start > end) {
        return;
    }

    invalidate_phys_range(uc, start, end, exit_pc);
}

static void uc_invalidate_tb(struct uc_struct *uc, uint64_t start, size_t len)
{
    invalidate_virtual_range(uc, start, len, 0);
}

struct trace_change {
    TCGContext *tcg;
    const struct hook *hook;
};

/* Whether HOOK is told of new blocks and of nothing else that is in the code
 * of a block. Only those that go on behind a branch are in its way: they have
 * others in them, which it would never hear of. */
static inline bool new_blocks_only(const struct hook *hook)
{
    return (hook->type & UC_HOOK_EDGE_GENERATED) &&
           !(hook->type & (UC_HOOK_CODE | UC_HOOK_BLOCK | UC_HOOK_BLOCK_ICOUNT |
                           UC_HOOK_TCG_OPCODE));
}

/* Invalidation unlinks chains and removes the TB from the page and jump
 * tables. The host-PC tree itself stays intact until a flush. */
static gboolean invalidate_trace_tb(gpointer key, gpointer value, gpointer data)
{
    struct trace_change *change = data;
    const struct hook *hook = change->hook;
    TranslationBlock *tb = value;
    (void)key;

    if (tb_cflags(tb) & (CF_INVALID | CF_NOCACHE)) {
        return false;
    }
    if (new_blocks_only(hook) && !tb->nb_side_exits) {
        return false;
    }
    /* A code observer may start inside the TB. Subtract in guest width
     * so the final byte of an interval cannot overflow the comparison. */
    target_ulong first = tb->pc - tb_code_before(tb);
    if (hook->begin > hook->end ||
        (tb->pc >= hook->begin && tb->pc <= hook->end) ||
        ((tb->nb_side_exits ||
          (hook->type & (UC_HOOK_CODE | UC_HOOK_TCG_OPCODE))) &&
         (tb_covers_code(tb, hook->begin) ||
          (first >= hook->begin && first <= hook->end)))) {
        tb_phys_invalidate(change->tcg, tb, -1);
    }
    return false;
}

/* Check cached guest intervals only when trace hooks change. No guest
 * address translation, page fault or per-hook region allocation is needed. */
static void uc_invalidate_trace(struct uc_struct *uc, const struct hook *hook)
{
    struct trace_change change = { uc->tcg_ctx, hook };
    if (!tcg_nb_tbs(change.tcg)) {
        return;
    }
    if (!uc->nested_level && hook->begin > hook->end &&
        !new_blocks_only(hook)) {
        uc_tb_flush(uc);
        return;
    }
    mmap_lock();
    tcg_tb_foreach(change.tcg, invalidate_trace_tb, &change);
    mmap_unlock();
}

/* Where a run ends at EXIT_PC and another does not: drops the blocks that
 * halt there and those that pass it. They have the byte in front of it, but
 * for one: the halt of a run that jumps to the first byte of a page is a
 * block without bytes, and nothing in front of it is on its page. */
static void uc_invalidate_exit(struct uc_struct *uc, uint64_t exit_pc)
{
    if (exit_pc) {
        invalidate_virtual_range(uc, exit_pc - 1, 1, exit_pc);
    }
    if (uc->tcg_ctx->halt_at_page_start && !(exit_pc & ~TARGET_PAGE_MASK)) {
        invalidate_virtual_range(uc, exit_pc, 0, exit_pc);
    }
}

/* A cached block that a request may return, or NULL. */
static TranslationBlock *requested_tb(struct uc_struct *uc,
                                      TranslationBlock *tb)
{
    if (tb && tb->nb_side_exits) {
        /* The size that is asked for ends at the first branch. */
        tb_phys_invalidate(uc->tcg_ctx, tb, -1);
        return NULL;
    }
#ifdef UC_X86_BAKED_EXIT_CHECK
    if (tb && (tb_cflags(tb) & CF_UC_EXIT)) {
        /* It has the halt of some run in it, and no run is under way. */
        tb_phys_invalidate(uc->tcg_ctx, tb, -1);
        return NULL;
    }
#endif
    return tb;
}

/* Finds or makes the block at PC for a request, as a level of its own: code
 * that cannot be fetched leaves by cpu_loop_exit, and a hook that a fetch
 * calls can start a run. A request that fails leaves neither a block nor a
 * trace in the guest. QEMU_NOINLINE keeps sigsetjmp out of the caller. */
static QEMU_NOINLINE uc_err make_requested_tb(struct uc_struct *uc,
                                              target_ulong pc,
                                              target_ulong cs_base,
                                              uint32_t flags, uint32_t cflags,
                                              TranslationBlock **made)
{
    CPUState *cpu = uc->cpu;
    struct uc_requested_fill *const around = uc->requested_fill;
    const int32_t exception_index = cpu->exception_index;
    const int can_do_io = cpu->can_do_io;
    const bool stopped = cpu->stopped;
    const bool exit_request = cpu->exit_request;
    const sig_atomic_t tcg_exit_req = cpu->tcg_exit_req;
    const uint16_t icount_high = cpu->icount_decr_ptr->u16.high;
    const int invalid_error = uc->invalid_error;
    const int size_recur_mem = uc->size_recur_mem;
    const uint8_t insn_state = cpu->uc_insn_state;
    const uint16_t level = uc->nested_level;
    struct uc_requested_fill request = {level + 1, NULL};
    TCGContext *translation;
    uc_err err = UC_ERR_OK;

    if (level >= UC_MAX_NESTED_LEVEL) {
        return UC_ERR_RESOURCE;
    }
    translation = level ? tcg_suspend(uc->tcg_ctx) : NULL;
    uc->requested_fill = &request;
    /* Outside a run no address is an exit. The one in front of the block is
     * not in it. */
    uc->exits[level] = level ? uc->exits[level - 1] : (uint64_t)pc - 1;
    uc->nested_level = level + 1;
    uc->invalid_error = UC_ERR_OK;
    uc->size_recur_mem = 0;
    cpu->stopped = false;
    /* What a hook asks for is for the run around the request, and waits. */
    cpu->uc_insn_state = UC_INSN_COMPLETES;

    if (sigsetjmp(uc->jmp_bufs[level], 0) == 0) {
        TranslationBlock *tb = requested_tb(
            uc, tb_htable_lookup(cpu, pc, cs_base, flags, cflags));

        if (!tb) {
            mmap_lock();
            tb = tb_gen_code(cpu, pc, cs_base, flags, cflags, true);
            mmap_unlock();
        }
        *made = tb;
        /* The buffer has no room for it. */
        err = tb ? UC_ERR_OK : UC_ERR_NOMEM;
    } else if (uc->invalid_error) {
        err = uc->invalid_error;
    } else {
        /* The guest's own translation refused, which its fault registers
         * tell the guest. */
        err = UC_ERR_EXCEPTION;
        if (request.env) {
            memcpy(cpu->env_ptr, request.env, UC_REQUEST_ENV_SIZE);
        }
    }

    g_free(request.env);
    uc->requested_fill = around;
    uc->nested_level = level;
    uc->invalid_error = invalid_error;
    uc->size_recur_mem = size_recur_mem;
    cpu->uc_insn_state = insn_state;
    cpu->stopped = stopped;
    cpu->can_do_io = can_do_io;
    cpu->exception_index = exception_index;
    cpu->exit_request = exit_request;
    cpu->tcg_exit_req = tcg_exit_req;
    cpu->icount_decr_ptr->u16.high = icount_high;
    /* A hook of the fetch, or a timer, may have asked the run around the
     * request for something. */
    smp_mb();
    if (level && uc_requests(uc)) {
        cpu_exit(cpu);
    }
    /* A hook that a fetch called can have started a run. */
    cpu_publish_run(cpu);
    tcg_resume(uc->tcg_ctx, translation);
    return err;
}

/* Whether a lookup of the code at PC finds its page without a fault or a
 * hook. */
static bool code_page_known(CPUArchState *env, target_ulong pc,
                            target_ulong cs_base)
{
    const uintptr_t mmu_idx = cpu_mmu_index(env, true);

#if defined(TARGET_I386)
    if (x86_code_ends(pc, cs_base)) {
        return false;
    }
#endif
    return tlb_hit(env->uc, tlb_entry(env, mmu_idx, pc)->addr_code, pc);
}

/* What the block at ADDR is looked up by where a run begins with it: nothing
 * of the place that the CPU is at, a branch, an IT block or the target of
 * an EXECUTE, is pending there. An address with bit 0 set asks for Thumb,
 * microMIPS or MIPS16 code, as for a run, and any other one for the instruction
 * set that the CPU is in. */
static void requested_tb_state(CPUArchState *env, uint64_t addr,
                               target_ulong *pc, target_ulong *cs_base,
                               uint32_t *flags)
{
    uint64_t state[UC_BLOCK_STATE_WORDS] = {0};
#if defined(TARGET_S390X)
    const uint64_t ex_value = env->ex_value;

    env->ex_value = 0;
#endif

    uc_block_state(env, state, false);
#if defined(TARGET_ARM)
    env->condexec_bits = 0;
    if (!is_a64(env) && (addr & 1)) {
        env->thumb = true;
        addr--;
    }
#elif defined(TARGET_MIPS)
    env->hflags &= ~MIPS_HFLAG_BMASK;
    if (addr & 1) {
        env->hflags |= MIPS_HFLAG_M16;
        addr--;
    }
#elif defined(TARGET_SPARC)
    env->npc = addr + 4;
#endif
    cpu_get_tb_cpu_state(env, pc, cs_base, flags);
    *pc = addr;
    uc_block_state(env, state, true);
#if defined(TARGET_S390X)
    env->ex_value = ex_value;
#endif
}

static uc_err uc_gen_tb(struct uc_struct *uc, uint64_t addr, uc_tb *out_tb)
{
    TranslationBlock *tb;

    /* Outside a run no address is an exit: neither return a block that
     * stops at the last run's exit nor keep one that runs through it. */
    uc_drop_kept_exit(uc);
    target_ulong cs_base, pc;
    CPUState *cpu = uc->cpu;
    CPUArchState *env = (CPUArchState *)cpu->env_ptr;
    uint32_t flags;
    uint32_t hash;
    uint32_t cflags = cpu->cflags_next_tb;

    if (cflags == -1) {
        cflags = curr_cflags();
    }

    requested_tb_state(env, addr, &pc, &cs_base, &flags);

    cpu_tb_jmp_cache_ready(cpu);
    hash = tb_jmp_cache_hash_func(env->uc, pc);
    tb = cpu->tb_jmp_cache[hash];

    cflags &= ~CF_CLUSTER_MASK;
    cflags |= CF_UC_CLUSTER;

    if (unlikely(!(tb &&
                   tb->pc == pc &&
                   tb->cs_base == cs_base &&
                   tb->flags == flags &&
                   tb->trace_vcpu_dstate == *cpu->trace_dstate &&
                   (tb_cflags(tb) & (CF_HASH_MASK | CF_INVALID)) == cflags))) {

        tb = code_page_known(env, pc, cs_base)
                 ? tb_htable_lookup(cpu, pc, cs_base, flags, cflags)
                 : NULL;
        cpu_tb_jmp_cache_set(cpu, hash, tb);
    }
    tb = requested_tb(uc, tb);
    if (tb == NULL) {
        const uc_err err =
            make_requested_tb(uc, pc, cs_base, flags, cflags, &tb);

        if (err != UC_ERR_OK) {
            return err;
        }
        /* We add the TB in the virtual pc hash table for the fast lookup */
        cpu_tb_jmp_cache_set(cpu, hash, tb);
    }

    if (out_tb != NULL) {
        UC_TB_COPY(out_tb, tb);
    }

    return UC_ERR_OK;
}

/* Must be called before using the QEMU cpus. 'tb_size' is the size
   (in bytes) allocated to the translation buffer. Zero means default
   size. */
void tcg_exec_init(struct uc_struct *uc, uint32_t tb_size)
{
    /* remove tcg object. init here. */
    /* tcg class init: tcg-all.c:tcg_accel_class_init(), skip all. */
    /* tcg object init: tcg-all.c:tcg_accel_instance_init(), skip all. */
    /* tcg init: tcg-all.c: tcg_init(), skip all. */
    /* run tcg_exec_init() here. */
    uc->tcg_ctx = g_malloc(sizeof(TCGContext));
    tcg_context_init(uc->tcg_ctx);
    uc->tcg_ctx->uc = uc;
    page_init(uc);
    tb_htable_init(uc);
    /* Freeze the effective size now, independently of later control
     * writes. Only an ordinary POSIX mapping can be deferred without
     * changing platform setup or adjusting the size during allocation. */
    uc->tcg_ctx->code_gen_buffer_size = size_code_gen_buffer(tb_size);
#if !defined(TARGET_I386) || defined(_WIN32) || defined(__mips__) || \
    defined(USE_STATIC_CODE_GEN_BUFFER) || defined(USE_MAP_JIT)
    if (!code_gen_alloc(uc->tcg_ctx)) {
        fprintf(stderr, "Could not allocate dynamic translator buffer\n");
        exit(1);
    }
#endif
    uc->tcg_buffer_size = uc->tcg_ctx->code_gen_buffer_size;
#ifndef TARGET_I386
    tb_exec_unlock(uc);
    tcg_prologue_init(uc->tcg_ctx);
    tb_exec_lock(uc);
#endif
    /* cpu_interrupt_handler is not used in uc1 */
    /* Invalidate / Cache TBs */
    uc->uc_invalidate_tb = uc_invalidate_tb;
    uc->invalidate_trace = uc_invalidate_trace;
    uc->invalidate_exit = uc_invalidate_exit;
    uc->uc_gen_tb = uc_gen_tb;
    uc->tb_flush = uc_tb_flush;
    uc->tb_recheck = uc_tb_recheck;

    /* Inline hooks optimization */
    uc->add_inline_hook = uc_add_inline_hook;
    uc->del_inline_hook = uc_del_inline_hook;
}

/* call with @p->lock held */
static inline void invalidate_page_bitmap(PageDesc *p)
{
    assert_page_locked(p);

    if (p->code_bitmap) {
        g_free(p->code_bitmap);
        p->code_bitmap = NULL;
    }
    p->code_write_count = 0;
}

/* At final release there are no more lookups. Only the SMC bitmaps
 * have separate ownership within a leaf. Free them as we walk the
 * radix tree, without first clearing every descriptor for reuse. */
static void tb_free_pages(void *node, int level)
{
    int i;

    if (level == 0) {
        PageDesc *pages = node;
        for (i = 0; i < V_L2_SIZE; ++i) {
            if (pages[i].code_bitmap) {
                g_free(pages[i].code_bitmap);
            }
        }
    } else {
        void **children = node;
        for (i = 0; i < V_L2_SIZE; ++i) {
            if (children[i]) {
                tb_free_pages(children[i], level - 1);
            }
        }
    }
    g_free(node);
}

void tb_cleanup(struct uc_struct *uc)
{
    int i;

    uc->code_page_desc = NULL;
    if (!uc->l1_map) {
        return;
    }
    for (i = 0; i < uc->v_l1_size; ++i) {
        if (uc->l1_map[i]) {
            tb_free_pages(uc->l1_map[i], uc->v_l2_levels);
            uc->l1_map[i] = NULL;
        }
    }
}

/* Set to NULL all the 'first_tb' fields in all PageDescs. */
static void page_flush_tb_1(struct uc_struct *uc, int level, void **lp)
{
    int i;

    if (*lp == NULL) {
        return;
    }
    if (level == 0) {
        PageDesc *pd = *lp;

        for (i = 0; i < V_L2_SIZE; ++i) {
            page_lock(&pd[i]);
            pd[i].first_tb = (uintptr_t)NULL;
            invalidate_page_bitmap(pd + i);
            page_unlock(&pd[i]);
        }
    } else {
        void **pp = *lp;

        for (i = 0; i < V_L2_SIZE; ++i) {
            page_flush_tb_1(uc, level - 1, pp + i);
        }
    }
}

static void page_flush_tb(struct uc_struct *uc)
{
    int i, l1_sz = uc->v_l1_size;

    if (!uc->l1_map) {
        return;
    }

    for (i = 0; i < l1_sz; i++) {
        page_flush_tb_1(uc, uc->v_l2_levels, uc->l1_map + i);
    }
}

#if 0
static gboolean tb_host_size_iter(gpointer key, gpointer value, gpointer data)
{
    const TranslationBlock *tb = value;
    size_t *size = data;

    *size += tb->tc.size;
    return false;
}
#endif

/* flush all the translation blocks */
static void do_tb_flush(CPUState *cpu, run_on_cpu_data tb_flush_count)
{
    mmap_lock();
    /* If it is already been done on request of another CPU,
     * just retry.
     */
    if (cpu->uc->tcg_ctx->tb_ctx.tb_flush_count != tb_flush_count.host_int) {
        goto done;
    }

#if 0
    if (DEBUG_TB_FLUSH_GATE) {
        size_t nb_tbs = tcg_nb_tbs(cpu->uc->tcg_ctx);
        size_t host_size = 0;

        tcg_tb_foreach(cpu->uc->tcg_ctx, tb_host_size_iter, &host_size);
        //printf("qemu: flush code_size=%zu nb_tbs=%zu avg_tb_size=%zu\n",
        //       tcg_code_size(cpu->uc->tcg_ctx), nb_tbs, nb_tbs > 0 ? host_size / nb_tbs : 0);
    }

    CPU_FOREACH(cpu) {
        cpu_tb_jmp_cache_clear(cpu);
    }
#else
    if (cpu->uc->tcg_ctx->code_gen_prologue) {
        cpu_tb_jmp_cache_clear(cpu);
    }
#endif

    qht_reset_size(cpu->uc, &cpu->uc->tcg_ctx->tb_ctx.htable,
                   CODE_GEN_HTABLE_INITIAL);
    page_flush_tb(cpu->uc);

#ifdef TARGET_I386
    cpu->uc->tcg_ctx->x86_page_targets = NULL;
#endif
#ifdef TARGET_HAS_PRECISE_SMC
    cpu->uc->tcg_ctx->dropped = NULL;
    cpu->uc->tcg_ctx->dropped_go = false;
#endif
    tcg_region_reset_all(cpu->uc->tcg_ctx);
    cpu->uc->tb_copies_used = 0;
    /* No block survives to be given back. */
    cpu->uc->tcg_ctx->uc_pending_tb = NULL;
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    /* The places can be given out anew. The MMU modes keep their banks. */
    if (cpu->uc->tcg_ctx->place_use) {
        struct TLBPlaceUse *use = cpu->uc->tcg_ctx->place_use;
        const unsigned banks = use->banks;

        g_free(use->mark);
        memset(use, 0, sizeof(*use));
        use->banks = banks;
    }
#endif
    /* XXX: flush processor icache at this point if cache flush is
       expensive */
    cpu->uc->tcg_ctx->tb_ctx.tb_flush_count = cpu->uc->tcg_ctx->tb_ctx.tb_flush_count + 1;

done:
    mmap_unlock();
}

void tb_flush(CPUState *cpu)
{
    unsigned tb_flush_count = cpu->uc->tcg_ctx->tb_ctx.tb_flush_count;
    do_tb_flush(cpu, RUN_ON_CPU_HOST_INT(tb_flush_count));
}

/* Whether the current run may translate another block. A run in a callback
 * can take back only the space it filled itself: each run leaves the next
 * level a part of the buffer, a quarter at the outermost. */
static bool code_space_left(const struct uc_struct *uc)
{
    const TCGContext *s = uc->tcg_ctx;
    const size_t left =
        (char *)s->code_gen_highwater - (char *)s->code_gen_ptr;
    const int level = MIN(MAX(uc->nested_level, 1), 24);

    return left > s->code_gen_buffer_size >> (level + 1);
}

struct blocks_behind {
    void *mark;
    TranslationBlock **blocks;
    size_t count;
    size_t copies; /* where the guest bytes of the other blocks end */
};

static gboolean collect_block_behind(gpointer key, gpointer value,
                                     gpointer data)
{
    struct blocks_behind *behind = data;
    TranslationBlock *tb = value;

    if (value >= behind->mark) {
        behind->blocks[behind->count++] = tb;
    } else if (tb->code_copy) {
        const size_t end =
            tb->code_copy - 1 + tb_code_before(tb) + tb_code_span(tb);

        behind->copies = MAX(behind->copies, end);
    }
    return false;
}

/* tb_flush for a run that a callback started. The runs around it go on in
 * their blocks when the callbacks return. Those blocks lie in front of
 * uc->nested_code: the ones behind it, which were made since this run
 * began, are dropped and their space is taken back. Returns false if there
 * are none. */
static bool tb_flush_nested(struct uc_struct *uc)
{
    TCGContext *s = uc->tcg_ctx;
    struct blocks_behind behind = {uc->nested_code};

    if (!behind.mark) {
        /* No code had been translated when this run began. */
        tb_flush(uc->cpu);
        return true;
    }
    behind.blocks = g_new(TranslationBlock *, tcg_nb_tbs(s) + 1);
    tcg_tb_foreach(s, collect_block_behind, &behind);
    for (size_t i = 0; i < behind.count; ++i) {
        TranslationBlock *tb = behind.blocks[i];

        if (!(tb_cflags(tb) & CF_INVALID)) {
            tb_phys_invalidate(s, tb, -1);
        }
        tcg_tb_remove(s, tb);
    }
#ifdef TARGET_HAS_PRECISE_SMC
    tb_forget_dropped(uc, NULL);
#endif
    g_free(behind.blocks);
    cpu_tb_jmp_cache_clear(uc->cpu);
    tcg_code_reset_to(s, behind.mark);
    uc->tb_copies_used = behind.copies;
    return behind.count != 0;
}

/*
 * user-mode: call with mmap_lock held
 * !user-mode: call with @pd->lock held
 */
static inline void tb_page_remove(PageDesc *pd, TranslationBlock *tb)
{
    TranslationBlock *tb1;
    uintptr_t *pprev;
    unsigned int n1;

    assert_page_locked(pd);
    pprev = &pd->first_tb;
    PAGE_FOR_EACH_TB(pd, tb1, n1) {
        if (tb1 == tb) {
            *pprev = tb1->page_next[n1];
            return;
        }
        pprev = &tb1->page_next[n1];
    }
    g_assert_not_reached();
}

/* remove @orig from its @n_orig-th jump list */
static inline void tb_remove_from_jmp_list(TranslationBlock *orig, int n_orig)
{
    uintptr_t ptr, ptr_locked;
    TranslationBlock *dest;
    TranslationBlock *tb;
    uintptr_t *pprev;
    int n;

    /* mark the LSB of jmp_dest so that no further jumps can be inserted */
    ptr = atomic_or_fetch(tb_jmp_dest(orig, n_orig), 1);
    dest = (TranslationBlock *)(ptr & ~1);
    if (dest == NULL) {
        return;
    }

    ptr_locked = *tb_jmp_dest(orig, n_orig);
    if (ptr_locked != ptr) {
        /*
         * The only possibility is that the jump was unlinked via
         * tb_jump_unlink(dest). Seeing here another destination would be a bug,
         * because we set the LSB above.
         */
        g_assert(ptr_locked == 1 && dest->cflags & CF_INVALID);
        return;
    }
    /*
     * We first acquired the lock, and since the destination pointer matches,
     * we know for sure that @orig is in the jmp list.
     */
    pprev = &dest->jmp_list_head;
    TB_FOR_EACH_JMP(dest, tb, n) {
        if (tb == orig && n == n_orig) {
            *pprev = *tb_jmp_list_next(tb, n);
            /* no need to set orig's jmp_dest; setting the LSB was enough */
            return;
        }
        pprev = tb_jmp_list_next(tb, n);
    }
    g_assert_not_reached();
}

/* reset the jump entry 'n' of a TB so that it is not chained to
   another TB */
static inline void tb_reset_jump(TranslationBlock *tb, int n)
{
    const uint32_t offset =
        n < TB_EXIT_SIDE ? tb->jmp_reset_offset[n]
                         : tb->side_exits[n - TB_EXIT_SIDE].jmp_reset_offset;
    uintptr_t addr = (uintptr_t)((char *)tb->tc.ptr + offset);
    tb_set_jmp_target(tb, n, addr);
}

/* The jump N out of TB leads to a lookup of the next block again. */
static inline void tb_unlink_exit(TranslationBlock *tb, int n)
{
    tb_reset_jump(tb, n);
#ifdef TARGET_I386
    if (!n) {
        tb->x86_dispatch_ready = false;
    }
#endif
}

/* remove any jumps to the TB */
static inline void tb_jmp_unlink(TranslationBlock *dest)
{
    TranslationBlock *tb;
    int n;

    TB_FOR_EACH_JMP(dest, tb, n) {
        tb_unlink_exit(tb, n);
        atomic_and(tb_jmp_dest(tb, n), (uintptr_t)NULL | 1);
        /* No need to clear the list entry; setting the dest ptr is enough */
    }
    dest->jmp_list_head = (uintptr_t)NULL;
}

#ifdef TARGET_HAS_PRECISE_SMC
static void tb_page_add(struct uc_struct *uc, PageDesc *p, TranslationBlock *tb,
                        unsigned int n, tb_page_addr_t page_addr);

/* Makes TB a block of the copy at TO of the pages it has been made from, those
 * of them that lie between START and END. */
static void tb_move_pages(struct uc_struct *uc, TranslationBlock *tb,
                          tb_page_addr_t start, tb_page_addr_t end,
                          tb_page_addr_t to)
{
    struct qht *table = &uc->tcg_ctx->tb_ctx.htable;
    const bool hashed = !(tb_cflags(tb) & (CF_NOCACHE | CF_INVALID));
    bool moves[2];
    unsigned n;

    if ((tb_cflags(tb) & CF_INVALID) && (tb_cflags(tb) & CF_NOCACHE)) {
        return;
    }
    for (n = 0; n < 2; n++) {
        moves[n] = tb->page_addr[n] >= start && tb->page_addr[n] < end;
    }
    if (moves[0] && hashed) {
        qht_remove(table, tb, tb->hash);
    }
    /* Both can be the same page. */
    for (n = 0; n < 2; n++) {
        if (moves[n]) {
            PageDesc *p = page_find(uc, tb->page_addr[n] >> TARGET_PAGE_BITS);

            tb_page_remove(p, tb);
            invalidate_page_bitmap(p);
        }
    }
    for (n = 0; n < 2; n++) {
        if (moves[n]) {
            const tb_page_addr_t page = tb->page_addr[n] - start + to;

            tb_page_add(uc, page_find_alloc(uc, page >> TARGET_PAGE_BITS, 1),
                        tb, n, page);
        }
    }
    if (moves[0] && hashed) {
        void *existing = NULL;

        tb->hash = tb_hash_func(
            tb->page_addr[0] + (tb->pc & ~TARGET_PAGE_MASK), tb->pc, tb->flags,
            tb_cflags(tb) & CF_HASH_MASK, tb->trace_vcpu_dstate);
        qht_insert(uc, table, tb, tb->hash, &existing);
    }
}
#endif

/* The blocks stay, since they are right again when a restore brings the pages
 * back. The TLB flush of the copy has cleared the jump cache. */
void tb_unlink_pages(struct uc_struct *uc, tb_page_addr_t start,
                     tb_page_addr_t end, tb_page_addr_t to, uintptr_t retaddr)
{
    const bool locked = tb_exec_is_locked(uc);
    tb_page_addr_t page;
#ifdef TARGET_HAS_PRECISE_SMC
    /* But a block that runs, or waits for a callback, goes on on the copy. What
     * is written there, now or by a later store of its own, can be the rest of
     * it. Nobody knows which ones wait: then all of the page go over. */
    TranslationBlock *running =
        retaddr ? tcg_tb_lookup(uc->tcg_ctx, retaddr) : NULL;
    const bool waits = uc->nested_level > (retaddr || uc->interpreting);
#endif

    tb_exec_unlock(uc);
    for (page = start; page < end; page += TARGET_PAGE_SIZE) {
        const PageDesc *p = page_find(uc, page >> TARGET_PAGE_BITS);
        TranslationBlock *tb;
        int n;

        if (!p) {
            continue;
        }
        PAGE_FOR_EACH_TB(p, tb, n) {
            tb_jmp_unlink(tb);
        }
#ifdef TARGET_HAS_PRECISE_SMC
        while (waits && p->first_tb) {
            tb = (TranslationBlock *)(p->first_tb & ~(uintptr_t)1);
            tb_move_pages(uc, tb, start, end, to);
        }
#endif
    }
#ifdef TARGET_HAS_PRECISE_SMC
    if (running) {
        tb_move_pages(uc, running, start, end, to);
    }
#endif
    tb_exec_change(uc, locked);
}

#ifdef TARGET_I386
/* Only destinations of cross-page patches need a visit. An individually
 * invalidated destination has no incoming edges but its storage remains
 * valid until do_tb_flush discards the list and resets the code region. */
void x86_unlink_pages(CPUState *cpu)
{
    TCGContext *s = cpu->uc->tcg_ctx;
    TranslationBlock *dest = s->x86_page_targets;
    bool locked;

    if (!dest) {
        return;
    }
    locked = tb_exec_is_locked(cpu->uc);
    tb_exec_unlock(cpu->uc);
    s->x86_page_targets = NULL;
    do {
        tb_jmp_unlink(dest);
        dest->x86_page_target = false;
        dest = dest->x86_page_next;
    } while (dest);
    tb_exec_change(cpu->uc, locked);
}
#endif

/* Takes TB off the lists of the blocks that its pages have. */
static void tb_leave_pages(struct uc_struct *uc, TranslationBlock *tb)
{
    for (int n = 0; n < 2 && tb->page_addr[n] != -1; n++) {
        PageDesc *p = page_find(uc, tb->page_addr[n] >> TARGET_PAGE_BITS);

        tb_page_remove(p, tb);
        invalidate_page_bitmap(p);
    }
}

/*
 * In user-mode, call with mmap_lock held.
 * In !user-mode, if @rm_from_page_list is set, call with the TB's pages'
 * locks held.
 */
static void do_tb_phys_invalidate(TCGContext *tcg_ctx, TranslationBlock *tb, bool rm_from_page_list)
{
    CPUState *cpu = tcg_ctx->uc->cpu;
    struct uc_struct *uc = tcg_ctx->uc;
    uint32_t h;
    tb_page_addr_t phys_pc;
    bool code_gen_locked;
#ifdef TARGET_HAS_PRECISE_SMC
    /* A block of one instruction has nothing behind its store. */
    const bool may_run = rm_from_page_list && uc->nested_level &&
                         !(tb_cflags(tb) & CF_NOCACHE);
#else
    const bool may_run = false;
#endif

    assert_memory_lock();
    code_gen_locked = tb_exec_is_locked(uc);
    tb_exec_unlock(uc);

    /* make sure no further incoming jumps will be chained to this TB */
    tb->cflags = tb->cflags | CF_INVALID;

    /* remove the TB from the hash list */
    phys_pc = tb->page_addr[0] + (tb->pc & ~TARGET_PAGE_MASK);
    h = tb_hash_func(phys_pc, tb->pc, tb->flags, tb_cflags(tb) & CF_HASH_MASK,
                     tb->trace_vcpu_dstate);
    if (!(tb->cflags & CF_NOCACHE) &&
        !qht_remove(&tcg_ctx->tb_ctx.htable, tb, h)) {
        tb_exec_change(uc, code_gen_locked);
        return;
    }

    /* remove the TB from the page list */
    if (rm_from_page_list && !may_run) {
        tb_leave_pages(uc, tb);
    }

    /* remove the TB from the hash list */
    h = tb_jmp_cache_hash_func(uc, tb->pc);
    if (cpu->tb_jmp_cache[h] == tb) {
        cpu->tb_jmp_cache[h] = NULL;
    }

    /* suppress this TB from the jump lists of its exits */
    for (unsigned n = 0; n < TB_EXIT_SIDE + tb->nb_side_exits; n++) {
        /* TB can be the block that runs, and a callback has dropped it, or
         * the engine for reasons of its own. Then it goes on to its end, and
         * the block behind it can be dropped as well before that, or even
         * lose its place in the buffer. Nobody would tell TB. */
        if (uc->nested_level && (*tb_jmp_dest(tb, n) & ~(uintptr_t)1)) {
            tb_unlink_exit(tb, n);
        }
        tb_remove_from_jmp_list(tb, n);
    }
#ifdef TCG_TARGET_KEEPS_REGISTERS
    /* Without exits in its middle such a block would end at its next branch:
     * there it is left. */
    for (unsigned n = 0; uc->nested_level && n < tb->nb_side_exits; n++) {
        if (tb->side_exits[n].next_offset) {
            tb_target_leave_at((uintptr_t)tb->tc.ptr +
                               tb->side_exits[n].next_offset);
        }
    }
#endif

    /* suppress any remaining jumps to this TB */
    tb_jmp_unlink(tb);

    tcg_ctx->tb_phys_invalidate_count = tcg_ctx->tb_phys_invalidate_count + 1;

    if (may_run) {
        /* If TB goes on, it may write over its own next instructions: that
         * is found by the lists of its pages. */
        tb->jmp_list_next[0] = (uintptr_t)tcg_ctx->dropped;
        tcg_ctx->dropped = tb;
        tcg_ctx->dropped_go = true;
        uc->code_page_desc = NULL;
    }
    tb_exec_change(uc, code_gen_locked);
}

static void tb_phys_invalidate__locked(TCGContext *tcg_ctx, TranslationBlock *tb)
{
    do_tb_phys_invalidate(tcg_ctx, tb, true);
}

#ifdef TARGET_HAS_PRECISE_SMC
/* Takes the dropped blocks that no run can be in off the lists of their pages.
 * RUNNING is the one that runs, or NULL. The runs around this one may go on
 * with those that are older than it. */
void tb_forget_dropped(struct uc_struct *uc, const TranslationBlock *running)
{
    TCGContext *s = uc->tcg_ctx;
    const void *mark = uc->nested_level > 1 ? uc->nested_code : NULL;
    TranslationBlock *tb = s->dropped, *next;
    const bool locked = tb_exec_is_locked(uc);

    if (!tb) {
        return;
    }
    /* Both the page links and the deferred list links live in the TB.
     * A store helper can get here while generated code is executing. */
    tb_exec_unlock(uc);
    s->dropped = NULL;
    s->dropped_go = false;
    for (; tb; tb = next) {
        next = (TranslationBlock *)tb->jmp_list_next[0];
        if (tb != running && (const void *)tb >= mark) {
            tb_leave_pages(uc, tb);
        } else {
            s->dropped_go |= tb == running;
            tb->jmp_list_next[0] = (uintptr_t)s->dropped;
            s->dropped = tb;
        }
    }
    tb_exec_change(uc, locked);
}
#endif

/* invalidate one TB
 *
 * Called with mmap_lock held in user-mode.
 */
void tb_phys_invalidate(TCGContext *tcg_ctx, TranslationBlock *tb, tb_page_addr_t page_addr)
{
    if (page_addr == -1 && tb->page_addr[0] != -1) {
        page_lock_tb(tcg_ctx->uc, tb);
        do_tb_phys_invalidate(tcg_ctx, tb, true);
        page_unlock_tb(tcg_ctx->uc, tb);
    } else {
        do_tb_phys_invalidate(tcg_ctx, tb, false);
    }
}

/* A hook change alone does not change the bytes of the running block. */
static bool tb_bytes_match(struct uc_struct *uc, const TranslationBlock *tb)
{
    const unsigned before = tb_code_before(tb);
    const unsigned len = before + tb_code_span(tb);
    const unsigned offset = (tb->pc & ~TARGET_PAGE_MASK) - before;
    const unsigned first = MIN(len, TARGET_PAGE_SIZE - offset);
    const uint8_t *copy, *page;

    if (!tb->code_copy) {
        return false;
    }
    copy = uc->tb_copies + tb->code_copy - 1;
    page = ram_page_or_null(uc, tb->page_addr[0]);
    if (!page || memcmp(page + offset, copy, first)) {
        return false;
    }
    if (len > first) {
        page = tb->page_addr[1] == -1 ? NULL
                                      : ram_page_or_null(uc, tb->page_addr[1]);
        return page && !memcmp(page, copy + first, len - first);
    }
    return true;
}

/* Reuse also requires the state and hooks the translator saw. */
static bool tb_code_is_current(struct uc_struct *uc,
                               const TranslationBlock *tb)
{
    return tb->made_at >= uc->tb_state_epoch && tb_bytes_match(uc, tb);
}

/* A block that is known to hold the code in memory is linked to such
 * blocks alone: a jump from one to another passes no lookup. The blocks TB
 * leads to are therefore looked at with it, as far as TB_CHECK_MAX of them
 * go, which keeps the links of a routine or a loop; behind that the links
 * are undone, and made again when the jump is taken. */
#define TB_CHECK_MAX 64

bool tb_check_code(struct uc_struct *uc, TranslationBlock *tb)
{
    TranslationBlock *todo[TB_CHECK_MAX + 1];
    unsigned left = TB_CHECK_MAX, n = 0;
    const bool locked = tb_exec_is_locked(uc);
    const bool current = tb_code_is_current(uc, tb);

    tb_exec_unlock(uc);
    if (current) {
        tb->checked_at = uc_block_epoch(uc);
        todo[n++] = tb;
    } else {
        tb_phys_invalidate(uc->tcg_ctx, tb, -1);
    }
    while (n) {
        TranslationBlock *from = todo[--n];

        for (unsigned exit = 0; exit < TB_EXIT_SIDE + from->nb_side_exits;
             ++exit) {
            TranslationBlock *to =
                (TranslationBlock *)(*tb_jmp_dest(from, exit) & ~(uintptr_t)1);

            if (!to || to->checked_at >= uc->tb_flush_epoch) {
                continue;
            }
            if (!left) {
                tb_jmp_unlink(to);
                continue;
            }
            left--;
            if (tb_code_is_current(uc, to)) {
                to->checked_at = uc_block_epoch(uc);
                todo[n++] = to;
            } else {
                tb_phys_invalidate(uc->tcg_ctx, to, -1);
            }
        }
    }
    tb_exec_change(uc, locked);
    return current;
}

/* call with @p->lock held */
static void build_page_bitmap(struct uc_struct *uc, PageDesc *p)
{
    int n, tb_start, tb_end;
    TranslationBlock *tb;

    assert_page_locked(p);
    p->code_bitmap = bitmap_new(TARGET_PAGE_SIZE);

    PAGE_FOR_EACH_TB(p, tb, n) {
        /* NOTE: this is subtle as a TB may span two physical pages */
        if (n == 0) {
            /* NOTE: tb_end may be after the end of the page, but
               it is not a problem */
            tb_start = tb->pc & ~TARGET_PAGE_MASK;
            tb_end = tb_start + tb_code_span(tb);
            tb_start -= tb_code_before(tb);
            if (tb_end > TARGET_PAGE_SIZE) {
                tb_end = TARGET_PAGE_SIZE;
             }
        } else {
            tb_start = 0;
            tb_end = ((tb->pc + tb_code_span(tb)) & ~TARGET_PAGE_MASK);
        }
        qemu_bitmap_set(p->code_bitmap, tb_start, tb_end - tb_start);
    }
}

#ifdef TARGET_I386
/* The bytes around ADDR on its page that a write changes without
 * invalidating a translation: *first is the page offset of the first of
 * them and *end is one past the last. The rule is the one a write is
 * held to in tb_invalidate_phys_page_range__locked. False where ADDR lies
 * in translated code, and where the page holds a block without code,
 * which any write to its page invalidates. */
bool tb_page_code_free_range(struct uc_struct *uc, tb_page_addr_t addr,
                             unsigned *first, unsigned *end)
{
    const unsigned at = addr & ~TARGET_PAGE_MASK;
    PageDesc *p = page_find(uc, addr >> TARGET_PAGE_BITS);
    unsigned lo = 0, hi = TARGET_PAGE_SIZE;
    TranslationBlock *tb;
    int n;

    if (p) {
        PAGE_FOR_EACH_TB(p, tb, n) {
            unsigned tb_start, tb_end;

            if (n == 0) {
                tb_start = tb->pc & ~TARGET_PAGE_MASK;
                tb_end = tb_start + tb_code_span(tb);
                tb_start -= tb_code_before(tb);
            } else {
                tb_start = 0;
                tb_end = (tb->pc + tb_code_span(tb)) & ~TARGET_PAGE_MASK;
            }
            if (tb_start == tb_end) {
                return false;
            }
            if (tb_end <= at) {
                lo = MAX(lo, tb_end);
            } else if (tb_start > at) {
                hi = MIN(hi, tb_start);
            } else {
                return false;
            }
        }
    }
    *first = lo;
    *end = hi;
    return true;
}
#endif

/* add the tb in the target page and protect it if necessary
 *
 * Called with mmap_lock held for user-mode emulation.
 * Called with @p->lock held in !user-mode.
 */
static void tb_page_add(struct uc_struct *uc, PageDesc *p, TranslationBlock *tb,
                        unsigned int n, tb_page_addr_t page_addr)
{
    bool page_already_protected;

    assert_page_locked(p);

    tb->page_addr[n] = page_addr;
    tb->page_next[n] = p->first_tb;
    page_already_protected = p->first_tb != (uintptr_t)NULL;
    p->first_tb = (uintptr_t)tb | n;
    invalidate_page_bitmap(p);

    /* if some code is already present, then the pages are already
       protected. So we handle the case where only the first TB is
       allocated in a physical page */
    if (!page_already_protected) {
        tlb_protect_code(uc, page_addr);
    }
}

/* add a new TB and link it to the physical page tables. phys_page2 is
 * (-1) to indicate that only one page contains the TB.
 *
 * Called with mmap_lock held for user-mode emulation.
 *
 * Returns a pointer @tb, or a pointer to an existing TB that matches @tb.
 * Note that in !user-mode, another thread might have already added a TB
 * for the same block of guest code that @tb corresponds to. In that case,
 * the caller should discard the original @tb, and use instead the returned TB.
 */
static TranslationBlock *
tb_link_page(struct uc_struct *uc, TranslationBlock *tb, tb_page_addr_t phys_pc,
             tb_page_addr_t phys_page2)
{
    PageDesc *p;
    PageDesc *p2 = NULL;

    assert_memory_lock();

    if (phys_pc == -1) {
        /*
         * If the TB is not associated with a physical RAM page then
         * it must be a temporary one-insn TB, and we have nothing to do
         * except fill in the page_addr[] fields.
         */
        assert(tb->cflags & CF_NOCACHE);
        tb->page_addr[0] = tb->page_addr[1] = -1;
        return tb;
    }

    /*
     * Add the TB to the page list, acquiring first the pages's locks.
     * We keep the locks held until after inserting the TB in the hash table,
     * so that if the insertion fails we know for sure that the TBs are still
     * in the page descriptors.
     * Note that inserting into the hash table first isn't an option, since
     * we can only insert TBs that are fully initialized.
     */
    page_lock_pair(uc, &p, phys_pc, &p2, phys_page2, 1);
    tb_page_add(uc, p, tb, 0, phys_pc & TARGET_PAGE_MASK);
    if (p2) {
        tb_page_add(uc, p2, tb, 1, phys_page2);
    } else {
        tb->page_addr[1] = -1;
    }

    if (!(tb->cflags & CF_NOCACHE)) {
        void *existing_tb = NULL;
        uint32_t h;

        /* add in the hash table */
        h = tb_hash_func(phys_pc, tb->pc, tb->flags, tb->cflags & CF_HASH_MASK,
                         tb->trace_vcpu_dstate);
        tb->hash = h;   // unicorn needs this so it can remove this tb
        qht_insert(uc, &uc->tcg_ctx->tb_ctx.htable, tb, h, &existing_tb);

        /* remove TB from the page(s) if we couldn't insert it */
        if (unlikely(existing_tb)) {
            tb_page_remove(p, tb);
            invalidate_page_bitmap(p);
            if (p2) {
                tb_page_remove(p2, tb);
                invalidate_page_bitmap(p2);
            }
            tb = existing_tb;
        }
    }

    if (p2 && p2 != p) {
        page_unlock(p2);
    }
    page_unlock(p);

    return tb;
}

/* Room for LEN bytes behind those that are saved, or NULL. */
static uint8_t *tb_copy_room(struct uc_struct *uc, size_t len)
{
    const size_t used = uc->tb_copies_used;

    if (!uc->tb_copies || uc->tb_copies_size - used < len) {
        const size_t size = MAX(2 * uc->tb_copies_size, used + len + 1000);
        /* a block holds its place in 32 bits */
        uint8_t *copies = size < UINT32_MAX ? realloc(uc->tb_copies, size)
                                            : NULL;

        if (!copies) {
            return NULL;
        }
        uc->tb_copies = copies;
        uc->tb_copies_size = size;
    }
    uc->tb_copies_used = used + len;
    return uc->tb_copies + used;
}

/* Saves the guest bytes TB depends on, those that a write to them drops it
 * for. Nothing is saved, and uc_ctl_flush_tb then drops the block, for code
 * that is not in RAM, where a callback called the API while the block was
 * made and may have changed the bytes behind the translator, and without
 * memory for them. A block of no bytes has nothing that could tell a
 * change: it is vouched for only where it ends the run at its address
 * without looking at the code. */
static void tb_save_code(struct uc_struct *uc, TranslationBlock *tb,
                         tb_page_addr_t phys_pc, tb_page_addr_t phys_page2,
                         uint32_t api_epoch)
{
    const unsigned before = tb_code_before(tb);
    const unsigned len = before + tb_code_span(tb);
    const unsigned offset = (tb->pc & ~TARGET_PAGE_MASK) - before;
    const unsigned first = MIN(len, TARGET_PAGE_SIZE - offset);
    const uint8_t *page, *next = NULL;
    uint8_t *copy;

    tb->code_copy = 0;
    tb->made_at = tb->checked_at = uc_block_epoch(uc);
    if (phys_pc == -1 || uc->api_epoch != api_epoch ||
        (!len && !uc_addr_is_exit(uc, tb->pc))) {
        return;
    }
    page = ram_page_or_null(uc, phys_pc & TARGET_PAGE_MASK);
    if (len > first && phys_page2 != -1) {
        next = ram_page_or_null(uc, phys_page2);
    }
    if (!page || (len > first && !next)) {
        return;
    }
    copy = tb_copy_room(uc, len);
    if (!copy) {
        return;
    }
    memcpy(copy, page + offset, first);
    if (len > first) {
        memcpy(copy + first, next, len - first);
    }
    tb->code_copy = copy - uc->tb_copies + 1;
}

#ifdef TCG_TARGET_KEEPS_REGISTERS
/* Puts the exits in the middle of a block behind its search data, which takes
 * SIZE bytes at DATA. Returns how many bytes both take, or -1. */
static int tb_save_side_exits(const TCGContext *s, TranslationBlock *tb,
                              uint8_t *data, int size)
{
    TBSideExit *exits =
        (TBSideExit *)ROUND_UP((uintptr_t)data + size, sizeof(uintptr_t));
    const unsigned n = s->nb_side_exits;

    if (unlikely((void *)(exits + n) > s->code_gen_highwater)) {
        return -1;
    }
    for (unsigned i = 0; i < n; i++) {
        exits[i].jmp_list_next = 0;
        exits[i].jmp_dest = 0;
        exits[i].jmp_insn_offset = s->side_exits[i].jmp_insn_offset;
        exits[i].jmp_reset_offset = s->side_exits[i].jmp_reset_offset;
        exits[i].next_offset = s->side_exits[i].next_offset;
    }
    tb->side_exits = exits;
    tb->nb_side_exits = n;
    return (uint8_t *)(exits + n) - data;
}
#endif

/* Called with mmap_lock held for user mode emulation.  */
TranslationBlock *tb_gen_code(CPUState *cpu,
                              target_ulong pc, target_ulong cs_base,
                              uint32_t flags, int cflags, bool requested)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = cpu->uc;
#endif
    TCGContext *tcg_ctx = cpu->uc->tcg_ctx;
    CPUArchState *env = cpu->env_ptr;
    TranslationBlock *tb, *existing_tb;
    tb_page_addr_t phys_pc, phys_page2;
    target_ulong virt_page2;
    tcg_insn_unit *gen_code_buf;
    int gen_code_size, search_size, max_insns;
    unsigned budget_cap = 0;
    bool retried = false;
    const uint32_t api_epoch = cpu->uc->api_epoch;

    note_translator_state(cpu->uc);
    assert_memory_lock();
#ifdef HAVE_PTHREAD_JIT_PROTECT
    tb_exec_unlock(cpu->uc);
#endif
    phys_pc = get_page_addr_code(env, pc);

    if (phys_pc == -1) {
        /* Generate a temporary TB; do not cache */
        cflags |= CF_NOCACHE;
    }

    cflags &= ~CF_CLUSTER_MASK;
    cflags |= CF_UC_CLUSTER;

    max_insns = cflags & CF_COUNT_MASK;
    if (max_insns == 0) {
        max_insns = CF_COUNT_MASK;
    }
    if (max_insns > TCG_MAX_INSNS) {
        max_insns = TCG_MAX_INSNS;
    }
    if (cflags & CF_UC_COUNT) {
        /* Do not fetch beyond a short run just to determine the TB size. */
        size_t left = cpu->uc->emu_count - cpu->uc->emu_counter;
        if (left < max_insns) {
            max_insns = left;
            budget_cap = left;
        }
    }
    if (cpu->singlestep_enabled) {
        max_insns = 1;
    }

#ifdef TARGET_I386
    if (unlikely(!tcg_ctx->code_gen_prologue) && !x86_init_codegen(tcg_ctx)) {
        return NULL;
    }
#endif
 buffer_overflow:
    /* A fault fetching guest code left the last translation, whose block
     * is still the last allocation: give its space back. Doing it here
     * keeps the execution loop as it was. */
    if (unlikely(tcg_ctx->uc_pending_tb)) {
        /* unless a hook that the fetch called made blocks behind it */
        if (tcg_ctx->code_gen_ptr == tcg_ctx->uc_pending_tb->tc.ptr) {
            tcg_ctx->code_gen_ptr = tcg_ctx->uc_pending_tb;
        }
        tcg_ctx->uc_pending_tb = NULL;
    }
    tb = code_space_left(cpu->uc) ? tcg_tb_alloc(tcg_ctx) : NULL;
    if (unlikely(!tb)) {
        if (requested) {
            /* A control request has no execution loop to restart. Inside
             * a hook, a flush could also reclaim the caller's live code.
             * Leave that request to the caller to retry after execution.
             * The request itself is the first level. */
            if (cpu->uc->nested_level > 1 || retried) {
                return NULL;
            }
            tb_flush(cpu);
            retried = true;
            goto buffer_overflow;
        }
        if (cpu->uc->nested_level <= 1) {
            tb_flush(cpu);
        } else if (!tb_flush_nested(cpu->uc)) {
            /* Too deep in callbacks for the size of the buffer. */
            mmap_unlock();
            cpu->uc->invalid_error = UC_ERR_NOMEM;
            cpu->exception_index = EXCP_HLT;
            cpu_loop_exit(cpu);
        }
        mmap_unlock();
        /* Make the execution loop process the flush as soon as possible.  */
        cpu->exception_index = EXCP_INTERRUPT;
        cpu_loop_exit(cpu);
    }

    gen_code_buf = tcg_ctx->code_gen_ptr;
    tb->tc.ptr = gen_code_buf;
    tb->pc = pc;
    tb->cs_base = cs_base;
    tb->flags = flags;
    tb->cflags = cflags;
#ifdef UC_HAS_LAZY_FLAGS
    tb->unwatched = !uc_has_memory_callbacks(cpu->uc);
    cpu->uc->unwatched_blocks |= tb->unwatched;
#endif
    tb->trace_vcpu_dstate = *cpu->trace_dstate;
    tcg_ctx->tb_cflags = cflags;
 tb_overflow:
#ifdef TARGET_I386
    tb->x86_loop_size = 0;
    tb->x86_loop_icount = 0;
    tb->x86_loop_before = 0;
    tb->x86_register_jump = 0;
    tb->x86_learned_exit = false;
    tb->x86_dispatch_reg = 0;
    tcg_ctx->x86_dispatch_pc = 0;
    tb->x86_dispatch_ready = false;
    tb->x86_page_target = false;
#endif
    tcg_func_start(tcg_ctx);

    tcg_ctx->cpu = env_cpu(env);
    UC_TRACE_START(UC_TRACE_TB_TRANS);
    tcg_ctx->uc_pending_tb = tb;
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    tcg_ctx->told[0] = all_are_told(cpu->uc, false);
    tcg_ctx->told[1] = all_are_told(cpu->uc, true);
#endif
#ifdef TARGET_HAS_PRECISE_SMC
    tcg_ctx->code_changes =
        phys_pc != -1 && page_code_changes(cpu->uc, phys_pc);
#endif
    gen_intermediate_code(cpu, tb, max_insns);
    tcg_ctx->uc_pending_tb = NULL;
    if (unlikely(tcg_ctx->code_gen_ptr != gen_code_buf)) {
        /* A hook that a fetch called made blocks behind this one. */
        gen_code_buf = tb->tc.ptr = tcg_ctx->code_gen_ptr =
            (void *)ROUND_UP((uintptr_t)tcg_ctx->code_gen_ptr,
                             cpu->uc->qemu_icache_linesize);
    }
    /* Key a translation that reached the budget cap by its exact
     * length. It must not split a later run's block or its callback. */
    if (budget_cap && tb->icount == budget_cap) {
        tb->cflags = (tb->cflags & ~CF_COUNT_MASK) | budget_cap;
    }
    UC_TRACE_END(UC_TRACE_TB_TRANS, "[uc] translate tb 0x%" PRIx64 ": ", tb->pc);
    tcg_ctx->cpu = NULL;

    /* generate machine code */
    tb->jmp_reset_offset[0] = TB_JMP_RESET_OFFSET_INVALID;
    tb->jmp_reset_offset[1] = TB_JMP_RESET_OFFSET_INVALID;
    tcg_ctx->tb_jmp_reset_offset = tb->jmp_reset_offset;
    if (TCG_TARGET_HAS_direct_jump) {
        tcg_ctx->tb_jmp_insn_offset = tb->jmp_target_arg;
        tcg_ctx->tb_jmp_target_addr = NULL;
    } else {
        tcg_ctx->tb_jmp_insn_offset = NULL;
        tcg_ctx->tb_jmp_target_addr = tb->jmp_target_arg;
    }

    gen_code_size = tcg_gen_code(tcg_ctx, tb);
    if (unlikely(gen_code_size < 0)) {
        switch (gen_code_size) {
        case -1:
            /*
             * Overflow of code_gen_buffer, or the current slice of it.
             *
             * TODO: We don't need to re-do gen_intermediate_code, nor
             * should we re-do the tcg optimization currently hidden
             * inside tcg_gen_code.  All that should be required is to
             * flush the TBs, allocate a new TB, re-initialize it per
             * above, and re-do the actual code generation.
             */
            goto buffer_overflow;

        case -2:
            /*
             * The code generated for the TranslationBlock is too large.
             * The maximum size allowed by the unwind info is 64k.
             * There may be stricter constraints from relocations
             * in the tcg backend.
             *
             * Try again with half as many insns as we attempted this time.
             * If a single insn overflows, there's a bug somewhere...
             */
            max_insns = tb->icount;
            assert(max_insns > 1);
            max_insns /= 2;
            goto tb_overflow;

        default:
            g_assert_not_reached();
        }
    }
    search_size = encode_search(cpu->uc, tb, (uint8_t *)gen_code_buf + gen_code_size);
    if (unlikely(search_size < 0)) {
        goto buffer_overflow;
    }
    tb->nb_side_exits = 0;
#ifdef TCG_TARGET_KEEPS_REGISTERS
    if (tcg_ctx->nb_side_exits) {
        search_size = tb_save_side_exits(
            tcg_ctx, tb, (uint8_t *)gen_code_buf + gen_code_size, search_size);
        if (unlikely(search_size < 0)) {
            goto buffer_overflow;
        }
    }
#endif
    tb->tc.size = gen_code_size;
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    place_change_ends(tcg_ctx, tb->pc);
#endif

    tcg_ctx->code_gen_ptr = (void *)
        ROUND_UP((uintptr_t)gen_code_buf + gen_code_size + search_size,
                 CODE_GEN_ALIGN);

    /* init jump list */
    tb->jmp_list_head = (uintptr_t)NULL;
    tb->jmp_list_next[0] = (uintptr_t)NULL;
    tb->jmp_list_next[1] = (uintptr_t)NULL;
    tb->jmp_dest[0] = (uintptr_t)NULL;
    tb->jmp_dest[1] = (uintptr_t)NULL;

    /* init original jump addresses which have been set during tcg_gen_code() */
    if (tb->jmp_reset_offset[0] != TB_JMP_RESET_OFFSET_INVALID) {
        tb_reset_jump(tb, 0);
    }
    if (tb->jmp_reset_offset[1] != TB_JMP_RESET_OFFSET_INVALID) {
        tb_reset_jump(tb, 1);
    }
    for (unsigned n = 0; n < tb->nb_side_exits; n++) {
        if (tb->side_exits[n].jmp_reset_offset) {
            tb_reset_jump(tb, TB_EXIT_SIDE + n);
        }
    }

#ifdef TCG_TARGET_KEEPS_REGISTERS
    if (tcg_ctx->loop.start) {
        /* The jump of a loop to its next turn is one to the block itself,
         * until the block is dropped. */
        const unsigned n = TB_EXIT_SIDE + tcg_ctx->loop.exit;

        *tb_jmp_dest(tb, n) = (uintptr_t)tb;
        tb->jmp_list_head = (uintptr_t)tb | n;
        tb_set_jmp_target(tb, n, (uintptr_t)tcg_ctx->loop.start);
    }
#endif

    /* check next page if needed. A block without bytes has none, and the
     * guest may have nothing in front of its page: to look there would raise
     * a fault. */
    virt_page2 = (pc + tb_code_span(tb) - 1) & TARGET_PAGE_MASK;
    phys_page2 = -1;
    if (!tb_code_span(tb)) {
        if (!(pc & ~TARGET_PAGE_MASK)) {
            tcg_ctx->halt_at_page_start = true;
        }
    } else if ((pc & TARGET_PAGE_MASK) != virt_page2) {
        phys_page2 = get_page_addr_code(env, tb_next_page(cpu->uc, pc, flags));
    }

    /*
     * No explicit memory barrier is required -- tb_link_page() makes the
     * TB visible in a consistent state.
     */
    do {
        existing_tb = tb_link_page(cpu->uc, tb, phys_pc, phys_page2);
        /* One that a run in a fetch hook made, in front of a flush there,
         * is compared with memory like any other that is looked up. */
    } while (unlikely(existing_tb != tb) &&
             existing_tb->checked_at < cpu->uc->tb_flush_epoch &&
             !tb_check_code(cpu->uc, existing_tb));
    /* if the TB already exists, discard what we just translated */
    if (unlikely(existing_tb != tb)) {
        const size_t size =
            ROUND_UP(sizeof(*tb), tcg_ctx->uc->qemu_icache_linesize);

        tcg_ctx->code_gen_ptr = (char *)tb + size == (char *)gen_code_buf
                                    ? (void *)tb : gen_code_buf;
        return existing_tb;
    }
    tb_save_code(cpu->uc, tb, phys_pc, phys_page2, api_epoch);
    tcg_tb_insert(tcg_ctx, tb);
    if (phys_pc == -1) {
        /* Code from a device is fetched again each time it runs. The
         * entry that asked for this block runs it once; marked invalid,
         * no lookup finds it again and no block chains to it. */
        tb->cflags |= CF_INVALID;
    }
    return tb;
}

void tb_part_left(uintptr_t left, uc_tb *told)
{
    const TranslationBlock *tb = (const void *)(left & ~TB_EXIT_MASK);
    const unsigned exit = (left & TB_EXIT_MASK) - TB_EXIT_SIDE;
    uint8_t *p = (uint8_t *)tb->tc.ptr + tb->tc.size;
    target_ulong data[TARGET_INSN_START_WORDS] = { tb->pc };
    target_ulong begin = tb->pc;
    uintptr_t end = 0;
    unsigned first = 0, n = 0, i;
    bool jumps = false, found = false;

    for (i = 0; tb->nb_side_exits && i < tb->icount; i++) {
        for (int j = 0; j < TARGET_INSN_START_WORDS; j++) {
            data[j] += decode_sleb128(&p);
        }
        end += decode_sleb128(&p);
        if (found) {
            told->size = data[0] - begin;
            break;
        }
        if (jumps) {
            begin = data[0];
            first = i;
            jumps = false;
        }
        while (n < tb->nb_side_exits && tb->side_exits[n].next_offset <= end) {
            /* 0: that one has been left out, or it is a loop's way back. */
            if (tb->side_exits[n].next_offset) {
                jumps = true;
                found |= n == exit;
            }
            n++;
        }
    }
    if (!found) {
        i = tb->icount;
        told->size = tb->size - (begin - tb->pc);
    }
    told->pc = begin;
    told->icount = i - first;
}

#ifdef TARGET_HAS_PRECISE_SMC
/* The last instruction already leaves the block. For earlier stores that
 * cannot safely be repeated, the translator has put an exit check before
 * the next instruction. Dispatch there, after all parts of this store.
 * Other stores can still restart in a one-instruction block. */
static bool finish_code_store(CPUState *cpu, const TranslationBlock *tb,
                              uintptr_t pc)
{
#ifdef TARGET_I386
    target_ulong data[TARGET_INSN_START_WORDS] = { tb->pc };
    uintptr_t end;
    int i = tb_find_insn_end(tb, pc, data, &end);

    if (i < 0) {
        return false;
    }
    if (i + 1 == tb->icount) {
        return true;
    }
    if (data[1] & X86_INSN_CHECK_AFTER) {
        cpu->uc->smc_end = end;
        cpu->uc->quit_request = true;
        cpu_exit(cpu);
        return true;
    }
#endif
    return false;
}

#ifdef TARGET_I386
/* After a callback, finish the reported instruction once. An unobserved
 * access can instead restart after the mapping is repaired, without a
 * check on every successful load or store. */
bool x86_retry_changed_code(CPUState *cpu, const TranslationBlock *tb,
                            uintptr_t host_pc, bool completed)
{
    struct uc_struct *uc = cpu->uc;

    if (!tb || !host_pc || uc->skip_sync_pc_on_exit || uc->interpreting ||
        uc->stop_request) {
        return false;
    }
    if (uc_smc_pending(uc)) {
        /* A second fetch can consume the first exit request. */
        cpu_exit(cpu);
        return false;
    }
    if (tb_bytes_match(uc, tb)) {
        return false;
    }
    if (completed) {
        /* The instruction hook has supplied its result and advanced
         * the PC. Dispatch directly from its own exit check. */
        uc->quit_request = true;
        cpu_exit(cpu);
        return false;
    }
    return !finish_code_store(cpu, tb, host_pc) && tb->unwatched;
}
#endif

/* Whether the code that is running, which called from RETADDR, has bytes from
 * FROM to TO, counted from the start of its block. A block that goes on behind
 * conditional jumps is several for this: a change in what the others have is
 * none for the instruction behind the store, and the block, which is dropped,
 * is left at its next branch. */
static bool tb_part_runs(const TranslationBlock *tb, uintptr_t retaddr,
                         target_long from, target_long to)
{
    const uintptr_t at = retaddr - GETPC_ADJ - (uintptr_t)tb->tc.ptr;
    uint8_t *p = (uint8_t *)tb->tc.ptr + tb->tc.size;
    target_ulong data[TARGET_INSN_START_WORDS] = { tb->pc };
    target_long begin = 0;
    uintptr_t end = 0;
    unsigned n = 0;
    bool runs = false, jumps = false;

    for (int i = 0; i < tb->icount && n <= tb->nb_side_exits; i++) {
        for (int j = 0; j < TARGET_INSN_START_WORDS; j++) {
            data[j] += decode_sleb128(&p);
        }
        end += decode_sleb128(&p);
        if (jumps) {
            const target_long next = data[0] - tb->pc;

            if (runs) {
                return from < next && to > begin;
            }
            begin = next;
            jumps = false;
        }
        runs |= end > at;
        while (n < tb->nb_side_exits && tb->side_exits[n].next_offset <= end) {
            /* 0: that one has been left out, or it is a loop's way back. */
            jumps |= tb->side_exits[n].next_offset != 0;
            n++;
        }
    }
    return to > begin;
}
#endif

/*
 * @p must be non-NULL.
 * user-mode: call with mmap_lock held.
 * !user-mode: call with all @pages locked.
 */
static void
tb_invalidate_phys_page_range__locked(struct uc_struct *uc, struct page_collection *pages,
                                      PageDesc *p, tb_page_addr_t start,
                                      tb_page_addr_t end,
                                      uintptr_t retaddr, uint64_t exit_pc)
{
    TranslationBlock *tb;
    tb_page_addr_t tb_start, tb_end;
    int n;
#ifdef TARGET_HAS_PRECISE_SMC
    CPUState *cpu = uc->cpu;
    CPUArchState *env = NULL;
    bool current_tb_not_found = retaddr != 0;
    bool current_tb_modified = false;
    TranslationBlock *current_tb = NULL;
    target_ulong current_pc = 0;
    target_ulong current_cs_base = 0;
    uint32_t current_flags = 0;
    bool code_changed = false;
#endif /* TARGET_HAS_PRECISE_SMC */

    assert_page_locked(p);

#if defined(TARGET_HAS_PRECISE_SMC)
    if (cpu != NULL) {
        env = cpu->env_ptr;
    }
#endif

    /* we remove all the TBs in the range [start, end[ */
    /* XXX: see if in some cases it could be faster to invalidate all
       the code */
    PAGE_FOR_EACH_TB(p, tb, n) {
        tb_page_addr_t tb_first;

        assert_page_locked(p);
#ifdef TARGET_I386
        /* Invalidation at exit_pc - 1 is conservative. A block that ends
         * exactly there remains valid: a terminating branch has no halt in
         * it, and a block with the halt of this address asks at each entry
         * whether the address still ends the run. Never apply this
         * exception to code writes or explicit cache removal. */
#ifdef UC_X86_BAKED_EXIT_CHECK
        if (exit_pc && tb->pc + tb_code_span(tb) == exit_pc &&
            (tb->size || (tb_cflags(tb) & CF_UC_EXIT))) {
            continue;
        }
#else
        if (exit_pc && tb->size && tb->pc + tb_code_span(tb) == exit_pc &&
            !(tb_cflags(tb) & CF_UC_EXIT)) {
            continue;
        }
#endif
#endif
        /* NOTE: this is subtle as a TB may span two physical pages */
        if (n == 0) {
            /* NOTE: tb_end may be after the end of the page, but
               it is not a problem */
            tb_first = tb->page_addr[0] + (tb->pc & ~TARGET_PAGE_MASK);
            tb_end = tb_first + tb_code_span(tb);
            tb_start = tb_first - tb_code_before(tb);
        } else {
            tb_start = tb->page_addr[1];
            /* where the block would begin if its pages were side by side */
            tb_first = tb_start - TARGET_PAGE_SIZE +
                       (tb->pc & ~TARGET_PAGE_MASK);
            tb_end = tb_start + ((tb->pc + tb_code_span(tb)) & ~TARGET_PAGE_MASK);
        }
        // Unicorn: We may indeed generate a TB without any instruction which breaks qemu assumption.
        if ( (!(tb_end <= start || tb_start >= end)) || (tb_start == tb_end) ) {
#ifdef TARGET_HAS_PRECISE_SMC
#ifdef TARGET_I386
            /* A nested guest store may also change a suspended block.
             * A host write has no return address. Check the running
             * block when its callback returns, after all the edits. */
            if (!exit_pc && uc->nested_level > 1) {
                uc->code_taken = true;
            }
            if (!retaddr && !exit_pc && uc->nested_level &&
                !uc->fetch_request && !tb_bytes_match(uc, tb)) {
                uc_take_code(uc);
            }
#endif
            if (current_tb_not_found) {
                current_tb_not_found = false;
                /* now we have a real cpu fault */
                current_tb = tcg_tb_lookup(uc->tcg_ctx, retaddr);
            }
            if (current_tb == tb &&
                (tb_cflags(current_tb) & CF_COUNT_MASK) != 1 &&
                (!tb->nb_side_exits ||
                 tb_part_runs(tb, retaddr, start - tb_first,
                              end - tb_first)) &&
                !finish_code_store(cpu, current_tb, retaddr)) {
                current_tb_modified = true;
                restore_state_to_retry(cpu, current_tb, retaddr);
                cpu_get_tb_cpu_state(env, &current_pc, &current_cs_base,
                                     &current_flags);
            }
#endif /* TARGET_HAS_PRECISE_SMC */
            if (tb_cflags(tb) & CF_INVALID) {
                /* It has been dropped before, and may still run. */
                continue;
            }
            tb_phys_invalidate__locked(uc->tcg_ctx, tb);
#ifdef TARGET_HAS_PRECISE_SMC
            code_changed = retaddr != 0;
#endif
        }
    }

    /* if no code remaining, no need to continue to use slow writes */
    if (!p->first_tb) {
        invalidate_page_bitmap(p);
        tlb_unprotect_code(uc, start);
    }

#ifdef TARGET_HAS_PRECISE_SMC
    if (code_changed) {
        page_code_changed(uc, p);
    }
    if (current_tb_modified) {
        page_collection_unlock(pages);
        /* Force execution of one insn next time.  */
        cpu->cflags_next_tb = 1 | curr_cflags();
        mmap_unlock();
        cpu_loop_exit_noexc(cpu);
    }
#endif
}

/*
 * Invalidate all TBs which intersect with the target physical address range
 * [start;end[. NOTE: start and end must refer to the *same* physical page.
 * 'is_cpu_write_access' should be true if called from a real cpu write
 * access: the virtual CPU will exit the current TB if code is modified inside
 * this TB.
 *
 * Called with mmap_lock held for user-mode emulation
 */
void tb_invalidate_phys_page_range(struct uc_struct *uc, tb_page_addr_t start, tb_page_addr_t end)
{
    struct page_collection *pages;
    PageDesc *p;

    assert_memory_lock();

    p = page_find(uc, start >> TARGET_PAGE_BITS);
    if (p == NULL) {
        return;
    }
    pages = page_collection_lock(uc, start, end);
    tb_invalidate_phys_page_range__locked(uc, pages, p, start, end, 0, 0);
    page_collection_unlock(pages);
}

/*
 * Invalidate all TBs which intersect with the target physical address range
 * [start;end[. NOTE: start and end may refer to *different* physical pages.
 * 'is_cpu_write_access' should be true if called from a real cpu write
 * access: the virtual CPU will exit the current TB if code is modified inside
 * this TB.
 *
 * Called with mmap_lock held for user-mode emulation.
 */
static void invalidate_phys_range(struct uc_struct *uc, ram_addr_t start,
                                  ram_addr_t end, uint64_t exit_pc)
{
    struct page_collection *pages;
    tb_page_addr_t next = (start & TARGET_PAGE_MASK) + TARGET_PAGE_SIZE;

    assert_memory_lock();

    pages = page_collection_lock(uc, start, end);
    /* An empty range is one of its page: the blocks without bytes there. */
    do {
        PageDesc *pd = page_find(uc, start >> TARGET_PAGE_BITS);
        tb_page_addr_t bound = MIN(next, end);

        if (pd) {
            tb_invalidate_phys_page_range__locked(uc, pages, pd, start, bound,
                                                  0, exit_pc);
        }
        start = next;
        next += TARGET_PAGE_SIZE;
        //start < end; Unicorn: Fix possible wrap around
    } while ((intptr_t)(end - start) > 0);
    page_collection_unlock(pages);
}

void tb_invalidate_phys_range(struct uc_struct *uc, ram_addr_t start, ram_addr_t end)
{
    invalidate_phys_range(uc, start, end, 0);
}

/* The whole of tb_invalidate_phys_page_fast, for the writes it does not
 * answer at once: the first ones to a page, the ones that touch code, and
 * the ones to a page other than the last. */
static QEMU_NOINLINE bool
tb_invalidate_phys_page_slow(struct uc_struct *uc,
                             struct page_collection *pages,
                             tb_page_addr_t start, int len, uintptr_t retaddr)
{
    const tb_page_addr_t index = start >> TARGET_PAGE_BITS;
    PageDesc *p;

    assert_memory_lock();

#ifdef TARGET_HAS_PRECISE_SMC
    if (unlikely(uc->tcg_ctx->dropped_go) && (retaddr || uc->interpreting)) {
        tb_forget_dropped(
            uc, retaddr ? tcg_tb_lookup(uc->tcg_ctx, retaddr) : NULL);
    }
#endif
    p = page_find(uc, index);
    if (!p) {
        return false;
    }
    /* A descriptor lives until tb_cleanup. */
    uc->code_page_index = index;
    uc->code_page_desc = p;
#ifdef TARGET_HAS_PRECISE_SMC
    if (unlikely(uc->tcg_ctx->dropped_go)) {
        /* The next store has to come here as well. */
        uc->code_page_desc = NULL;
    }
#endif
    if (!p->first_tb) {
        return false;
    }

    assert_page_locked(p);
    if (!p->code_bitmap &&
        ++p->code_write_count >= SMC_BITMAP_USE_THRESHOLD) {
        build_page_bitmap(uc, p);
    }
    if (p->code_bitmap) {
        unsigned nr = start & ~TARGET_PAGE_MASK;
        /* Aliased host buffers need not have the same alignment. Check
         * all affected bytes even when they span two bitmap words. */
        if (find_next_bit(p->code_bitmap, nr + len, nr) < nr + len) {
            goto do_invalidate;
        }
    } else {
    do_invalidate:
        tb_invalidate_phys_page_range__locked(uc, pages, p, start, start + len,
                                              retaddr, 0);
    }
    return true;
}

/* Whether a write of LEN bytes at START, all on one page, is known to
 * touch no translated code: the page is the one the last write asked
 * about, it has its bitmap of code, and the bitmap shows none under the
 * write. False says nothing. */
bool tb_page_write_misses_code(struct uc_struct *uc, tb_page_addr_t start,
                               unsigned len)
{
    const PageDesc *p = uc->code_page_desc;
    const unsigned nr = start & ~TARGET_PAGE_MASK;
    const unsigned bit = nr % BITS_PER_LONG;

    /* The bits of a write shorter than a word are in one word of the
     * bitmap or in two. */
    if (likely(p && uc->code_page_index == start >> TARGET_PAGE_BITS &&
               p->first_tb && p->code_bitmap && len > 0 &&
               len < BITS_PER_LONG && nr + len <= TARGET_PAGE_SIZE)) {
        const unsigned long *map = p->code_bitmap + nr / BITS_PER_LONG;
        unsigned long bits = map[0] >> bit;

        if (bit + len > BITS_PER_LONG) {
            bits |= map[1] << (BITS_PER_LONG - bit);
        }
        return !(bits & ((1ul << len) - 1));
    }
    return false;
}

/* len must be <= 8 and start must be a multiple of len.
 * Called via softmmu_template.h when code areas are written to with
 * iothread mutex not held.
 *
 * Call with all @pages in the range [@start, @start + len[ locked.
 *
 * Most writes to a page with code on it touch no code, and one page takes
 * most of them in a row: data next to a routine, a buffer that a decoder
 * on the same page fills. Those are answered here from the page's bitmap,
 * with the descriptor the last write found and without a frame: the walk
 * to the descriptor and the search of the bitmap were most of the 135
 * instructions this took. Everything else goes the whole way.
 */
bool tb_invalidate_phys_page_fast(struct uc_struct *uc, struct page_collection *pages,
                                  tb_page_addr_t start, int len,
                                  uintptr_t retaddr)
{
    if (likely(tb_page_write_misses_code(uc, start, len))) {
        return true;
    }
    return tb_invalidate_phys_page_slow(uc, pages, start, len, retaddr);
}

/* user-mode: call with mmap_lock held */
void tb_check_watchpoint(CPUState *cpu, uintptr_t retaddr)
{
    TCGContext *tcg_ctx = cpu->uc->tcg_ctx;
    TranslationBlock *tb;

    assert_memory_lock();

    tb = tcg_tb_lookup(tcg_ctx, retaddr);
    if (tb) {
        /* We can use retranslation to find the PC.  */
        restore_state_to_retry(cpu, tb, retaddr);
        tb_phys_invalidate(tcg_ctx, tb, -1);
    } else {
        /* The exception probably happened in a helper.  The CPU state should
           have been saved before calling it. Fetch the PC from there.  */
        CPUArchState *env = cpu->env_ptr;
        target_ulong pc, cs_base;
        tb_page_addr_t addr;
        uint32_t flags;

        cpu_get_tb_cpu_state(env, &pc, &cs_base, &flags);
        addr = get_page_addr_code(env, pc);
        if (addr != -1) {
            tb_invalidate_phys_range(cpu->uc, addr, addr + 1);
        }
    }
}

static void tb_jmp_cache_clear_page(CPUState *cpu, target_ulong page_addr)
{
    unsigned base = tb_jmp_cache_hash_page(cpu->uc, page_addr);
    unsigned group = base >> TB_JMP_PAGE_BITS;
    uint64_t bit = UINT64_C(1) << group;

    if (cpu->tb_jmp_groups & bit) {
        cpu_tb_jmp_cache_clear_group(cpu, group);
        cpu->tb_jmp_groups &= ~bit;
    }
}

void tb_flush_jmp_cache(CPUState *cpu, target_ulong addr)
{
#ifdef TARGET_ARM
    struct uc_struct *uc = cpu->uc;
#endif

#ifdef TARGET_I386
    x86_unlink_pages(cpu);
#endif
    /* Discard jump cache entries for any tb which might potentially
       overlap the flushed page.  */
    tb_jmp_cache_clear_page(cpu, addr - TARGET_PAGE_SIZE);
    tb_jmp_cache_clear_page(cpu, addr);
}

/* This is a wrapper for common code that can not use CONFIG_SOFTMMU */
void tcg_flush_softmmu_tlb(struct uc_struct *uc)
{
    tlb_flush(uc->cpu);
}


#if defined(__APPLE__) && defined(HAVE_PTHREAD_JIT_PROTECT) && (defined(__arm__) || defined(__aarch64__))
static bool tb_exec_is_locked(struct uc_struct *uc)
{
    return uc->current_executable;
}

static void tb_exec_change(struct uc_struct *uc, bool executable)
{
    assert_executable(uc->current_executable);
    if (uc->current_executable != executable) {
        jit_write_protect(executable);
        uc->current_executable = executable;
        assert_executable(executable);
    }
}
#else /* not needed on non-Darwin platforms */
static bool tb_exec_is_locked(struct uc_struct *uc)
{
    return false;
}

static void tb_exec_change(struct uc_struct *uc, bool locked) {}
#endif

#ifdef HAVE_PTHREAD_JIT_PROTECT
void tb_exec_lock(struct uc_struct *uc)
{
    /* assumes sys_icache_invalidate already called */
    tb_exec_change(uc, true);
}

void tb_exec_unlock(struct uc_struct *uc)
{
    tb_exec_change(uc, false);
}
#endif
