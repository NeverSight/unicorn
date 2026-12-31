/* Unicorn Emulator Engine */
/* Modified by NeverD contributors, 2026-12-31: live x86 registers. */
/* Modified by NeverD contributors, 2026-12-31: checked x86 batches. */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */

/* Modified by NeverD contributors, 2026-12-19: scalar execution and register transfers. */

#ifndef UC_QEMU_TARGET_I386_H
#define UC_QEMU_TARGET_I386_H

// functions to read & write registers
uc_err reg_read_x86_64(void *env, int mode, unsigned int regid, void *value,
                       size_t *size);
uc_err reg_write_x86_64(void *env, int mode, unsigned int regid,
                        const void *value, size_t *size, int *setpc);

uc_err x86_read_reg(struct uc_struct *uc, unsigned regid, void *value);
uc_err x86_read_batch(struct uc_struct *uc, const int *regs,
                      void *const *vals, int count);

uc_err x86_write_reg(struct uc_struct *uc, unsigned regid, const void *value,
                     int *setpc);
uc_err x86_write_batch(struct uc_struct *uc, const int *regs,
                       void *const *vals, int count, int *setpc);

#if defined(__GNUC__) && !defined(_WIN32)
#define X86_REG_INTERNAL __attribute__((visibility("hidden")))
#else
#define X86_REG_INTERNAL
#endif
X86_REG_INTERNAL
uc_err x86_read_batch2(struct uc_struct *uc, const int *regs,
                       void *const *vals, size_t *sizes, int count);
X86_REG_INTERNAL
uc_err x86_write_batch2(struct uc_struct *uc, const int *regs,
                        const void *const *vals, size_t *sizes, int count,
                        int *setpc);

/* Only live, unsized transfers may use this layout. The target
 * supplies offsets into the CPU state. A zero width delegates to
 * the target accessor, including its handling of unsupported IDs.
 * Every legacy entry also has a long-mode view. */
typedef struct X86LiveReg {
    uint16_t offset;
    uint8_t wide;
    uint8_t legacy;
} X86LiveReg;

X86_REG_INTERNAL extern const X86LiveReg x86_live_regs[UC_X86_REG_ENDING];

static inline bool x86_pc_register(int id)
{
    return id == UC_X86_REG_RIP || id == UC_X86_REG_EIP || id == UC_X86_REG_IP;
}

/* Public buffers can be unaligned. Keep fixed-size copies for each
 * common width, and use host integers for views that need the full slot. */
static inline bool x86_live_register(void *env, int mode, unsigned id,
                                     void *out, const void *in, bool write)
{
    if (id >= UC_X86_REG_ENDING) {
        return false;
    }
    const X86LiveReg *reg = &x86_live_regs[id];
    if (!reg->wide) {
        return false;
    }
    uint8_t *field = (uint8_t *)env + reg->offset;
    unsigned width;

    if (likely(mode == UC_MODE_64)) {
        if (likely(reg->wide == sizeof(uint64_t))) {
            if (write) {
                memcpy(field, in, sizeof(uint64_t));
            } else {
                memcpy(out, field, sizeof(uint64_t));
            }
            return true;
        }
        if (reg->wide == sizeof(uint32_t)) {
            uint32_t value;
            uint64_t word;
            memcpy(&word, field, sizeof(word));
            if (write) {
                memcpy(&value, in, sizeof(value));
                word = id == UC_X86_REG_EIP
                           ? value
                           : (word & ~((uint64_t)UINT32_MAX)) | value;
                memcpy(field, &word, sizeof(word));
            } else {
                value = (uint32_t)word;
                memcpy(out, &value, sizeof(value));
            }
            return true;
        }
        width = reg->wide;
    } else if (mode == UC_MODE_32 || mode == UC_MODE_16) {
        if (likely(reg->legacy == sizeof(uint32_t))) {
            uint32_t value;
            uint64_t word;
            if (write) {
                memcpy(&value, in, sizeof(value));
                word = value;
                memcpy(field, &word, sizeof(word));
            } else {
                memcpy(&word, field, sizeof(word));
                value = (uint32_t)word;
                memcpy(out, &value, sizeof(value));
            }
            return true;
        }
        if (reg->legacy == sizeof(uint64_t)) {
            if (write) {
                memcpy(field, in, sizeof(uint64_t));
            } else {
                memcpy(out, field, sizeof(uint64_t));
            }
            return true;
        }
        width = reg->legacy;
        if (!width) {
            return false;
        }
    } else {
        return false;
    }
    if (width == sizeof(uint16_t)) {
        if (id == UC_X86_REG_IP) {
            uint64_t word;
            uint16_t value;
            memcpy(&word, field, sizeof(word));
            if (write) {
                memcpy(&value, in, sizeof(value));
                word = mode == UC_MODE_64
                           ? (word & ~((uint64_t)UINT16_MAX)) | value
                           : value;
                memcpy(field, &word, sizeof(word));
            } else {
                value = (uint16_t)word;
                memcpy(out, &value, sizeof(value));
            }
            return true;
        }
        if (write) {
            memcpy(field, in, sizeof(uint16_t));
        } else {
            memcpy(out, field, sizeof(uint16_t));
        }
        return true;
    }
    if (width == 2 * sizeof(uint64_t)) {
        if (write) {
            memcpy(field, in, 2 * sizeof(uint64_t));
        } else {
            memcpy(out, field, 2 * sizeof(uint64_t));
        }
        return true;
    }
    if (width == 4 * sizeof(uint64_t)) {
        if (write) {
            memcpy(field, in, 4 * sizeof(uint64_t));
        } else {
            memcpy(out, field, 4 * sizeof(uint64_t));
        }
        return true;
    }
    if (width == sizeof(uint8_t)) {
        if (write) {
            memcpy(field, in, sizeof(uint8_t));
        } else {
            memcpy(out, field, sizeof(uint8_t));
        }
        return true;
    }
    return false;
}

X86_REG_INTERNAL
uc_err x86_read_remaining(struct uc_struct *uc, unsigned regid, void *value);
X86_REG_INTERNAL
uc_err x86_write_remaining(struct uc_struct *uc, unsigned regid,
                           const void *value, int *setpc);
#undef X86_REG_INTERNAL

void uc_init_x86_64(struct uc_struct *uc);
bool x86_resident_scalar(struct uc_struct *uc, uint64_t pc, uint64_t until,
                         size_t count);
bool x86_observed_step(struct uc_struct *uc, uint64_t pc, uint64_t until);
void x86_observed_run(struct uc_struct *uc, uint64_t pc);
#endif
