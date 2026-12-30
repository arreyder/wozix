/* id_common.h -- shared identity resolution for id/whoami/groups
 * (A2-705, A2-3519). Target-side (SDK pwd/grp calls live here, not in the
 * pure id_core.h that host tests exercise). Self resolves through
 * maux_getcred() (SYS_CRED, fail-closed: an unavailable credential read
 * is an error, never uid/gid 0/root); for a named user, egid is the
 * passwd primary gid and supplementary groups come from /etc/group
 * membership scans only. */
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

/* Resolve self (user == NULL) or a named user.
 * 0 ok, -1 unknown user, -2 credentials unavailable (self, SYS_CRED failed). */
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
        uid_t uid;
        gid_t gid;
        if (maux_getcred(&uid, &gid) < 0)
            return -2;
        t->uid = t->euid = (unsigned)uid;
        t->gid = t->egid = (unsigned)gid;
        pw = getpwuid(uid);
        if (pw) {
            id_copy_name(t->name, (int)sizeof t->name, pw->pw_name);
            t->have_name = 1;
        }
    }
    id_collect_groups(t->egid, t->have_name ? t->name : (const char *)0, t);
    return 0;
}

#endif /* ID_COMMON_H */
