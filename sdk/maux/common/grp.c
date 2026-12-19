/* getgrnam/getgrgid/getgrent over /etc/group (A2-705).
 * Whole-file slurp (1 KiB static) + static result storage incl. a
 * NULL-terminated gr_mem array (max MAUX_GRP_MAX_MEMBERS names).
 * Missing/unreadable file = no entries.
 *
 * A2-1930 cache contract: /etc/group is slurped at most once per process and
 * every lookup (getgrnam/getgrgid/getgrent) reuses that copy, including
 * a cached "file missing" result. setgrent() drops the cache and re-reads
 * the file; endgrent() drops it so the next lookup re-reads. A process that
 * rewrites /etc/group and wants to see the change must call setgrent()
 * or endgrent() first (no SDK tool does this today). */
#include <fcntl.h>
#include <grp.h>
#include <unistd.h>

#include "pwd_internal.h"

#define GRP_FILE_MAX 1024

static char grp_file[GRP_FILE_MAX];
static int grp_file_len;
static int grp_iter_off;
static signed char grp_state; /* 0 not loaded, 1 loaded, -1 missing */

static struct group result;
static char r_name[MAUX_PWD_NAME_MAX];
static char r_passwd[MAUX_PWD_PASSWD_MAX];
static char r_members[MAUX_GRP_MEMBERS_MAX];
static char *r_mem[MAUX_GRP_MAX_MEMBERS + 1];

static int grp_slurp(void)
{
    int fd = open("/etc/group", O_RDONLY);
    int n = 0;
    if (fd < 0) {
        grp_file_len = 0;
        return -1;
    }
    while (n < GRP_FILE_MAX - 1) {
        int r = read(fd, grp_file + n, (unsigned)(GRP_FILE_MAX - 1 - n));
        if (r <= 0)
            break;
        n += r;
    }
    close(fd);
    grp_file[n] = '\0';
    grp_file_len = n;
    return 0;
}

/* Load once; later calls reuse the cached copy (or cached miss). */
static int grp_load(void)
{
    if (!grp_state)
        grp_state = grp_slurp() == 0 ? 1 : -1;
    return grp_state > 0 ? 0 : -1;
}

static void grp_copy(char *dst, int cap, const char *src)
{
    int i = 0;
    while (src[i] && i < cap - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* Split the raw comma list into r_mem[] pointers into r_members. */
static void grp_split_members(const char *raw)
{
    int count = 0;
    int pos = 0;
    const char *p = raw;
    r_members[0] = '\0';
    while (*p && count < MAUX_GRP_MAX_MEMBERS) {
        int i = 0;
        if (pos < (int)sizeof r_members - 1)
            r_mem[count] = r_members + pos;
        else
            break;
        while (*p && *p != ',') {
            if (pos < (int)sizeof r_members - 1)
                r_members[pos++] = *p;
            p++;
            i++;
        }
        if (i > 0) {
            r_members[pos] = '\0';
            pos++;
            count++;
        }
        if (*p == ',')
            p++;
    }
    r_members[pos > 0 ? pos - 1 : 0] = '\0';
    while (count < MAUX_GRP_MAX_MEMBERS + 1)
        r_mem[count++] = (char *)0;
}

static struct group *grp_emit(const struct maux_grp_fields *f)
{
    grp_copy(r_name, (int)sizeof r_name, f->name);
    grp_copy(r_passwd, (int)sizeof r_passwd, f->passwd);
    grp_split_members(f->members);
    result.gr_name = r_name;
    result.gr_passwd = r_passwd;
    result.gr_gid = (gid_t)f->gid;
    result.gr_mem = r_mem;
    return &result;
}

struct group *getgrnam(const char *name)
{
    struct maux_grp_fields f;
    if (!name || grp_load() != 0)
        return (struct group *)0;
    if (maux_grp_find_name(grp_file, grp_file_len, name, &f) != 0)
        return (struct group *)0;
    return grp_emit(&f);
}

struct group *getgrgid(gid_t gid)
{
    struct maux_grp_fields f;
    if (grp_load() != 0)
        return (struct group *)0;
    if (maux_grp_find_gid(grp_file, grp_file_len, (unsigned)gid, &f) != 0)
        return (struct group *)0;
    return grp_emit(&f);
}

void setgrent(void)
{
    grp_state = 0;
    (void)grp_load();
    grp_iter_off = 0;
}

struct group *getgrent(void)
{
    struct maux_grp_fields f;
    if (grp_load() != 0)
        return (struct group *)0;
    if (maux_grp_next(grp_file, grp_file_len, &grp_iter_off, &f) != 0)
        return (struct group *)0;
    return grp_emit(&f);
}

void endgrent(void)
{
    grp_iter_off = 0;
    grp_file_len = 0;
    grp_state = 0;
}
