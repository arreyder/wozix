/* maux SDK, LLVM-MOS only: the common libc's stdio.h plus POSIX extras. */
#include_next <stdio.h>
#ifndef _MAUX_LLVM_STDIO_H
#define _MAUX_LLVM_STDIO_H
#include <sys/types.h>
ssize_t getline(char **line, size_t *size, FILE *fp);
ssize_t getdelim(char **line, size_t *size, int delim, FILE *fp);
FILE *fdopen(int fd, const char *mode);
int fileno(FILE *fp);
#endif
