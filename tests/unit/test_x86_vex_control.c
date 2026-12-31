/* Modified by NeverD contributors, 2026-12-31:
 * use little-endian memory operands. */
/* Original VEX MXCSR regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"

#define UC_X86_CONTROL_VALUE(Name, Value) static const uint64_t Name = Value;
#define UC_X86_CONTROL_BYTES(Name, ...)                                        \
  static const uint8_t Name[] = {__VA_ARGS__};
#include "x86_vex_control.def"
#undef UC_X86_CONTROL_BYTES
#undef UC_X86_CONTROL_VALUE

/* VLDMXCSR and VSTMXCSR load and store MXCSR like LDMXCSR and STMXCSR. */
static void load_store(uint64_t Limit) {
  uc_engine *UC = NULL;
  uint32_t Value = (uint32_t)Loaded, Stored = 0, Control = 0;
  uint64_t BX = Data;
  OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
  OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
  OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
  OK(uc_mem_write(UC, Code, LoadStore, sizeof(LoadStore)));
  OK(WRITE_VALUES(UC, Data, &Value, sizeof(Value)));
  OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
  OK(uc_emu_start(UC, Code, Code + sizeof(LoadStore), Limit, 0));
  OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Control));
  OK(READ_VALUES(UC, Data + StoreOffset, &Stored, sizeof(Stored)));
  TEST_CHECK(Control == Loaded);
  TEST_MSG("mxcsr %#x", Control);
  TEST_CHECK(Stored == Loaded);
  TEST_MSG("stored %#x", Stored);
  OK(uc_close(UC));
}

/* Only the unprefixed VEX 0F AE forms exist. */
static void prefixed_group(uint64_t Limit) {
  uc_engine *UC = NULL;
  OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
  OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
  OK(uc_mem_write(UC, Code, PrefixedGroup, sizeof(PrefixedGroup)));
  uc_assert_err(UC_ERR_INSN_INVALID,
                uc_emu_start(UC, Code, Code + sizeof(PrefixedGroup), Limit,
                             0));
  OK(uc_close(UC));
}

static void GenericEntry(void) {
  load_store(Timeout);
  prefixed_group(Timeout);
}
static void ResidentEntry(void) {
  load_store(0);
  prefixed_group(0);
}

TEST_LIST = {
#define UC_X86_CONTROL_TEST(Name) {#Name, Name},
#include "x86_vex_control.def"
#undef UC_X86_CONTROL_TEST
    {NULL, NULL}};
