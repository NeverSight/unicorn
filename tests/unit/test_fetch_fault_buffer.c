/* Original code buffer regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"
#include <string.h>

/* A run that ends fetching code from a page it may not execute leaves a
 * translation half done. That block's space went back to the code buffer
 * only at the next flush, about 190 bytes per fault: memory grew with the
 * number of such runs. */

#define FAULTS 100000

#ifdef __linux__
static long resident_kb(void)
{
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    long kb = -1;

    while (f && fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "VmRSS:", 6)) {
            kb = atol(line + 6);
        }
    }
    if (f) {
        fclose(f);
    }
    return kb;
}
#endif

/* nop; inc eax; call 0x2000, where the page may be read but not executed */
static void test_fetch_faults_keep_buffer(void)
{
    static const char code[] = "\x90\x40\xe8\xf9\x0f\x00\x00";
    uc_engine *uc;
    int faults = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code) - 1));
    OK(uc_mem_map(uc, 0x2000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, 0x100000, 0x10000, UC_PROT_ALL));
#ifdef __linux__
    long before = 0;
#endif
    for (int i = 0; i < FAULTS; i++) {
        uint32_t esp = 0x108000;

        OK(uc_reg_write(uc, UC_X86_REG_ESP, &esp));
        if (uc_emu_start(uc, 0x1000, 0x9000, 0, 20000) == UC_ERR_FETCH_PROT) {
            faults++;
        }
#ifdef __linux__
        /* Measure after the first runs have touched their pages. */
        if (i == 1000) {
            before = resident_kb();
        }
#endif
    }
    TEST_CHECK(faults == FAULTS);
#ifdef __linux__
    /* About 18 MB before the fix. */
    long grown = resident_kb() - before;
    TEST_CHECK(grown < 4 * 1024);
    TEST_MSG("resident memory grew by %ld kB", grown);
#endif
    OK(uc_close(uc));
}

TEST_LIST = {{"test_fetch_faults_keep_buffer", test_fetch_faults_keep_buffer},
             {NULL, NULL}};
