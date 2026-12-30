/*
 * common defines for all CPUs
 * Modified by NeverD contributors, 2026-12-19: track observed TLB permissions.
 * Modified by NeverD contributors, 2026-12-25: the end of the run, for every
 * target.
 * Modified by NeverD contributors, 2026-12-27: what the TLB marks and counts;
 * the CPU state begins at a cache line.
 * Modified by NeverD contributors, 2026-12-28: the pages that accesses of
 * generated code have found lately.
 * Modified by NeverD contributors, 2026-12-29: runs of pages and the
 * bytes scanned during TLB flushes.
 *
 * Copyright (c) 2003 Fabrice Bellard
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */
#ifndef CPU_DEFS_H
#define CPU_DEFS_H

#ifndef NEED_CPU_H
#error cpu.h included from common code
#endif

#include "qemu/host-utils.h"
#include "qemu/thread.h"
#include "tcg-target.h"
#include "exec/hwaddr.h"
#include "exec/memattrs.h"
#include "hw/core/cpu.h"

#include "cpu-param.h"
#include "uc_priv.h"

#ifndef TARGET_LONG_BITS
# error TARGET_LONG_BITS must be defined in cpu-param.h
#endif
#ifndef NB_MMU_MODES
# error NB_MMU_MODES must be defined in cpu-param.h
#endif
#ifndef TARGET_PHYS_ADDR_SPACE_BITS
# error TARGET_PHYS_ADDR_SPACE_BITS must be defined in cpu-param.h
#endif
#ifndef TARGET_VIRT_ADDR_SPACE_BITS
# error TARGET_VIRT_ADDR_SPACE_BITS must be defined in cpu-param.h
#endif
#ifndef TARGET_PAGE_BITS
# ifdef TARGET_PAGE_BITS_VARY
#  ifndef TARGET_PAGE_BITS_MIN
#   error TARGET_PAGE_BITS_MIN must be defined in cpu-param.h
#  endif
# else
#  error TARGET_PAGE_BITS must be defined in cpu-param.h
# endif
#endif

#define TARGET_LONG_SIZE (TARGET_LONG_BITS / 8)

/* target_ulong is the type of a virtual address */
#if TARGET_LONG_SIZE == 4
typedef int32_t target_long;
typedef uint32_t target_ulong;
#define TARGET_FMT_lx "%08x"
#define TARGET_FMT_ld "%d"
#define TARGET_FMT_lu "%u"
#elif TARGET_LONG_SIZE == 8
typedef int64_t target_long;
typedef uint64_t target_ulong;
#define TARGET_FMT_lx "%016" PRIx64
#define TARGET_FMT_ld "%" PRId64
#define TARGET_FMT_lu "%" PRIu64
#else
#error TARGET_LONG_SIZE undefined
#endif

/* use a fully associative victim tlb of 8 entries */
#define CPU_VTLB_SIZE 8

/* The slots of a table are marked as used with at most 1 << 12 bits, see
 * tlb_mark_slot. */
#define CPU_TLB_MARK_BITS 12

#if HOST_LONG_BITS == 32 && TARGET_LONG_BITS == 32
#define CPU_TLB_ENTRY_BITS 5
#else
#define CPU_TLB_ENTRY_BITS 6
#endif

#define CPU_TLB_DYN_MIN_BITS 6
#define CPU_TLB_DYN_DEFAULT_BITS 8

# if HOST_LONG_BITS == 32
/* Make sure we do not require a double-word shift for the TLB load */
#  define CPU_TLB_DYN_MAX_BITS (32 - TARGET_PAGE_BITS)
# else /* HOST_LONG_BITS == 64 */
/*
 * Assuming TARGET_PAGE_BITS==12, with 2**22 entries we can cover 2**(22+12) ==
 * 2**34 == 16G of address space. This is roughly what one would expect a
 * TLB to cover in a modern (as of 2018) x86_64 CPU. For instance, Intel
 * Skylake's Level-2 STLB has 16 1G entries.
 * Also, make sure we do not size the TLB past the guest's address space.
 */
#  define CPU_TLB_DYN_MAX_BITS                                  \
    MIN(22, TARGET_VIRT_ADDR_SPACE_BITS - TARGET_PAGE_BITS)
# endif

typedef struct CPUTLBEntry {
    /* bit TARGET_LONG_BITS to TARGET_PAGE_BITS : virtual address
       bit TARGET_PAGE_BITS-1..4  : Nonzero for accesses that should not
                                    go directly to ram.
       bit 3                      : indicates that the entry is invalid
       bit 2..0                   : zero
    */
    union {
        struct {
            target_ulong addr_read;
            target_ulong addr_write;
            target_ulong addr_code;
            hwaddr paddr;
            /* Addend to virtual address to get host address.  IO accesses
               use the corresponding iotlb value.  */
            uintptr_t addend;
            /* PAGE_READ/WRITE bits for TLB_FORCE_SLOW added by observers,
             * independent of permissions and code write protection. */
            uint8_t hook_slow;
            /* Who holds the page that this entry is of: bit 0 is about loads
             * and bit 1 about stores, in all three. tlb_page_alone() has found
             * it as a neighbour of another one; */
            uint8_t in_run;
            /* a place has taken it from here. */
            uint8_t taken;
            /* Who may still hold pages that had this slot of the table before.
             * It stays with the slot, also when a flush of one page empties
             * that. All ones: nobody, since all entries went. */
            uint8_t others;
        };
        /* padding to get a power of two size */
        uint8_t dummy[1 << CPU_TLB_ENTRY_BITS];
    };
} CPUTLBEntry;

QEMU_BUILD_BUG_ON(sizeof(CPUTLBEntry) != (1 << CPU_TLB_ENTRY_BITS));

/* The IOTLB is not accessed directly inline by generated TCG code,
 * so the CPUIOTLBEntry layout is not as critical as that of the
 * CPUTLBEntry. (This is also why we don't want to combine the two
 * structs into one.)
 */
typedef struct CPUIOTLBEntry {
    /*
     * @addr contains:
     *  - in the lower TARGET_PAGE_BITS, a physical section number
     *  - with the lower TARGET_PAGE_BITS masked off, an offset which
     *    must be added to the virtual address to obtain:
     *     + the ram_addr_t of the target RAM (if the physical section
     *       number is PHYS_SECTION_NOTDIRTY or PHYS_SECTION_ROM)
     *     + the offset within the target MemoryRegion (otherwise)
     */
    hwaddr addr;
    MemTxAttrs attrs;
} CPUIOTLBEntry;

/*
 * Data elements that are per MMU mode, minus the bits accessed by
 * the TCG fast path.
 */
typedef struct CPUTLBDesc {
    /*
     * Describe a region covering all of the large pages allocated
     * into the tlb.  When any page within this region is flushed,
     * we must flush the entire tlb.  The region is matched if
     * (addr & large_page_mask) == large_page_addr.
     */
    target_ulong large_page_addr;
    target_ulong large_page_mask;
    /* Bytes of slot marks scanned during consecutive sparse flushes. */
    uint64_t window_scan_bytes;
    /* maximum number of entries observed in the window */
    size_t window_max_entries;
    /* what is in use, in the table and in the victim table */
    size_t n_used_entries;
    /* How often a page has taken the slot of another one since the table was
     * last flushed or resized. */
    size_t n_evicted;
    /* How many accesses the victim table has served since then, and how many of
     * x86's interpreter, which leaves the entry where it is. */
    size_t n_victim_hits;
    size_t n_peeks;
    /* marks for the slots that are in use, or have been since the last flush */
    uint64_t *used;
    /* The next index to use in the tlb victim table, which is empty as long as
     * this is zero: the index behind the last one is CPU_VTLB_SIZE. */
    size_t vindex;
    /* A byte of the number of each page in the victim table, that of slot N in
     * bits 8 * N and up: one look at them tells that a page is not there. */
    uint64_t victims;
    /* The tlb victim table, in two parts.  */
    CPUTLBEntry vtable[CPU_VTLB_SIZE];
    CPUIOTLBEntry viotlb[CPU_VTLB_SIZE];
    /* The iotlb.  */
    CPUIOTLBEntry *iotlb;
    /* the memory that the table, the iotlb and the marks lie in */
    void *storage;
} CPUTLBDesc;

/*
 * Data elements that are per MMU mode, accessed by the fast path.
 * The structure is aligned to aid loading the pair with one insn.
 */
typedef struct CPUTLBDescFast {
    /* Contains (n_entries - 1) << CPU_TLB_ENTRY_BITS */
    uintptr_t mask;
    /* The array of tlb entries itself. */
    CPUTLBEntry *table;
} CPUTLBDescFast QEMU_ALIGNED(2 * sizeof(void *));

#ifdef TCG_TARGET_HAS_RECENT_PAGES
/*
 * Pages that accesses of generated code have found in the table lately. Each
 * access has its place and asks there first: that takes a subtraction and a
 * comparison, and what it loads from there does not depend on the address.
 * Accesses whose addresses are made of the same registers share a place, see
 * tlb_place_for().
 *
 * A place holds a page to which an entry of the table let such an access go at
 * once: plain RAM that nobody watches. When its neighbours are such pages too,
 * and are its neighbours in the host's memory, it holds the whole run of them.
 * The runs that were found last are in a list, where all places of the MMU mode
 * look for them. A page may stay when another one takes its entry, but not when
 * the entry would have to go or to change for the page itself:
 * tlb_forget_places(), tlb_forget_page().
 */
#define TLB_PLACES 64 /* for loads, and as many for stores */
/* how many MMU modes have places */
#define TLB_PLACE_BANKS (NB_MMU_MODES < 4 ? NB_MMU_MODES : 4)
#define TLB_PLACE_NONE UINT32_MAX
#define TLB_RUNS 5 /* for loads, and as many for stores */

typedef struct CPUTLBRun {
    uint64_t start;
    uint64_t bytes;  /* of all its pages; 0: there are none */
    uint64_t addend; /* from an address on them to the host's */
} CPUTLBRun;

typedef struct CPUTLBPlace {
    uint64_t start;
    uint64_t room; /* the bytes that an access can begin with: all but the
                      last BEHIND ones; 0: it holds nothing */
    uint64_t addend;
    uint32_t behind; /* how many bytes the widest access that asks here has
                        behind its first one, or 7 */
    uint32_t left;   /* misses until tlb_place_missed() looks at the place */
    uint32_t turns;  /* accesses until tlb_place_counted() ends the counting,
                        where they are counted */
    uint32_t alone;  /* misses on pages that are in no run until
                        tlb_page_alone() looks at their neighbours */
    uint32_t armed;  /* what that began with */
    uint32_t looked; /* the number of the page where it was last */
} CPUTLBPlace;

/* The first index is 1 for stores, here and below. */
typedef struct CPUTLBPlaces {
    CPUTLBPlace place[2][TLB_PLACES];
} CPUTLBPlaces;

/* What an MMU mode has of all this */
typedef struct CPUTLBRuns {
    CPUTLBRun run[2][TLB_RUNS];
    uint64_t held;   /* 0: none of its runs and places holds anything */
    uint8_t bank;    /* where its places are, counted from 1; 0: nowhere */
    uint8_t used[2]; /* how many of them were ever in use */
    uint8_t next[2]; /* the run that has to go for a new one */
    uint8_t looks[2]; /* for neighbours: each one goes further, up to a limit */
} CPUTLBRuns;

/* The places of an MMU mode that have gone on to a page next to theirs last:
 * tlb_page_comes() */
typedef struct CPUTLBWalks {
    uint32_t last[2]; /* four of them: in a byte the number + 1 of each */
    uint32_t in_vain; /* pages that have come since one of them took one */
} CPUTLBWalks;
#endif

/*
 * Data elements that are shared between all MMU modes.
 */
typedef struct CPUTLBCommon {
    /*
     * Within dirty, for each bit N, modifications have been made to
     * mmu_idx N since the last time that mmu_idx was flushed.
     * Protected by tlb_c.lock.
     */
    uint16_t dirty;
    /*
     * Goes up whenever an entry is taken away or gets another meaning. What
     * has been found in the tables holds as long as this stands still.
     */
    size_t changes;
    /*
     * Statistics.  These are not lock protected, but are read and
     * written atomically.  This allows the monitor to print a snapshot
     * of the stats without interfering with the cpu.
     */
    size_t full_flush_count;
    size_t part_flush_count;
    size_t elide_flush_count;
} CPUTLBCommon;

/*
 * The entire softmmu tlb, for all MMU modes.
 * The meaning of each of the MMU modes is defined in the target code.
 * Since this is placed within CPUNegativeOffsetState, the smallest
 * negative offsets are at the end of the struct.
 */

typedef struct CPUTLB {
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    /* The banks are given out from the last one on: nothing ever touches the
     * memory of the others. */
    CPUTLBPlaces places[TLB_PLACE_BANKS];
    CPUTLBRuns runs[NB_MMU_MODES];
    CPUTLBWalks walks[NB_MMU_MODES];
#endif
    CPUTLBCommon c;
    CPUTLBDesc d[NB_MMU_MODES];
    CPUTLBDescFast f[NB_MMU_MODES];
} CPUTLB;

/* This will be used by TCG backends to compute offsets.  */
#define TLB_MASK_TABLE_OFS(IDX) \
    ((int)offsetof(ArchCPU, neg.tlb.f[IDX]) - (int)offsetof(ArchCPU, env))

#ifdef TCG_TARGET_HAS_RECENT_PAGES
#define TLB_PLACE_OFS                                                          \
    ((int)offsetof(ArchCPU, neg.tlb.places) - (int)offsetof(ArchCPU, env))
#define TLB_RUNS_OFS                                                           \
    ((int)offsetof(ArchCPU, neg.tlb.runs) - (int)offsetof(ArchCPU, env))
#endif

/*
 * This structure must be placed in ArchCPU immediately
 * before CPUArchState, as a field named "neg".
 */
typedef struct CPUNegativeOffsetState {
    CPUTLB tlb;
    IcountDecr icount_decr;
#ifdef TARGET_I386
    /* Zero only in an outermost run with a single exit and no observers,
     * where guarded register exits may run. It follows icount_decr, so
     * one 8-byte comparison also sees a pending exit request. */
    uint32_t x86_fast_guard;
#endif
    uint64_t run_exit; /* Where the current run ends, without a list. */
} CPUNegativeOffsetState;

/* Goes in front of "neg" and puts "env" at a multiple of the alignment that the
 * ArchCPU is allocated with. */
#define CPU_ENV_PADDING                                                        \
    uint8_t env_padding[UC_CPU_STATE_ALIGNMENT +                               \
                        ((0 - sizeof(CPUState) -                               \
                          sizeof(CPUNegativeOffsetState)) &                    \
                         (UC_CPU_STATE_ALIGNMENT - 1))]

#endif
