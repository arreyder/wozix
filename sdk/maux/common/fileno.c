/* fileno(3) in its own archive object so callers of fileno()/isatty(fileno(stdout))
 * do not pull posixextra.o (which references fopen/fclose -> llvm-mos stdio-full.c.obj
 * and its .fini.100 _stdio_closeall anchor, plus malloc/free/fileio/stat/proc/kstat).
 *
 * Semantic compatibility across all three LLVM-MOS stdio tiers:
 *  - llvm-mos stdio-minimal: defines weak stdin=(FILE*)1, stdout=(FILE*)2,
 *    stderr=(FILE*)3 (sentinel pointers in zero page, never valid struct _FILE*
 *    on maux where user RAM starts at $0800). Handled explicitly without
 *    referencing stdin/stdout/stderr symbols.
 *  - llvm-mos stdio-full & maux ministdio: real struct _FILE* (>= $0800) with
 *    signed char fd at offset 0.
 */
#include <errno.h>
#include <stdio.h>

#ifndef __CC65__
int fileno(FILE *fp)
{
    int fd;
    if (!fp) {
        errno = EBADF;
        return -1;
    }
    if (fp == (FILE *)1)
        return 0;
    if (fp == (FILE *)2)
        return 1;
    if (fp == (FILE *)3)
        return 2;
    fd = *(const signed char *)fp;
    if (fd < 0 || fd > 7) {
        errno = EBADF;
        return -1;
    }
    return fd;
}
#endif
