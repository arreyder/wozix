#include <regex.h>
#include <stdio.h>
struct tc { const char *pat; int flags; const char *s; int want; };
static struct tc tcs[] = {
  /* BRE */
  {"alpha", 0, "alpha", 1}, {"alpha", 0, "beta", 0}, {"alpha", 0, "xalphax", 1},
  {"^a", 0, "abc", 1}, {"^a", 0, "bac", 0}, {"c$", 0, "abc", 1}, {"c$", 0, "acb", 0},
  {"a.c", 0, "abc", 1}, {"a.c", 0, "ac", 0}, {"a.*c", 0, "abbbc", 1},
  {"[a-z]", 0, "abc", 1}, {"[^a-z]", 0, "abc", 0}, {"[^a-z]", 0, "a1c", 1},
  {"a\\|b", 0, "b", 1}, {"a\\|b", 0, "c", 0},
  {"a\\{2\\}", 0, "aa", 1}, {"a\\{2\\}", 0, "a", 0},
  {"a\\{2,3\\}", 0, "aaa", 1}, {"a\\{2,\\}", 0, "aaaa", 1},
  {"\\(ab\\)\\+", 0, "abab", 1}, {"\\(ab\\)*", 0, "abab", 1},
  {"a\\?b", 0, "b", 1}, {"a\\?b", 0, "ab", 1}, {"a\\+b", 0, "ab", 1}, {"a\\+b", 0, "b", 0},
  {"a\\(.\\)a", 0, "axa", 1}, {"a\\(.\\)a", 0, "axb", 0},
  {"[[:digit:]]", 0, "a12b", 1}, {"[[:digit:]]", 0, "abc", 0},
  {"[[:digit:]]\\+", 0, "a12b", 1},
  {"a", REG_ICASE, "A", 1}, {"alpha", REG_ICASE, "ALPHA", 1},
  {"a$", REG_NEWLINE, "a\nb", 1}, {"^b", REG_NEWLINE, "a\nb", 1},
  {"\\(\\(a\\)\\)", 0, "a", 1},
  {"", 0, "x", 1}, {"a\\{0\\}", 0, "", 1}, {"x\\{3\\}", 0, "xxx", 1},
  /* ERE */
  {"[a-z]+", REG_EXTENDED, "abc", 1}, {"[a-z]+", REG_EXTENDED, "123", 0},
  {"a|b", REG_EXTENDED, "b", 1}, {"a|b", REG_EXTENDED, "c", 0},
  {"a{2}", REG_EXTENDED, "aa", 1}, {"a{2}", REG_EXTENDED, "a", 0},
  {"a{2,3}", REG_EXTENDED, "aaa", 1}, {"a{2,}", REG_EXTENDED, "aaaa", 1},
  {"(ab)+", REG_EXTENDED, "abab", 1}, {"(ab)*", REG_EXTENDED, "x", 1},
  {"a?b", REG_EXTENDED, "b", 1}, {"a?b", REG_EXTENDED, "ab", 1},
  {"a+b", REG_EXTENDED, "ab", 1}, {"a+b", REG_EXTENDED, "b", 0},
  {"a(.)a", REG_EXTENDED, "axa", 1}, {"a(.)a", REG_EXTENDED, "axb", 0},
  {"^(a|b)+c$", REG_EXTENDED, "ababc", 1}, {"^(a|b)+c$", REG_EXTENDED, "abx", 0},
  {"a.*c", REG_EXTENDED, "abbbc", 1}, {"[[:digit:]]+", REG_EXTENDED, "a12b", 1},
  {"(a|)b", REG_EXTENDED, "b", 1}, {"a{0,2}b", REG_EXTENDED, "aab", 1},
};
/* A2-1846: the engine has always treated ERE "*a" and BRE "(" as
 * literals/extension; those two are intentionally not errors here. */
static struct tc bad[] = {
  {"(", REG_EXTENDED}, {"[", REG_EXTENDED}, {"a{", REG_EXTENDED},
  {"a{2,1}", REG_EXTENDED}, {"\\1", REG_EXTENDED},
  {"a\\{2,1\\}", 0}, {"\\1", 0},
};
int main(void) {
    int i, fail = 0, n = sizeof tcs / sizeof tcs[0];
    for (i = 0; i < n; i++) {
        regex_t re; int r = regcomp(&re, tcs[i].pat, REG_NOSUB | tcs[i].flags);
        if (r) { printf("FAIL compile /%s/ (ERE=%d) err=%d\n", tcs[i].pat, !!(tcs[i].flags & REG_EXTENDED), r); fail++; continue; }
        r = regexec(&re, tcs[i].s, 0, 0, 0);
        if ((r == 0) != tcs[i].want) { printf("FAIL /%s/ on [%s] got=%d want=%d\n", tcs[i].pat, tcs[i].s, r == 0, tcs[i].want); fail++; }
        regfree(&re);
    }
    for (i = 0; i < (int)(sizeof bad / sizeof bad[0]); i++) {
        regex_t re; int r = regcomp(&re, bad[i].pat, REG_NOSUB | bad[i].flags);
        if (!r) { printf("FAIL bad /%s/ compiled\n", bad[i].pat); fail++; regfree(&re); }
    }
    { regex_t re; regmatch_t m[3];
      if (regcomp(&re, "(a+)(b+)", REG_EXTENDED)) { printf("FAIL compile sub\n"); fail++; }
      else { int r = regexec(&re, "xxaaabb", 3, m, 0);
        if (r || m[0].rm_so != 2 || m[0].rm_eo != 7 || m[1].rm_so != 2 || m[1].rm_eo != 5 || m[2].rm_so != 5 || m[2].rm_eo != 7) {
          printf("FAIL sub r=%d [%d,%d][%d,%d][%d,%d]\n", r, m[0].rm_so, m[0].rm_eo, m[1].rm_so, m[1].rm_eo, m[2].rm_so, m[2].rm_eo); fail++; }
        regfree(&re); } }
    printf("regex host: %d checks, %d failures\n", n + (int)(sizeof bad / sizeof bad[0]) + 1, fail);
    return fail != 0;
}
