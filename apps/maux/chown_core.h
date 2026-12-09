/* chown_core.h -- owner[:group] parsing + /etc/passwd|group lookup (A2-697).
 * Pure C over in-memory file text (the CLI reads the files). No I/O here.
 *
 * Spec forms: "uid", "uid:gid", ":gid", "uid:" (gid = uid's login group),
 * and names in place of numbers. "user:group" resolves user via passwd and
 * group via group. ":group" leaves uid unchanged. Unset ids are -1 (the
 * POSIX (uid_t)-1 "leave unchanged" sentinel the CLI passes to chown(2)).
 * Ids are Minix v2 uint16: range 0..65535.
 */
#ifndef CHOWN_CORE_H
#define CHOWN_CORE_H

#define CO_MAX_ID 65535L

struct chown_spec {
    long uid;        /* -1 = leave unchanged */
    long gid;        /* -1 = leave unchanged */
};

static int co_all_digits(const char *s, int n)
{
    int i;
    if (n <= 0)
        return 0;
    for (i = 0; i < n; i++)
        if (s[i] < '0' || s[i] > '9')
            return 0;
    return 1;
}

static long co_num(const char *s, int n)
{
    long v = 0;
    int i;
    for (i = 0; i < n; i++) {
        v = v * 10 + (s[i] - '0');
        if (v > CO_MAX_ID)
            return -1;
    }
    return v;
}

/* Find colon field `want` (0-based) of the line [p,eol); returns offset/len. */
static int co_field(const char *p, const char *eol, int want,
                    const char **fs, int *fl)
{
    int f = 0;
    const char *s = p;
    const char *q = p;
    while (q <= eol) {
        if (q == eol || *q == ':') {
            if (f == want) {
                *fs = s;
                *fl = (int)(q - s);
                return 0;
            }
            f++;
            s = q + 1;
        }
        q++;
    }
    return -1;
}

static int co_line_id(const char *text, int len, const char *name, int nlen,
                      int id_field, long *id_out, long *second_id_out)
{
    int i = 0;
    if (!text || !name || nlen <= 0)
        return -1;
    while (i < len) {
        int eol = i;
        const char *p;
        const char *fs;
        int fl;
        while (eol < len && text[eol] != '\n')
            eol++;
        p = text + i;
        if (eol > i && (co_field(p, text + eol, 0, &fs, &fl) == 0) &&
            fl == nlen) {
            int j, match = 1;
            for (j = 0; j < fl; j++)
                if (fs[j] != name[j]) { match = 0; break; }
            if (match && fl > 0 && fs[0] != '#' && fs[0] != '\r') {
                long v;
                if (co_field(p, text + eol, id_field, &fs, &fl) != 0)
                    return -1;
                if (!co_all_digits(fs, fl))
                    return -1;
                v = co_num(fs, fl);
                if (v < 0)
                    return -1;
                *id_out = v;
                if (second_id_out) {
                    /* passwd: field 3 is the login gid */
                    if (co_field(p, text + eol, id_field + 1, &fs, &fl) != 0 ||
                        !co_all_digits(fs, fl))
                        return -1;
                    v = co_num(fs, fl);
                    if (v < 0)
                        return -1;
                    *second_id_out = v;
                }
                return 0;
            }
        }
        i = eol + 1;
    }
    return -1;
}

int chown_lookup_passwd(const char *text, int len, const char *name,
                        long *uid_out, long *gid_out)
{
    int n = 0;
    if (!name)
        return -1;
    while (name[n])
        n++;
    return co_line_id(text, len, name, n, 2, uid_out, gid_out);
}

int chown_lookup_group(const char *text, int len, const char *name, long *gid_out)
{
    int n = 0;
    if (!name)
        return -1;
    while (name[n])
        n++;
    return co_line_id(text, len, name, n, 2, gid_out, (long *)0);
}

/* Resolve one side: numeric if all digits, else a name lookup. */
static int co_side(const char *s, int n, int is_user,
                   const char *passwd, int plen, const char *group, int glen,
                   long *id_out, long *login_gid_out)
{
    if (co_all_digits(s, n)) {
        long v = co_num(s, n);
        if (v < 0)
            return -1;
        *id_out = v;
        return 0;
    }
    if (n <= 0)
        return -1;
    if (is_user) {
        long gid = -1;
        if (co_line_id(passwd, plen, s, n, 2, id_out, &gid) != 0)
            return -1;
        if (login_gid_out)
            *login_gid_out = gid;
        return 0;
    }
    return co_line_id(group, glen, s, n, 2, id_out, (long *)0);
}

int chown_resolve(const char *spec, const char *passwd, int plen,
                  const char *group, int glen, struct chown_spec *out)
{
    const char *colon = 0;
    const char *p;
    long login_gid = -1;

    if (!spec || !out)
        return -1;
    out->uid = -1;
    out->gid = -1;
    for (p = spec; *p; p++) {
        if (*p == ':') {
            if (colon)
                return -1;                /* a second colon */
            colon = p;
        }
    }
    if (!colon) {
        /* bare user (numeric uid or passwd name); group unchanged */
        return co_side(spec, (int)(p - spec), 1, passwd, plen, group, glen,
                       &out->uid, (long *)0);
    }
    if (colon > spec) {
        if (co_side(spec, (int)(colon - spec), 1, passwd, plen, group, glen,
                    &out->uid, &login_gid) != 0)
            return -1;
    }
    if (colon[1] == '\0') {
        /* "uid:" -- group = user's login group (passwd name/number alike:
         * for a numeric uid there is none, so this is an error) */
        if (login_gid < 0)
            return -1;
        out->gid = login_gid;
        return 0;
    }
    if (co_side(colon + 1, (int)(p - (colon + 1)), 0, passwd, plen, group,
                glen, &out->gid, (long *)0) != 0)
        return -1;
    return 0;
}

#endif /* CHOWN_CORE_H */
