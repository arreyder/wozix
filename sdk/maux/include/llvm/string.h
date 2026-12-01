/* maux SDK, LLVM-MOS only: the common libc's string.h plus POSIX extras. */
#include_next <string.h>
char *strdup(const char *s);
char *strndup(const char *s, size_t n);
size_t strnlen(const char *s, size_t n);
size_t strlcpy(char *dst, const char *src, size_t size);
size_t strlcat(char *dst, const char *src, size_t size);
char *strsep(char **stringp, const char *delim);
void *memmem(const void *haystack, size_t hlen, const void *needle, size_t nlen);
