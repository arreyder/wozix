/* getpwnam/getpwuid/getpwent over /etc/passwd (A2-705).
 * Whole-file slurp (2 KiB static) + static result storage, POSIX
 * non-reentrant semantics. Missing/unreadable file = no entries.
 *
 * A2-1930 cache contract: /etc/passwd is slurped at most once per process and
 * every lookup (getpwnam/getpwuid/getpwent) reuses that copy, including
 * a cached "file missing" result. setpwent() drops the cache and re-reads
 * the file; endpwent() drops it so the next lookup re-reads. A process that
 * rewrites /etc/passwd and wants to see the change must call setpwent()
 * or endpwent() first (no SDK tool does this today). */
#include <fcntl.h>
#include <pwd.h>
#include <unistd.h>

#include "pwd_internal.h"

#define PWD_FILE_MAX 2048

static char pwd_file[PWD_FILE_MAX];
static int pwd_file_len;
static int pwd_iter_off;
static signed char pwd_state; /* 0 not loaded, 1 loaded, -1 missing */

static struct passwd result;
static char r_name[MAUX_PWD_NAME_MAX];
static char r_passwd[MAUX_PWD_PASSWD_MAX];
static char r_gecos[MAUX_PWD_GECOS_MAX];
static char r_dir[MAUX_PWD_DIR_MAX];
static char r_shell[MAUX_PWD_SHELL_MAX];

static int pwd_slurp(void)
{
    int fd = open("/etc/passwd", O_RDONLY);
    int n = 0;
    if (fd < 0) {
        pwd_file_len = 0;
        return -1;
    }
    while (n < PWD_FILE_MAX - 1) {
        int r = read(fd, pwd_file + n, (unsigned)(PWD_FILE_MAX - 1 - n));
        if (r <= 0)
            break;
        n += r;
    }
    close(fd);
    pwd_file[n] = '\0';
    pwd_file_len = n;
    return 0;
}

/* Load once; later calls reuse the cached copy (or cached miss). */
static int pwd_load(void)
{
    if (!pwd_state)
        pwd_state = pwd_slurp() == 0 ? 1 : -1;
    return pwd_state > 0 ? 0 : -1;
}

static void pwd_copy(char *dst, int cap, const char *src)
{
    int i = 0;
    while (src[i] && i < cap - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static struct passwd *pwd_emit(const struct maux_pwd_fields *f)
{
    pwd_copy(r_name, (int)sizeof r_name, f->name);
    pwd_copy(r_passwd, (int)sizeof r_passwd, f->passwd);
    pwd_copy(r_gecos, (int)sizeof r_gecos, f->gecos);
    pwd_copy(r_dir, (int)sizeof r_dir, f->dir);
    pwd_copy(r_shell, (int)sizeof r_shell, f->shell);
    result.pw_name = r_name;
    result.pw_passwd = r_passwd;
    result.pw_uid = (uid_t)f->uid;
    result.pw_gid = (gid_t)f->gid;
    result.pw_gecos = r_gecos;
    result.pw_dir = r_dir;
    result.pw_shell = r_shell;
    return &result;
}

struct passwd *getpwnam(const char *name)
{
    struct maux_pwd_fields f;
    if (!name || pwd_load() != 0)
        return (struct passwd *)0;
    if (maux_pwd_find_name(pwd_file, pwd_file_len, name, &f) != 0)
        return (struct passwd *)0;
    return pwd_emit(&f);
}

struct passwd *getpwuid(uid_t uid)
{
    struct maux_pwd_fields f;
    if (pwd_load() != 0)
        return (struct passwd *)0;
    if (maux_pwd_find_uid(pwd_file, pwd_file_len, (unsigned)uid, &f) != 0)
        return (struct passwd *)0;
    return pwd_emit(&f);
}

void setpwent(void)
{
    pwd_state = 0;
    (void)pwd_load();
    pwd_iter_off = 0;
}

struct passwd *getpwent(void)
{
    struct maux_pwd_fields f;
    if (pwd_load() != 0)
        return (struct passwd *)0;
    if (maux_pwd_next(pwd_file, pwd_file_len, &pwd_iter_off, &f) != 0)
        return (struct passwd *)0;
    return pwd_emit(&f);
}

void endpwent(void)
{
    pwd_iter_off = 0;
    pwd_file_len = 0;
    pwd_state = 0;
}
