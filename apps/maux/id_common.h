/* id_common.h -- shared identity resolution for id/whoami/groups
 * (A2-705). Target-side (SDK pwd/grp calls live here, not in the pure
 * id_core.h that host tests exercise). For a named user, egid is the
 * passwd primary gid — there is no per-process credential store yet
 * (single-user kernel; getuid family returns 0), so supplementary
 * groups come from /etc/group membership scans only. */
#ifndef ID_COMMON_H
#define ID_COMMON_H

#include <grp.h>
#include <pwd.h>
#include <sys/types.h>
#include <unistd.h>

#include "id_core.h"

struct id_target {
    unsigned uid, euid, gid, egid;
    char name[32];
    int have_name;
    unsigned groups[ID_MAX_GROUPS];
    int ngroups;
};

static void id_copy_name(char *dst, int cap, const char *src)
{
    int i = 0;
    while (src[i] && i < cap - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* Collect primary gid + every group whose gr_mem lists `name`. */
static void id_collect_groups(unsigned primary, const char *name,
                              struct id_target *t)
{
    struct group *gr;
    t->ngroups = id_add_group(t->groups, 0, primary);
    if (!name)
        return;
    setgrent();
    while ((gr = getgrent()) != (struct group *)0) {
        if (id_group_has_member(gr->gr_mem, name))
            t->ngroups = id_add_group(t->groups, t->ngroups,
                                      (unsigned)gr->gr_gid);
    }
    endgrent();
}

/* Resolve self (user == NULL) or a named user. 0 ok, -1 unknown user. */
static int id_resolve(const char *user, struct id_target *t)
{
    struct passwd *pw;
    if (!t)
        return -1;
    t->name[0] = '\0';
    t->have_name = 0;
    t->ngroups = 0;
    if (user) {
        pw = getpwnam(user);
        if (!pw)
            return -1;
        t->uid = t->euid = (unsigned)pw->pw_uid;
        t->gid = t->egid = (unsigned)pw->pw_gid;
        id_copy_name(t->name, (int)sizeof t->name, pw->pw_name);
        t->have_name = 1;
    } else {
        t->uid = (unsigned)getuid();
        t->euid = (unsigned)geteuid();
        t->gid = (unsigned)getgid();
        t->egid = (unsigned)getegid();
        pw = getpwuid((uid_t)t->euid);
        if (pw) {
            id_copy_name(t->name, (int)sizeof t->name, pw->pw_name);
            t->have_name = 1;
        }
    }
    id_collect_groups(t->egid, t->have_name ? t->name : (const char *)0, t);
    return 0;
}

#endif /* ID_COMMON_H */
