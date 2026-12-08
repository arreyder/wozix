/* maux SDK integer + POSIX limits for cc65.
 *
 * maux-cl65 passes -I sdk/maux/include, and cc65 has no #include_next, so this
 * file must supply the standard integer limits itself (shadowing
 * share/cc65/include/limits.h, which under -t none would give PATH_MAX=17) plus
 * the maux POSIX limits that sdk/maux/include/llvm/limits.h gives LLVM-MOS.
 *
 * Under LLVM-MOS the search order is "-I sdk/include/llvm -I sdk/include", so
 * <limits.h> resolves to llvm/limits.h first. Its "#include_next <limits.h>"
 * reaches this file; this file then #include_next's the real LLVM-MOS SDK
 * limits.h, so nothing is shadowed and llvm/limits.h still owns the maux POSIX
 * limits (its own "#ifndef" guards make them idempotent).
 */
#ifndef _MAUX_LIMITS_H
#define _MAUX_LIMITS_H

#if defined(__mos__) || defined(__LLVM_MOS__)
/* Reached only through sdk/include/llvm/limits.h's #include_next: pull the
 * compiler's own limits.h from the next search directory (GCC/clang only). */
#include_next <limits.h>
#else
/* cc65's standard integer limits (cc65 charset: char is unsigned). */
#define CHAR_BIT  8

#define SCHAR_MIN ((signed char) 0x80)
#define SCHAR_MAX 127

#define UCHAR_MAX 255

#define CHAR_MIN  0
#define CHAR_MAX  255

#define SHRT_MIN  ((short) 0x8000)
#define SHRT_MAX  32767

#define USHRT_MAX 65535U

#define INT_MIN   ((int) 0x8000)
#define INT_MAX   32767

#define UINT_MAX  65535U

#define LONG_MAX  2147483647L
#define LONG_MIN  ((long) 0x80000000)

#define ULONG_MAX 4294967295UL

/* maux POSIX limits -- keep in sync with sdk/maux/include/llvm/limits.h. */
#ifndef PATH_MAX
#define PATH_MAX 64
#endif
#ifndef NAME_MAX
#define NAME_MAX 15
#endif
#ifndef LINE_MAX
#define LINE_MAX 256
#endif
#ifndef PIPE_BUF
#define PIPE_BUF 1
#endif
#ifndef IOV_MAX
#define IOV_MAX 16
#endif
#ifndef SYMLOOP_MAX
#define SYMLOOP_MAX 8
#endif
#ifndef OPEN_MAX
#define OPEN_MAX 8
#endif
#ifndef ARG_MAX
#define ARG_MAX 1024
#endif
#ifndef SSIZE_MAX
#define SSIZE_MAX 32767
#endif
#endif /* __mos__ || __LLVM_MOS__ */

#endif /* _MAUX_LIMITS_H */
