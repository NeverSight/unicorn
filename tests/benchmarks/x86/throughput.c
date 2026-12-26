/* SPDX-License-Identifier: GPL-2.0-or-later
 * Reproducible x86 execution measurements through the public Unicorn API.
 * See README.md for state checks, timing boundaries and workload definitions.
 */
#define _POSIX_C_SOURCE 200809L
#include "bench.h"

#include <string.h>

enum {
    code_base = 0x100000,
    data_base = 0x200000,
    page_size = 4096,
    stream_words = 4096,
    data_size = stream_words * 4,
    stack_top = data_base + data_size,
    cold_groups = 8192,
    warm_iterations = 32,
    hot_iterations = 1000000,
    step_iterations = 20000,
    short_runs = 50000,
    switch_sites = 4,
    bulk_size = 1024 * 1024,
    engine_lifetimes = 192,
};

enum workload {
    cold_linear,
    cold_branches,
    cold_memory,
    integer_loop,
    wide_integer,
    conditional,
    memory_loop,
    wide_memory,
    stream,
    calls,
    distant_hook,
    local_hook,
    counted,
    traced,
    single_step,
    step_memory,
    cold_mixed,
    mixed,
    byte_table,
    short_program,
    vector,
    string_copy,
    string_fill,
    short_memory,
    pointer_chase,
    block_traced,
    observed_memory,
    cold_traced,
    cold_observed,
    ascending,
    short_observed,
    cold_jumps,
    cold_hook,
    short_hook,
    short_traced,
    slice_stop,
    array_sum,
    array_update,
    cold_alu,
    short_alu,
    step_alu,
    pointer_ring,
    signed_branch,
    cold_observed_alu,
    short_observed_alu,
    step_block,
    step_observed,
    counted_block,
    counted_probes,
    counted_observed,
    short_switch,
    unsigned_bound,
    signed_bound,
    signed_count,
    counted_memory,
    counted_array,
    counted_calls,
    pointer_chain,
    limit_program,
    limit_memory,
    string_scan,
    string_compare,
    create_step,
    create_observed,
    x87_arith,
    sse_arith,
    x87_transcendental,
    extend,
    count_shift,
    select_loop,
    byte_update,
    switch_traced,
    loop_update,
    flush_traced,
    workload_count
};

static const char *const names[] = {
    "cold-linear",  "cold-branches", "cold-memory",  "integer",
    "wide-integer", "conditional",   "memory",       "wide-memory",
    "stream",       "calls",         "distant-hook", "local-hook",
    "counted",      "traced",        "single-step",  "step-memory",
    "cold-mixed",   "mixed",         "byte-table",   "short-program",
    "vector",       "string-copy",   "string-fill",  "short-memory",
    "pointer-chase", "block-traced", "observed-memory", "cold-traced",
    "cold-observed", "ascending", "short-observed", "cold-jumps",
    "cold-hook", "short-hook", "short-traced", "slice-stop",
    "array-sum", "array-update", "cold-alu", "short-alu", "step-alu",
    "pointer-ring", "signed-branch", "cold-observed-alu", "short-observed-alu",
    "step-block", "step-observed", "counted-block", "counted-probes",
    "counted-observed", "short-switch", "unsigned-bound", "signed-bound",
    "signed-count", "counted-memory", "counted-array", "counted-calls",
    "pointer-chain", "limit-program", "limit-memory", "string-scan",
    "string-compare", "create-step", "create-observed", "x87-arith",
    "sse-arith", "x87-transcendental", "extend", "count-shift", "select",
    "byte-update", "switch-traced", "loop-update",
    "flush-traced"};

static bool absolute_links(enum workload w)
{
    return w == pointer_ring || w == pointer_chain;
}

static bool increasing(enum workload w)
{
    return w == ascending || w == unsigned_bound || w == signed_bound ||
           w == extend || w == count_shift || w == select_loop;
}

static bool repeated_start(enum workload w)
{
    return w == short_program || w == short_memory || w == short_observed ||
           w == short_hook || w == short_traced || w == slice_stop ||
           w == short_alu || w == short_observed_alu || w == short_switch;
}

static bool combined_hooks(enum workload w)
{
    return w == observed_memory || w == cold_observed || w == short_observed ||
           w == slice_stop || w == cold_observed_alu || w == short_observed_alu ||
           w == step_observed || w == counted_observed;
}

static void trace(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    (void)uc;
    (void)pc;
    (void)size;
    (*(uint64_t *)opaque)++;
}

struct stop_trace {
    uint64_t end;
    uint64_t count;
};

static void stop_at_end(uc_engine *uc, uint64_t pc, uint32_t size, void *opaque)
{
    struct stop_trace *s = opaque;
    (void)size;
    ++s->count;
    if (pc == s->end) {
        check(uc_emu_stop(uc));
    }
}

static void observe(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                    int64_t value, void *opaque)
{
    (void)uc;
    (void)type;
    (void)address;
    (void)size;
    (void)value;
    (*(uint64_t *)opaque)++;
}

static bool unexpected_access(uc_engine *uc, uc_mem_type type, uint64_t addr,
                              int size, int64_t value, void *opaque)
{
    observe(uc, type, addr, size, value, opaque);
    return false;
}

static bool unexpected_insn(uc_engine *uc, void *opaque)
{
    (void)uc;
    (*(uint64_t *)opaque)++;
    return false;
}

static void unexpected_interrupt(uc_engine *uc, uint32_t vector, void *opaque)
{
    (void)vector;
    unexpected_insn(uc, opaque);
}

/* Build the guest program and its independent reference result before timing.
 */
struct program {
    uint8_t code[cold_groups * 16];
    size_t length;
    uint64_t instructions, a, d;
    uint32_t index;
    uint8_t expected[data_size];
};

static void build(struct program *p, enum workload w, unsigned loops, bool cold,
                  bool wide, bool long_mode)
{
    /* add eax,edx / xor eax,imm8 / rol eax,5 / add edx,3 */
    static const uint8_t mix[] = {0x01, 0xd0, 0x83, 0xf0, 0x01, 0xc1,
                                  0xc0, 0x05, 0x83, 0xc2, 0x03};
    static const uint8_t mix64[] = {0x48, 0x01, 0xd0, 0x48, 0x83,
                                    0xf0, 0x01, 0x48, 0xc1, 0xc0,
                                    0x05, 0x48, 0x83, 0xc2, 0x03};
    /* mov eax,[edi] / add eax,edx / mov [edi],eax / add edx,3 */
    static const uint8_t ram[] = {0x8b, 0x07, 0x01, 0xd0, 0x89,
                                  0x07, 0x83, 0xc2, 0x03};
    static const uint8_t ram64[] = {0x48, 0x8b, 0x07, 0x48, 0x01, 0xd0, 0x48,
                                    0x89, 0x07, 0x48, 0x83, 0xc2, 0x03};
    /* test al,4 / jz skip / add eax,edx / rol eax,5 / xor eax,edx / add edx,3
     */
    static const uint8_t branch[] = {0xa8, 4, 0x74, 2,    0x01, 0xd0, 0xc1,
                                     0xc0, 5, 0x31, 0xd0, 0x83, 0xc2, 3};
    /* cmp eax,edx / jge skip / add eax,edx / rol eax,5 / xor eax,edx /
     * add edx,3 */
    static const uint8_t compare[] = {0x39, 0xd0, 0x7d, 2,    0x01, 0xd0, 0xc1,
                                      0xc0, 5,    0x31, 0xd0, 0x83, 0xc2, 3};
    /* add eax,ebx / xor eax,edx / add edx,3 / inc ebx / cmp ebx,ecx */
    static const uint8_t ascend[] = {1, 0xd8, 0x31, 0xd0, 0x83, 0xc2,
                                     3, 0xff, 0xc3, 0x39, 0xcb};
    /* movsx esi,al / add eax,esi / movzx esi,dx / xor eax,esi / add eax,ebx /
     * add edx,3 / inc ebx / cmp ebx,ecx */
    static const uint8_t widen[] = {0x0f, 0xbe, 0xf0, 0x01, 0xf0, 0x0f, 0xb7,
                                    0xf2, 0x31, 0xf0, 0x01, 0xd8, 0x83, 0xc2,
                                    3,    0xff, 0xc3, 0x39, 0xcb};
    /* add eax,ebx / cmp eax,edx / cmova edx,eax / seta al / add edx,3 /
     * inc ebx / cmp ebx,ecx */
    static const uint8_t choose[] = {0x01, 0xd8, 0x39, 0xd0, 0x0f, 0x47,
                                     0xd0, 0x0f, 0x97, 0xc0, 0x83, 0xc2,
                                     3,    0xff, 0xc3, 0x39, 0xcb};
    /* The counter is ECX here, so that it is the count as well:
     * add eax,ecx / rol eax,cl / mov esi,edx / shr esi,cl / add eax,esi /
     * xor eax,edx / add edx,3 / inc ecx / cmp ecx,ebx */
    static const uint8_t shifts[] = {0x01, 0xc8, 0xd3, 0xc0, 0x89, 0xd6, 0xd3,
                                     0xee, 0x01, 0xf0, 0x31, 0xd0, 0x83, 0xc2,
                                     3,    0xff, 0xc1, 0x39, 0xd9};
    /* ADD EAX,[EDI] / XOR [EDI],EDX / ROL EAX,5 / ADD EDX,3 */
    static const uint8_t direct[] = {3,    7, 0x31, 0x17, 0xc1,
                                     0xc0, 5, 0x83, 0xc2, 3};
    /* ADD EAX,[EDI+EBX*4] or ADD [EDI+EBX*4],EDX and ADD EDX,3.
     * Increment EBX modulo the number of 32-bit words in either case. */
    static const uint8_t sum[] = {3,    4,    0x9f, 0xff, 0xc3, 0x81,
                                  0xe3, 0xff, 0x0f, 0,    0};
    static const uint8_t update[] = {1,    0x14, 0x9f, 0x83, 0xc2, 3, 0xff,
                                     0xc3, 0x81, 0xe3, 0xff, 0x0f, 0, 0};
    /* Change successive bytes in place, as a decryption stub does, with a
     * key that changes: xor [edi+ebx],dl / add edx,3 / inc ebx /
     * and ebx,0x3fff */
    static const uint8_t patch[] = {0x30, 0x14, 0x1f, 0x83, 0xc2, 3, 0xff,
                                    0xc3, 0x81, 0xe3, 0xff, 0x3f, 0, 0};
    /* Add to successive words using [edi + ebx*4], wrapping at 4096. */
    static const uint8_t walk[] = {0x8b, 0x04, 0x9f, 0x01, 0xd0, 0x89, 0x04,
                                   0x9f, 0x83, 0xc2, 3,    0xff, 0xc3, 0x81,
                                   0xe3, 0xff, 0x0f, 0,    0};
    /* imul eax,eax,imm8 / lea eax,[eax+edx*2+11] / shr edx,1 / xor edx,eax */
    static const uint8_t arithmetic[] = {0x6b, 0xc0, 5,    0x8d, 0x44, 0x50,
                                         11,   0xd1, 0xea, 0x31, 0xc2};
    /* movzx eax,byte [edi+ebx] / add edx,eax / inc ebx / and ebx,0x3fff */
    static const uint8_t lookup[] = {0x0f, 0xb6, 4,    0x1f, 1,    0xc2, 0xff,
                                     0xc3, 0x81, 0xe3, 0xff, 0x3f, 0,    0};
    /* mov ebx,[edi+ebx*4] / add edx,ebx / xor eax,edx / rol eax,3 */
    static const uint8_t chase[] = {0x8b, 0x1c, 0x9f, 0x01, 0xda,
                                    0x31, 0xd0, 0xc1, 0xc0, 3};
    /* A dependent load with no flag updates before DEC. */
    static const uint8_t chain[] = {0x8b, 0x3f};
    /* mov edi,[edi] / add edx,edi / xor eax,edx / rol eax,3 */
    static const uint8_t ring[] = {0x8b, 0x3f, 1, 0xfa, 0x31, 0xd0, 0xc1, 0xc0, 3};
    /* call sub / add edx,3 / dec ecx / jnz start / jmp end /
     * sub: push edx / add eax,edx / pop edx / ret */
    static const uint8_t call_loop[] = {
        0xe8, 9,    0,    0, 0,    0x83, 0xc2, 3,    0xff, 0xc9,
        0x75, 0xf4, 0xeb, 5, 0x52, 0x01, 0xd0, 0x5a, 0xc3};
    bool alu = w == cold_alu || w == short_alu || w == step_alu ||
               w == cold_observed_alu || w == short_observed_alu;
    bool memory = w == memory_loop || w == wide_memory || w == cold_memory ||
                  w == distant_hook || w == local_hook || w == step_memory ||
                  w == short_memory || w == short_hook || w == cold_hook ||
                  (combined_hooks(w) && !alu);
    bool repeated = repeated_start(w);
    bool forward_jumps = w == cold_branches || w == cold_jumps;
    const uint64_t mask = wide ? UINT64_MAX : UINT32_MAX;
    uint32_t words[stream_words] = {17};
    uint8_t bytes[data_size] = {17};
    p->expected[0] = 17;
    if (w == pointer_chase || w == array_sum || absolute_links(w)) {
        /* A full-period permutation. Every load supplies the next index. */
        for (unsigned i = 0; i < stream_words; ++i) {
            words[i] = (5 * i + 137) % stream_words;
            uint32_t next = absolute_links(w) ? data_base + 4 * words[i]
                                              : words[i];
            put_le(p->expected + 4 * i, next, 4);
        }
    } else if (w == byte_table) {
        for (unsigned i = 0; i < data_size; ++i) {
            p->expected[i] = (uint8_t)(i * 83 + 13);
        }
    }
    for (unsigned i = 0; i < loops; i++) {
        uint8_t imm = cold ? 1 + i % 127 :
                      w == short_switch ? 1 + i % switch_sites : 1;
        if (cold || !i || (w == short_switch && i < switch_sites)) {
            if (w == short_switch) {
                p->length = i * page_size;
            }
            const uint8_t *body = memory ? ram : mix;
            size_t size = memory ? sizeof(ram) : sizeof(mix);
            if (w == mixed || w == cold_mixed) {
                body = arithmetic;
                size = sizeof(arithmetic);
            } else if (w == pointer_chain) {
                body = chain;
                size = sizeof(chain);
            } else if (w == pointer_ring) {
                body = ring;
                size = sizeof(ring);
            } else if (w == signed_branch) {
                body = compare;
                size = sizeof(compare);
            } else if (w == pointer_chase) {
                body = chase;
                size = sizeof(chase);
            } else if (w == byte_table) {
                body = lookup;
                size = sizeof(lookup);
            } else if (w == extend) {
                body = widen;
                size = sizeof(widen);
            } else if (w == count_shift) {
                body = shifts;
                size = sizeof(shifts);
            } else if (w == select_loop) {
                body = choose;
                size = sizeof(choose);
            } else if (increasing(w)) {
                body = ascend;
                size = sizeof(ascend);
            } else if (w == conditional) {
                body = branch;
                size = sizeof(branch);
            } else if (alu) {
                body = direct;
                size = sizeof(direct);
            } else if (w == array_sum) {
                body = sum;
                size = sizeof(sum);
            } else if (w == array_update) {
                body = update;
                size = sizeof(update);
            } else if (w == byte_update || w == loop_update) {
                body = patch;
                size = sizeof(patch);
            } else if (w == stream) {
                body = walk;
                size = sizeof(walk);
            } else if (w == calls) {
                body = call_loop;
                size = sizeof(call_loop);
            } else if (wide) {
                body = memory ? ram64 : mix64;
                size = memory ? sizeof(ram64) : sizeof(mix64);
            }
            memcpy(p->code + p->length, body, size);
            if (body == mix) {
                p->code[p->length + 4] = imm;
            } else if (w == signed_bound) {
                /* CMP ECX,EBX instead of CMP EBX,ECX. */
                p->code[p->length + size - 1] = 0xd9;
            } else if (w == cold_mixed) {
                p->code[p->length + 2] = imm;
            }
            p->length += size;
            if (forward_jumps) {
                p->code[p->length++] = 0xeb; /* jmp over int3 */
                p->code[p->length++] = 1;
                p->code[p->length++] = 0xcc;
            }
        }
        if (w == mixed || w == cold_mixed) {
            p->a = (uint32_t)(p->a * (cold ? imm : 5) + p->d * 2 + 11);
            p->d = (p->d >> 1) ^ p->a;
            p->instructions += cold ? 4 : 6;
            continue;
        } else if (w == pointer_chain) {
            p->index = words[p->index];
            p->instructions += 3;
            continue;
        } else if (w == pointer_chase || w == pointer_ring) {
            p->index = words[p->index];
            uint32_t next = w == pointer_ring ? data_base + 4 * p->index
                                               : p->index;
            p->d = (uint32_t)(p->d + next);
            uint32_t value = (uint32_t)(p->a ^ p->d);
            p->a = (value << 3) | (value >> 29);
            p->instructions += 6;
            continue;
        } else if (w == byte_table) {
            p->a = p->expected[i % data_size];
            p->d = (uint32_t)(p->d + p->a);
            p->instructions += 6;
            continue;
        } else if (w == extend) {
            uint32_t value = (uint32_t)p->a + (uint32_t)(int8_t)p->a;
            p->a = (uint32_t)((value ^ (p->d & 0xffff)) + i);
            p->instructions += 9;
        } else if (w == count_shift) {
            uint32_t value = (uint32_t)p->a + i;
            unsigned count = i & 31;
            value = count ? (value << count) | (value >> (32 - count)) : value;
            p->a = (uint32_t)(value + ((uint32_t)p->d >> count)) ^
                   (uint32_t)p->d;
            p->instructions += 10;
        } else if (w == select_loop) {
            uint32_t value = (uint32_t)p->a + i;
            bool above = value > (uint32_t)p->d;
            if (above) {
                p->d = value;
            }
            p->a = (value & ~0xffu) | above;
            p->instructions += 8;
        } else if (increasing(w)) {
            p->a = (uint32_t)(p->a + i) ^ p->d;
            p->instructions += 6;
        } else if (w == array_sum) {
            p->a = (uint32_t)(p->a + words[i % stream_words]);
            p->instructions += 5;
            continue;
        } else if (alu) {
            uint32_t value = p->a + words[0];
            words[0] ^= (uint32_t)p->d;
            p->a = (value << 5) | (value >> 27);
            p->instructions += cold || repeated ? 4 : 6;
        } else if (w == array_update) {
            words[i % stream_words] += (uint32_t)p->d;
            p->instructions += 6;
        } else if (w == byte_update || w == loop_update) {
            bytes[i % data_size] ^= (uint8_t)p->d;
            p->instructions += w == loop_update ? 5 : 6;
        } else if (w == stream) {
            p->a = words[i % stream_words] += (uint32_t)p->d;
            p->instructions += 8;
        } else if (w == conditional || w == signed_branch) {
            bool less = ((uint32_t)p->a ^ 0x80000000u) <
                        ((uint32_t)p->d ^ 0x80000000u);
            if (w == signed_branch ? less : (p->a & 4) != 0) {
                p->a = (p->a + p->d) & mask;
                p->instructions++;
            }
            p->a = (((p->a << 5) | (p->a >> 27)) ^ p->d) & mask;
            p->instructions += 7;
        } else {
            p->a = (p->a + p->d) & mask;
            if (!memory && w != calls) {
                p->a ^= imm;
                p->a = ((p->a << 5) | (p->a >> (wide ? 59 : 27))) & mask;
            }
            p->instructions += cold || repeated
                                   ? 4 + forward_jumps
                                   : (w == calls ? 8 : 6);
        }
        p->d = (p->d + 3) & mask;
    }
    if (!cold && w != calls && !repeated) {
        if (!increasing(w) && w != loop_update) {
            p->code[p->length++] = 0xff; /* dec ecx */
            p->code[p->length++] = 0xc9;
        }
        /* JB for an unsigned bound, JG for reversed signed CMP or
         * a positive countdown, JNZ for the equality-based loops, and
         * the LOOP instruction, which is the countdown as well. */
        uint8_t branch = 0x75;
        if (w == loop_update) {
            branch = 0xe2;
        } else if (w == unsigned_bound) {
            branch = 0x72;
        } else if (w == signed_bound || w == signed_count) {
            branch = 0x7f;
        }
        p->code[p->length++] = branch;
        p->code[p->length] = (uint8_t)(0 - (p->length + 1));
        p->length++;
    }
    if (memory) {
        put_le(p->expected, p->a, wide ? 8 : 4);
    } else if (w == stream || w == array_update || alu) {
        for (unsigned i = 0; i < stream_words; ++i) {
            put_le(p->expected + 4 * i, words[i], 4);
        }
    } else if (w == byte_update || w == loop_update) {
        memcpy(p->expected, bytes, data_size);
    } else if (w == calls) {
        unsigned width = long_mode ? 8 : 4;
        put_le(p->expected + data_size - width, code_base + 5, width);
        put_le(p->expected + data_size - 2 * width, p->d - 3, width);
        p->instructions++; /* final jump */
    }
}

/* Exercise packed integer arithmetic and the architectural string operations.
 * Keep the independent reference and all memory initialization outside timing.
 */
static void run_bulk(uc_mode mode, enum workload w)
{
    /* Load three vectors, then paddd, pxor, paddd, dec, jnz and two stores. */
    static const uint8_t packed[] = {
        0xf3, 0x0f, 0x6f, 7,    0xf3, 0x0f, 0x6f, 0x4f, 16,   0xf3,
        0x0f, 0x6f, 0x57, 32,   0x66, 0x0f, 0xfe, 0xc1, 0x66, 0x0f,
        0xef, 0xc2, 0x66, 0x0f, 0xfe, 0xca, 0xff, 0xc9, 0x75, 0xf0,
        0xf3, 0x0f, 0x7f, 0x47, 48,   0xf3, 0x0f, 0x7f, 0x4f, 64};
    static const uint8_t copy[] = {0xf3, 0xa4}; /* rep movsb */
    static const uint8_t fill[] = {0xf3, 0xab}; /* rep stosd */
    static const uint8_t scan[] = {0xf2, 0xae}; /* repne scasb */
    static const uint8_t compare[] = {0xf3, 0xa6}; /* repe cmpsb */
    const bool simd = w == vector;
    const bool search = w == string_scan || w == string_compare;
    const bool long_mode = mode == UC_MODE_64;
    const uint8_t *code = simd ? packed : w == string_copy ? copy :
                          w == string_fill ? fill : w == string_scan ? scan :
                          compare;
    const size_t length = simd ? sizeof(packed) : sizeof(copy);
    const unsigned size = simd ? page_size : bulk_size;
    const unsigned iterations = simd ? hot_iterations :
                                w == string_fill ? size / 4 : size;
    const uint32_t pattern = 0x9b35a7cf;
    uint8_t *actual = calloc(2, size);
    uint8_t *expected = calloc(2, size);
    uint64_t wall = 0, cpu = 0;
    uc_engine *uc;
    if (!actual || !expected) {
        perror("calloc");
        exit(EXIT_FAILURE);
    }
    if (simd) {
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t a = pattern + i, b = 37 + i * 5, c = pattern * (i + 3);
            put_le(actual + i * 4, a, 4);
            put_le(actual + 16 + i * 4, b, 4);
            put_le(actual + 32 + i * 4, c, 4);
            for (unsigned j = 0; j < iterations; ++j) {
                a = (a + b) ^ c;
                b += c;
            }
            put_le(expected + 48 + i * 4, a, 4);
            put_le(expected + 64 + i * 4, b, 4);
        }
        memcpy(expected, actual, 48);
    } else {
        for (unsigned i = 0; i < size; ++i) {
            uint8_t byte = (uint8_t)((i * 13) ^ (i >> 8));
            actual[size + i] = expected[size + i] = byte;
            if (search) {
                /* Terminate on the final byte. Check both untouched inputs. */
                uint8_t value = w == string_scan ? byte & 0x7f : byte;
                if (i + 1 == size) {
                    value = w == string_scan ? (uint8_t)pattern : 1;
                    actual[size + i] = expected[size + i] = 0x80;
                }
                actual[i] = expected[i] = value;
            } else {
                expected[i] = w == string_copy ? byte : pattern >> (8 * (i % 4));
            }
        }
    }
    check(uc_open(UC_ARCH_X86, mode, &uc));
    check(uc_mem_map(uc, code_base, page_size, UC_PROT_ALL));
    check(uc_mem_write(uc, code_base, code, length));
    check(uc_mem_map(uc, data_base, 2 * size, UC_PROT_READ | UC_PROT_WRITE));
    for (unsigned pass = 0; pass <= 1; ++pass) {
        write_reg(uc, UC_X86_REG_EAX, pattern, false);
        write_reg(uc, UC_X86_REG_ESI, data_base + size, false);
        write_reg(uc, UC_X86_REG_EDI, data_base, false);
        write_reg(uc, UC_X86_REG_ECX, pass ? iterations : warm_iterations,
                  false);
        check(uc_mem_write(uc, data_base, actual, 2 * size));
        uint64_t cpu_start = now(CLOCK_THREAD_CPUTIME_ID);
        uint64_t start = now(CLOCK_MONOTONIC);
        check(uc_emu_start(uc, code_base, code_base + length, 0, 0));
        wall = now(CLOCK_MONOTONIC) - start;
        cpu = now(CLOCK_THREAD_CPUTIME_ID) - cpu_start;
    }
    verify("pc",
           read_reg(uc, long_mode ? UC_X86_REG_RIP : UC_X86_REG_EIP, long_mode),
           code_base + length);
    verify("ecx", read_reg(uc, UC_X86_REG_ECX, false), 0);
    verify("eax", read_reg(uc, UC_X86_REG_EAX, false), pattern);
    verify("edi", read_reg(uc, UC_X86_REG_EDI, false),
           data_base + (simd ? 0 : size));
    verify("esi", read_reg(uc, UC_X86_REG_ESI, false),
           data_base + size + (w == string_copy || w == string_compare ? size : 0));
    if (search) {
        /* Scan ends on equality. CMPSB ends on 0x80 - 1. */
        verify("flags", read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5,
               w == string_scan ? 0x44 : 0x810);
    }
    check(uc_mem_read(uc, data_base, actual, 2 * size));
    verify("output or source changed", memcmp(actual, expected, 2 * size) != 0,
           0);
    check(uc_close(uc));
    free(expected);
    free(actual);
    printf("%d,%s,%u,%" PRIu64 ",%" PRIu64 "\n", long_mode ? 64 : 32, names[w],
           simd ? 5 * iterations + 5 : 1, wall, cpu);
    fflush(stdout);
}

/* Scalar floating-point arithmetic through x87 or SSE helpers. Each
 * iteration adds one, multiplies by one, subtracts one, adds one and takes
 * an absolute value or square root, so the result is exactly the iteration
 * count whatever the host's floating point. */
static void run_float(uc_mode mode, enum workload w)
{
    /* fld qword [edi]; fld qword [edi]; fldz; fadd st0,st1; fmul st0,st2;
     * fsub st0,st1; fadd st0,st1; fabs; dec ecx; jnz; fistp qword [edi+8];
     * fstp st0; fstp st0 */
    static const uint8_t x87[] = {0xdd, 0x07, 0xdd, 0x07, 0xd9, 0xee, 0xd8,
                                  0xc1, 0xd8, 0xca, 0xd8, 0xe1, 0xd8, 0xc1,
                                  0xd9, 0xe1, 0xff, 0xc9, 0x75, 0xf2, 0xdf,
                                  0x7f, 0x08, 0xdd, 0xd8, 0xdd, 0xd8};
    /* movsd xmm1,[edi]; movsd xmm2,[edi]; xorpd xmm0,xmm0; addsd xmm0,xmm1;
     * mulsd xmm0,xmm2; subsd xmm0,xmm1; addsd xmm0,xmm1; sqrtsd xmm3,xmm1;
     * dec ecx; jnz; movsd [edi+8],xmm0 */
    static const uint8_t sse[] = {
        0xf2, 0x0f, 0x10, 0x0f, 0xf2, 0x0f, 0x10, 0x17, 0x66, 0x0f, 0x57,
        0xc0, 0xf2, 0x0f, 0x58, 0xc1, 0xf2, 0x0f, 0x59, 0xc2, 0xf2, 0x0f,
        0x5c, 0xc1, 0xf2, 0x0f, 0x58, 0xc1, 0xf2, 0x0f, 0x51, 0xd9, 0xff,
        0xc9, 0x75, 0xe8, 0xf2, 0x0f, 0x11, 0x47, 0x08};
    /* fld qword [edi]; then per iteration fsin, fcos, fptan, f2xm1,
     * fyl2x and fpatan of a copy of x, each result discarded; dec ecx; jnz;
     * fstp qword [edi+8] */
    static const uint8_t trans[] = {
        0xdd, 0x07, 0xd9, 0xc0, 0xd9, 0xfe, 0xdd, 0xd8, 0xd9, 0xc0, 0xd9,
        0xff, 0xdd, 0xd8, 0xd9, 0xc0, 0xd9, 0xf2, 0xdd, 0xd8, 0xdd, 0xd8,
        0xd9, 0xc0, 0xd9, 0xf0, 0xdd, 0xd8, 0xd9, 0xe8, 0xd9, 0xc1, 0xd9,
        0xf1, 0xdd, 0xd8, 0xd9, 0xe8, 0xd9, 0xc1, 0xd9, 0xf3, 0xdd, 0xd8,
        0xff, 0xc9, 0x75, 0xd2, 0xdd, 0x5f, 0x08};
    const bool transcendental = w == x87_transcendental;
    const bool use_x87 = w == x87_arith;
    const bool long_mode = mode == UC_MODE_64;
    const uint8_t *code = transcendental ? trans : use_x87 ? x87 : sse;
    const size_t length = transcendental ? sizeof(trans)
                          : use_x87      ? sizeof(x87)
                                         : sizeof(sse);
    /* Six transcendental instructions take as long as hundreds of simple
     * ones: run fewer iterations. */
    const unsigned iterations =
        transcendental ? hot_iterations / 64 : hot_iterations;
    /* x = 0.75 for the transcendental loop, 1.0 otherwise */
    const uint64_t one = transcendental ? UINT64_C(0x3fe8000000000000)
                                        : UINT64_C(0x3ff0000000000000);
    uint64_t wall = 0, cpu = 0;
    uint8_t data[16] = {0};
    uc_engine *uc;
    check(uc_open(UC_ARCH_X86, mode, &uc));
    check(uc_mem_map(uc, code_base, page_size, UC_PROT_ALL));
    check(uc_mem_write(uc, code_base, code, length));
    check(uc_mem_map(uc, data_base, page_size, UC_PROT_READ | UC_PROT_WRITE));
    for (unsigned pass = 0; pass <= 1; ++pass) {
        put_le(data, one, 8);
        put_le(data + 8, 0, 8);
        check(uc_mem_write(uc, data_base, data, sizeof(data)));
        write_reg(uc, UC_X86_REG_EDI, data_base, false);
        write_reg(uc, UC_X86_REG_ECX, pass ? iterations : warm_iterations,
                  false);
        uint64_t cpu_start = now(CLOCK_THREAD_CPUTIME_ID);
        uint64_t start = now(CLOCK_MONOTONIC);
        check(uc_emu_start(uc, code_base, code_base + length, 0, 0));
        wall = now(CLOCK_MONOTONIC) - start;
        cpu = now(CLOCK_THREAD_CPUTIME_ID) - cpu_start;
    }
    verify("pc",
           read_reg(uc, long_mode ? UC_X86_REG_RIP : UC_X86_REG_EIP, long_mode),
           code_base + length);
    verify("ecx", read_reg(uc, UC_X86_REG_ECX, false), 0);
    check(uc_mem_read(uc, data_base, data, sizeof(data)));
    uint64_t result = 0;
    for (unsigned i = 0; i < 8; ++i) {
        result |= (uint64_t)data[8 + i] << (8 * i);
    }
    /* x87 stores the count as an integer; SSE as a double, exact here. The
     * transcendental loop leaves x unchanged. */
    double count = (double)hot_iterations;
    uint64_t count_bits;
    memcpy(&count_bits, &count, sizeof(count_bits));
    verify("result", result,
           transcendental ? one : use_x87 ? hot_iterations : count_bits);
    check(uc_close(uc));
    printf("%d,%s,%u,%" PRIu64 ",%" PRIu64 "\n", long_mode ? 64 : 32,
           names[w],
           transcendental ? 23 * iterations + 2
                          : 7 * hot_iterations + (use_x87 ? 6 : 4),
           wall, cpu);
    fflush(stdout);
}

/* Include the complete lifetime of short-lived engines. The checks are
 * intentionally inside the timed loop: no engine survives an iteration. */
static void run_lifecycle(uc_mode mode, enum workload w)
{
    const bool wide = mode == UC_MODE_64;
    const bool observed = w == create_observed;
    const int sp = wide ? UC_X86_REG_RSP : UC_X86_REG_ESP;
    const int pc = wide ? UC_X86_REG_RIP : UC_X86_REG_EIP;
    const uint8_t code[] = {0x83, 0xc0, 42}; /* add eax,42 */
    uint64_t start = now(CLOCK_MONOTONIC);
    uint64_t cpu = now(CLOCK_THREAD_CPUTIME_ID);
    for (unsigned i = 0; i < engine_lifetimes; ++i) {
        uc_engine *uc;
        uc_hook hook;
        uint64_t events = 0;
        uint32_t initial = i << 8;
        check(uc_open(UC_ARCH_X86, mode, &uc));
        check(uc_mem_map(uc, code_base, page_size, UC_PROT_ALL));
        check(uc_mem_write(uc, code_base, code, sizeof(code)));
        write_reg(uc, UC_X86_REG_EAX, initial, false);
        write_reg(uc, sp, stack_top, wide);
        if (observed) {
            check(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, trace, &events, 1, 0));
        }
        check(uc_emu_start(uc, code_base, code_base + sizeof(code), 0, 1));
        verify("a", read_reg(uc, UC_X86_REG_EAX, false), initial + 42);
        verify("pc", read_reg(uc, pc, wide), code_base + sizeof(code));
        verify("sp", read_reg(uc, sp, wide), stack_top);
        verify("events", events, observed);
        /* No carry, signed overflow or zero. The low byte has odd parity. */
        verify("flags", read_reg(uc, UC_X86_REG_EFLAGS, false) & 0x8d5, 0);
        check(uc_close(uc));
    }
    cpu = now(CLOCK_THREAD_CPUTIME_ID) - cpu;
    uint64_t wall = now(CLOCK_MONOTONIC) - start;
    printf("%d,%s,%u,%" PRIu64 ",%" PRIu64 "\n", wide ? 64 : 32, names[w],
           engine_lifetimes, wall, cpu);
    fflush(stdout);
}

static void run(uc_mode mode, enum workload workload)
{
    if (workload == create_step || workload == create_observed) {
        run_lifecycle(mode, workload);
        return;
    }
    /* Use identical guest bytes and expected state with and without a budget. */
    const enum workload w = workload == counted_memory ? memory_loop :
                            workload == counted_array ? array_update :
                            workload == counted_calls ? calls :
                            workload == limit_program ? short_program :
                            workload == limit_memory ? short_memory :
                            workload == switch_traced ? short_switch :
                            workload == flush_traced ? short_traced : workload;
    const bool budget = w == counted || w == counted_block ||
                        w == counted_probes || w == counted_observed ||
                        workload == counted_memory || workload == counted_array ||
                        workload == counted_calls;
    if (w == vector || w == string_copy || w == string_fill ||
        w == string_scan || w == string_compare) {
        run_bulk(mode, w);
        return;
    }
    if (w == x87_arith || w == sse_arith || w == x87_transcendental) {
        run_float(mode, w);
        return;
    }
    const bool cold = w == cold_linear || w == cold_branches ||
                      w == cold_memory || w == cold_mixed ||
                      w == cold_traced || w == cold_observed || w == cold_jumps ||
                      w == cold_hook || w == cold_alu || w == cold_observed_alu;
    const bool observe_all = combined_hooks(w);
    const bool trace_code = w == traced || w == cold_traced || w == cold_jumps ||
                            w == short_traced;
    const bool wide = w == wide_integer || w == wide_memory;
    const bool step = w == single_step || w == step_memory || w == step_alu ||
                      w == step_block || w == step_observed;
    const bool trace_block = w == block_traced || w == step_block ||
                             w == counted_block || w == counted_probes ||
                             workload == switch_traced;
    const bool long_mode = mode == UC_MODE_64;
    const bool repeated = repeated_start(w);
    const unsigned loops = repeated ? short_runs
                           : cold             ? cold_groups
                           : step             ? step_iterations
                                              : hot_iterations;
    const int pc_reg = long_mode ? UC_X86_REG_RIP : UC_X86_REG_EIP;
    const int sp_reg = long_mode ? UC_X86_REG_RSP : UC_X86_REG_ESP;
    const int a_reg = wide ? UC_X86_REG_RAX : UC_X86_REG_EAX;
    const int d_reg = wide ? UC_X86_REG_RDX : UC_X86_REG_EDX;
    const uint64_t a = wide ? UINT64_C(0x1234567800000011) : 17;
    const uint64_t d = wide ? UINT64_C(0xabcdef010000001d) : 29;
    struct program p = {.a = a, .d = d};
    uint8_t data[data_size] = {0};
    uc_engine *uc;
    uc_hook hook;
    uint64_t events = 0, probes = 0, reads = 0, writes = 0, faults = 0;
    build(&p, w, loops, cold, wide, long_mode);
    uint64_t end = code_base + p.length;
    struct stop_trace stop = {end, 0};
    if (w == slice_stop) {
        /* A callback must stop before this INC can execute. */
        p.code[p.length++] = 0xff;
        p.code[p.length++] = 0xc0;
        p.code[p.length++] = 0xf4;
    }
    check(uc_open(UC_ARCH_X86, mode, &uc));
    check(uc_mem_map(uc, code_base, (p.length / page_size + 1) * page_size,
                     UC_PROT_ALL));
    check(uc_mem_write(uc, code_base, p.code, p.length));
    check(uc_mem_map(uc, data_base, data_size, UC_PROT_READ | UC_PROT_WRITE));
    if (w == distant_hook || w == local_hook || w == cold_hook ||
        w == short_hook) {
        uint64_t watched = data_base + (w == distant_hook ? page_size : 0);
        check(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                          observe, &events, watched, watched + page_size - 1));
    } else if (trace_code || trace_block) {
        int kind = trace_code ? UC_HOOK_CODE : UC_HOOK_BLOCK;
        check(uc_hook_add(uc, &hook, kind, trace, &events, 1, 0));
        if (w == counted_probes) {
            /* Only the second instruction is inside the probe range. */
            check(uc_hook_add(uc, &hook, UC_HOOK_CODE, trace, &probes,
                              code_base + 2, code_base + 2));
            check(uc_hook_add(uc, &hook, UC_HOOK_INTR, unexpected_interrupt,
                              &faults, 1, 0));
            check(uc_hook_add(uc, &hook, UC_HOOK_INSN_INVALID, unexpected_insn,
                              &faults, 1, 0));
        }
    } else if (observe_all) {
        if (w == slice_stop) {
            check(uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_at_end, &stop, 1, 0));
        } else {
            check(uc_hook_add(uc, &hook, UC_HOOK_CODE, trace, &events, 1, 0));
        }
        check(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, observe, &reads, 1, 0));
        check(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, observe, &writes, 1, 0));
        check(uc_hook_add(uc, &hook, UC_HOOK_MEM_INVALID, unexpected_access,
                          &faults, 1, 0));
        check(uc_hook_add(uc, &hook, UC_HOOK_INTR, unexpected_interrupt,
                          &faults, 1, 0));
        check(uc_hook_add(uc, &hook, UC_HOOK_INSN_INVALID, unexpected_insn,
                          &faults, 1, 0));
    }

    uint64_t elapsed = 0, cpu_ns = 0;
    for (unsigned pass = cold ? 1 : 0; pass <= 1; pass++) {
        unsigned remaining = pass ? loops : warm_iterations;
        write_reg(uc, a_reg, a, wide);
        write_reg(uc, d_reg, d, wide);
        /* The count-shift loop counts in ECX up to EBX. */
        write_reg(uc, UC_X86_REG_EBX, w == count_shift ? remaining : 0, false);
        write_reg(uc, UC_X86_REG_ECX, w == count_shift ? 0 : remaining, false);
        write_reg(uc, sp_reg, stack_top, long_mode);
        write_reg(uc, UC_X86_REG_EDI, data_base, false);
        if (w == pointer_chain) {
            write_reg(uc, UC_X86_REG_EFLAGS, 3, false);
        }
        if (w == byte_table || w == pointer_chase || w == array_sum ||
            absolute_links(w)) {
            memcpy(data, p.expected, sizeof(data));
        } else {
            put_le(data, w == wide_memory ? a : 17, 8);
        }
        check(uc_mem_write(uc, data_base, data, sizeof(data)));
        events = probes = reads = writes = stop.count = 0;
        uint64_t cpu_start = now(CLOCK_THREAD_CPUTIME_ID);
        uint64_t start = now(CLOCK_MONOTONIC);
        if (w == short_switch) {
            size_t length = p.length - (switch_sites - 1) * page_size;
            for (unsigned i = 0; i < remaining; ++i) {
                uint64_t start_pc = code_base + (i % switch_sites) * page_size;
                check(uc_emu_start(uc, start_pc, start_pc + length, 0, 0));
            }
        } else if (workload == limit_program || workload == limit_memory) {
            for (unsigned i = 0; i < remaining; ++i) {
                check(uc_emu_start(uc, code_base, 0, 0, 4));
            }
        } else if (repeated) {
            for (unsigned i = 0; i < remaining; ++i) {
                if (workload == flush_traced) {
                    check(uc_ctl_flush_tb(uc));
                }
                check(uc_emu_start(uc, code_base,
                                   w == slice_stop ? UINT64_MAX : end, 0, 0));
            }
        } else if (step) {
            uint64_t pc = code_base;
            for (uint64_t i = 0; i < 6 * remaining; i++) {
                check(uc_emu_start(uc, pc, 0, 0, 1));
                pc = read_reg(uc, pc_reg, long_mode);
            }
        } else {
            check(uc_emu_start(uc, code_base, end, 0,
                               budget ? p.instructions : 0));
        }
        elapsed = now(CLOCK_MONOTONIC) - start;
        cpu_ns = now(CLOCK_THREAD_CPUTIME_ID) - cpu_start;
    }

    verify("pc", read_reg(uc, pc_reg, long_mode), end);
    verify("a", read_reg(uc, a_reg, wide), p.a);
    verify("d", read_reg(uc, d_reg, wide), p.d);
    verify("ebx", read_reg(uc, UC_X86_REG_EBX, false),
           (w == stream || w == array_sum || w == array_update)
               ? loops % stream_words
           : w == byte_table || w == byte_update || w == loop_update
               ? loops % data_size
           : w == pointer_chase ? p.index
           : increasing(w)      ? loops
                                : 0);
    verify("ecx", read_reg(uc, UC_X86_REG_ECX, false),
           cold || repeated || increasing(w) ? loops : 0);
    verify("edi", read_reg(uc, UC_X86_REG_EDI, false),
           absolute_links(w) ? data_base + 4 * p.index : data_base);
    verify("sp", read_reg(uc, sp_reg, long_mode), stack_top);
    uint32_t flags = read_reg(uc, UC_X86_REG_EFLAGS, false);
    if (w == loop_update) {
        /* LOOP writes no flag: the status is that of the AND in front of
         * it, which leaves AF undefined. */
        uint32_t index = loops % data_size;
        uint8_t x = index;
        x ^= x >> 4;
        x ^= x >> 2;
        x ^= x >> 1;
        verify("status", flags & 0x8c5, (!index << 6) | (!(x & 1) << 2));
    } else if (!cold && !repeated) {
        /* CMP ends with equality. DEC preserves the incoming carry on a
         * pure chain and the last ROL's carry on the mixed load loops. */
        unsigned carry = w == pointer_chain ? 1 :
                         w == pointer_chase || w == pointer_ring ? p.a & 1 : 0;
        verify("status", flags & 0x8d5, 0x44 | carry);
    } else {
        /* Cold and short programs finish with ADD EDX,3 or XOR EDX,EAX.
         * The fixed ADD inputs never overflow. XOR leaves AF undefined. */
        uint32_t d = p.d;
        uint8_t x = d;
        x ^= x >> 4;
        x ^= x >> 2;
        x ^= x >> 1;
        unsigned status = ((d >> 24) & 0x80) | (!d << 6) | (!(x & 1) << 2);
        if (w != cold_mixed && (d & 15) < 3) {
            status |= 0x10;
        }
        verify("status", flags & (w == cold_mixed ? 0x8c5 : 0x8d5), status);
    }
    check(uc_mem_read(uc, data_base, data, sizeof(data)));
    verify("ram mismatch", memcmp(data, p.expected, sizeof(data)) != 0, 0);
    if (w == slice_stop) {
        verify("callbacks including stops", stop.count, p.instructions + loops);
    } else {
        verify("callbacks", events,
               trace_code || observe_all || w == step_block ? p.instructions :
               w == local_hook || w == cold_hook || w == short_hook ? 2 * loops :
               trace_block ? loops : 0);
    }
    unsigned reads_per_group = w == cold_observed_alu || w == short_observed_alu
                                   ? 2 : observe_all ? 1 : 0;
    verify("reads", reads, loops * reads_per_group);
    verify("writes", writes, observe_all ? loops : 0);
    verify("probes", probes, w == counted_probes ? loops : 0);
    verify("faults", faults, 0);
    check(uc_close(uc));
    printf("%d,%s,%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n", long_mode ? 64 : 32,
           names[workload], p.instructions, elapsed, cpu_ns);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    bool list = argc == 2 && !strcmp(argv[1], "--list");
    bool run64 = argc < 3 || (argc == 3 && !strcmp(argv[2], "64"));
    bool run32 = argc < 3 || (argc == 3 && !strcmp(argv[2], "32"));
    bool matched = false;
    for (unsigned i = 0; i < workload_count; i++) {
        bool both = i != wide_integer && i != wide_memory;
        if (list) {
            printf("%s,64%s\n", names[i], both ? ",32" : "");
            matched = true;
        } else if (argc == 1 || !strcmp(argv[1], names[i])) {
            if (run64) {
                run(UC_MODE_64, i);
                matched = true;
            }
            if (both && run32) {
                run(UC_MODE_32, i);
                matched = true;
            }
        }
    }
    if (!matched) {
        fprintf(stderr, "usage: %s [--list | workload [32 | 64]]\n", argv[0]);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
