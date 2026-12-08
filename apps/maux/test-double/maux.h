/* Host-test double for <maux.h> (A2-640): only what iotop.c needs. The
 * real SDK header is target-only; sleep()/read() come from the system
 * <unistd.h> via test-double/unistd.h below.
 */
#ifndef IOTOP_TEST_MAUX_H
#define IOTOP_TEST_MAUX_H

int maux_poll(unsigned char mask, unsigned long deadline);

#endif
