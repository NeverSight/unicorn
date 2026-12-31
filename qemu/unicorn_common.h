/* Modified by NeverD contributors, 2026-12-30: native register transfers. */
/* Modified by NeverD contributors, 2026-12-30: hardwired zero registers. */
/* Modified by NeverD contributors, 2026-12-19: release optional hook metadata. */
/* Modified by NeverD contributors, 2026-12-24: find_memory_mapping is defined in exec.c. */
/* Modified by NeverD contributors, 2026-12-25: what a run in a callback gives
 * back. */
/* Modified by NeverD contributors, 2026-12-27: the address of a fetch; pages
 * that no store has reached; whole physical addresses; the registers that a
 * translation depends on; the tables of the TLB go in one place.
 * Modified by NeverD contributors, 2026-12-28: free the use of the places. */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
#ifndef UNICORN_COMMON_H
#define UNICORN_COMMON_H

#include "exec/exec-all.h"
#include "tcg/tcg.h"
#include "qemu-common.h"
#include "exec/memory.h"
#include "exec/cpu_ldst.h"
#include "exec/uc_live_state.h"

// This header define common patterns/codes that will be included in all arch-sepcific
// codes for unicorns purposes.

void vm_start(struct uc_struct*);
void uc_publish_run(struct uc_struct *uc);
bool uc_fetch_again(struct uc_struct *uc, uintptr_t retaddr,
                    enum uc_fetched what);
void tcg_exec_init(struct uc_struct *uc, uint32_t tb_size);
bool unicorn_fill_tlb(CPUState *cs, vaddr address, int size,
                      MMUAccessType rw, int mmu_idx,
                      bool probe, uintptr_t retaddr);

// return true on success, false on failure
static inline bool cpu_physical_mem_read(AddressSpace *as, hwaddr addr,
                                            uint8_t *buf, hwaddr len)
{
    return cpu_physical_memory_rw(as, addr, (void *)buf, len, 0);
}

/* The MMU index that the guest makes an access of this kind with, or -1 if it
 * makes none. */
static inline int access_mmu_index(struct uc_struct *uc, uint32_t prot)
{
    CPUArchState *env = uc->cpu->env_ptr;
    const bool ifetch = prot == UC_PROT_EXEC;

#ifdef TARGET_S390X
    if (!ifetch && access_register_mode(env)) {
        return -1;
    }
#endif
    return cpu_mmu_index(env, ifetch);
}

static bool cpu_virtual_mem_read(struct uc_struct *uc, vaddr addr, uint32_t prot, uint8_t *buf, int len)
{
    MMUAccessType access_type;
    const MemoryRegion *mr;
    hwaddr paddr;
    void *hostptr;
    int mmu_idx = access_mmu_index(uc, prot);

    /*
     * Only page aligned access is allowed,
     * because tlb_fill() might change the mappings
     */
    assert((addr & TARGET_PAGE_MASK) == ((addr + len - 1) & TARGET_PAGE_MASK));

    if (mmu_idx < 0) {
        return false;
    }
    switch(prot) {
    case UC_PROT_READ:
        access_type = MMU_DATA_LOAD;
        break;
    case UC_PROT_WRITE:
        access_type = MMU_DATA_STORE;
        break;
    case UC_PROT_EXEC:
        access_type = MMU_INST_FETCH;
        break;
    default:
        return false;
    }

    hostptr = tlb_vaddr_to_host(uc->cpu->env_ptr, addr, access_type, mmu_idx);
    if (hostptr) {
        memcpy(buf, hostptr, len);
        return true;
    }
    /* No host address stands for a page that is accessed on a slower way: it
     * may have code or a watchpoint, or not permit the access. A device is not
     * asked for its bytes. */
    if (!tlb_vaddr_to_paddr(uc->cpu->env_ptr, addr, access_type, mmu_idx,
                            &paddr)) {
        return false;
    }
    mr = uc->memory_mapping(uc, paddr);
    return mr && mr->ram && (mr->perms & prot) &&
           uc->read_mem(&uc->address_space_memory, paddr, buf, len);
}

static bool cpu_virtual_to_physical(struct uc_struct *uc, vaddr addr, uint32_t prot, uint64_t *paddr)
{
    MMUAccessType access_type;
    int mmu_idx = access_mmu_index(uc, prot);

    if (mmu_idx < 0) {
        return false;
    }
    switch(prot) {
    case UC_PROT_READ:
        access_type = MMU_DATA_LOAD;
        break;
    case UC_PROT_WRITE:
        access_type = MMU_DATA_STORE;
        break;
    case UC_PROT_EXEC:
        access_type = MMU_INST_FETCH;
        break;
    default:
        return false;
    }

    return tlb_vaddr_to_paddr(uc->cpu->env_ptr, addr, access_type, mmu_idx,
                              paddr);
}

void tb_cleanup(struct uc_struct *uc);
void free_code_gen_buffer(struct uc_struct *uc);

/* Which registers the entries of a TLB were made with is the target's to say.
 * uc_context_restore() keeps the entries where those that go in have the same
 * values; the register API drops them where it changes one of them. Programs
 * have their own instructions for that. SAME(field) compares one of them. */
#define UC_SAME_FIELD(a, b, field)                                             \
    uc_same_bytes(&(a)->field, &(b)->field, sizeof((a)->field))

/* Most of them are a few words long, which takes less time than a call. */
static inline QEMU_ALWAYS_INLINE bool uc_same_bytes(const void *a,
                                                    const void *b, size_t size)
{
    uint64_t other = 0;
    size_t i;

    if (size > 64 || size % 4) {
        return !memcmp(a, b, size);
    }
    for (i = 0; i + 8 <= size; i += 8) {
        other |= ldq_he_p((const char *)a + i) ^ ldq_he_p((const char *)b + i);
    }
    if (i < size) {
        other |= (uint32_t)ldl_he_p((const char *)a + i) ^
                 (uint32_t)ldl_he_p((const char *)b + i);
    }
    return !other;
}

#define UC_WRITE_TRANSLATION_REG(env, mode, field, value)                      \
    do {                                                                       \
        const bool changed_ = (field) != (value);                              \
        (field) = (value);                                                     \
        if (changed_ && !((mode) & UC_MODE_CONTEXT_REGS)) {                    \
            tlb_flush(env_cpu(env));                                           \
        }                                                                      \
    } while (0)

/** Freeing common resources */
static void release_common(void *t)
{
    TCGPool *po, *to;
    TCGContext *s = (TCGContext *)t;
    CPUTLB *tlb = env_tlb((CPUArchState *)s->uc->cpu->env_ptr);
    int i;

    // Clear bps
    cpu_watchpoint_remove_all(CPU(s->uc->cpu), BP_CPU);
    cpu_breakpoint_remove_all(CPU(s->uc->cpu), BP_CPU);

    // Clean TCG.
#ifndef TCG_TARGET_SHARED_CONSTRAINTS
    if (s->tcg_op_defs) {
        g_free(s->tcg_op_defs->args_ct);
        g_free(s->tcg_op_defs->sorted_args);
        g_free(s->tcg_op_defs);
    }
#endif

    for (po = s->pool_first; po; po = to) {
        to = po->next;
        g_free(po);
    }
    tcg_pool_reset(s);
    if (s->custom_helper_infos) {
        g_hash_table_destroy(s->custom_helper_infos);
    }
    g_free(s->indirect_reg_alloc_order);
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    tlb_places_free(s);
#endif
    if (s->one_entry) {
        g_free((void *)s->one_entry->symfile_addr);
        g_free(s->one_entry);
    }
    g_tree_destroy(s->tree);

    // these function is not available outside qemu
    // so we keep them here instead of outside uc_close.
    address_space_destroy(&s->uc->address_space_memory);
    address_space_destroy(&s->uc->address_space_io);
    memory_free(s->uc);
    /* clean up uc->l1_map. */
    tb_cleanup(s->uc);
    /* clean up tcg_ctx->code_gen_buffer. */
    free_code_gen_buffer(s->uc);
    /* qemu/util/qht.c:264: map = qht_map_create(n_buckets); */
    qht_destroy(&s->tb_ctx.htable);
    for (i = 0; i < NB_MMU_MODES; i++) {
        g_free(tlb->d[i].storage);
    }

#if TCG_TARGET_REG_BITS == 32
    for(i = 0; i < s->nb_globals; i++) {
        TCGTemp *ts = &s->temps[i];
        if (ts->base_type == TCG_TYPE_I64) {
            if (ts->name && ((strcmp(ts->name+(strlen(ts->name)-2), "_0") == 0) ||
                        (strcmp(ts->name+(strlen(ts->name)-2), "_1") == 0))) {
                free((void *)ts->name);
            }
        }
    }
#endif
}

static inline void target_page_init(struct uc_struct* uc)
{
    uc->target_page_size = TARGET_PAGE_SIZE;
    uc->target_page_align = TARGET_PAGE_SIZE - 1;
}

static uc_err uc_set_tlb(struct uc_struct *uc, int mode)
{
    CPUClass *cc = uc->cpu->cc;
    bool initialized = cc->tlb_fill != NULL;

    switch (mode) {
    case UC_TLB_VIRTUAL:
        if (cc->tlb_fill == unicorn_fill_tlb) {
            return UC_ERR_OK;
        }
        cc->tlb_fill = unicorn_fill_tlb;
        break;
    case UC_TLB_CPU:
        if (cc->tlb_fill == cc->tlb_fill_cpu) {
            return UC_ERR_OK;
        }
        cc->tlb_fill = cc->tlb_fill_cpu;
        break;
    default:
        return UC_ERR_ARG;
    }
    /* The old provider's cached translations need not describe the same
     * pages or permissions. The first provider has no entries to retire. */
    if (initialized) {
        uc->tcg_flush_tlb(uc);
    }
    return UC_ERR_OK;
}

static void uc_keep_block_state(struct uc_struct *uc, uint64_t *state,
                                bool load)
{
    uc_block_state(uc->cpu->env_ptr, state, load);
}

/* In exec.c, next to the lookup it uses. */
MemoryRegion *find_memory_mapping(struct uc_struct *uc, hwaddr address);

void softfloat_init(void);
static inline void uc_common_init(struct uc_struct* uc)
{
    uc->read_mem = cpu_physical_mem_read;
    uc->read_mem_virtual = cpu_virtual_mem_read;
    uc->virtual_to_physical = cpu_virtual_to_physical;
    uc->keep_block_state = uc_keep_block_state;
    uc->tcg_exec_init = tcg_exec_init;
    uc->cpu_exec_init_all = cpu_exec_init_all;
    uc->vm_start = vm_start;
    uc->publish_run = uc_publish_run;
    uc->fetch_again = uc_fetch_again;
    uc->memory_map = memory_map;
    uc->memory_map_ptr = memory_map_ptr;
    uc->split_ram = memory_split_ram;
    uc->memory_unmap = memory_unmap;
    uc->memory_moveout = memory_moveout;
    uc->memory_movein = memory_movein;
    uc->protect_ram = memory_region_set_permissions;
    uc->target_page = target_page_init;
    uc->softfloat_initialize = softfloat_init;
    uc->tcg_flush_tlb = tcg_flush_softmmu_tlb;
    uc->memory_map_io = memory_map_io;
    uc->set_tlb = uc_set_tlb;
    uc->memory_mapping = find_memory_mapping;
    uc->memory_filter_subregions = memory_region_filter_subregions;
    uc->flatview_copy = flatview_copy;
    uc->memory_cow = memory_cow;

    if (!uc->release)
        uc->release = release_common;
}

#define CHECK_REG_TYPE(type) do {             \
    if (unlikely(*size < sizeof(type))) {     \
        return UC_ERR_OVERFLOW;               \
    }                                         \
    *size = sizeof(type);                     \
    ret = UC_ERR_OK;                          \
} while(0)

/* The API takes byte buffers. Transfer one guest-width integer in host
 * byte order, without assuming the caller provides a target_ulong object. */
static inline target_ulong uc_load_reg_word(const void *value)
{
    target_ulong word;

    memcpy(&word, value, sizeof(word));
    return word;
}

static inline void uc_store_reg_word(void *value, target_ulong word)
{
    memcpy(value, &word, sizeof(word));
}

/* Integer register banks with a hardwired zero at index 0. Its backing
 * slot is not architectural state, even in a saved context. Check the
 * width before discarding a write, just as for a writable register. */
static inline uc_err uc_read_gpr_with_zero(const target_ulong *regs,
                                           unsigned index, void *value,
                                           size_t *size)
{
    uc_err ret;

    CHECK_REG_TYPE(target_ulong);
    uc_store_reg_word(value, index ? regs[index] : 0);
    return ret;
}

static inline uc_err uc_write_gpr_with_zero(target_ulong *regs, unsigned index,
                                            const void *value, size_t *size)
{
    uc_err ret;

    CHECK_REG_TYPE(target_ulong);
    if (index) {
        regs[index] = uc_load_reg_word(value);
    }
    return ret;
}

#define CHECK_RET_DEPRECATE(ret, regid) do {                                    \
    if (ret == UC_ERR_ARG && !getenv("UC_IGNORE_REG_BREAK")) {                  \
        fprintf(stderr,                                                         \
        "WARNING: Your register accessing on id %"PRIu32" is deprecated "       \
        "and will get UC_ERR_ARG in the future release (2.2.0) because "        \
        "the accessing is either no-op or not defined. If you believe "         \
        "the register should be implemented or there is a bug, please "         \
        "submit an issue to https://github.com/unicorn-engine/unicorn. "        \
        "Set UC_IGNORE_REG_BREAK=1 to ignore this warning.\n",                  \
        regid);                                                                 \
        ret = UC_ERR_OK;                                                        \
    }                                                                           \
} while (0)

#endif
