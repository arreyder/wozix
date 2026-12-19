/* Host shim for <maux.h> (the guest branch of apps/maux/service.c needs the
 * launch and poll primitives; POSIX supplies the rest). A2-1259. */
#ifndef MAUX_H
#define MAUX_H
#include <sys/types.h>
#define MAUX_FDACT_END 0
#define MAUX_FDACT_DUP 1
extern char **maux_environ;
pid_t maux_spawn(const char *path, char *const argv[], const unsigned char *act,
                 char *const envp[]);
int maux_poll(unsigned char mask, unsigned long deadline);
#endif
