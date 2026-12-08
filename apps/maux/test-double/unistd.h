/* Host-test double for <unistd.h> (A2-640): forwards to the system
 * header. The real SDK <unistd.h> redefines size_t and cannot coexist
 * with host libc, but iotop.c only needs sleep()/read() here.
 */
#ifndef IOTOP_TEST_UNISTD_H
#define IOTOP_TEST_UNISTD_H

#include_next <unistd.h>

#endif
