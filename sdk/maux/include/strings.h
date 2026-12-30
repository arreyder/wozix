#ifndef _MAUX_STRINGS_H
#define _MAUX_STRINGS_H
#include <stddef.h>
int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, size_t n);
size_t strlcpy(char *dst, const char *src, size_t size);
size_t strlcat(char *dst, const char *src, size_t size);
char *strsep(char **stringp, const char *delim);
void *memmem(const void *haystack, size_t hlen, const void *needle, size_t nlen);
#endif
