/* doas_core.h -- /etc/doas.conf parsing and rule matching (A2-1070).
 *
 * Grammar, one rule per line; '#' starts a comment; blank lines are kept:
 *
 *   permit [nopass] <user|:group> [as <target>] [cmd <path>]
 *   deny            <user|:group> [as <target>] [cmd <path>]
 *
 * Rules are tried in order and the first match decides (as OpenBSD doas
 * does); no match is a denial. The subject is a user name or, with a leading
 * ':', a group the caller belongs to. `as` restricts the target user, `cmd`
 * the command (the resolved path or its base name). No SDK calls, so the
 * host tests drive the same parser and matcher the target runs.
 */
#ifndef DOAS_CORE_H
#define DOAS_CORE_H

#include <string.h>

#define DOAS_RULES    32
#define DOAS_SUBJ_MAX 24
#define DOAS_CMD_MAX  72

struct doas_rule {
    unsigned char action;               /* 0 deny, 1 permit */
    unsigned char nopass;
    unsigned char is_group;
    char subject[DOAS_SUBJ_MAX];
    char target[DOAS_SUBJ_MAX];         /* "" = any target */
    char cmd[DOAS_CMD_MAX];             /* "" = any command */
};

/* One whitespace-delimited token; '#' ends the line. 0 = token copied,
 * 1 = end of line or comment, -1 = the token does not fit. */
static inline int doas_tok(const char **p, char *out, unsigned cap)
{
    unsigned n = 0;

    while (**p == ' ' || **p == '\t')
        (*p)++;
    if (!**p || **p == '#' || **p == '\n' || **p == '\r')
        return 1;
    while (**p && **p != ' ' && **p != '\t' && **p != '#' &&
           **p != '\n' && **p != '\r') {
        if (n + 1 >= cap)
            return -1;
        out[n++] = *(*p)++;
    }
    out[n] = 0;
    return 0;
}

/* Parse one line. 0 = rule in *r, 1 = comment/blank (skip), -1 = malformed. */
static inline int doas_parse(const char *line, struct doas_rule *r)
{
    const char *p = line;
    char t[DOAS_CMD_MAX];
    int rc;

    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p || *p == '#' || *p == '\n' || *p == '\r')
        return 1;
    memset(r, 0, sizeof *r);
    if (doas_tok(&p, t, sizeof t) != 0)
        return -1;
    if (!strcmp(t, "permit"))
        r->action = 1;
    else if (!strcmp(t, "deny"))
        r->action = 0;
    else
        return -1;
    if (doas_tok(&p, t, sizeof t) != 0)
        return -1;
    if (!strcmp(t, "nopass")) {
        if (!r->action)
            return -1;                  /* nopass is a permit clause */
        r->nopass = 1;
        if (doas_tok(&p, t, sizeof t) != 0)
            return -1;
    }
    if (t[0] == ':') {
        r->is_group = 1;
        if (!t[1] || strlen(t + 1) >= DOAS_SUBJ_MAX)
            return -1;
        strcpy(r->subject, t + 1);
    } else {
        if (strlen(t) >= DOAS_SUBJ_MAX)
            return -1;
        strcpy(r->subject, t);
    }
    while ((rc = doas_tok(&p, t, sizeof t)) == 0) {
        if (!strcmp(t, "as")) {
            if (r->target[0] || doas_tok(&p, t, sizeof t) != 0 ||
                strlen(t) >= DOAS_SUBJ_MAX)
                return -1;
            strcpy(r->target, t);
        } else if (!strcmp(t, "cmd")) {
            if (r->cmd[0] || doas_tok(&p, t, sizeof t) != 0 ||
                strlen(t) >= DOAS_CMD_MAX)
                return -1;
            strcpy(r->cmd, t);
        } else {
            return -1;
        }
    }
    return rc == 1 ? 0 : -1;
}

/* 1 when the rule covers this caller, target and command. */
static inline int doas_match(const struct doas_rule *r, const char *user,
                             const char *const *groups, int ngroups,
                             const char *target, const char *cmd)
{
    if (r->is_group) {
        int i, hit = 0;

        for (i = 0; i < ngroups; i++)
            if (groups[i] && !strcmp(groups[i], r->subject)) {
                hit = 1;
                break;
            }
        if (!hit)
            return 0;
    } else if (strcmp(user, r->subject)) {
        return 0;
    }
    if (r->target[0] && strcmp(target, r->target))
        return 0;
    if (r->cmd[0]) {
        const char *base = strrchr(cmd, '/');

        base = base ? base + 1 : cmd;
        if (strcmp(cmd, r->cmd) && strcmp(base, r->cmd))
            return 0;
    }
    return 1;
}

/* The first matching rule, or -1 when none does. */
static inline int doas_first(const struct doas_rule *rules, int n,
                             const char *user, const char *const *groups,
                             int ngroups, const char *target, const char *cmd)
{
    int i;

    for (i = 0; i < n; i++)
        if (doas_match(&rules[i], user, groups, ngroups, target, cmd))
            return i;
    return -1;
}

#endif /* DOAS_CORE_H */
