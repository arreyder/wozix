/* maux SDK: <fnmatch.h> -- POSIX filename pattern matching. */
#ifndef _MAUX_FNMATCH_H
#define _MAUX_FNMATCH_H
#ifndef _FNMATCH_H
#define _FNMATCH_H
#endif

#define FNM_NOMATCH  1
#define FNM_NOESCAPE 0x01
#define FNM_PATHNAME 0x02
#define FNM_PERIOD   0x04
#define FNM_CASEFOLD 0x10

int fnmatch(const char *pattern, const char *string, int flags);
#endif
