/* maux SDK, LLVM-MOS only: the common libc's stdio.h plus POSIX extras. */
#include_next <stdio.h>
#ifndef _MAUX_LLVM_STDIO_H
#define _MAUX_LLVM_STDIO_H
#include <sys/types.h>
ssize_t getline(char **line, size_t *size, FILE *fp);
ssize_t getdelim(char **line, size_t *size, int delim, FILE *fp);
FILE *fdopen(int fd, const char *mode);
int fileno(FILE *fp);
FILE *fmemopen(void *buf, size_t size, const char *mode);
FILE *popen(const char *cmd, const char *mode);
int pclose(FILE *fp);
/* N13: POSIX homes renameat here; also declared in <unistd.h> for cc65. */
int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath);
#endif
