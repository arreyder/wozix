/* maux SDK: process priority, getpriority()/setpriority() over SYS_CRED ops
 * 7/8 of the direct-boot kernel (A2-1619; <maux.h> maux_getpriority).
 * PRIO_PROCESS only: a who of 0 is the caller. A nice is -20..+19; setting
 * clamps. Root may set any process to anything, anyone else only its own and
 * only up (EPERM). getpriority returns the nice itself, so -1 is a valid
 * answer: clear errno before the call. PRIO_PGRP and PRIO_USER: EINVAL. */
#ifndef _MAUX_SYS_RESOURCE_H
#define _MAUX_SYS_RESOURCE_H
#include <sys/types.h>
#define PRIO_PROCESS 0
#define PRIO_PGRP    1
#define PRIO_USER    2
#ifndef _MAUX_HOST_POSIX_TYPES
#ifndef _MAUX_HAVE_id_t
#define _MAUX_HAVE_id_t
typedef int id_t;
#endif
#endif
int getpriority(int which, id_t who);
int setpriority(int which, id_t who, int prio);
#endif
