/* Modified by NeverD contributors, 2026-12-31: AArch64 register reads. */
/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified by NeverD contributors, 2026-12-27: AArch64 batch reads. */
/* Modified by NeverD contributors, 2026-12-30: AArch64 register writes. */
/* Modified by NeverD contributors, 2026-12-31: ARM register batches. */

#ifndef UC_QEMU_TARGET_ARM_H
#define UC_QEMU_TARGET_ARM_H

// functions to read & write registers
uc_err reg_read_arm(void *env, int mode, unsigned int regid, void *value,
                    size_t *size);
uc_err reg_read_aarch64(void *env, int mode, unsigned int regid, void *value,
                        size_t *size);

#if defined(__GNUC__) && !defined(_WIN32)
#define ARM_REG_INTERNAL __attribute__((visibility("hidden")))
#else
#define ARM_REG_INTERNAL
#endif
ARM_REG_INTERNAL
uc_err arm64_read_reg(struct uc_struct *uc, unsigned int regid, void *value);
ARM_REG_INTERNAL
uc_err arm64_read_batch(struct uc_struct *uc, const int *regs,
                        void *const *vals, int count);
ARM_REG_INTERNAL
uc_err arm64_read_batch2(struct uc_struct *uc, const int *regs,
                         void *const *vals, size_t *sizes, int count);
ARM_REG_INTERNAL
uc_err arm64_write_batch(struct uc_struct *uc, const int *regs,
                         void *const *vals, int count, int *setpc);
ARM_REG_INTERNAL
uc_err arm64_write_batch2(struct uc_struct *uc, const int *regs,
                          const void *const *vals, size_t *sizes, int count,
                          int *setpc);
ARM_REG_INTERNAL
uc_err arm64_write_reg(struct uc_struct *uc, unsigned int regid,
                       const void *value, int *setpc);

ARM_REG_INTERNAL
uc_err arm_read_batch(struct uc_struct *uc, const int *regs,
                      void *const *vals, int count);
ARM_REG_INTERNAL
uc_err arm_read_batch2(struct uc_struct *uc, const int *regs,
                       void *const *vals, size_t *sizes, int count);
ARM_REG_INTERNAL
uc_err arm_write_batch(struct uc_struct *uc, const int *regs,
                       void *const *vals, int count, int *setpc);
ARM_REG_INTERNAL
uc_err arm_write_batch2(struct uc_struct *uc, const int *regs,
                        const void *const *vals, size_t *sizes, int count,
                        int *setpc);
#undef ARM_REG_INTERNAL

uc_err reg_write_arm(void *env, int mode, unsigned int regid, const void *value,
                     size_t *size, int *setpc);
uc_err reg_write_aarch64(void *env, int mode, unsigned int regid,
                         const void *value, size_t *size, int *setpc);

void uc_init_arm(struct uc_struct *uc);
void uc_init_aarch64(struct uc_struct *uc);
#endif
