/* Original tests of INS and OUTS whose callbacks end the run or write a PC,
 * NeverD contributors, 2026-12-25. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

/* A device cannot be read or written twice for one iteration: when a callback
 * stops the run or writes a PC, the iteration is completed first if its port
 * has been accessed, and has not begun if OUTS has only read its memory. */
enum { Code = 0x10000, Elsewhere = 0x10800, Data = 0x20000, Size = 0x1000 };
enum { Iterations = 4 };
enum action { StopAtPort, MoveAtPort, StopAtMemory, MoveAtMemory, Actions };

static struct {
    int pc;
    enum action action;
    unsigned at; /* acts at this access, 1 for the first */
    unsigned ports, accesses;
    uint8_t sent[2 * Iterations];
    bool acted;
} h;

static void act(uc_engine *uc, bool at_memory, unsigned n)
{
    const uint64_t pc = Elsewhere;

    if (h.acted || n != h.at || at_memory != (h.action >= StopAtMemory)) {
        return;
    }
    h.acted = true;
    if (h.action == StopAtPort || h.action == StopAtMemory) {
        OK(uc_emu_stop(uc));
    } else {
        OK(uc_reg_write(uc, h.pc, &pc));
    }
}

static uint32_t on_in(uc_engine *uc, uint32_t port, int size, void *user_data)
{
    const unsigned n = ++h.ports;

    act(uc, false, n);
    return n;
}

static void on_out(uc_engine *uc, uint32_t port, int size, uint32_t value,
                   void *user_data)
{
    if (h.ports < sizeof(h.sent)) {
        h.sent[h.ports] = (uint8_t)value;
    }
    act(uc, false, ++h.ports);
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    act(uc, true, ++h.accesses);
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
}

static uint32_t read_reg(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_reg(uc_engine *uc, int reg, uint32_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static void check(bool wide, bool outs, bool rep, enum action action,
                  unsigned at, bool memory_hook, bool code_hook)
{
    /* (rep) insb or outsb; inc eax; inc eax, and inc ebx elsewhere */
    const uint8_t code[] = {0xf3, outs ? 0x6e : 0x6c, 0xff, 0xc0, 0xff, 0xc0};
    const uint64_t begin = rep ? Code : Code + 1, end = Code + sizeof(code);
    const bool moves = action == MoveAtPort || action == MoveAtMemory;
    const uint32_t count = rep ? Iterations : 1;
    /* The iterations that are over then. */
    const uint32_t done =
        outs && action >= StopAtMemory ? at - 1 : (uint32_t)at;
    const uint32_t last = moves ? done : count;
    const int pointer = outs ? UC_X86_REG_ESI : UC_X86_REG_EDI;
    uint32_t pc, ports, left, late;
    uint8_t data[16] = {0};
    bool same = true;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_mem_write(uc, Elsewhere, "\xff\xc3", 2));
    for (unsigned i = 0; outs && i < sizeof(data); i++) {
        data[i] = (uint8_t)(0x40 + i);
    }
    OK(uc_mem_write(uc, Data, data, sizeof(data)));
    write_reg(uc, UC_X86_REG_EDX, 0x60);
    write_reg(uc, UC_X86_REG_ECX, count);
    write_reg(uc, pointer, Data);
    OK(uc_hook_add(uc, &hook, UC_HOOK_INSN, outs ? (void *)on_out : on_in, NULL,
                   1, 0, outs ? UC_X86_INS_OUT : UC_X86_INS_IN));
    if (memory_hook) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                       on_access, NULL, 1, 0));
    }
    if (code_hook) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    }
    memset(&h, 0, sizeof(h));
    h.pc = wide ? UC_X86_REG_RIP : UC_X86_REG_EIP;
    h.action = action;
    h.at = at;

    OK(uc_emu_start(uc, begin, moves ? Elsewhere + 2 : end, 0, 0));
    pc = read_reg(uc, UC_X86_REG_EIP);
    ports = h.ports;
    left = read_reg(uc, UC_X86_REG_ECX);
    late = read_reg(uc, UC_X86_REG_EAX);
    if (!moves) {
        /* REP looks at its counter once more before it ends. */
        TEST_CHECK(late == 0 && ports == done &&
                   (!rep || left == count - done) &&
                   (pc == begin || (pc == Code + 2 && done == count)));
        OK(uc_emu_start(uc, pc, end, 0, 0));
    }
    OK(uc_mem_read(uc, Data, data, sizeof(data)));
    for (unsigned i = 0; i < last; i++) {
        same &= outs ? h.sent[i] == 0x40 + i : data[i] == i + 1;
    }
    TEST_CHECK(h.acted && same && h.ports == last &&
               read_reg(uc, pointer) == Data + last &&
               (!rep || read_reg(uc, UC_X86_REG_ECX) == count - last) &&
               read_reg(uc, UC_X86_REG_EAX) == (moves ? 0 : 2) &&
               read_reg(uc, UC_X86_REG_EBX) == (moves ? 1 : 0));
    TEST_MSG("%d-bit %s%s, %s at %s access %u%s%s: PC +%x, %u ports, ECX %u; "
             "in the end %u ports, not %u, pointer +%u, EAX %u, EBX %u%s",
             wide ? 64 : 32, rep ? "rep " : "", outs ? "outsb" : "insb",
             moves ? "a new PC" : "a stop",
             action >= StopAtMemory ? "memory" : "port", at,
             memory_hook ? ", memory hook" : "", code_hook ? ", code hook" : "",
             pc - Code, ports, left, h.ports, last,
             read_reg(uc, pointer) - Data, read_reg(uc, UC_X86_REG_EAX),
             read_reg(uc, UC_X86_REG_EBX), same ? "" : ", other data");
    OK(uc_close(uc));
}

static void check_all(bool moves)
{
    for (unsigned i = 0; i < 1 << 6; i++) {
        const bool at_memory = i & 8, memory_hook = at_memory || i & 16;
        const enum action action =
            (at_memory ? StopAtMemory : StopAtPort) + moves;
        const bool rep = i & 4;

        if (at_memory && i & 16) {
            continue;
        }
        for (unsigned at = 1; at <= (rep ? Iterations : 1); at++) {
            check(i & 1, i & 2, rep, action, at, memory_hook, i & 32);
        }
    }
}

static void test_x86_string_port_stop(void)
{
    check_all(false);
}

static void test_x86_string_port_new_pc(void)
{
    check_all(true);
}

TEST_LIST = {{"test_x86_string_port_stop", test_x86_string_port_stop},
             {"test_x86_string_port_new_pc", test_x86_string_port_new_pc},
             {NULL, NULL}};
