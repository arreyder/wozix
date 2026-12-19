/* maux SDK: <grp.h> for cc65 and LLVM-MOS (A2-705).
 * POSIX group database over /etc/group (colon fields
 * name:passwd:gid:members(comma-separated)). Results live in static
 * storage and are overwritten by the next call (POSIX non-reentrant
 * semantics); gr_mem is a NULL-terminated member-name array (max 8). */
#ifndef _MAUX_GRP_H
#define _MAUX_GRP_H
#ifndef _GRP_H
#define _GRP_H
#endif
#include <sys/types.h>

struct group {
    char *gr_name;                        /* group name */
    char *gr_passwd;                      /* password ("x" in this lab) */
    gid_t gr_gid;                         /* group id */
    char **gr_mem;                        /* member user names, NULL-ended */
};

struct group *getgrnam(const char *name);
struct group *getgrgid(gid_t gid);
struct group *getgrent(void);
void setgrent(void);
void endgrent(void);

#endif /* MAUX_GRP_H */
