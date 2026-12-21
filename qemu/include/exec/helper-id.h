/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Copyright (C) 2026 NeverD contributors
 *
 * Emit the same target-specific indices in helper generators and the
 * descriptor table. Inline hooks are runtime callbacks and have no ID.
 */
#ifndef EXEC_HELPER_ID_H
#define EXEC_HELPER_ID_H

#include "exec/helper-head.h"

#define TCG_HELPER_ID(name) glue(TCG_HELPER_ID_, name)

enum {
#define DEF_HELPER_FLAGS_0(name, ...) TCG_HELPER_ID(name),
#define DEF_HELPER_FLAGS_1 DEF_HELPER_FLAGS_0
#define DEF_HELPER_FLAGS_2 DEF_HELPER_FLAGS_0
#define DEF_HELPER_FLAGS_3 DEF_HELPER_FLAGS_0
#define DEF_HELPER_FLAGS_4 DEF_HELPER_FLAGS_0
#define DEF_HELPER_FLAGS_5 DEF_HELPER_FLAGS_0
#define DEF_HELPER_FLAGS_6 DEF_HELPER_FLAGS_0
#define DEF_HELPER_FLAGS_7 DEF_HELPER_FLAGS_0
#include "helper.h"
#include "accel/tcg/tcg-runtime.h"
#undef DEF_HELPER_FLAGS_0
#undef DEF_HELPER_FLAGS_1
#undef DEF_HELPER_FLAGS_2
#undef DEF_HELPER_FLAGS_3
#undef DEF_HELPER_FLAGS_4
#undef DEF_HELPER_FLAGS_5
#undef DEF_HELPER_FLAGS_6
#undef DEF_HELPER_FLAGS_7
    TCG_HELPER_ID_COUNT
};

#endif /* EXEC_HELPER_ID_H */
