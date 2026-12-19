/* chmod_core.h -- octal + symbolic mode parsing for chmod(1) (A2-697).
 * Pure C, no I/O: the CLI stats each file, calls chmod_apply(), then chmod(2).
 *
 * Octal: 1-4 octal digits, value 0..07777 ("644", "0755", "4755").
 * Symbolic: comma-separated clauses [who]op[perms]... where who is any of
 * u,g,o,a (omitted = a), op is one of + - =, perms any of rwxXst, and a
 * clause may chain op/perms pairs ("u+r-x"). Semantics (POSIX/GNU subset):
 *   X grants execute only if the original mode has any x bit or is a dir;
 *   s sets setuid (who u/a) / setgid (who g/a); t sets sticky (who o/a/omitted);
 *   '=' first clears the who-selected rwx bits (and s/t bits of that class).
 * umask is not applied to an omitted who (documented simplification for the
 * single-user lab; maux has no per-process umask honouring symbolic yet).
 */
#ifndef CHMOD_CORE_H
#define CHMOD_CORE_H

#define CHM_SETUID 04000u
#define CHM_SETGID 02000u
#define CHM_STICKY 01000u
#define CHM_RWXALL 00777u

static int chm_is_octal(const char *s)
{
    int n = 0;
    if (!s || !*s)
        return 0;
    while (s[n]) {
        if (s[n] < '0' || s[n] > '7')
            return 0;
        n++;
    }
    return n <= 4;
}

int chmod_parse_octal(const char *s, unsigned *out)
{
    unsigned v = 0;
    int n = 0;
    if (!out || !chm_is_octal(s))
        return -1;
    while (s[n]) {
        v = (v << 3) | (unsigned)(s[n] - '0');
        n++;
    }
    if (v > 07777u)
        return -1;
    *out = v;
    return 0;
}

/* Bits for classes selected by who mask (bit0=u,1=g,2=o). */
static unsigned chm_class_bits(unsigned who, unsigned perm3)
{
    unsigned b = 0;
    if (who & 1u) b |= perm3 << 6;
    if (who & 2u) b |= perm3 << 3;
    if (who & 4u) b |= perm3;
    return b;
}

int chmod_apply_symbolic(unsigned cur, int is_dir, const char *spec, unsigned *out)
{
    unsigned mode = cur & 07777u;
    unsigned orig = mode;
    const char *p = spec;

    if (!spec || !*spec || !out)
        return -1;
    if (chm_is_octal(spec))
        return chmod_parse_octal(spec, out);

    while (*p) {
        unsigned who = 0;
        int seen_who = 0;
        /* who letters */
        while (*p == 'u' || *p == 'g' || *p == 'o' || *p == 'a') {
            seen_who = 1;
            if (*p == 'u') who |= 1u;
            else if (*p == 'g') who |= 2u;
            else if (*p == 'o') who |= 4u;
            else who |= 7u;               /* a */
            p++;
        }
        if (!seen_who)
            who = 7u;
        if (*p != '+' && *p != '-' && *p != '=')
            return -1;
        /* one or more op-perms pairs */
        while (*p == '+' || *p == '-' || *p == '=') {
            char op = *p++;
            unsigned perm3 = 0, special = 0;
            int any_perm = 0;
            while (*p && *p != '+' && *p != '-' && *p != '=' && *p != ',') {
                char c = *p++;
                any_perm = 1;
                if (c == 'r') perm3 |= 4u;
                else if (c == 'w') perm3 |= 2u;
                else if (c == 'x') perm3 |= 1u;
                else if (c == 'X') {
                    if (is_dir || (orig & 0111u))
                        perm3 |= 1u;
                } else if (c == 's') {
                    if (who & 1u) special |= CHM_SETUID;
                    if (who & 2u) special |= CHM_SETGID;
                } else if (c == 't') {
                    if ((who & 4u) || !seen_who)
                        special |= CHM_STICKY;
                } else {
                    return -1;
                }
            }
            if (op == '=' && !any_perm) {
                /* "u=" clears the class; allowed */
                perm3 = 0; special = 0;
            }
            {
                unsigned bits = chm_class_bits(who, perm3) | special;
                unsigned clear = chm_class_bits(who, 7u);
                if ((who & 1u)) clear |= CHM_SETUID;
                if ((who & 2u)) clear |= CHM_SETGID;
                if (who & 4u) clear |= CHM_STICKY;
                if (op == '+')
                    mode |= bits;
                else if (op == '-')
                    mode &= ~bits;
                else
                    mode = (mode & ~clear) | bits;
            }
        }
        if (*p == ',') {
            p++;
            if (!*p)
                return -1;                /* trailing comma */
            continue;
        }
        if (*p)
            return -1;
    }
    *out = mode & 07777u;
    return 0;
}

/* Octal if the spec is all octal digits, else symbolic against cur. */
int chmod_apply(unsigned cur, int is_dir, const char *spec, unsigned *out)
{
    if (!spec || !out)
        return -1;
    if (chm_is_octal(spec))
        return chmod_parse_octal(spec, out);
    return chmod_apply_symbolic(cur, is_dir, spec, out);
}

#endif /* CHMOD_CORE_H */
