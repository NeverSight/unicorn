/* Original Thumb instruction tests, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-24: a context restored from a
 * code callback, and from a memory callback in or into an IT block; code
 * callbacks in an IT block. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
static int last_intno;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    last_intno = (int)intno;
    OK(uc_emu_stop(uc));
}

/* Runs one instruction, in Thumb state when thumb is set, with every
 * register pointing at writable memory; returns whether it was undefined,
 * which ends the run with UC_ERR_INSN_INVALID or raises EXCP_UDEF (1). */
static bool undefined(const uint8_t *code, size_t len, bool thumb)
{
    uc_err err;
    uc_engine *uc;
    uc_hook hook;
    uint32_t r = 0x20100;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A15));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, code, len));
    for (int i = 0; i < 13; i++) {
        OK(uc_reg_write(uc, UC_ARM_REG_R0 + i, &r));
    }
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    last_intno = -1;
    err = uc_emu_start(uc, code_start | (thumb ? 1 : 0), code_start + len, 0,
                       1);
    TEST_CHECK(err == UC_ERR_OK || err == UC_ERR_INSN_INVALID);
    OK(uc_close(uc));
    return err == UC_ERR_INSN_INVALID || last_intno == 1;
}

/* A Thumb store with the PC as its base register is UNDEFINED; they ran as
 * stores to the PC's address. An Arm store through the PC is defined. */
static void test_arm_t32_store_pc_base(void)
{
    static const uint8_t stores[][4] = {
        {0xcf, 0xf8, 0x04, 0x00}, /* str.w r0, [pc, #4] */
        {0x8f, 0xf8, 0x04, 0x00}, /* strb.w r0, [pc, #4] */
        {0xaf, 0xf8, 0x04, 0x00}, /* strh.w r0, [pc, #4] */
        {0x4f, 0xf8, 0x04, 0x0c}, /* str r0, [pc, #-4] */
        {0x4f, 0xf8, 0x01, 0x00}, /* str.w r0, [pc, r1] */
    };
    static const uint8_t arm_store[4] = {0x04, 0x00, 0x8f, 0xe5}; /* str r0, [pc, #4] */
    static const uint8_t t32_load[4] = {0xdf, 0xf8, 0x04, 0x00};  /* ldr.w r0, [pc, #4] */

    for (size_t i = 0; i < sizeof(stores) / sizeof(stores[0]); i++) {
        TEST_CHECK(undefined(stores[i], 4, true));
        TEST_MSG("store %u ran", (unsigned)i);
    }
    TEST_CHECK(!undefined(arm_store, 4, false));
    TEST_CHECK(!undefined(t32_load, 4, true));
}

/* Runs one Thumb instruction in M-class mode on the given model, or the
 * default when model is -1; returns whether it was undefined. */
static bool m_undefined(int model, const uint8_t *code)
{
    uc_engine *uc;
    uint32_t r = 0x20100;
    uc_err err;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS, &uc));
    if (model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, model));
    }
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, code_start, code, 4));
    for (int i = 0; i < 13; i++) {
        OK(uc_reg_write(uc, UC_ARM_REG_R0 + i, &r));
    }
    err = uc_emu_start(uc, code_start | 1, code_start + 4, 0, 1);
    TEST_CHECK(err == UC_ERR_OK || err == UC_ERR_INSN_INVALID);
    OK(uc_close(uc));
    return err == UC_ERR_INSN_INVALID;
}

/* In M-class mode the engine built a Cortex-M33 whatever model was set:
 * a Cortex-M0 ran Thumb-2 and a Cortex-M3 the DSP instructions. */
static void test_arm_cortex_m_models(void)
{
    static const uint8_t add_w[4] = {0x00, 0xeb, 0x01, 0x00};  /* add.w r0, r0, r1 */
    static const uint8_t sadd16[4] = {0x90, 0xfa, 0x01, 0xf0}; /* sadd16 r0, r0, r1 */
    static const uint8_t dmb[4] = {0xbf, 0xf3, 0x5f, 0x8f};    /* dmb sy */
    static const uint8_t cbz[4] = {0x08, 0xb1, 0x00, 0xbf};    /* cbz r0, .+6; nop */
    static const uint8_t it[4] = {0x08, 0xbf, 0x00, 0xbf};     /* it eq; nopeq */

    /* ARMv6-M: no Thumb-2 beyond BL, MSR, MRS and the barriers, and no
       CBZ, CBNZ or IT; the ARMv7-M Cortex-M3 has them */
    TEST_CHECK(m_undefined(UC_CPU_ARM_CORTEX_M0, add_w));
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_M0, dmb));
    TEST_CHECK(m_undefined(UC_CPU_ARM_CORTEX_M0, cbz));
    TEST_CHECK(m_undefined(UC_CPU_ARM_CORTEX_M0, it));
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_M3, cbz));
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_M3, it));
    /* ARMv7-M without the DSP extension, which the Cortex-M4 has */
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_M3, add_w));
    TEST_CHECK(m_undefined(UC_CPU_ARM_CORTEX_M3, sadd16));
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_M4, sadd16));
    /* the default, and a model of another profile as before, give the
       Cortex-M33 */
    TEST_CHECK(!m_undefined(-1, sadd16));
    TEST_CHECK(!m_undefined(UC_CPU_ARM_CORTEX_A15, sadd16));
}

/* YIELD and WFE, hints that spin loops use, stopped every AArch32 run
 * with UC_ERR_INSN_INVALID. */
static void test_arm_yield(void)
{
    static const uint8_t arm[8] = {0x01, 0xf0, 0x20, 0xe3,  /* yield */
                                   0x01, 0x00, 0x80, 0xe2}; /* add r0, r0, #1 */
    static const uint8_t arm_wfe[8] = {0x02, 0xf0, 0x20, 0xe3,  /* wfe */
                                       0x01, 0x00, 0x80, 0xe2};
    static const uint8_t thumb[4] = {0x10, 0xbf,            /* yield */
                                     0x01, 0x30};           /* adds r0, #1 */
    static const uint8_t thumb_wfe[4] = {0x20, 0xbf, 0x01, 0x30};
    static const struct {
        int mode, model;
        const uint8_t *code;
        size_t len;
    } cases[] = {
        {UC_MODE_ARM, UC_CPU_ARM_CORTEX_A15, arm, sizeof(arm)},
        {UC_MODE_ARM, UC_CPU_ARM_CORTEX_A15, arm_wfe, sizeof(arm_wfe)},
        {UC_MODE_THUMB, UC_CPU_ARM_CORTEX_A15, thumb, sizeof(thumb)},
        {UC_MODE_THUMB, UC_CPU_ARM_CORTEX_A15, thumb_wfe, sizeof(thumb_wfe)},
        {UC_MODE_THUMB | UC_MODE_MCLASS, UC_CPU_ARM_CORTEX_M33, thumb,
         sizeof(thumb)},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc;
        uint32_t r0 = 0, pc = 0;
        bool thumb_mode = cases[i].mode & UC_MODE_THUMB;

        OK(uc_open(UC_ARCH_ARM, cases[i].mode, &uc));
        OK(uc_ctl_set_cpu_model(uc, cases[i].model));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, code_start, cases[i].code, cases[i].len));
        OK(uc_reg_write(uc, UC_ARM_REG_R0, &r0));
        OK(uc_emu_start(uc, code_start | thumb_mode, code_start + cases[i].len,
                        0, 0));
        OK(uc_reg_read(uc, UC_ARM_REG_R0, &r0));
        OK(uc_reg_read(uc, UC_ARM_REG_PC, &pc));
        TEST_CHECK(r0 == 1 && pc == code_start + cases[i].len);
        TEST_MSG("case %u: r0 %u pc %x", (unsigned)i, r0, pc);
        OK(uc_close(uc));
    }
}

/* A run whose exit address starts a Thumb block, here the target of a
 * branch, stops in the block's entry check, which set the PC from the
 * block's address and so cleared the Thumb state: a run resumed from the
 * state then took the Thumb code as Arm code. */
static void test_arm_thumb_exit_keeps_state(void)
{
    static const uint8_t code[8] = {0x00, 0xe0,  /* b.n 0x10004 */
                                    0x01, 0x30,  /* adds r0, #1 */
                                    0x01, 0x31,  /* adds r1, #1 */
                                    0x01, 0x32}; /* adds r2, #1 */
    uc_engine *uc;
    uint32_t r1 = 0, r2 = 0, pc = 0, cpsr = 0;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB, &uc));
    OK(uc_mem_map(uc, 0x10000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x10000, code, sizeof(code)));
    OK(uc_emu_start(uc, 0x10001, 0x10004, 0, 0));
    OK(uc_reg_read(uc, UC_ARM_REG_PC, &pc));
    OK(uc_reg_read(uc, UC_ARM_REG_CPSR, &cpsr));
    OK(uc_reg_read(uc, UC_ARM_REG_R1, &r1));
    TEST_CHECK(pc == 0x10004 && (cpsr & 0x20) && r1 == 0);
    TEST_MSG("pc %x cpsr %x r1 %u", pc, cpsr, r1);
    OK(uc_emu_start(uc, pc | ((cpsr >> 5) & 1), 0x10008, 0, 0));
    OK(uc_reg_read(uc, UC_ARM_REG_R1, &r1));
    OK(uc_reg_read(uc, UC_ARM_REG_R2, &r2));
    TEST_CHECK(r1 == 1 && r2 == 1);
    TEST_MSG("resumed: r1 %u r2 %u", r1, r2);
    OK(uc_close(uc));
}

static uc_context *thumb_restore_ctx;
static int thumb_restore_calls, thumb_restore_at;

static void thumb_restore_cb(uc_engine *uc, uint64_t address, uint32_t size,
                             void *user_data)
{
    if (thumb_restore_calls++ == thumb_restore_at) {
        OK(uc_context_restore(uc, thumb_restore_ctx));
    }
}

/* A context restored from a code callback goes on from its PC, which is
 * the instruction's own address when the callback runs for that one: the
 * block then goes on without running the callback again, though the PC
 * has the Thumb bit. */
static void test_arm_thumb_context_restore_in_hook(void)
{
    static const uint8_t code[10] = {0x01, 0x30, 0x01, 0x30,  /* adds r0, #1 */
                                     0x01, 0x31, 0x01, 0x31,  /* adds r1, #1 */
                                     0x01, 0x31};
    static const struct {
        int at, calls;
    } cases[] = {{2, 8}, {0, 5}};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc;
        uc_hook hook;
        uint32_t r0 = 0, r1 = 0, pc = 0x10001;

        OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB, &uc));
        OK(uc_mem_map(uc, 0x10000, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, 0x10000, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_ARM_REG_PC, &pc));
        OK(uc_context_alloc(uc, &thumb_restore_ctx));
        OK(uc_context_save(uc, thumb_restore_ctx));
        thumb_restore_calls = 0;
        thumb_restore_at = cases[i].at;
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, thumb_restore_cb, NULL, 1, 0));
        OK(uc_emu_start(uc, 0x10001, 0x10000 + sizeof(code), 0, 0));
        OK(uc_reg_read(uc, UC_ARM_REG_R0, &r0));
        OK(uc_reg_read(uc, UC_ARM_REG_R1, &r1));
        TEST_CHECK(r0 == 2 && r1 == 3 && thumb_restore_calls == cases[i].calls);
        TEST_MSG("restore at %d: r0 %u r1 %u calls %d", cases[i].at, r0, r1,
                 thumb_restore_calls);
        OK(uc_context_free(thumb_restore_ctx));
        OK(uc_close(uc));
    }
}

static uc_context *thumb_it_ctx;
static int thumb_it_reads;

static void thumb_it_mem_cb(uc_engine *uc, uc_mem_type type, uint64_t address,
                            int size, int64_t value, void *user_data)
{
    switch (thumb_it_reads++) {
    case 0:
        /* ldrne, in the IT block */
        OK(uc_context_save(uc, thumb_it_ctx));
        break;
    case 1:
        /* ldr, after it */
        OK(uc_context_restore(uc, thumb_it_ctx));
        break;
    }
}

/* A memory callback that restores a context saved in an IT block goes on
 * from its PC in that IT block: the access does not go on, so its block's
 * own IT state does not replace the context's. Outside the IT block, ADDS
 * would clear the carry that ADDNE keeps. */
static void test_arm_thumb_context_restore_it_state(void)
{
    static const uint8_t code[] = {
        0x01, 0x23, /* movs r3, #1 */
        0x1c, 0xbf, /* itt ne */
        0x11, 0x68, /* ldrne r1, [r2] */
        0x01, 0x34, /* addne r4, #1 */
        0x15, 0x68, /* ldr r5, [r2] */
        0x00, 0xbf, /* nop */
    };
    uc_engine *uc;
    uc_hook hook;
    uint32_t r2 = 0x20000, r4 = 0, cpsr;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB, &uc));
    OK(uc_mem_map(uc, 0x10000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x10000, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_ARM_REG_R2, &r2));
    OK(uc_reg_read(uc, UC_ARM_REG_CPSR, &cpsr));
    cpsr |= 1u << 29; /* C */
    OK(uc_reg_write(uc, UC_ARM_REG_CPSR, &cpsr));
    OK(uc_context_alloc(uc, &thumb_it_ctx));
    thumb_it_reads = 0;
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, thumb_it_mem_cb, NULL, 1, 0));
    OK(uc_emu_start(uc, 0x10001, 0x10000 + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_ARM_REG_R4, &r4));
    OK(uc_reg_read(uc, UC_ARM_REG_CPSR, &cpsr));
    TEST_CHECK(thumb_it_reads == 4 && r4 == 1 && (cpsr & (1u << 29)));
    TEST_MSG("reads %d r4 %u cpsr %08x", thumb_it_reads, r4, cpsr);
    OK(uc_context_free(thumb_it_ctx));
    OK(uc_close(uc));
}

static uc_context *thumb_it_mem_ctx;
static int thumb_it_mem_reads;

static void thumb_it_mem_restore_cb(uc_engine *uc, uc_mem_type type,
                                    uint64_t address, int size, int64_t value,
                                    void *user_data)
{
    if (thumb_it_mem_reads++ == 0) {
        OK(uc_context_restore(uc, thumb_it_mem_ctx));
    }
}

/* A memory callback in an IT block that restores a context ends the
 * access and goes on from the context's PC at once. The IT block has no
 * exit check, so its block went on and the PC moved past the restored one. */
static void test_arm_thumb_restore_in_it_access(void)
{
    static const uint8_t code[] = {
        0x01, 0x34, /* adds r4, #1 */
        0x01, 0x23, /* movs r3, #1 */
        0x1c, 0xbf, /* itt ne */
        0x11, 0x68, /* ldrne r1, [r2] */
        0x01, 0x35, /* addne r5, #1 */
        0x00, 0xbf, /* nop */
    };
    uc_engine *uc;
    uc_hook hook;
    uint32_t r2 = 0x20000, r4 = 0, r5 = 0, pc = 0x10001;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB, &uc));
    OK(uc_mem_map(uc, 0x10000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x10000, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_ARM_REG_R2, &r2));
    OK(uc_reg_write(uc, UC_ARM_REG_PC, &pc));
    OK(uc_context_alloc(uc, &thumb_it_mem_ctx));
    OK(uc_context_save(uc, thumb_it_mem_ctx));
    thumb_it_mem_reads = 0;
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, thumb_it_mem_restore_cb, NULL,
                   1, 0));
    OK(uc_emu_start(uc, 0x10001, 0x10000 + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_ARM_REG_R4, &r4));
    OK(uc_reg_read(uc, UC_ARM_REG_R5, &r5));
    TEST_CHECK(thumb_it_mem_reads == 2 && r4 == 1 && r5 == 1);
    TEST_MSG("reads %d r4 %u r5 %u", thumb_it_mem_reads, r4, r5);
    OK(uc_context_free(thumb_it_mem_ctx));
    OK(uc_close(uc));
}

typedef struct ThumbItHookData {
    uc_context *context;
    uint64_t save_at, restore_at;
    int calls[8];
} ThumbItHookData;

static void thumb_it_hook_cb(uc_engine *uc, uint64_t address, uint32_t size,
                             void *user_data)
{
    ThumbItHookData *data = user_data;
    const int index = (int)(address - 0x10000) / 2;

    if (index < 0 || index >= 8 || data->calls[index]++) {
        return;
    }
    if (address == data->save_at) {
        OK(uc_context_save(uc, data->context));
    } else if (address == data->restore_at) {
        OK(uc_context_restore(uc, data->context));
    }
}

static void thumb_it_hook_run(const uint8_t *code, size_t size,
                              ThumbItHookData *data, uint32_t *regs)
{
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB, &uc));
    OK(uc_mem_map(uc, 0x10000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x10000, code, size));
    OK(uc_context_alloc(uc, &data->context));
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, thumb_it_hook_cb, data, 1, 0));
    OK(uc_emu_start(uc, 0x10001, 0x10000 + size, 0, 0));
    OK(uc_reg_read(uc, UC_ARM_REG_R4, &regs[0]));
    OK(uc_reg_read(uc, UC_ARM_REG_R5, &regs[1]));
    OK(uc_reg_read(uc, UC_ARM_REG_R6, &regs[2]));
    OK(uc_context_free(data->context));
    OK(uc_close(uc));
}

/* A code callback in an IT block sees the IT state, which the block keeps
 * to itself: a context saved there and restored later goes on in the IT
 * block, where the else instruction stays skipped. */
static void test_arm_thumb_it_state_in_code_callback(void)
{
    static const uint8_t code[] = {
        0x01, 0x23, /* movs r3, #1 */
        0x14, 0xbf, /* ite ne */
        0x01, 0x34, /* addne r4, #1: saved here */
        0x01, 0x35, /* addeq r5, #1 */
        0x01, 0x36, /* adds r6, #1: restored here */
        0x00, 0xbf, /* nop */
    };
    ThumbItHookData data = {.save_at = 0x10004, .restore_at = 0x10008};
    uint32_t regs[3];

    thumb_it_hook_run(code, sizeof(code), &data, regs);
    TEST_CHECK(data.calls[2] == 2 && regs[0] == 1 && regs[1] == 0 &&
               regs[2] == 1);
    TEST_MSG("addne calls %d r4 %u r5 %u r6 %u", data.calls[2], regs[0],
             regs[1], regs[2]);
}

/* A code callback in an IT block that restores a context goes on from its
 * PC at once, not after the IT block, by when the PC had moved on. */
static void test_arm_thumb_restore_in_it_block(void)
{
    static const uint8_t code[] = {
        0x01, 0x23, /* movs r3, #1: saved here */
        0x1c, 0xbf, /* itt ne */
        0x01, 0x34, /* addne r4, #1: restored here */
        0x01, 0x35, /* addne r5, #1 */
        0x00, 0xbf, /* nop */
    };
    ThumbItHookData data = {.save_at = 0x10000, .restore_at = 0x10004};
    uint32_t regs[3];

    thumb_it_hook_run(code, sizeof(code), &data, regs);
    TEST_CHECK(data.calls[0] == 2 && regs[0] == 1 && regs[1] == 1);
    TEST_MSG("movs calls %d r4 %u r5 %u", data.calls[0], regs[0], regs[1]);
}

TEST_LIST = {{"test_arm_t32_store_pc_base", test_arm_t32_store_pc_base},
             {"test_arm_yield", test_arm_yield},
             {"test_arm_cortex_m_models", test_arm_cortex_m_models},
             {"test_arm_thumb_exit_keeps_state", test_arm_thumb_exit_keeps_state},
             {"test_arm_thumb_context_restore_in_hook",
              test_arm_thumb_context_restore_in_hook},
             {"test_arm_thumb_context_restore_it_state",
              test_arm_thumb_context_restore_it_state},
             {"test_arm_thumb_restore_in_it_access",
              test_arm_thumb_restore_in_it_access},
             {"test_arm_thumb_it_state_in_code_callback",
              test_arm_thumb_it_state_in_code_callback},
             {"test_arm_thumb_restore_in_it_block",
              test_arm_thumb_restore_in_it_block},
             {NULL, NULL}};
