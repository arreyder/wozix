/* maux SDK: POSIX <regex.h> INTERFACE ONLY. The types and prototypes are
 * here so ported sources that include it compile; no regcomp/regexec is
 * linked yet, so a program that calls them fails at link time (see
 * sdk/maux/POSIX.md, "Not provided"). */
#ifndef _MAUX_REGEX_H
#define _MAUX_REGEX_H
#include <sys/types.h>
typedef int regoff_t;
typedef struct { size_t re_nsub; void *re_impl; } regex_t;
typedef struct { regoff_t rm_so, rm_eo; } regmatch_t;
#define REG_EXTENDED 1
#define REG_ICASE    2
#define REG_NOSUB    4
#define REG_NEWLINE  8
#define REG_NOTBOL   1
#define REG_NOTEOL   2
#define REG_NOMATCH  1
#define REG_BADPAT   2
#define REG_ESPACE   12
int regcomp(regex_t *re, const char *pattern, int cflags);
int regexec(const regex_t *re, const char *s, size_t nmatch, regmatch_t m[], int eflags);
size_t regerror(int err, const regex_t *re, char *buf, size_t size);
void regfree(regex_t *re);
#endif
