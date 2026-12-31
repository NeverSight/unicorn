/* Modified by NeverD contributors, 2026-12-31:
 * load the control word and environment from little-endian memory. */
/* Original x87 control-load regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"

#define UC_X86_FPU_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_fpu_control_load.def"
#undef UC_X86_FPU_VALUE

typedef struct {
  const char *Name;
  uint16_t Stored, Loaded;
} ControlCase;

typedef struct {
  const char *Name;
  uint16_t Control, Status, Loaded;
} EnvironmentCase;

static const ControlCase Controls[] = {
#define UC_X86_FPU_CONTROL(Name, Stored, Loaded) {#Name, Stored, Loaded},
#include "x86_fpu_control_load.def"
#undef UC_X86_FPU_CONTROL
};

static const EnvironmentCase Environments[] = {
#define UC_X86_FPU_ENVIRONMENT(Name, Control, Status, Loaded)                  \
  {#Name, Control, Status, Loaded},
#include "x86_fpu_control_load.def"
#undef UC_X86_FPU_ENVIRONMENT
};

static const uint8_t LoadControl[] = {0xd9, 0x2b};     /* fldcw [rbx] */
static const uint8_t LoadEnvironment[] = {0xd9, 0x23}; /* fldenv [rbx] */

static uc_engine *open_code(const uint8_t *Bytes, size_t Size,
                            const uint16_t *Image, size_t ImageBytes) {
  uc_engine *UC = NULL;
  uint64_t BX = Data;
  OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
  OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
  OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
  OK(uc_mem_write(UC, Code, Bytes, Size));
  OK(WRITE_VALUES(UC, Data, Image, ImageBytes));
  OK(uc_reg_write(UC, UC_X86_REG_RBX, &BX));
  return UC;
}

/* A loaded control word keeps bits 0-5 and 8-12, reads bit 6 as 1 and
 * the other reserved bits as 0. A loaded status word's error summary and
 * busy bits follow the exceptions the control word leaves unmasked. */
static void run_cases(uint64_t Limit) {
  for (size_t I = 0; I < sizeof(Controls) / sizeof(Controls[0]); ++I) {
    uint16_t Word = Controls[I].Stored;
    uc_engine *UC = open_code(LoadControl, sizeof(LoadControl), &Word,
                              sizeof(Word));
    TEST_CASE(Controls[I].Name);
    OK(uc_emu_start(UC, Code, Code + sizeof(LoadControl), Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_FPCW, &Word));
    TEST_CHECK(Word == Controls[I].Loaded);
    TEST_MSG("control %#x", Word);
    OK(uc_close(UC));
  }
  for (size_t I = 0; I < sizeof(Environments) / sizeof(Environments[0]);
       ++I) {
    const EnvironmentCase *Case = &Environments[I];
    uint16_t Image[14] = {Case->Control, 0, Case->Status, 0, 0xffff, 0};
    uint16_t Word = 0;
    uc_engine *UC = open_code(LoadEnvironment, sizeof(LoadEnvironment),
                              Image, sizeof(Image));
    TEST_CASE(Case->Name);
    OK(uc_emu_start(UC, Code, Code + sizeof(LoadEnvironment), Limit, 0));
    OK(uc_reg_read(UC, UC_X86_REG_FPSW, &Word));
    TEST_CHECK(Word == Case->Loaded);
    TEST_MSG("status %#x", Word);
    OK(uc_close(UC));
  }
  TEST_CASE(NULL);
}

static void GenericEntry(void) { run_cases(Timeout); }
static void ResidentEntry(void) { run_cases(0); }

TEST_LIST = {
#define UC_X86_FPU_TEST(Name) {#Name, Name},
#include "x86_fpu_control_load.def"
#undef UC_X86_FPU_TEST
    {NULL, NULL}};
