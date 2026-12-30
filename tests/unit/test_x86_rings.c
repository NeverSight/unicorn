/* Modified by NeverD contributors, 2026-12-30:
 * encode ring operands in guest order. */
/* Rings of short blocks of register operations that end with register jumps.
 * Such a block has a guarded form in front of it, and learns where it leads
 * to. Random rings, whose code changes while they run and in between, against
 * an engine that is told of every instruction. */
#include "test_word.h"

/* A block moves the address of one that comes later, or of the first one, into
 * its target register, works with the other registers, and jumps there: by
 * itself or by way of a block that all of them share. It can choose between two
 * addresses, and change where another block leads to. The first block counts,
 * so that every run has an end. */
enum {
    Page = 0x1000,
    Area = 0x600000,
    Pages = 3,
    BlockSize = 96,
    Places = Page / BlockSize,
    MostBlocks = 10,
    RingEnd = MostBlocks,
    OtherEnd,
    Shared,
    Addresses
};

typedef struct Ring {
    uc_engine *uc[2]; /* the second one is told of every instruction */
    bool wide;
    bool list;  /* of exits */
    bool quiet; /* It counts without the flags, which go around with it. */
    int blocks;
    int target; /* the register of all blocks, if they share a jump, or -1 */
    uint32_t at[Addresses];
} Ring;

static uint32_t random_state;

static unsigned pick(unsigned n)
{
    random_state = random_state * 1664525 + 1013904223;
    return (random_state >> 8) % n;
}

/* Neither ECX, which counts, nor ESP or EBP, nor any of these. */
static int other_register(int one, int two)
{
    static const int all[] = {0, 2, 3, 6, 7};
    int r;

    do {
        r = all[pick(5)];
    } while (r == one || r == two);
    return r;
}

static uint8_t *put_dword(uint8_t *p, uint32_t value)
{
    value = LEINT32(value);
    memcpy(p, &value, 4);
    return p + 4;
}

static uint8_t *put_mov(uint8_t *p, int r, uint32_t value)
{
    *p++ = 0xb8 + r;
    return put_dword(p, value);
}

static uint8_t *put_modrm(uint8_t *p, bool wide, int opcode, int r, int rm)
{
    if (wide) {
        *p++ = 0x48;
    }
    *p++ = opcode;
    *p++ = 0xc0 | r << 3 | rm;
    return p;
}

static uint8_t *put_operation(const Ring *ring, uint8_t *p, int target)
{
    static const uint8_t binary[] = {0x01, 0x29, 0x31, 0x09, 0x21, 0x89};
    const bool wide = ring->wide && !pick(3);
    const int to = other_register(target, -1), from = other_register(-1, -1);

    switch (pick(6)) {
    case 0:
        return put_mov(p, to, pick(~0u));
    case 1: /* add or sub to, imm8 */
        p = put_modrm(p, wide, 0x83, pick(2) * 5, to);
        *p++ = pick(256);
        return p;
    case 2: /* inc or dec */
        return put_modrm(p, wide, 0xff, pick(2), to);
    case 3: /* lea to, [from + disp8] */
        p = put_modrm(p, wide, 0x8d, to, from);
        p[-1] ^= 0x80;
        *p++ = pick(256);
        return p;
    default:
        return put_modrm(p, wide, binary[pick(6)], from, to);
    }
}

static uint32_t onwards(const Ring *ring, int i)
{
    const int next = i + 1 + pick(ring->blocks - i);

    return ring->at[next == ring->blocks ? 0 : next];
}

static void write_block(const Ring *ring, int i)
{
    static const uint8_t conditions[] = {0x44, 0x45, 0x42, 0x43, 0x48, 0x4c};
    const uint32_t at = ring->at[i];
    const int target = ring->target < 0 ? other_register(-1, -1) : ring->target;
    uint8_t code[BlockSize], *p = put_mov(code, target, onwards(ring, i));
    int n;

    if (!i || !pick(6)) {
        if (ring->quiet) {
            /* lea ecx, [ecx - 1]; jecxz 1f; jmp 2f; 1: jmp RingEnd; 2: */
            memcpy(p, "\x8d\x49\xff\xe3\x02\xeb\x05\xe9", 8);
            p += 8;
        } else { /* sub ecx, 1; jz RingEnd */
            memcpy(p, "\x83\xe9\x01\x0f\x84", 5);
            p += 5;
        }
        p = put_dword(p, ring->at[RingEnd] - (at + (p - code) + 4));
    }
    if (!pick(8)) { /* the address that another block begins with */
        const int which = pick(ring->blocks);

        *p++ = 0xc7;
        if (ring->wide) {
            *p++ = 0x04;
            *p++ = 0x25;
        } else {
            *p++ = 0x05;
        }
        p = put_dword(p, ring->at[which] + 1);
        p = put_dword(p, onwards(ring, which));
    }
    for (n = pick(5); n > 0; n--) {
        p = put_operation(ring, p, target);
    }
    if (!pick(3)) { /* cmovcc target, the other one */
        const int other = other_register(target, -1);
        const int to = other_register(target, other);

        p = put_mov(p, other, onwards(ring, i));
        p = pick(2) ? put_modrm(p, false, 0xff, pick(2), to)
                    : put_modrm(p, false, 0x29, other_register(-1, -1), to);
        if (ring->wide) {
            *p++ = 0x48;
        }
        *p++ = 0x0f;
        *p++ = conditions[pick(6)];
        *p++ = 0xc0 | target << 3 | other;
    }
    for (n = pick(3); n > 0; n--) {
        p = put_operation(ring, p, target);
    }
    if (ring->target >= 0 && pick(5)) {
        *p++ = 0xe9;
        p = put_dword(p, ring->at[Shared] - (at + (p - code) + 4));
    } else {
        p = put_modrm(p, false, 0xff, 4, target);
    }
    TEST_ASSERT(p - code <= BlockSize);
    OK(uc_mem_write(ring->uc[0], at, code, p - code));
    OK(uc_mem_write(ring->uc[1], at, code, p - code));
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
}

static void make_ring(Ring *ring, bool wide, uc_hook *hook)
{
    int i, n;

    ring->wide = wide;
    ring->list = false;
    ring->quiet = pick(2);
    ring->blocks = 2 + pick(MostBlocks - 1);
    ring->target = pick(2) ? other_register(-1, -1) : -1;
    for (i = 0; i < Addresses; i++) {
        do {
            ring->at[i] = Area + pick(Pages) * Page + pick(Places) * BlockSize;
            for (n = 0; n < i && ring->at[n] != ring->at[i]; n++) {}
        } while (n < i);
    }
    for (i = 0; i < 2; i++) {
        OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &ring->uc[i]));
        OK(uc_mem_map(ring->uc[i], Area, Pages * Page, UC_PROT_ALL));
        if (ring->target >= 0) {
            const uint8_t jump[] = {0xff, 0xe0 | ring->target};

            OK(uc_mem_write(ring->uc[i], ring->at[Shared], jump, 2));
        }
    }
    for (i = 0; i < ring->blocks; i++) {
        write_block(ring, i);
    }
    OK(uc_hook_add(ring->uc[1], hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
}

typedef struct State {
    uint64_t registers[8]; /* RAX, RCX, RDX, RBX, RSI, RDI, RIP, the flags */
    uint8_t memory[Pages * Page];
} State;

static void run_ring(uc_engine *uc, const Ring *ring, const State *in,
                     State *out)
{
    static const int names[][8] = {
        {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EBX,
         UC_X86_REG_ESI, UC_X86_REG_EDI, UC_X86_REG_EIP, UC_X86_REG_EFLAGS},
        {UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX,
         UC_X86_REG_RSI, UC_X86_REG_RDI, UC_X86_REG_RIP, UC_X86_REG_RFLAGS}};
    const int *name = names[ring->wide];
    int i;

    for (i = 0; i < 6; i++) {
        write_word(uc, name[i], in->registers[i], ring->wide);
    }
    OK(uc_emu_start(uc, in->registers[6], ring->at[RingEnd], 0, 0));
    memset(out, 0, sizeof(*out));
    for (i = 0; i < 8; i++) {
        out->registers[i] = read_word(uc, name[i]);
    }
    OK(uc_mem_read(uc, Area, out->memory, sizeof(out->memory)));
}

static void change_ring(Ring *ring)
{
    const int change = pick(8), which = pick(ring->blocks);
    const uint32_t at = ring->at[which], page = at & ~(Page - 1);
    const uint64_t ends[] = {ring->at[RingEnd], ring->at[OtherEnd]};
    int i;

    if (change < 3) {
        write_block(ring, which);
    }
    for (i = 0; i < 2; i++) {
        uc_engine *uc = ring->uc[i];

        switch (change) {
        case 3:
            OK(uc_ctl_remove_cache(uc, at, at + 1));
            break;
        case 4:
            OK(uc_ctl_flush_tlb(uc));
            break;
        case 5:
            OK(uc_ctl_flush_tb(uc));
            break;
        case 6:
            if (!ring->list) {
                OK(uc_ctl_exits_enable(uc));
                OK(uc_ctl_set_exits(uc, (uint64_t *)ends, 2));
            }
            break;
        case 7:
            OK(uc_mem_protect(uc, page, Page, UC_PROT_READ));
            OK(uc_mem_protect(uc, page, Page, UC_PROT_ALL));
            break;
        }
    }
    ring->list |= change == 6;
}

static void test_random_rings(void)
{
    static State in, out[2];
    int program, run, i;

    random_state = 1229;
    for (program = 0; program < 100; program++) {
        Ring ring;
        uc_hook hook;

        TEST_CASE_("program %d", program);
        make_ring(&ring, program % 2, &hook);
        for (run = 0; run < 12; run++) {
            for (i = 0; i < 6; i++) {
                in.registers[i] = pick(~0u);
                if (ring.wide && pick(2)) {
                    in.registers[i] |= (uint64_t)pick(~0u) << 32;
                }
            }
            in.registers[1] = 1 + pick(300);
            in.registers[6] = ring.at[pick(2) ? 0 : pick(ring.blocks)];
            for (i = 0; i < 2; i++) {
                run_ring(ring.uc[i], &ring, &in, &out[i]);
            }
            if (!TEST_CHECK(!memcmp(&out[0], &out[1], sizeof(out[0])))) {
                TEST_MSG("run %d from 0x%x ends at 0x%x, not at 0x%x", run,
                         (unsigned)in.registers[6],
                         (unsigned)out[0].registers[6],
                         (unsigned)out[1].registers[6]);
                break;
            }
            change_ring(&ring);
        }
        OK(uc_close(ring.uc[0]));
        OK(uc_close(ring.uc[1]));
    }
}

TEST_LIST = {{"test_random_rings", test_random_rings}, {NULL, NULL}};
