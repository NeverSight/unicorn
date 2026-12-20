/* By Dang Hoang Vu <dang.hvu -at- gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */

/* Modified by NeverD contributors, 2026-12-19: track external RAM aliases. */

#ifndef UC_QEMU_H
#define UC_QEMU_H

struct uc_struct;

#define OPC_BUF_SIZE 640

#include "sysemu/sysemu.h"
#include "sysemu/cpus.h"
#include "exec/cpu-common.h"
#include "exec/memory.h"

#include "qemu/thread.h"
#include "hw/core/cpu.h"

#include "vl.h"

// This struct is originally from qemu/include/exec/ramblock.h
// Temporarily moved here since there is circular inclusion.
struct RAMBlock {
    struct MemoryRegion *mr;
    uint8_t *host;
    ram_addr_t offset;
    ram_addr_t used_length;
    ram_addr_t max_length;
    uint32_t flags;
    unsigned host_aliases;
    /* Shared only by pieces of a split anonymous allocation. */
    struct RAMBacking *backing;
#ifdef __linux__
    struct RAMPagePool *pool;
#endif
    /* RCU-enabled, writes protected by the ramlist lock */
    QLIST_ENTRY(RAMBlock) next;
    size_t page_size;
};

/* Intersect host bytes with one RAM block without forming a one-past
 * pointer. Aliases can start at unrelated offsets within a guest page. */
static inline ram_addr_t ramblock_host_overlap(const RAMBlock *block,
                                              uintptr_t host, ram_addr_t size,
                                              ram_addr_t *start)
{
    uintptr_t base = (uintptr_t)block->host;
    uintptr_t first = host > base ? host : base;
    ram_addr_t offset = first - base;
    ram_addr_t skip = first - host;
    if (offset >= block->used_length || skip >= size) {
        return 0;
    }
    if (start) {
        *start = block->offset + offset;
    }
    return block->used_length - offset < size - skip
               ? block->used_length - offset
               : size - skip;
}

typedef struct {
    MemoryRegion *mr;
    void *buffer;
    hwaddr addr;
    hwaddr len;
} BounceBuffer;

// This struct is originally from qemu/include/exec/ramlist.h
typedef struct RAMList {
    bool freed;
    RAMBlock *mru_block;
    RAMBlock *last_block;
    QLIST_HEAD(, RAMBlock) blocks;
#ifdef __linux__
    QLIST_HEAD(, RAMPagePool) available;
    bool no_guard_pool;
#endif
} RAMList;

#endif
