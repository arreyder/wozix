/* maux SDK, LLVM-MOS only: the common libc's string.h plus POSIX extras. */
#include_next <string.h>
char *strdup(const char *s);
char *strndup(const char *s, size_t n);
size_t strnlen(const char *s, size_t n);
