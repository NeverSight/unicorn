/*
 * TCG Backend Data: load-store optimization only.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
/* Modified by NeverD contributors, 2026-12-25: the slow paths of questions,
 * tcg_out_question.
 * Modified by NeverD contributors, 2026-12-27: those of x86_sse and of
 * x86_ld_vec.
 * Modified by NeverD contributors, 2026-12-28: the place of an access.
 * Modified by NeverD contributors, 2026-12-29: what a slow path stores and
 * loads, and questions; exits from the middle of a block. */

typedef struct TCGLabelQemuLdst {
    bool question;          /* not an access: OI is what to ask uc_ask */
    bool is_ld;             /* qemu_ld: true, qemu_st: false */
    TCGMemOpIdx oi;
    TCGType type;           /* result type of a load */
    TCGReg addrlo_reg;      /* reg index for low word of guest virtual addr */
    TCGReg addrhi_reg;      /* reg index for high word of guest virtual addr */
    TCGReg datalo_reg;      /* reg index for low word to be loaded or stored */
    TCGReg datahi_reg;      /* reg index for high word to be loaded or stored */
    tcg_insn_unit *raddr;   /* gen code addr of the next IR of qemu_ld/st IR */
    tcg_insn_unit *label_ptr[2]; /* label pointers to be updated */
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    uint32_t place;       /* a FIND_PAGE */
    tcg_insn_unit *found; /* where it goes on with an answer; or NULL */
    tcg_insn_unit *counted; /* its jump behind the last turn; or NULL */
#endif
#ifdef TCG_TARGET_KEEPS_REGISTERS
    const TCGSlowPath *path; /* the registers it stores and loads, or NULL */
    uintptr_t side_exit; /* not an access: the value of an exit_tb, or 0, */
    uint64_t pc;         /* the PC that it leads to, */
    uint64_t next_pc;    /* and the one at which the block goes on */
#endif
#ifdef TCG_TARGET_SSE_SLOW_PATH
    uintptr_t sse_model;   /* not an access: the model of an x86_sse, */
    uint64_t sse_operands; /* its operands, */
    int sse_input;         /* the register of its integer, or -1, */
    int sse_result;        /* the register of its result, or -1, */
    TCGRegSet sse_live;    /* and the registers its call has to keep */
    uint64_t vec;          /* what x86_ld_vec or x86_st_vec moves, or 0 */
#endif
    QSIMPLEQ_ENTRY(TCGLabelQemuLdst) next;
} TCGLabelQemuLdst;


/*
 * Generate TB finalization at the end of block
 */

static bool tcg_out_qemu_ld_slow_path(TCGContext *s, TCGLabelQemuLdst *l);
static bool tcg_out_qemu_st_slow_path(TCGContext *s, TCGLabelQemuLdst *l);
#ifdef TCG_TARGET_HAS_QUESTIONS
static void tcg_out_question_slow_path(TCGContext *s, TCGLabelQemuLdst *l);
#endif
#ifdef TCG_TARGET_SSE_SLOW_PATH
static void tcg_out_sse_slow_path(TCGContext *s, TCGLabelQemuLdst *l);
static void tcg_out_x86_vec_slow_path(TCGContext *s, TCGLabelQemuLdst *l);
#endif

#ifdef TCG_TARGET_KEEPS_REGISTERS
static void tcg_out_side_exit_path(TCGContext *s, TCGLabelQemuLdst *l);
#endif

static int tcg_out_ldst_finalize(TCGContext *s)
{
    TCGLabelQemuLdst *lb;

    /* qemu_ld/st slow paths */
    QSIMPLEQ_FOREACH(lb, &s->ldst_labels, next) {
#ifdef TCG_TARGET_KEEPS_REGISTERS
        if (lb->side_exit) {
            tcg_out_side_exit_path(s, lb);
        } else
#endif
#ifdef TCG_TARGET_HAS_QUESTIONS
        if (lb->question) {
            tcg_out_question_slow_path(s, lb);
        } else
#endif
#ifdef TCG_TARGET_SSE_SLOW_PATH
        if (lb->sse_model) {
            tcg_out_sse_slow_path(s, lb);
        } else if (lb->vec) {
            tcg_out_x86_vec_slow_path(s, lb);
        } else
#endif
        if (lb->is_ld
            ? !tcg_out_qemu_ld_slow_path(s, lb)
            : !tcg_out_qemu_st_slow_path(s, lb)) {
            return -2;
        }

        /* Test for (pending) buffer overflow.  The assumption is that any
           one operation beginning below the high water mark cannot overrun
           the buffer completely.  Thus we can test for overflow after
           generating code without having to check during generation.  */
        if (unlikely((void *)s->code_ptr > s->code_gen_highwater)) {
            return -1;
        }
    }
    return 0;
}

/*
 * Allocate a new TCGLabelQemuLdst entry.
 */

static inline TCGLabelQemuLdst *new_ldst_label(TCGContext *s)
{
    TCGLabelQemuLdst *l = tcg_malloc(s, sizeof(*l));

    l->question = false;
#ifdef TCG_TARGET_HAS_RECENT_PAGES
    l->place = 0;
    l->found = NULL;
#endif
#ifdef TCG_TARGET_KEEPS_REGISTERS
    l->path = s->slow_path;
    l->side_exit = 0;
#endif
#ifdef TCG_TARGET_SSE_SLOW_PATH
    l->sse_model = 0;
    l->vec = 0;
#endif
    QSIMPLEQ_INSERT_TAIL(&s->ldst_labels, l, next);

    return l;
}
