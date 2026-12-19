/* maux SDK: POSIX types, shared by cc65 and LLVM-MOS (sdk/maux/README.md).
 * Widths are this machine's: int is 16 bits, long 32. */
#ifndef _MAUX_SYS_TYPES_H
#define _MAUX_SYS_TYPES_H
#ifndef _TYPES_H
#define _TYPES_H            /* keep cc65's own sys/types.h out */
#endif
/* Host unit tests compile the shipped SDK sources with the host compiler.
 * The C library already owns the POSIX names (gcc 15 brings size_t in via
 * <stddef.h> from <string.h>), so defer to the real header instead of the
 * 16-bit maux typedefs below.  Cross builds (__mos__ / __CC65__) are
 * unchanged (A2-1411). */
#if !defined(__mos__) && !defined(__CC65__)
#include_next <sys/types.h>
#define _MAUX_HOST_POSIX_TYPES 1
/* A2-1972: glibc's blksize_t typedef is __USE_MISC/__USE_XOPEN_EXTENDED
 * only, and this header set is compiled with -std=c99 (no default
 * feature macros) by the host gates -- so the host header included
 * above often does NOT define it, and sys/stat.h's st_blksize then
 * fails with "unknown type name blksize_t". Supply the maux width in
 * exactly that case; when a host TU enables the feature macros
 * (e.g. -D_DEFAULT_SOURCE) glibc's own typedef is taken instead and
 * there is no duplicate. Cross builds never enter this block. */
#if !defined(__USE_MISC) && !defined(__USE_XOPEN_EXTENDED)
typedef unsigned blksize_t;
#endif
#endif
#ifndef _HAVE_size_t
#define _HAVE_size_t
#ifndef _MAUX_HOST_POSIX_TYPES
typedef unsigned size_t;
#endif
#endif
#ifndef _HAVE_off_t
#define _HAVE_off_t
#ifndef _MAUX_HOST_POSIX_TYPES
typedef long off_t;         /* ProDOS EOF is 24 bits */
#endif
#endif
#ifndef _MAUX_HOST_POSIX_TYPES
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
#endif
#define _HAVE_dev_t
#define _HAVE_ino_t
#define _HAVE_nlink_t
#define _HAVE_uid_t
#define _HAVE_gid_t
#define _HAVE_mode_t
#endif
