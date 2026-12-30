#ifndef SHIM_STRING_H
#define SHIM_STRING_H
#include <sys/types.h>
void *memcpy(void *d, const void *s, unsigned long n);
void *memset(void *d, int c, unsigned long n);
unsigned long strlen(const char *s);
int strcmp(const char *a, const char *b);
#endif
