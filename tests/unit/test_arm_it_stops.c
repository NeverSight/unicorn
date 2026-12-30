/* Original tests of runs that end, begin and are redirected inside Thumb IT
 * blocks, NeverD contributors, 2026-12-25. Licensed under the same terms as
 * the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

/* The condition of an instruction in an IT block is part of the CPU's state,
 * so a run can end in front of each of them and go on there. A stop used to
 * wait for the end of the block, where it could get lost.
 *
 * Every program is: cmp r0, #0; IT EQ with one of its 15 masks; 1 to 4
 * instructions that add 1, 2, 4 and 8 to R4 or that load; three that add 1
 * to R6. */
enum {
    Code = 0x10000,
    Far = 0x10400, /* eight more that add 1 to R6 */
    Data = 0x20000,
    Behind = 3,
    Max = 2 + 4 + Behind,
    Shapes = 15 * 2, /* the masks, with a condition that holds and one not */
};

static struct {
    uint16_t code[Max];
    unsigned length, conditional; /* instructions */
    bool executed[Max];
    uint32_t r4[Max + 1]; /* in front of each instruction */
    unsigned count;       /* the executed ones */
} p;

static uint64_t address(unsigned instruction)
{
    return Code + 2 * (uint64_t)instruction;
}

static void make_program(unsigned shape, bool loads)
{
    const unsigned mask = 1 + shape / 2;
    const bool holds = shape & 1;

    memset(&p, 0, sizeof(p));
    p.conditional = 4;
    for (unsigned bits = mask; !(bits & 1); bits >>= 1) {
        p.conditional--;
    }
    p.length = 2 + p.conditional + Behind;
    p.code[0] = holds ? 0x2800 : 0x2801; /* cmp r0, #0 or #1 */
    p.code[1] = 0xbf00 | mask;
    for (unsigned i = 0; i < p.length; i++) {
        const unsigned place = i - 2;
        const bool inside = i >= 2 && place < p.conditional;

        /* EQ ends with 0, like the mask bit of an instruction that is
         * executed if the condition holds. */
        p.executed[i] =
            !inside || (place && (mask >> (4 - place) & 1)) != holds;
        p.count += p.executed[i];
        if (inside) {
            /* adds r4, #n; ldr r3, [r1] */
            p.code[i] = loads ? 0x680b : 0x3400 | 1 << place;
        } else if (i >= 2) {
            p.code[i] = 0x3601; /* adds r6, #1 */
        }
        p.r4[i + 1] =
            p.r4[i] + (inside && p.executed[i] && !loads ? 1u << place : 0);
    }
}

static struct {
    unsigned told;
    uint64_t last;
    unsigned stop_at; /* the instruction that is told to be stopped at */
    unsigned from;    /* the instruction whose hook writes the PC */
    uint64_t to;
} h;

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    h.last = at;
    if (++h.told == h.stop_at) {
        OK(uc_emu_stop(uc));
    }
    if (h.to && at == address(h.from)) {
        const uint32_t pc = (uint32_t)h.to | 1;

        h.to = 0;
        OK(uc_reg_write(uc, UC_ARM_REG_PC, &pc));
    }
}

static uc_engine *machine(bool hooked)
{
    const uint32_t zero = 0, data = Data;
    uint16_t more[8];
    uc_engine *uc;
    uc_hook hook;

    for (unsigned i = 0; i < 8; i++) {
        more[i] = 0x3601;
    }
    OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB, &uc));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    arm_write_halfwords(uc, Code, p.code, Max);
    arm_write_halfwords(uc, Far, more, sizeof(more) / sizeof(*more));
    OK(uc_reg_write(uc, UC_ARM_REG_R0, &zero));
    OK(uc_reg_write(uc, UC_ARM_REG_R1, &data));
    if (hooked) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    }
    memset(&h, 0, sizeof(h));
    return uc;
}

static uint32_t read_reg(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void check_end(uc_engine *uc, unsigned shape, const char *what,
                      unsigned where)
{
    const uint32_t r4 = read_reg(uc, UC_ARM_REG_R4);
    const uint32_t r6 = read_reg(uc, UC_ARM_REG_R6);
    const uint32_t pc = read_reg(uc, UC_ARM_REG_PC);

    TEST_CHECK(r4 == p.r4[p.length] && r6 == Behind && pc == address(p.length));
    TEST_MSG("shape %u, %s %u: R4 %x, not %x; R6 %u, PC +%x", shape, what,
             where, r4, p.r4[p.length], r6, pc - Code);
}

/* A stop leaves in front of the instruction it is asked for at. */
static void test_arm_it_stop(void)
{
    for (unsigned shape = 0; shape < Shapes; shape++) {
        make_program(shape, false);
        for (unsigned i = 0, told = 0; i < p.length; i++) {
            uc_engine *uc;
            uint32_t pc, r4;

            if (!p.executed[i]) {
                continue; /* hooks are not told of it */
            }
            uc = machine(true);
            h.stop_at = ++told;
            OK(uc_emu_start(uc, Code | 1, address(p.length), 0, 0));
            pc = read_reg(uc, UC_ARM_REG_PC);
            r4 = read_reg(uc, UC_ARM_REG_R4);
            TEST_CHECK(pc == address(i) && h.told == told && r4 == p.r4[i]);
            TEST_MSG("shape %u, stop at %u: PC +%x, %u told, R4 %x, not %x",
                     shape, i, pc - Code, h.told, r4, p.r4[i]);
            OK(uc_emu_start(uc, pc | 1, address(p.length), 0, 0));
            TEST_CHECK(h.told == p.count + 1);
            check_end(uc, shape, "going on at", i);
            OK(uc_close(uc));
        }
    }
}

/* A run of COUNT instructions executes as many, and those that the condition
 * excludes are none. */
static void test_arm_it_count(void)
{
    for (unsigned shape = 0; shape < 2 * Shapes; shape++) {
        const bool hooked = shape % 2;

        make_program(shape / 2, false);
        for (unsigned step = 1; step < p.count; step++) {
            uc_engine *uc = machine(hooked);
            unsigned runs = 0;

            for (uint32_t pc = Code; pc != address(p.length) && runs < 20;
                 runs++) {
                OK(uc_emu_start(uc, pc | 1, address(p.length), 0, step));
                pc = read_reg(uc, UC_ARM_REG_PC);
            }
            TEST_CHECK(runs == (p.count + step - 1) / step &&
                       (!hooked || h.told == p.count));
            TEST_MSG("shape %u, %s: %u runs of %u for %u instructions, "
                     "%u told",
                     shape / 2, hooked ? "hooked" : "not hooked", runs, step,
                     p.count, h.told);
            check_end(uc, shape / 2, "in steps of", step);
            OK(uc_close(uc));
        }
    }
}

/* The instruction at a PC that a hook writes has the condition of its place in
 * the block, and behind the block none. */
static void test_arm_it_new_pc(void)
{
    for (unsigned shape = 0; shape < Shapes; shape++) {
        make_program(shape, false);
        for (unsigned from = 2; from < 2 + p.conditional; from++) {
            for (unsigned to = from; to <= p.length; to++) {
                const bool far_away = to == p.length;
                const unsigned end =
                    2 + p.conditional > to ? 2 + p.conditional : to;
                const uint32_t expected4 =
                    p.r4[from] + (far_away ? 0 : p.r4[p.length] - p.r4[to]);
                const uint32_t expected6 = far_away ? 8 : p.length - end;
                uint32_t r4, r6;
                uc_engine *uc;

                if (!p.executed[from]) {
                    continue;
                }
                uc = machine(true);
                h.from = from;
                h.to = far_away ? Far : address(to);
                OK(uc_emu_start(uc, Code | 1,
                                far_away ? Far + 16 : address(p.length), 0, 0));
                r4 = read_reg(uc, UC_ARM_REG_R4);
                r6 = read_reg(uc, UC_ARM_REG_R6);
                TEST_CHECK(r4 == expected4 && r6 == expected6);
                TEST_MSG("shape %u, from %u to %u%s: R4 %x, not %x; R6 %u, "
                         "not %u",
                         shape, from, to, far_away ? " (far away)" : "", r4,
                         expected4, r6, expected6);
                OK(uc_close(uc));
            }
        }
    }
}

/* A callback that leaves the IT block for a run of its own and puts back what
 * it has found has written no IT state: a PC that it writes then is in no
 * block. One that it has written does go with the PC. */
static struct {
    bool own_state; /* a state of its own goes with the new PC */
    bool done;
} w;

enum {
    ItMask = 0x0600fc00,
    ItHigher = 0x8800, /* one more instruction, if C is set and Z is not */
    Carry = 0x20000000,
};

static void on_code_restore(uc_engine *uc, uint64_t at, uint32_t size,
                            void *user_data)
{
    const uint32_t far_away = Far | 1;
    uint32_t cpsr, outside, r6;

    if (w.done || at != address(h.from)) {
        return;
    }
    w.done = true;
    OK(uc_reg_read(uc, UC_ARM_REG_CPSR, &cpsr));
    OK(uc_reg_read(uc, UC_ARM_REG_R6, &r6));
    outside = cpsr & ~(uint32_t)ItMask;
    OK(uc_reg_write(uc, UC_ARM_REG_CPSR, &outside));
    OK(uc_emu_start(uc, Far | 1, Far + 4, 0, 0));
    OK(uc_reg_write(uc, UC_ARM_REG_R6, &r6));
    if (w.own_state) {
        cpsr = (outside & ~(uint32_t)Carry) | ItHigher;
    }
    OK(uc_reg_write(uc, UC_ARM_REG_CPSR, &cpsr));
    OK(uc_reg_write(uc, UC_ARM_REG_PC, &far_away));
}

static void test_arm_it_restored(void)
{
    for (unsigned shape = 0; shape < 2 * Shapes; shape++) {
        const bool own_state = shape % 2;

        make_program(shape / 2, false);
        for (unsigned from = 2; from < 2 + p.conditional; from++) {
            uint32_t r6;
            uc_engine *uc;
            uc_hook hook;

            if (!p.executed[from]) {
                continue;
            }
            uc = machine(false);
            h.from = from;
            w.done = false;
            w.own_state = own_state;
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code_restore, NULL, 1,
                           0));
            OK(uc_emu_start(uc, Code | 1, Far + 16, 0, 0));
            r6 = read_reg(uc, UC_ARM_REG_R6);
            TEST_CHECK(r6 == (own_state ? 7 : 8));
            TEST_MSG("shape %u, from %u, %s state: %u of 8 instructions",
                     shape / 2, from, own_state ? "its own" : "the restored",
                     r6);
            OK(uc_close(uc));
        }
    }
}

/* A load whose memory is mapped only when it has failed, or whose hook stops
 * the run. */
static void on_read(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                    int64_t value, void *user_data)
{
    if (++h.told == h.stop_at) {
        OK(uc_emu_stop(uc));
    }
}

static void test_arm_it_access(void)
{
    for (unsigned shape = 0; shape < Shapes; shape++) {
        unsigned loads = 0;

        make_program(shape, true);
        for (unsigned i = 2; i < 2 + p.conditional; i++) {
            uc_engine *uc;
            uc_hook hook;
            uint32_t pc;

            if (!p.executed[i]) {
                continue;
            }
            uc = machine(false);
            if (loads++ == 0) {
                uc_assert_err(
                    UC_ERR_READ_UNMAPPED,
                    uc_emu_start(uc, Code | 1, address(p.length), 0, 0));
                pc = read_reg(uc, UC_ARM_REG_PC);
                TEST_CHECK(pc == address(i));
                TEST_MSG("shape %u, fault at %u: PC +%x", shape, i, pc - Code);
                OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
                OK(uc_emu_start(uc, pc | 1, address(p.length), 0, 0));
                check_end(uc, shape, "behind a fault at", i);
                OK(uc_close(uc));
                uc = machine(false);
            }
            OK(uc_mem_map(uc, Data, 0x1000, UC_PROT_ALL));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, on_read, NULL, 1, 0));
            h.stop_at = loads;
            OK(uc_emu_start(uc, Code | 1, address(p.length), 0, 0));
            pc = read_reg(uc, UC_ARM_REG_PC);
            TEST_CHECK(pc == address(i));
            TEST_MSG("shape %u, stop at load %u: PC +%x", shape, i, pc - Code);
            OK(uc_emu_start(uc, pc | 1, address(p.length), 0, 0));
            check_end(uc, shape, "behind a stop at load", i);
            OK(uc_close(uc));
        }
    }
}

/* The time of a run ends in a loop of nothing but IT blocks too. */
static void test_arm_it_timeout(void)
{
    /* cmp r2, r2; itttt eq; adds r4, #1 (4 times); b to the cmp */
    static const uint16_t loop[] = {0x4292, 0xbf01, 0x3401, 0x3401,
                                    0x3401, 0x3401, 0xe7f8};
    const size_t count = 20000000; /* so that a failure ends */
    size_t timed_out = 0;
    uc_engine *uc;

    make_program(0, false);
    uc = machine(true);
    arm_write_halfwords(uc, Code, loop, sizeof(loop) / sizeof(*loop));
    OK(uc_emu_start(uc, Code | 1, Far, 2000, count));
    OK(uc_query(uc, UC_QUERY_TIMEOUT, &timed_out));
    TEST_CHECK(timed_out == 1 && h.told < count);
    TEST_MSG("%u instructions told", h.told);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_arm_it_stop", test_arm_it_stop},
             {"test_arm_it_count", test_arm_it_count},
             {"test_arm_it_new_pc", test_arm_it_new_pc},
             {"test_arm_it_restored", test_arm_it_restored},
             {"test_arm_it_access", test_arm_it_access},
             {"test_arm_it_timeout", test_arm_it_timeout},
             {NULL, NULL}};
