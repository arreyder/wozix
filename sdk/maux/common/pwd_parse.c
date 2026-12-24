/* Pure-C /etc/passwd + /etc/group text parsers (A2-705).
 * Shared by common/pwd.c, common/grp.c and the host tests
 * (common/pwd_host_test.c). No I/O, no allocation. */
#include <string.h>
#include "pwd_internal.h"

/* Field `want` of [p,eol): 0 found (fs/fl set), -1 absent. */
static int pp_field(const char *p, const char *eol, int want,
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

static void pp_copy(char *dst, int cap, const char *fs, int fl)
{
    int n = fl < cap - 1 ? fl : cap - 1;
    int i;
    for (i = 0; i < n; i++)
        dst[i] = fs[i];
    dst[n] = '\0';
}

static int pp_id(const char *fs, int fl, unsigned *out)
{
    unsigned long v = 0;
    int i;
    if (fl <= 0 || fl > 5)          /* 5 digits max: 99999, no 32-bit wrap */
        return -1;
    for (i = 0; i < fl; i++) {
        if (fs[i] < '0' || fs[i] > '9')
            return -1;
        v = v * 10ul + (unsigned long)(fs[i] - '0');
    }
    if (v > 65535ul)                /* Minix v2 i_uid/i_gid are uint16 */
        return -1;
    *out = (unsigned)v;
    return 0;
}

/* Skip blank/comment lines are handled by the scanners; a directly
 * handed malformed line still fails here. */
static int pp_line_bad(const char *p, const char *eol)
{
    if (p >= eol)
        return 1;
    if (*p == '#' || *p == '\n' || *p == '\r')
        return 1;
    return 0;
}

int maux_pwd_parse_line(const char *p, const char *eol,
                        struct maux_pwd_fields *out)
{
    const char *fs;
    int fl;
    unsigned uid, gid;

    if (!p || !eol || !out || pp_line_bad(p, eol))
        return -1;
    if (pp_field(p, eol, 0, &fs, &fl) != 0 || fl <= 0)
        return -1;
    pp_copy(out->name, (int)sizeof out->name, fs, fl);
    if (pp_field(p, eol, 1, &fs, &fl) == 0)
        pp_copy(out->passwd, (int)sizeof out->passwd, fs, fl);
    else
        out->passwd[0] = '\0';
    if (pp_field(p, eol, 2, &fs, &fl) != 0 || pp_id(fs, fl, &uid) != 0)
        return -1;
    if (pp_field(p, eol, 3, &fs, &fl) != 0 || pp_id(fs, fl, &gid) != 0)
        return -1;
    out->uid = uid;
    out->gid = gid;
    if (pp_field(p, eol, 4, &fs, &fl) == 0)
        pp_copy(out->gecos, (int)sizeof out->gecos, fs, fl);
    else
        out->gecos[0] = '\0';
    if (pp_field(p, eol, 5, &fs, &fl) == 0)
        pp_copy(out->dir, (int)sizeof out->dir, fs, fl);
    else
        out->dir[0] = '\0';
    if (pp_field(p, eol, 6, &fs, &fl) == 0)
        pp_copy(out->shell, (int)sizeof out->shell, fs, fl);
    else
        out->shell[0] = '\0';
    return 0;
}

int maux_grp_parse_line(const char *p, const char *eol,
                        struct maux_grp_fields *out)
{
    const char *fs;
    int fl;
    unsigned gid;

    if (!p || !eol || !out || pp_line_bad(p, eol))
        return -1;
    if (pp_field(p, eol, 0, &fs, &fl) != 0 || fl <= 0)
        return -1;
    pp_copy(out->name, (int)sizeof out->name, fs, fl);
    if (pp_field(p, eol, 1, &fs, &fl) == 0)
        pp_copy(out->passwd, (int)sizeof out->passwd, fs, fl);
    else
        out->passwd[0] = '\0';
    if (pp_field(p, eol, 2, &fs, &fl) != 0 || pp_id(fs, fl, &gid) != 0)
        return -1;
    out->gid = gid;
    if (pp_field(p, eol, 3, &fs, &fl) == 0)
        pp_copy(out->members, (int)sizeof out->members, fs, fl);
    else
        out->members[0] = '\0';
    return 0;
}

static int pp_next_line(const char *text, int len, int *offset,
                        const char **lp, const char **le)
{
    int i = *offset;
    if (!text || !offset || i < 0 || i >= len)
        return -1;
    while (i < len) {
        int eol = i;
        int end;
        while (eol < len && text[eol] != '\n')
            eol++;
        /* A2-3555 (gh#44): records are LF-terminated; strip the CR of a
         * CRLF terminator and trailing spaces/tabs so CRLF group/passwd
         * lines parse identically to LF records.  A CR-only or Apple II
         * high-bit $8D file has no interior LF, so it stays one record
         * (the legacy pinned behavior). */
        end = eol;
        while (end > i && (text[end - 1] == '\r' ||
                           text[end - 1] == ' ' ||
                           text[end - 1] == '\t'))
            end--;
        *lp = text + i;
        *le = text + end;
        *offset = eol + 1;
        if (!pp_line_bad(*lp, *le))
            return 0;
        i = eol + 1;
    }
    *offset = i;
    return -1;
}

int maux_pwd_next(const char *text, int len, int *offset,
                  struct maux_pwd_fields *out)
{
    const char *lp, *le;
    while (pp_next_line(text, len, offset, &lp, &le) == 0) {
        if (maux_pwd_parse_line(lp, le, out) == 0)
            return 0;
    }
    return -1;
}

int maux_grp_next(const char *text, int len, int *offset,
                  struct maux_grp_fields *out)
{
    const char *lp, *le;
    while (pp_next_line(text, len, offset, &lp, &le) == 0) {
        if (maux_grp_parse_line(lp, le, out) == 0)
            return 0;
    }
    return -1;
}

static int pp_key_eq(const char *fs, int fl, const char *name)
{
    int n = 0, i;
    if (!name)
        return 0;
    while (name[n])
        n++;
    if (fl != n)
        return 0;
    for (i = 0; i < n; i++)
        if (fs[i] != name[i])
            return 0;
    return 1;
}

int maux_pwd_find_name(const char *text, int len, const char *name,
                       struct maux_pwd_fields *out)
{
    int off = 0;
    const char *lp, *le;
    const char *fs;
    int fl;
    if (!name)
        return -1;
    while (pp_next_line(text, len, &off, &lp, &le) == 0) {
        if (pp_field(lp, le, 0, &fs, &fl) == 0 && pp_key_eq(fs, fl, name) &&
            maux_pwd_parse_line(lp, le, out) == 0)
            return 0;
    }
    return -1;
}

int maux_pwd_find_uid(const char *text, int len, unsigned uid,
                      struct maux_pwd_fields *out)
{
    int off = 0;
    struct maux_pwd_fields f;
    while (maux_pwd_next(text, len, &off, &f) == 0) {
        if (f.uid == uid) {
            *out = f;
            return 0;
        }
    }
    return -1;
}

int maux_grp_find_name(const char *text, int len, const char *name,
                       struct maux_grp_fields *out)
{
    int off = 0;
    const char *lp, *le;
    const char *fs;
    int fl;
    if (!name)
        return -1;
    while (pp_next_line(text, len, &off, &lp, &le) == 0) {
        if (pp_field(lp, le, 0, &fs, &fl) == 0 && pp_key_eq(fs, fl, name) &&
            maux_grp_parse_line(lp, le, out) == 0)
            return 0;
    }
    return -1;
}

int maux_grp_find_gid(const char *text, int len, unsigned gid,
                      struct maux_grp_fields *out)
{
    int off = 0;
    struct maux_grp_fields f;
    while (maux_grp_next(text, len, &off, &f) == 0) {
        if (f.gid == gid) {
            *out = f;
            return 0;
        }
    }
    return -1;
}
