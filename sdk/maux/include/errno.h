/* maux SDK: <errno.h> for cc65 and LLVM-MOS. Each libc's own numbers are
 * kept (its strerror table and runtime use them); the codes Unix programs
 * need and neither libc has are added above them. common/strerror.c
 * knows them all. */
#ifndef _MAUX_ERRNO_H
#define _MAUX_ERRNO_H
#ifdef __CC65__
#define _ERRNO_H
extern unsigned char __oserror;
extern int __errno;
#define errno __errno
#if __CC65_STD__ >= __CC65_STD_CC65__
#define _oserror __oserror
#define _osmaperrno __osmaperrno
#define _seterrno __seterrno
#define _directerrno __directerrno
#define _mappederrno __mappederrno
#endif
int __fastcall__ __osmaperrno(unsigned char oserror);
unsigned char __fastcall__ __seterrno(unsigned char code);
int __fastcall__ __directerrno(unsigned char code);
int __fastcall__ __mappederrno(unsigned char code);
#define ENOENT 1
#define ENOMEM 2
#define EACCES 3
#define ENODEV 4
#define EMFILE 5
#define EBUSY 6
#define EINVAL 7
#define ENOSPC 8
#define EEXIST 9
#define EAGAIN 10
#define EIO 11
#define EINTR 12
#define ENOSYS 13
#define ESPIPE 14
#define ERANGE 15
#define EBADF 16
#define ENOEXEC 17
#define EUNKNOWN 18
/* maux SDK additions */
#define ENOTDIR 19
#define EISDIR 20
#define EPIPE 21
#define ECHILD 22
#define E2BIG 23
#define ESRCH 24
#define EPERM 25
#define ENOTEMPTY 26
#define ENAMETOOLONG 27
#define EXDEV 28
#define EROFS 29
#define EDOM 30
#define EILSEQ 31
#define ENOTTY 32
#define ETIMEDOUT 33
#define ECONNREFUSED 34
#define ECONNRESET 35
#define ENOTCONN 36
#define EHOSTUNREACH 37
#define ENOTSUP 38
#define EMSGSIZE 39
#define __MAUX_ELAST 39
#else
#define _ERRNO_H_
extern int _errno;
#define errno _errno
#define EPERM 1
#define ENOENT 2
#define ESRCH 3
#define EINTR 4
#define EIO 5
#define E2BIG 7
#define ENOEXEC 8
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EBUSY 16
#define EEXIST 17
#define EXDEV 18
#define ENODEV 19
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define EMFILE 24
#define ENOTTY 25
#define ENOSPC 28
#define ESPIPE 29
#define EROFS 30
#define EPIPE 32
#define EDOM 33
#define ERANGE 34
#define ENAMETOOLONG 36
#define ENOSYS 38
#define ENOTEMPTY 39
#define EILSEQ 84
#define EUNKNOWN 85
#define EMSGSIZE 90
#define ECONNRESET 104
#define ENOTCONN 107
#define ETIMEDOUT 110
#define ECONNREFUSED 111
#define EHOSTUNREACH 113
#define ENOTSUP 114
#define __MAUX_ELAST 114
#endif
#endif
