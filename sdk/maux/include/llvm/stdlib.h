/* maux SDK, LLVM-MOS only: stdlib.h plus POSIX env/temp/path prototypes. */
#include_next <stdlib.h>
#ifndef _MAUX_LLVM_STDLIB_H
#define _MAUX_LLVM_STDLIB_H
int putenv(char *s);
int setenv(const char *name, const char *val, int overwrite);
int unsetenv(const char *name);
int mkstemp(char *tmpl);
char *mkdtemp(char *tmpl);
char *realpath(const char *path, char *resolved);
#endif
