/* rc_conf.h -- pure C99 /etc/rc.conf parser + service registry for the maux
 * Minimal BSD Service Manager (M6 item #6).
 *
 * Zero maux-only headers: compiles under host gcc -std=c99 -Wall -Wextra
 * -Werror and llvm-mos, so the whole parser/registry is unit-tested on Linux
 * (service_host_test.c) and shipped unchanged on the 6502.
 *
 * ProDOS note: maux's VR_TAB has no /var. PID files live under a single macro
 * (SVC_RUN_DIR = /tmp -- a 9-char ProDOS-legal name, auto-cleared on cold
 * boot, trivially switchable to /var/run under M7+ Minix v2).
 */
#ifndef MAUX_RC_CONF_H
#define MAUX_RC_CONF_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SVC_RUN_DIR    "/tmp"
#define RC_VIDMODE_MAX 8
#define RC_HOST_MAX    64
#define RC_RUNDIR_MAX  40   /* -p override buffer (A2-611) */
#define RC_PIDPATH_MAX 64   /* rundir + '/' + name + ".pid" */
#define RC_TZ_MAX      40   /* POSIX TZ spec (A2-1637) */
#define RC_LINE_MAX    160
#define RC_NAME_MAX    11   /* 1..10 [A-Za-z0-9] */

/* RC_PID_MAX: the largest pid a pid file may carry (A2-611).
 *
 * On the TARGET a pid is the process's RamWorks bank number --
 * sdk/maux/include/sys/types.h:17 says so in as many words -- banks are
 * 0..127 on a 128-bank RamWorks III (docs/dev-workstation-handoff.md:5),
 * and the kernel SPI takes it as one byte (sdk/maux/common/posixextra.c:59
 * casts getpid() to unsigned char). 32767 is therefore unreachable on
 * maux and is kept
 * as the bound, unchanged. On the HOST a pid is a native pid_t and
 * routinely exceeds 32767 (Linux default pid_max is 4194304), so the
 * host build accepts any positive pid_t; the bound is a target bound
 * only (A2-610 F1). */
#ifdef SERVICE_HOST
#define RC_PID_MAX    2147483647L
#else
#define RC_PID_MAX    32767L
#endif

/* Runlevels (A2-1105, P5.1; 0 kernel bytes): DEFAULT_RUNLEVEL in
 * /etc/rc.conf picks a preset; an explicit ENABLE_<SVC>=yes/no always
 * overrides the preset for that service.
 *   1 = single-user/minimal: vidmode only (low-RAM, no optional daemons)
 *   2 = local workstation (default): + dmesg; network/background
 *       daemons (httpd, gopherd, inetd, crond, netd) off
 *   3 = server/networked: + timesync, inetd, crond, netd, httpd, gopherd
 * ENABLE_INETD=AUTO (A2-1246): the preset still applies and, in
 * addition, the boot-time hardware rule starts inetd on a machine with
 * >= 8 probed banks and a socket chip (see service cmd_boot).
 * Boot args runlevel=<1|2|3> / single (alias 1) in the /boot/cmdline
 * file override DEFAULT_RUNLEVEL for that boot (userland-only). */
#define RC_DEFAULT_RUNLEVEL 2

struct rc_conf {
    char vidmode[RC_VIDMODE_MAX];   /* "40" or "80" */
    int  enable_dmesg;              /* 0/1 (resolved: explicit or preset) */
    int  enable_timesync;           /* 0/1 */
    char timesync_host[RC_HOST_MAX];
    int  timesync_cogs;             /* 0/1: prefer the A2CoGS card (A2-1361) */
    int  enable_inetd;              /* 0/1 */
    int  enable_crond;              /* 0/1, default off (A2-665) */
    int  enable_netd;               /* 0/1, default off (A2-687) */
    int  enable_httpd;              /* 0/1 (A2-1105) */
    int  enable_gopherd;            /* 0/1 (A2-1105) */
    char syslog_host[RC_HOST_MAX];
    int  default_runlevel;          /* 1..3, from DEFAULT_RUNLEVEL */
    /* P6.8: boot-time dirty-superblock policy (0 kernel bytes). */
    int  fsck_on_dirty;             /* 0/1: run /bin/fsck on FSCK_IMAGE */
    int  fsck_auto_repair;          /* 0/1: fsck -p instead of read-only */
    char fsck_image[RC_HOST_MAX];   /* image to check (default /mnt/MINIX) */
    /* A2-1385: BOOT_VERBOSE=YES makes `service boot` write
     * /var/run/boot.verbose; /etc/rc then sources /etc/rc.verbose, which
     * reports runlevel, daemons/PIDs, routes and drivers. Off by default. */
    int  boot_verbose;
    /* A2-1616: LOGIN_REQUIRED=YES runs /bin/login on the local console
     * (the mshwrap wrapper), the serial getty and inetd's telnet shell;
     * NO (default) boots straight to an unauthenticated msh$.  This full
     * parser is the service manager's view (strict bool); the three
     * consumers scan the file with rc_login.h instead of linking the
     * registry. */
    int  login_required;
    /* P6.17: SSC serial getty (0 kernel bytes). ENABLE_GETTY is tri-state:
     * AUTO (the default when the key is absent), YES or NO. AUTO resolves
     * enable_getty to 1 ("candidate") here; the actual boot start is gated
     * on the machine by rc_getty_should_boot() (>= 8 banks, SSC present,
     * netd off). Explicit YES starts at boot whenever an SSC is present;
     * NO never does. `service getty start` always tries, any mode. */
    int  enable_getty;              /* 0/1 candidate (see getty_auto) */
    int  getty_auto;                /* 1 = AUTO (conditional), 0 = YES/NO */
    char getty_args[RC_HOST_MAX];   /* GETTY_ARGS, default "9600 8n1" */
    /* A2-1637: the boot-time system timezone.  `service boot` exports it to
     * the services it starts, but /etc/timezone (what `tzset` writes) wins
     * when it exists, so a runtime `tzset` survives a reboot. */
    char tz[RC_TZ_MAX];             /* TZ=, empty = no default */
    /* Explicit ENABLE_* overrides: -1 unset (preset applies), 0, 1. */
    int  exp_dmesg, exp_timesync, exp_inetd, exp_crond, exp_netd;
    int  exp_httpd, exp_gopherd, exp_getty;
};

struct rc_service {
    const char *name;
    const char *path;
    int daemon;                     /* 1 = long-running, has a PID file */
    int one_shot;                   /* 1 = run and exit */
};

/* Case-insensitive string equality (avoids <strings.h>/feature macros). */
static int rc_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb + 32);
        if (ca != cb)
            return 0;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static char *rc_trim(char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t')
        ++s;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        *--e = '\0';
    return s;
}

/* 1 = true, 0 = false, -1 = unrecognized. */
static int rc_bool(const char *v)
{
    if (!v)
        return -1;
    if (rc_ieq(v, "yes") || rc_ieq(v, "1") || rc_ieq(v, "true") || rc_ieq(v, "on"))
        return 1;
    if (rc_ieq(v, "no") || rc_ieq(v, "0") || rc_ieq(v, "false") || rc_ieq(v, "off"))
        return 0;
    return -1;
}

/* Preset enable for a service at a runlevel (before ENABLE_* override).
 * vidmode is not here: it follows the VIDMODE= value itself. */
static int rc_runlevel_preset(int level, const char *name)
{
    if (strcmp(name, "dmesg") == 0)
        return level >= 2;
    /* getty is a boot candidate at every runlevel (P6.17): the terminal
     * is how an operator reaches a single-user box too. Its boot start
     * is still gated on banks/SSC/netd by rc_getty_should_boot(). */
    if (strcmp(name, "getty") == 0)
        return 1;
    /* timesync and every network/background daemon: server level only */
    return level >= 3;
}

static int rc_exp_for(const struct rc_conf *c, const char *name)
{
    if (strcmp(name, "dmesg") == 0)
        return c->exp_dmesg;
    if (strcmp(name, "timesync") == 0)
        return c->exp_timesync;
    if (strcmp(name, "inetd") == 0)
        return c->exp_inetd;
    if (strcmp(name, "crond") == 0)
        return c->exp_crond;
    if (strcmp(name, "netd") == 0)
        return c->exp_netd;
    if (strcmp(name, "httpd") == 0)
        return c->exp_httpd;
    if (strcmp(name, "gopherd") == 0)
        return c->exp_gopherd;
    if (strcmp(name, "getty") == 0)
        return c->exp_getty;
    return -1;
}

/* P6.17: should `service boot` start getty on this machine? Pure so the
 * host tests pin the whole matrix. AUTO needs a multi-bank boot
 * (>= 8 banks; the same threshold that turns tmpfs on) and suppresses
 * whenever netd is enabled (resolved, so a level-3 preset counts: never
 * fight SLIP for the one SSC). Explicit YES drops only the bank
 * condition. ssc_present is the caller's slot-2 SSC probe. */
#define RC_GETTY_MIN_BANKS 8
static int rc_getty_should_boot(const struct rc_conf *c, int banks,
                                int ssc_present)
{
    if (!c->enable_getty || !ssc_present || c->enable_netd)
        return 0;
    if (c->getty_auto)
        return banks >= RC_GETTY_MIN_BANKS;
    return 1;
}

/* Is `name` enabled at `level`? Explicit ENABLE_<NAME> wins over preset. */
static int rc_enabled_at(const struct rc_conf *c, int level, const char *name)
{
    int e = rc_exp_for(c, name);
    if (e >= 0)
        return e;
    return rc_runlevel_preset(level, name);
}

/* Resolve the enable_* fields from explicit overrides + the preset for
 * default_runlevel. Called when defaults are set and at end of parse. */
static void rc_conf_resolve(struct rc_conf *c)
{
    int l = c->default_runlevel;
    c->enable_dmesg = rc_enabled_at(c, l, "dmesg");
    c->enable_timesync = rc_enabled_at(c, l, "timesync");
    c->enable_inetd = rc_enabled_at(c, l, "inetd");
    c->enable_crond = rc_enabled_at(c, l, "crond");
    c->enable_netd = rc_enabled_at(c, l, "netd");
    c->enable_httpd = rc_enabled_at(c, l, "httpd");
    c->enable_gopherd = rc_enabled_at(c, l, "gopherd");
    c->enable_getty = rc_enabled_at(c, l, "getty");
}

static void rc_conf_defaults(struct rc_conf *c)
{
    memset(c, 0, sizeof *c);
    strcpy(c->vidmode, "80");
    c->exp_dmesg = c->exp_timesync = c->exp_inetd = c->exp_crond = -1;
    c->exp_netd = c->exp_httpd = c->exp_gopherd = c->exp_getty = -1;
    c->getty_auto = 1;              /* ENABLE_GETTY absent: AUTO */
    strcpy(c->getty_args, "9600 8n1");
    c->default_runlevel = RC_DEFAULT_RUNLEVEL;
    c->timesync_host[0] = '\0';
    c->timesync_cogs = 0;
    c->syslog_host[0] = '\0';
    c->tz[0] = '\0';
    c->fsck_on_dirty = 0;
    c->fsck_auto_repair = 0;
    c->boot_verbose = 0;
    c->login_required = 0;
    strcpy(c->fsck_image, "/mnt/MINIX");
    rc_conf_resolve(c);
}

/* Parse a runlevel value: exactly "1", "2" or "3". 0/-1. */
static int rc_runlevel_value(const char *v, int *level)
{
    if (!v || v[0] < '1' || v[0] > '3' || v[1] != '\0')
        return -1;
    *level = v[0] - '0';
    return 0;
}

/* Scan a boot cmdline (/boot/cmdline contents) for runlevel words.
 * `single` = runlevel 1; `runlevel=<1|2|3>` sets that level. Later words
 * win (a2boot convention). A malformed runlevel= word is an error (-1)
 * so the caller falls back to DEFAULT_RUNLEVEL rather than guessing.
 * Returns 0 with *level set, 1 with *level untouched (no word), -1 bad. */
static int rc_parse_boot_runlevel(const char *text, int *level)
{
    int found = 0;
    const char *p = text;

    while (*p) {
        const char *w;
        size_t n;
        while (*p && (unsigned char)*p <= ' ')
            ++p;
        w = p;
        while (*p && (unsigned char)*p > ' ')
            ++p;
        n = (size_t)(p - w);
        if (!n)
            break;
        if (n == 6 && strncmp(w, "single", 6) == 0) {
            *level = 1;
            found = 1;
        } else if (n >= 9 && strncmp(w, "runlevel=", 9) == 0) {
            char v[4];
            if (n != 10)
                return -1;
            v[0] = w[9];
            v[1] = '\0';
            if (rc_runlevel_value(v, level) != 0)
                return -1;
            found = 1;
        }
    }
    return found ? 0 : 1;
}

/* Parse KEY=VALUE lines: blank lines and '#' comments (full-line or inline)
 * ignored, surrounding whitespace trimmed, matching ".." / '..' quotes
 * stripped. Unknown keys are ignored (forward-compatible). Returns 0, or -1
 * on a malformed line (no '='), a bad bool, a bad VIDMODE, or overflow. */
static int rc_conf_parse(const char *text, struct rc_conf *c)
{
    const char *p = text;

    rc_conf_defaults(c);
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[RC_LINE_MAX];
        char *key, *val, *eq, *hash;

        if (len >= sizeof line)
            return -1;
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl ? nl + 1 : p + len;

        hash = strchr(line, '#');
        if (hash)
            *hash = '\0';
        key = rc_trim(line);
        if (!*key)
            continue;
        eq = strchr(key, '=');
        if (!eq)
            return -1;
        *eq = '\0';
        key = rc_trim(key);
        val = rc_trim(eq + 1);
        {
            size_t vl = strlen(val);
            if (vl >= 2 &&
                ((val[0] == '"' && val[vl - 1] == '"') ||
                 (val[0] == '\'' && val[vl - 1] == '\''))) {
                val[vl - 1] = '\0';
                ++val;
            }
        }
        if (rc_ieq(key, "VIDMODE")) {
            /* empty: leave the console as the boot left it */
            if (*val && strcmp(val, "40") != 0 && strcmp(val, "80") != 0)
                return -1;
            strcpy(c->vidmode, val);
        } else if (rc_ieq(key, "DEFAULT_RUNLEVEL") || rc_ieq(key, "RUNLEVEL")) {
            if (rc_runlevel_value(val, &c->default_runlevel) != 0)
                return -1;
        } else if (rc_ieq(key, "ENABLE_DMESG")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->exp_dmesg = b;
        } else if (rc_ieq(key, "ENABLE_TIMESYNC")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->exp_timesync = b;
        } else if (rc_ieq(key, "ENABLE_INETD")) {
            int b = rc_bool(val);
            /* A2-1246: AUTO is not an explicit decision: keep exp = -1 so
             * the preset applies and the hardware rule can start it. */
            if (b < 0 && !rc_ieq(val, "AUTO"))
                return -1;
            c->exp_inetd = b;
        } else if (rc_ieq(key, "ENABLE_NETD")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->exp_netd = b;
        } else if (rc_ieq(key, "ENABLE_CROND")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->exp_crond = b;
        } else if (rc_ieq(key, "ENABLE_HTTPD")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->exp_httpd = b;
        } else if (rc_ieq(key, "ENABLE_GOPHERD")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->exp_gopherd = b;
        } else if (rc_ieq(key, "ENABLE_GETTY")) {
            /* Tri-state (P6.17): AUTO is not a bool; it leaves the
             * explicit override unset and marks the mode conditional. */
            if (rc_ieq(val, "auto")) {
                c->exp_getty = -1;
                c->getty_auto = 1;
            } else {
                int b = rc_bool(val);
                if (b < 0)
                    return -1;
                c->exp_getty = b;
                c->getty_auto = 0;
            }
        } else if (rc_ieq(key, "GETTY_ARGS")) {
            if (strlen(val) >= sizeof c->getty_args)
                return -1;
            strcpy(c->getty_args, val);
        } else if (rc_ieq(key, "TIMESYNC_HOST")) {
            if (strlen(val) >= sizeof c->timesync_host)
                return -1;
            strcpy(c->timesync_host, val);
        } else if (rc_ieq(key, "TIMESYNC_COGS")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->timesync_cogs = b;
        } else if (rc_ieq(key, "SYSLOG_HOST")) {
            if (strlen(val) >= sizeof c->syslog_host)
                return -1;
            strcpy(c->syslog_host, val);
        } else if (rc_ieq(key, "TZ")) {
            if (strlen(val) >= sizeof c->tz)
                return -1;
            strcpy(c->tz, val);
        } else if (rc_ieq(key, "FSCK_ON_DIRTY")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->fsck_on_dirty = b;
        } else if (rc_ieq(key, "FSCK_AUTO_REPAIR")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->fsck_auto_repair = b;
        } else if (rc_ieq(key, "FSCK_IMAGE")) {
            if (strlen(val) >= sizeof c->fsck_image)
                return -1;
            strcpy(c->fsck_image, val);
        } else if (rc_ieq(key, "BOOT_VERBOSE")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->boot_verbose = b;
        } else if (rc_ieq(key, "LOGIN_REQUIRED")) {
            int b = rc_bool(val);
            if (b < 0)
                return -1;
            c->login_required = b;
        }
        /* else: unknown key, ignore */
    }
    rc_conf_resolve(c);
    return 0;
}

/* Service names must be 1..10 [A-Za-z0-9] (PID-file-safe; no '/', no '..'). */
static int rc_name_ok(const char *name)
{
    unsigned i;
    if (!name)
        return 0;
    for (i = 0; name[i]; ++i) {
        char ch = name[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
              (ch >= '0' && ch <= '9')))
            return 0;
    }
    return i >= 1 && i <= 10;
}

/* Built-in service registry, or NULL for an unknown/path-traversal name. */
static const struct rc_service *rc_service_lookup(const char *name)
{
    static const struct rc_service tbl[] = {
        { "inetd",    "/bin/inetd",    1, 0 },
        { "dmesg",    "/bin/dmesg",    0, 1 },
        { "timesync", "/bin/timesync", 0, 1 },
        { "vidmode",  "/bin/vidmode",  0, 1 },
        { "crond",    "/bin/crond",    1, 0 },
        /* A2-687: netd is a daemon like inetd, but msh's `&` never ran it
         * from a script (the child's spawn needs the shell's heap and its
         * stdio is the console). Starting it here goes through maux_spawn:
         * a kernel spawn that returns the real pid, detaches stdio and
         * reports failure synchronously. -t keeps the tap a2dump reads. */
        { "netd",     "/bin/netd",     1, 0 },
        { "httpd",    "/bin/httpd",    1, 0 },
        { "gopherd",  "/bin/gopherd",  1, 0 },
        /* P6.17: getty opens the SSC itself (/dev/ttya0 in slot 2), so the
         * detached stdio spawn_prog gives every daemon is correct here. */
        { "getty",    "/bin/getty",    1, 0 },
    };
    unsigned i;

    if (!rc_name_ok(name))
        return 0;
    for (i = 0; i < sizeof tbl / sizeof tbl[0]; ++i)
        if (strcmp(name, tbl[i].name) == 0)
            return &tbl[i];
    return 0;
}

/* Rewrite the ENABLE_<NAME> line to YES (yes != 0) or NO, preserving every
 * other line byte-for-byte (blank lines, comments, other keys, and any
 * trailing comment on the edited line itself). When the key is absent it is
 * appended. `name` must pass rc_name_ok; the KEY comparison is
 * case-insensitive but the stored form is always canonical upper case.
 * `text` and `out` must not overlap (a rewrite can expand a line).
 * Returns the bytes written to out (NUL-terminated), or -1 on overflow. */
static int rc_conf_set_enable(const char *text, const char *name, int yes,
                              char *out, unsigned cap)
{
    char key[8 + RC_NAME_MAX];
    unsigned i, used = 0, matched = 0;
    const char *val = yes ? "YES" : "NO";

    if (!rc_name_ok(name))
        return -1;
    strcpy(key, "ENABLE_");
    for (i = 0; name[i] && i + 7 < sizeof key - 1; ++i) {
        char ch = name[i];
        key[7 + i] = (char)((ch >= 'a' && ch <= 'z') ? ch - 32 : ch);
    }
    key[7 + i] = '\0';
    {
        unsigned kl = i + 7;

        while (*text) {
            const char *nl = strchr(text, '\n');
            size_t len = nl ? (size_t)(nl - text) : strlen(text);
            const char *eol = text + len;
            const char *k = text;
            const char *eq;
            int is_key = 0;

            while (k < eol && (*k == ' ' || *k == '\t'))
                k++;
            eq = k;
            while (eq < eol && *eq != '=' && *eq != ' ' && *eq != '\t')
                eq++;
            if ((unsigned)(eq - k) == kl) {
                unsigned j;
                is_key = 1;
                for (j = 0; j < kl; j++) {
                    char a = k[j], b = key[j];
                    if (a >= 'a' && a <= 'z')
                        a = (char)(a - 32);
                    if (a != b) {
                        is_key = 0;
                        break;
                    }
                }
            }
            if (is_key) {
                /* rewrite: leading ws + KEY=VAL [+ trailing comment] */
                const char *hash = 0;
                const char *q = text;
                while (q < eol) {
                    if (*q == '#') {
                        hash = q;
                        break;
                    }
                    q++;
                }
                {
                    unsigned vl = 0, need;
                    while (val[vl])
                        vl++;
                    need = (unsigned)(k - text) + kl + 1 + vl +
                           (hash ? (unsigned)(eol - hash) + 1 : 0) + 2;
                    if (used + need > cap)
                        return -1;
                    while (text < k)
                        out[used++] = *text++;
                    for (i = 0; i < kl; i++)
                        out[used++] = key[i];
                    out[used++] = '=';
                    for (i = 0; i < vl; i++)
                        out[used++] = val[i];
                    if (hash) {
                        out[used++] = ' ';
                        while (hash < eol)
                            out[used++] = *hash++;
                    }
                    out[used++] = '\n';
                }
                matched = 1;
            } else {
                if (used + len + 1 >= cap)
                    return -1;
                memcpy(out + used, text, len);
                used += (unsigned)len;
                out[used++] = '\n';
            }
            text = nl ? nl + 1 : eol;
        }
        if (!matched) {
            unsigned kl2 = kl, extra = 0;
            while (val[extra])
                extra++;
            if (used > 0 && out[used - 1] != '\n') {
                if (used + 1 >= cap)
                    return -1;
                out[used++] = '\n';
            }
            if (used + kl2 + 1 + extra + 1 >= cap)
                return -1;
            for (i = 0; i < kl2; i++)
                out[used++] = key[i];
            out[used++] = '=';
            for (i = 0; i < extra; i++)
                out[used++] = val[i];
            out[used++] = '\n';
        }
        if (used >= cap)
            return -1;
        out[used] = '\0';
        return (int)used;
    }
}

/* HOST-only test hook (A2-602; never in the maux build): redirect a
 * service's binary via SERVICE_TEST_BIN_<UPPERNAME> ("path [args ...]").
 * Lets the Linux host test launch a daemon without touching /bin; the
 * maux build has no such override. */
#ifdef SERVICE_TEST_HOOK
#ifndef SERVICE_HOST
#error "SERVICE_TEST_HOOK requires SERVICE_HOST (never in the maux build)"
#endif
static char hook_argbuf[256];

static int rc_hook_argv(const char *name, char *out[], int maxa)
{
    char var[32];
    unsigned i = 0, j;
    const char *v;
    int ac = 0;
    static const char pre[] = "SERVICE_TEST_BIN_";
    while (pre[i] && i + 1 < sizeof var) {
        var[i] = pre[i];
        ++i;
    }
    for (j = 0; name[j] && i + 1 < sizeof var; ++j) {
        char ch = name[j];
        var[i++] = (char)((ch >= 'a' && ch <= 'z') ? ch - 32 : ch);
    }
    var[i] = '\0';
    if (name[j] != '\0')
        return 0;
    v = getenv(var);
    if (!v || !*v)
        return 0;
    /* split on blanks into the static buffer (no shell, no malloc) */
    i = 0;
    for (;;) {
        while (*v == ' ' || *v == '\t')
            ++v;
        if (!*v)
            break;
        if (ac + 1 >= maxa || i >= sizeof hook_argbuf - 1)
            return 0;
        out[ac++] = &hook_argbuf[i];
        while (*v && *v != ' ' && *v != '\t' &&
               i + 1 < sizeof hook_argbuf)
            hook_argbuf[i++] = *v++;
        hook_argbuf[i++] = '\0';
    }
    out[ac] = 0;
    return ac;
}
#endif

/* Build "/tmp/<name>.pid" (ProDOS-legal: basename <= 15 chars). 0/-1. */
/* The pid-file directory: SVC_RUN_DIR by default, overridable with
 * `-p <dir>` (A2-611) so a host test can use a private directory. */
static char rc_run_dir[RC_RUNDIR_MAX] = SVC_RUN_DIR;

static int rc_set_run_dir(const char *dir)
{
    unsigned n;

    if (!dir)
        return -1;
    n = (unsigned)strlen(dir);
    if (n == 0 || n >= RC_RUNDIR_MAX)
        return -1;
    memcpy(rc_run_dir, dir, n + 1);
    return 0;
}

/* Current-runlevel file: "<run_dir>/runlevel" (one digit + NL). The run
 * dir is SVC_RUN_DIR (/tmp) by default -- the same place pid files live,
 * ProDOS-legal and auto-cleared on cold boot; on the direct Minix card
 * /tmp is tmpfs. -p overrides it for host tests. */
static int rc_runlevel_path(char *out, unsigned cap)
{
    if ((unsigned)snprintf(out, cap, "%s/runlevel", rc_run_dir) >= cap)
        return -1;
    return 0;
}

static int rc_pid_path(const char *name, char *out, unsigned cap)
{
    if (!rc_name_ok(name))
        return -1;
    if ((unsigned)snprintf(out, cap, "%s/%s.pid", rc_run_dir, name) >= cap)
        return -1;
    return 0;
}

/* Parse a PID file body: decimal, 1..RC_PID_MAX, trailing whitespace
 * allowed. Rejects empty, non-numeric, <= 0, out of range, trailing
 * garbage. 0/-1. */
static int rc_parse_pid(const char *s, int *pid)
{
    char *end;
    long v;

    if (!s)
        return -1;
    v = strtol(s, &end, 10);
    if (end == s)
        return -1;
    while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r')
        ++end;
    if (*end != '\0')
        return -1;
    if (v <= 0 || v > RC_PID_MAX)
        return -1;
    *pid = (int)v;
    return 0;
}

#endif /* MAUX_RC_CONF_H */
