/* maux SDK, LLVM-MOS only: the common libc's time.h plus what maux adds. */
#include_next <time.h>
typedef long clock_t;          /* the common libc declares long clock(void) */
#ifndef CLOCKS_PER_SEC
#define CLOCKS_PER_SEC 60L  /* maux's tick: mouse VBL or Mockingboard timer */
#endif
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif
int clock_gettime(clockid_t id, struct timespec *tp);
