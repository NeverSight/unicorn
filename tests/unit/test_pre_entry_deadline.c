/* Original pre-entry deadline regression, NeverD contributors, 2026-09-30.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#include <errno.h>
#include <time.h>
#include <pthread.h>

#define UC_DEADLINE_VALUE(Name, Value) static const uint64_t Name = Value;
#include "pre_entry_deadline.def"
#undef UC_DEADLINE_VALUE

static bool Delay;
static uc_engine *Engine;
extern int __real_pthread_cond_signal(pthread_cond_t *);

/* The engine wakes its timer thread with this signal when a timed run
 * starts. Hold the run until the timer has fired, so that its deadline
 * passes before vm_start can reset the native exit state. No engine-private
 * state is read or changed by this scheduling control. */
int __wrap_pthread_cond_signal(pthread_cond_t *Cond) {
  int Status = __real_pthread_cond_signal(Cond);
  if (Delay) {
    struct timespec Pause = {0, 100000};
    for (unsigned I = 0; I < 100000; ++I) {
      size_t TimedOut = 0;
      if (uc_query(Engine, UC_QUERY_TIMEOUT, &TimedOut) == UC_ERR_OK &&
          TimedOut)
        break;
      nanosleep(&Pause, NULL);
    }
  }
  return Status;
}

static void deadline_before_entry(uc_arch Arch, uc_mode Mode, int Register,
                                  const uint8_t *Bytes, size_t Size) {
  uc_engine *UC = NULL;
  uint64_t Counter = 0;
  size_t TimedOut = 0;
  OK(uc_open(Arch, Mode, &UC));
  OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
  OK(uc_mem_write(UC, Code, Bytes, Size));
  OK(uc_reg_write(UC, Register, &Counter));
  Engine = UC;
  Delay = true;
  OK(uc_emu_start(UC, Code, UINT64_MAX, ShortTimeout, 0));
  Delay = false;
  OK(uc_query(UC, UC_QUERY_TIMEOUT, &TimedOut));
  TEST_CHECK(TimedOut);
  OK(uc_reg_read(UC, Register, &Counter));
  TEST_CHECK(Counter == 0);
  // A subsequent run consumes its own budget and makes exactly one effect.
  OK(uc_emu_start(UC, Code, UINT64_MAX, Timeout, OneInstruction));
  OK(uc_query(UC, UC_QUERY_TIMEOUT, &TimedOut));
  TEST_CHECK(!TimedOut);
  OK(uc_reg_read(UC, Register, &Counter));
  TEST_CHECK(Counter == OneInstruction);
  OK(uc_close(UC));
}

#define UC_DEADLINE_CASE(Name, Arch, Mode, Register, ...)                      \
  static void Name(void) {                                                     \
    const uint8_t Bytes[] = {__VA_ARGS__};                                     \
    deadline_before_entry(Arch, Mode, Register, Bytes, sizeof(Bytes));         \
  }
#include "pre_entry_deadline.def"
#undef UC_DEADLINE_CASE

TEST_LIST = {
#define UC_DEADLINE_CASE(Name, Arch, Mode, Register, ...) {#Name, Name},
#include "pre_entry_deadline.def"
#undef UC_DEADLINE_CASE
    {NULL, NULL}};
