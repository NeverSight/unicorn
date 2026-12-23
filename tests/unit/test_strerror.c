/* Original error message regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* Every error code has its own message, which names the code. */
static void test_strerror_names_every_error(void)
{
    static const struct {
        uc_err err;
        const char *name;
    } errors[] = {
#define E(x) {x, #x}
        E(UC_ERR_OK),           E(UC_ERR_NOMEM),
        E(UC_ERR_ARCH),         E(UC_ERR_HANDLE),
        E(UC_ERR_MODE),         E(UC_ERR_VERSION),
        E(UC_ERR_READ_UNMAPPED), E(UC_ERR_WRITE_UNMAPPED),
        E(UC_ERR_FETCH_UNMAPPED), E(UC_ERR_HOOK),
        E(UC_ERR_INSN_INVALID), E(UC_ERR_MAP),
        E(UC_ERR_WRITE_PROT),   E(UC_ERR_READ_PROT),
        E(UC_ERR_FETCH_PROT),   E(UC_ERR_ARG),
        E(UC_ERR_READ_UNALIGNED), E(UC_ERR_WRITE_UNALIGNED),
        E(UC_ERR_FETCH_UNALIGNED), E(UC_ERR_HOOK_EXIST),
        E(UC_ERR_RESOURCE),     E(UC_ERR_EXCEPTION),
        E(UC_ERR_OVERFLOW),     E(UC_ERR_MMU_READ),
        E(UC_ERR_MMU_WRITE),    E(UC_ERR_MMU_FETCH),
#undef E
    };

    TEST_CHECK(sizeof(errors) / sizeof(errors[0]) == UC_ERR_MMU_FETCH + 1);
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
        const char *message = uc_strerror(errors[i].err);
        TEST_CHECK(strstr(message, errors[i].name) != NULL);
        TEST_MSG("%s: \"%s\"", errors[i].name, message);
    }
}

TEST_LIST = {{"test_strerror_names_every_error",
              test_strerror_names_every_error},
             {NULL, NULL}};
