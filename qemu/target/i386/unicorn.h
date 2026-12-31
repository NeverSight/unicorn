/* Unicorn Emulator Engine */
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
#undef X86_REG_INTERNAL

void uc_init_x86_64(struct uc_struct *uc);
bool x86_resident_scalar(struct uc_struct *uc, uint64_t pc, uint64_t until,
                         size_t count);
bool x86_observed_step(struct uc_struct *uc, uint64_t pc, uint64_t until);
void x86_observed_run(struct uc_struct *uc, uint64_t pc);
#endif
