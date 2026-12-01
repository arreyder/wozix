/* String functions POSIX programs expect that a libc here lacks, and
 * strerror for the SDK's extended errno (include/errno.h). */
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef __CC65__                    /* cc65's stricmp.o already exports these */
int strcasecmp(const char *a, const char *b)
{
    unsigned char x, y;
    do {
        x = tolower((unsigned char)*a++);
        y = tolower((unsigned char)*b++);
    } while (x && x == y);
    return x - y;
}

int strncasecmp(const char *a, const char *b, size_t n)
{
    unsigned char x = 0, y = 0;
    while (n--) {
        x = tolower((unsigned char)*a++);
        y = tolower((unsigned char)*b++);
        if (!x || x != y)
            break;
    }
    return x - y;
}

size_t strnlen(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && s[i])
        ++i;
    return i;
}

char *strndup(const char *s, size_t n)
{
    size_t len = strnlen(s, n);
    char *d = malloc(len + 1);
    if (d) {
        memcpy(d, s, len);
        d[len] = 0;
    }
    return d;
}

char *strdup(const char *s)
{
    return strndup(s, (size_t)-1);
}
#endif

size_t strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src), copy;
    if (size) {
        copy = len >= size ? size - 1 : len;
        memcpy(dst, src, copy);
        dst[copy] = 0;
    }
    return len;
}

size_t strlcat(char *dst, const char *src, size_t size)
{
    size_t dlen = 0, slen = strlen(src), copy;
    while (dlen < size && dst[dlen])
        ++dlen;
    if (dlen == size)
        return size + slen;
    copy = slen >= size - dlen ? size - dlen - 1 : slen;
    memcpy(dst + dlen, src, copy);
    dst[dlen + copy] = 0;
    return dlen + slen;
}

char *strsep(char **stringp, const char *delim)
{
    char *s = *stringp, *p;
    if (!s)
        return 0;
    p = s + strcspn(s, delim);
    if (*p) {
        *p++ = 0;
        *stringp = p;
    } else {
        *stringp = 0;
    }
    return s;
}

void *memmem(const void *haystack, size_t hlen, const void *needle, size_t nlen)
{
    const unsigned char *h = (const unsigned char *)haystack;
    const unsigned char *n = (const unsigned char *)needle;
    size_t i;
    if (!nlen)
        return (void *)h;
    if (nlen > hlen)
        return 0;
    for (i = 0; i <= hlen - nlen; ++i)
        if (h[i] == n[0] && memcmp(h + i, n, nlen) == 0)
            return (void *)(h + i);
    return 0;
}

#ifdef __CC65__
char *strerror(int e)
#else
const char *strerror(int e)         /* the LLVM-MOS libc declares it const */
#endif
{
    static char unk[] = "Unknown error 000";
    switch (e) {
    case 0: return "Success";
    case EPERM: return "Operation not permitted";
    case ENOENT: return "No such file or directory";
    case ESRCH: return "No such process";
    case EINTR: return "Interrupted system call";
    case EIO: return "Input/output error";
    case E2BIG: return "Argument list too long";
    case ENOEXEC: return "Exec format error";
    case EBADF: return "Bad file descriptor";
    case ECHILD: return "No child processes";
    case EAGAIN: return "Resource temporarily unavailable";
    case ENOMEM: return "Cannot allocate memory";
    case EACCES: return "Permission denied";
    case EBUSY: return "Device or resource busy";
    case EEXIST: return "File exists";
    case EXDEV: return "Invalid cross-device link";
    case ENODEV: return "No such device";
    case ENOTDIR: return "Not a directory";
    case EISDIR: return "Is a directory";
    case EINVAL: return "Invalid argument";
    case EMFILE: return "Too many open files";
    case ENOTTY: return "Inappropriate ioctl for device";
    case ENOSPC: return "No space left on device";
    case ESPIPE: return "Illegal seek";
    case EROFS: return "Read-only file system";
    case EPIPE: return "Broken pipe";
    case ETIMEDOUT: return "Connection timed out";
    case ECONNREFUSED: return "Connection refused";
    case ECONNRESET: return "Connection reset";
    case ENOTCONN: return "Not connected";
    case EHOSTUNREACH: return "Host unreachable";
    case EDOM: return "Numerical argument out of domain";
    case ERANGE: return "Numerical result out of range";
    case ENAMETOOLONG: return "File name too long";
    case ENOSYS: return "Function not implemented";
    case ENOTEMPTY: return "Directory not empty";
    case EILSEQ: return "Invalid or incomplete multibyte or wide character";
    }
    unk[14] = '0' + (e / 100) % 10;
    unk[15] = '0' + (e / 10) % 10;
    unk[16] = '0' + e % 10;
    return unk;
}
