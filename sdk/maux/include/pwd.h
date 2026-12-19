/* maux SDK: <pwd.h> for cc65 and LLVM-MOS (A2-705).
 * POSIX passwd database over /etc/passwd (colon fields
 * name:passwd:uid:gid:gecos:dir:shell). Results live in static storage
 * and are overwritten by the next call (POSIX non-reentrant semantics);
 * copy what you keep. getpwent/setpwent/endpwent iterate the file. */
#ifndef _MAUX_PWD_H
#define _MAUX_PWD_H
#ifndef _PWD_H
#define _PWD_H
#endif
#include <sys/types.h>

struct passwd {
    char *pw_name;                        /* user name */
    char *pw_passwd;                      /* password ("x" in this lab) */
    uid_t pw_uid;                         /* user id */
    gid_t pw_gid;                         /* primary group id */
    char *pw_gecos;                       /* comment */
    char *pw_dir;                         /* home directory */
    char *pw_shell;                       /* login shell */
};

struct passwd *getpwnam(const char *name);
struct passwd *getpwuid(uid_t uid);
struct passwd *getpwent(void);
void setpwent(void);
void endpwent(void);

#endif /* MAUX_PWD_H */
