/*
 * Modified by NeverD contributors, 2026-12-19: size the initial block cache on demand.
 * Internal structs that QEMU exports to TCG
 * Modified by NeverD contributors, 2026-12-29: the exits of a block.
 *
 *  Copyright (c) 2003 Fabrice Bellard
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

#ifndef QEMU_TB_CONTEXT_H
#define QEMU_TB_CONTEXT_H

#include "qemu/thread.h"
#include "qemu/qht.h"

/* A short run starts with 4 KiB of buckets on a 64-bit host. On
 * collision pressure, grow directly to the normal translation cache. */
#define CODE_GEN_HTABLE_INITIAL  (1 << 8)
#define CODE_GEN_HTABLE_BITS     15
#define CODE_GEN_HTABLE_SIZE     (1 << CODE_GEN_HTABLE_BITS)

/* The exits of a block: see tcg_qemu_tb_exec. */
#define TB_EXIT_MASK      15
#define TB_EXIT_IDX0      0
#define TB_EXIT_IDX1      1
#define TB_EXIT_SIDE      2 /* the first in the middle of a block */
#define TB_SIDE_EXITS     12
#define TB_EXIT_IDXMAX    (TB_EXIT_SIDE + TB_SIDE_EXITS - 1)
#define TB_EXIT_UNLINKED  14
#define TB_EXIT_REQUESTED 15

typedef struct TranslationBlock TranslationBlock;
typedef struct TBContext TBContext;

struct TBContext {
    struct qht htable;

    /* statistics */
    unsigned tb_flush_count;
};

#endif
