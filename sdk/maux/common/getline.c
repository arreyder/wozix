/* getline/getdelim (POSIX.1-2008) over the libc's getc. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>

ssize_t getdelim(char **line, size_t *size, int delim, FILE *fp)
{
    size_t n = 0;
    int c;
    char *p;
    if (!line || !size) {
        errno = EINVAL;
        return -1;
    }
    for (;;) {
        if (n + 2 > *size || !*line) {
            size_t ns = *size < 64 ? 64 : *size * 2;
            if ((p = realloc(*line, ns)) == 0) {
                errno = ENOMEM;
                return -1;
            }
            *line = p;
            *size = ns;
        }
        /* L4 workaround: never call getc() on a stream already at EOF.
         * LLVM-MOS stdio-full fgetc treats the already-set _FEOF as an
         * error (_FERROR + errno=EBADF); stopping here keeps ferror() == 0
         * with POSIX -1 return. Genuine errors still surface: feof() is
         * false for them, so the getc below still runs and reports. */
        if (feof(fp))
            break;
        if ((c = getc(fp)) == EOF)
            break;
        (*line)[n++] = (char)c;
        if (c == delim)
            break;
    }
    (*line)[n] = 0;
    return n ? (ssize_t)n : -1;
}

ssize_t getline(char **line, size_t *size, FILE *fp)
{
    return getdelim(line, size, '\n', fp);
}
