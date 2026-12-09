/* maux SDK: POSIX types, shared by cc65 and LLVM-MOS (sdk/maux/README.md).
 * Widths are this machine's: int is 16 bits, long 32. */
#ifndef _MAUX_SYS_TYPES_H
#define _MAUX_SYS_TYPES_H
#ifndef _TYPES_H
#define _TYPES_H            /* keep cc65's own sys/types.h out */
#endif
#ifndef _HAVE_size_t
#define _HAVE_size_t
typedef unsigned size_t;
#endif
#ifndef _HAVE_off_t
#define _HAVE_off_t
typedef long off_t;         /* ProDOS EOF is 24 bits */
#endif
typedef int ssize_t;
typedef int pid_t;          /* a pid is the process's RamWorks bank number */
typedef unsigned mode_t;
typedef unsigned uid_t;   /* Minix v2 i_uid is uint16 (A2-719) */
typedef unsigned gid_t;   /* Minix v2 i_gid is uint16 (A2-719) */
typedef unsigned long dev_t;
typedef unsigned long ino_t;
typedef unsigned nlink_t;
typedef unsigned long blkcnt_t;
typedef unsigned blksize_t;
#define _HAVE_dev_t
#define _HAVE_ino_t
#define _HAVE_nlink_t
#define _HAVE_uid_t
#define _HAVE_gid_t
#define _HAVE_mode_t
#endif
