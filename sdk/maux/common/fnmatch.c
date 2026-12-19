/* POSIX fnmatch(3) -- iterative wildcard matching (no recursion for 6502
 * stack safety). Supports *, ?, [...], [!...] / [^...], ranges, backslash
 * escaping, FNM_PATHNAME, FNM_PERIOD, FNM_NOESCAPE, FNM_CASEFOLD. */
#include <ctype.h>
#include <fnmatch.h>

static unsigned char fold(unsigned char c, int flags)
{
    return (flags & FNM_CASEFOLD) ? (unsigned char)tolower(c) : c;
}

static int match_bracket(const char **pat, unsigned char sc, int flags)
{
    const char *p = *pat;
    int neg = 0, ok = 0;
    unsigned char c, c2;
    sc = fold(sc, flags);
    if (*p == '!' || *p == '^') {
        neg = 1;
        ++p;
    }
    if (*p == ']') {
        if (sc == ']')
            ok = 1;
        ++p;
    }
    while (*p && *p != ']') {
        if (*p == '\\' && !(flags & FNM_NOESCAPE) && p[1])
            ++p;
        c = fold((unsigned char)*p++, flags);
        if (p[0] == '-' && p[1] && p[1] != ']') {
            ++p;
            if (*p == '\\' && !(flags & FNM_NOESCAPE) && p[1])
                ++p;
            c2 = fold((unsigned char)*p++, flags);
            if (sc >= c && sc <= c2)
                ok = 1;
        } else if (sc == c) {
            ok = 1;
        }
    }
    if (*p != ']')
        return -1;              /* unclosed '[': treat as literal */
    *pat = p + 1;
    return neg ? !ok : ok;
}

int fnmatch(const char *pattern, const char *string, int flags)
{
    const char *p = pattern, *s = string;
    const char *star_p = 0, *star_s = 0;
    unsigned char pc, sc;

    for (;;) {
        if (*p == '*') {
            if ((flags & FNM_PERIOD) && *s == '.' &&
                (s == string || ((flags & FNM_PATHNAME) && s[-1] == '/')))
                return FNM_NOMATCH;
            while (*p == '*')
                ++p;
            star_p = p;
            star_s = s;
            continue;
        }
        if (*s == '\0') {
            return *p == '\0' ? 0 : FNM_NOMATCH;
        }
        if (*p != '\0') {
            if (*p == '?') {
                if ((flags & FNM_PATHNAME) && *s == '/')
                    goto backtrack;
                if ((flags & FNM_PERIOD) && *s == '.' &&
                    (s == string || ((flags & FNM_PATHNAME) && s[-1] == '/')))
                    goto backtrack;
                ++p;
                ++s;
                continue;
            }
            if (*p == '[') {
                const char *bp = p + 1;
                int r;
                if ((flags & FNM_PATHNAME) && *s == '/')
                    goto backtrack;
                if ((flags & FNM_PERIOD) && *s == '.' &&
                    (s == string || ((flags & FNM_PATHNAME) && s[-1] == '/')))
                    goto backtrack;
                r = match_bracket(&bp, (unsigned char)*s, flags);
                if (r > 0) {
                    p = bp;
                    ++s;
                    continue;
                }
                if (r == 0)
                    goto backtrack;
                /* r < 0: unclosed '[', fall through to literal compare */
            }
            if (*p == '\\' && !(flags & FNM_NOESCAPE) && p[1])
                ++p;
            pc = fold((unsigned char)*p, flags);
            sc = fold((unsigned char)*s, flags);
            if (pc == sc) {
                ++p;
                ++s;
                continue;
            }
        }
    backtrack:
        if (star_p) {
            if ((flags & FNM_PATHNAME) && *star_s == '/')
                return FNM_NOMATCH;
            if (*star_s == '\0')
                return FNM_NOMATCH;
            ++star_s;
            s = star_s;
            p = star_p;
            continue;
        }
        return FNM_NOMATCH;
    }
}
