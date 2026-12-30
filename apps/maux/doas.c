/* doas -- run a command as another user (A2-1070). OpenBSD-style tiny sudo.
 *
 *   doas [-n] [-u user] command [args...]
 *
 * Reads /etc/doas.conf (first matching rule wins, default deny; see
 * doas_core.h), authenticates the caller with the existing /etc/passwd
 * XTEA/Davies-Meyer hash (pwdb.h + pwhash.h, exactly as login/su), then
 * drops to the target user's gid/uid and runs the command with maux_spawn(),
 * inheriting HOME/USER/LOGNAME/SHELL and PATH=/bin. The program is
 * set-user-ID root (mode 4755): maux has one id for a process, so a
 * set-user-ID program has its owner's and cannot see who ran it (as
 * passwd.c documents). The caller is therefore the LOGNAME the shell was
 * given by login/su (USER is the fallback) -- which is not kernel-
 * authenticated: `nopass` trusts it, so ship it only where every local user
 * is trusted. Everyone else authenticates with their own password. -n never
 * prompts (it fails when a password would be needed). /etc/passwd and
 * /etc/group are read with pwdb.h and a small scanner, not the SDK pwd/grp
 * (which would link stdio). Exit: the command's status, or 1 refused, 2
 * usage.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <maux.h>
#include <tinyfmt.h>

#include "doas_core.h"
#include "pwdb.h"
#include "which_core.h"

#define DOAS_CONF        "/etc/doas.conf"
#define DOAS_CONF_MAX    4096
#define DOAS_GROUP       "/etc/group"
#define DOAS_GROUP_MAX   2048
#define DOAS_GROUPS      16
#define DOAS_PATH_DEFAULT "/bin:/usr/bin"

static char conf[DOAS_CONF_MAX + 1];
static struct doas_rule rules[DOAS_RULES];
static char groupbuf[DOAS_GROUP_MAX + 1];
static char gbuf[DOAS_GROUPS + 1][24];
static const char *gnames[DOAS_GROUPS + 1];
static char env_home[64], env_user[40], env_logname[40], env_shell[44];
static char env_path[] = "PATH=/bin";

static void usage(void)
{
    tf_puts(2, "usage: doas [-n] [-u user] command [args...]\n");
}

static int read_file(const char *path, char *buf, unsigned cap)
{
    int fd, n = 0, got;

    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    while (n < (int)cap) {
        got = (int)read(fd, buf + n, cap - (unsigned)n);
        if (got <= 0)
            break;
        n += got;
    }
    close(fd);
    buf[n] = 0;
    return n;
}

/* The number of rules, or -1 on a malformed line or too many rules. */
static int parse_conf(void)
{
    const char *p = conf;
    int n = 0;

    while (*p) {
        char line[200];
        struct doas_rule r;
        unsigned i = 0;
        int rc;

        while (*p && *p != '\n' && i < sizeof line - 1)
            line[i++] = *p++;
        line[i] = 0;
        while (*p && *p != '\n')
            p++;                        /* an overlong line: skip the rest */
        if (*p == '\n')
            p++;
        rc = doas_parse(line, &r);
        if (rc < 0)
            return -1;
        if (rc == 0) {
            if (n >= DOAS_RULES)
                return -1;
            rules[n++] = r;
        }
    }
    return n;
}

/* 1 when the comma-separated member list [m, end) contains name. */
static int member_has(const char *m, const char *name, const char *end)
{
    while (m < end) {
        const char *start = m;
        unsigned n, i, ok = 1;

        while (m < end && *m != ',' && *m != '\n' && *m != '\r')
            m++;
        n = (unsigned)(m - start);
        if (n) {
            for (i = 0; i < n; i++)
                if (start[i] != name[i]) {
                    ok = 0;
                    break;
                }
            if (ok && !name[n])
                return 1;
        }
        if (m < end && *m == ',')
            m++;
        else
            break;
    }
    return 0;
}

/* The caller's group names for ":group" rules: every /etc/group line whose
 * gid is the caller's primary gid or whose member list names the caller.
 * Returns the count; gnames is NULL-terminated. */
static int caller_groups(const struct pwdb_ent *caller)
{
    const char *p = groupbuf;
    int n = 0;

    while (*p && n < DOAS_GROUPS) {
        const char *e = p, *c1, *c2, *c3;
        char name[24];
        unsigned gid = 0, len;

        while (*e && *e != '\n')
            e++;
        if (*p != '#') {
            c1 = strchr(p, ':');
            c2 = c1 ? strchr(c1 + 1, ':') : 0;
            c3 = c2 ? strchr(c2 + 1, ':') : 0;
            if (c1 && c2 && c3 && c1 - p < (int)sizeof name) {
                const char *q;

                len = (unsigned)(c1 - p);
                memcpy(name, p, len);
                name[len] = 0;
                for (q = c2 + 1; q < c3 && *q >= '0' && *q <= '9'; q++)
                    gid = gid * 10 + (unsigned)(*q - '0');
                if (gid == caller->gid || member_has(c3 + 1, caller->name, e)) {
                    memcpy(gbuf[n], name, len + 1);
                    gnames[n] = gbuf[n];
                    n++;
                }
            }
        }
        if (*e == '\n')
            e++;
        p = e;
    }
    gnames[n] = 0;
    return n;
}

/* The command as a maux path: with a '/', as given; otherwise the first
 * match in $PATH. 0, or -1 when it is not there. */
static int resolve_cmd(const char *name, char *path, unsigned cap)
{
    static char dir[WC_PATH_MAX];
    const char *list;
    unsigned pos = 0;

    if (strchr(name, '/')) {
        if (wc_join("", name, path, cap))
            return -1;
        return access(path, X_OK) == 0 ? 0 : -1;
    }
    list = getenv("PATH");
    if (!list || !*list)
        list = DOAS_PATH_DEFAULT;
    while (wc_next(list, &pos, dir, sizeof dir)) {
        if (wc_join(dir, name, path, cap))
            continue;
        if (access(path, X_OK) == 0)
            return 0;
    }
    return -1;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    static char path[WC_PATH_MAX];
    const char *target = "root", *who;
    static struct pwdb_ent cent, tent;
    char pass[PW_MAXLEN + 2];
    char *envp[6];
    int i = 1, ci, pid, status, idx, nrules, ngroups, noprompt = 0;

    for (; i < argc; i++) {
        const char *a = argv[i];

        if (a[0] == '-' && a[1]) {
            if (!strcmp(a, "-u") && i + 1 < argc) {
                target = argv[++i];
            } else if (!strcmp(a, "-n")) {
                noprompt = 1;
            } else {
                usage();
                return 2;
            }
        } else {
            break;
        }
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    ci = i;
    if (geteuid() != 0) {
        tf_puts(2, "doas: not set-user-ID root\n");
        return 1;
    }
    /* maux has one id per process: this program's is root's, so the caller
     * is the name login/su put in the environment (passwd.c does the same). */
    who = getenv("LOGNAME");
    if (!who || !*who)
        who = getenv("USER");
    if (!who || !*who) {
        tf_puts(2, "doas: cannot tell who you are (no LOGNAME)\n");
        return 1;
    }
    nrules = read_file(DOAS_CONF, conf, DOAS_CONF_MAX) < 0 ? -1 : parse_conf();
    if (nrules < 0) {
        tf_puts(2, "doas: cannot read /etc/doas.conf\n");
        return 1;
    }
    if (pwdb_load()) {
        tf_puts(2, "doas: cannot read /etc/passwd\n");
        return 1;
    }
    if (pwdb_find(who, &cent)) {
        tf_puts(2, "doas: no such user: ");
        tf_puts(2, who);
        tf_nl(2);
        return 1;
    }
    if (pwdb_find(target, &tent)) {
        tf_puts(2, "doas: no such user\n");
        return 1;
    }
    if (read_file(DOAS_GROUP, groupbuf, DOAS_GROUP_MAX) < 0)
        groupbuf[0] = 0;                /* no /etc/group: no :group matches */
    ngroups = caller_groups(&cent);
    if (resolve_cmd(argv[ci], path, sizeof path)) {
        tf_puts(2, "doas: ");
        tf_puts(2, argv[ci]);
        tf_puts(2, ": command not found\n");
        return 1;
    }
    idx = doas_first(rules, nrules, cent.name, gnames, ngroups, target, path);
    if (idx < 0 || rules[idx].action == 0) {
        tf_puts(2, "doas: not permitted\n");
        return 1;
    }
    if (!rules[idx].nopass) {
        if (noprompt) {
            tf_puts(2, "doas: a password is required\n");
            return 1;
        }
        tf_puts(1, "doas password: ");
        if (pw_readline(pass, sizeof pass, 0)) {
            pw_wipe(pass, sizeof pass);
            return 1;
        }
        tf_nl(1);
        if (!pw_check(cent.hash, pass)) {
            pw_wipe(pass, sizeof pass);
            sleep(1);
            tf_puts(2, "doas: authentication failure\n");
            return 1;
        }
        pw_wipe(pass, sizeof pass);
    }
    if (setgid((gid_t)tent.gid) || setuid((uid_t)tent.uid)) {
        tf_puts(2, "doas: cannot change to that user\n");
        return 1;
    }
    strcpy(env_home, "HOME=");
    strncat(env_home, tent.dir, sizeof env_home - 6);
    strcpy(env_user, "USER=");
    strncat(env_user, tent.name, sizeof env_user - 6);
    strcpy(env_logname, "LOGNAME=");
    strncat(env_logname, tent.name, sizeof env_logname - 9);
    strcpy(env_shell, "SHELL=");
    strncat(env_shell, tent.shell, sizeof env_shell - 7);
    envp[0] = env_home;
    envp[1] = env_user;
    envp[2] = env_logname;
    envp[3] = env_shell;
    envp[4] = env_path;
    envp[5] = 0;
    pid = maux_spawn(path, &argv[ci], 0, envp);
    if (pid < 0) {
        tf_puts(2, "doas: cannot run ");
        tf_puts(2, path);
        tf_nl(2);
        return 1;
    }
    status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        maux_sigdispatch();
    return (status >> 8) & 0xFF;
}
