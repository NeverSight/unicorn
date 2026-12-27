/* Original s390x EXECUTE tests, NeverD contributors, 2026-12-25. Licensed
 * under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* EXECUTE and its target are one instruction, at the address of the EXECUTE.
 * Hooks used to be told of it twice, a run counted it as two, and one that
 * ended between the two went on with the next instruction. */
enum { Code = 0x10000, Target = 0x10040, MaxAddresses = 16 };

/* aghi %r2, 1; ex %r1, 0(%r3); aghi %r2, 4; nopr; the target: aghi %r2, 16,
 * whose bits 8 to 15 the EXECUTE leaves alone with %r1 = 0 */
static const uint8_t code[] = {0xa7, 0x2b, 0,    1, 0x44, 0x10, 0x30,
                               0,    0xa7, 0x2b, 0, 4,    7,    7};
static const uint8_t target[] = {0xa7, 0x2b, 0, 16};
static const unsigned starts[] = {0, 4, 8, 12, 14}; /* and the end */
static const uint64_t sums[] = {0, 1, 17, 21, 21};
enum { Length = 4 };

static struct {
    unsigned instructions, blocks;
    uint64_t addresses[MaxAddresses];
    uint32_t sizes[MaxAddresses];
} told;

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    if (told.instructions < MaxAddresses) {
        told.addresses[told.instructions] = address;
        told.sizes[told.instructions] = size;
    }
    told.instructions++;
}

static void on_block(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    told.blocks++;
    TEST_CHECK(address != Target);
}

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static uc_engine *machine(int hooks)
{
    const uint64_t zero = 0, at = Target;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_mem_write(uc, Target, target, sizeof(target)));
    OK(uc_reg_write(uc, UC_S390X_REG_R1, &zero));
    OK(uc_reg_write(uc, UC_S390X_REG_R2, &zero));
    OK(uc_reg_write(uc, UC_S390X_REG_R3, &at));
    if (hooks & 1) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    }
    if (hooks & 2) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_block, NULL, 1, 0));
    }
    memset(&told, 0, sizeof(told));
    return uc;
}

/* A run of COUNT instructions ends where COUNT instructions end. */
static void test_s390x_execute_count(void)
{
    for (int hooks = 0; hooks < 4; hooks++) {
        for (int count = 1; count <= Length; count++) {
            uc_engine *uc = machine(hooks);
            uint64_t pc, sum;

            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, count));
            pc = read_reg(uc, UC_S390X_REG_PC);
            sum = read_reg(uc, UC_S390X_REG_R2);
            TEST_CHECK(pc == Code + starts[count] && sum == sums[count]);
            TEST_MSG("hooks %d, a run of %d: PC +%llx, R2 %llu", hooks, count,
                     (unsigned long long)(pc - Code), (unsigned long long)sum);
            OK(uc_close(uc));
        }
    }
}

/* Runs of one instruction do what one run does. */
static void test_s390x_execute_steps(void)
{
    for (int hooks = 0; hooks < 4; hooks++) {
        uc_engine *uc = machine(hooks);

        for (int step = 1; step <= Length; step++) {
            uint64_t pc = read_reg(uc, UC_S390X_REG_PC), sum;

            pc = step == 1 ? Code : pc;
            OK(uc_emu_start(uc, pc, Code + sizeof(code), 0, 1));
            pc = read_reg(uc, UC_S390X_REG_PC);
            sum = read_reg(uc, UC_S390X_REG_R2);
            TEST_CHECK(pc == Code + starts[step] && sum == sums[step]);
            TEST_MSG("hooks %d, step %d: PC +%llx, R2 %llu", hooks, step,
                     (unsigned long long)(pc - Code), (unsigned long long)sum);
        }
        OK(uc_close(uc));
    }
}

/* The hooks are told of each instruction once. */
static void test_s390x_execute_hooks(void)
{
    uc_engine *uc = machine(3);

    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(told.instructions == Length);
    TEST_MSG("%u instructions told", told.instructions);
    for (unsigned i = 0; i < Length; i++) {
        TEST_CHECK(told.addresses[i] == Code + starts[i] &&
                   told.sizes[i] == starts[i + 1] - starts[i]);
        TEST_MSG("instruction %u: +%llx, %u bytes", i,
                 (unsigned long long)(told.addresses[i] - Code), told.sizes[i]);
    }
    OK(uc_close(uc));
}

/* A code hook that writes the PC at the EXECUTE skips the target too. */
static void on_execute(uc_engine *uc, uint64_t address, uint32_t size,
                       void *user_data)
{
    const uint64_t next = Code + 8;

    OK(uc_reg_write(uc, UC_S390X_REG_PC, &next));
}

static void test_s390x_execute_skipped(void)
{
    uc_engine *uc = machine(0);
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_execute, NULL, Code + 4,
                   Code + 4));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_S390X_REG_R2) == 5);
    TEST_CHECK(read_reg(uc, UC_S390X_REG_PC) == Code + sizeof(code));
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_execute_count", test_s390x_execute_count},
             {"test_s390x_execute_steps", test_s390x_execute_steps},
             {"test_s390x_execute_hooks", test_s390x_execute_hooks},
             {"test_s390x_execute_skipped", test_s390x_execute_skipped},
             {NULL, NULL}};
