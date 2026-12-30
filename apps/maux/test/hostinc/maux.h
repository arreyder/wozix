/* maux.h for the host tests of pwdb.h (A2-893): the one call it uses. */
#ifndef HOST_MAUX_H
#define HOST_MAUX_H
static inline int maux_set_binary(int fd, int on) { (void)fd; (void)on; return 0; }
#endif
