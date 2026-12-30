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
