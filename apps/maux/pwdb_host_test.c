/* pwdb_host_test.c -- pwdb.h and pwhash.h on the host (A2-893):
 * pwdb_host_test DIR, with DIR an empty directory. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define sleep(n) ((void)(n))            /* the lock is tried 5 times; no waiting */
static char pwfile[256], pwlock[260], pwnew[260];
#define PWDB_FILE pwfile
#define PWDB_LOCK pwlock
#define PWDB_NEW  pwnew
#include "pwdb.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

static void put(const char *text)
{
    FILE *f = fopen(pwfile, "w");

    fputs(text, f);
    fclose(f);
}

static char *get(void)
{
    static char b[4096];
    FILE *f = fopen(pwfile, "r");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;

    if (f)
        fclose(f);
    b[n] = 0;
    return b;
}

static int exists(const char *suffix)
{
    char p[300];

    strcpy(p, pwfile);
    strcat(p, suffix);
    return access(p, F_OK) == 0;
}

int main(int argc, char **argv)
{
    struct pwdb_ent e;
    char field[PW_FIELD], again[PW_FIELD];
    int i;

    if (argc != 2)
        return 2;
    strcpy(pwfile, argv[1]);
    strcat(pwfile, "/passwd");
    strcat(strcpy(pwlock, pwfile), ".lock");
    strcat(strcpy(pwnew, pwfile), ".new");

    /* the hash: deterministic, salted, 16 characters, checked both ways */
    pw_hash("apple", "aP.1", field);
    pw_hash("apple", "aP.1", again);
    CHECK(!strcmp(field, again) && strlen(field) == 16 && field[0] == '$' &&
          !strncmp(field + 1, "aP.1", 4), "hash %s", field);
    CHECK(pw_check(field, "apple") && !pw_check(field, "Apple") &&
          !pw_check(field, "apple ") && !pw_check(field, ""), "check");
    pw_hash("apple", "aP.2", again);
    CHECK(strcmp(field, again), "a different salt, a different hash");
    CHECK(pw_check("", "anything") && pw_check("", ""), "no password: any");
    CHECK(!pw_check("*", "x") && !pw_check("x", "x") && !pw_check("$short", "x") &&
          !pw_check("$aP.1abcdefghijklmn", "apple"), "locked and damaged fields");
    {
        char a[40], b[40];

        memset(a, 'q', 30);
        a[30] = 0;
        memcpy(b, a, 31);
        b[24] = 'z';                    /* past the 24th character: not used */
        pw_hash(a, "Zz09", field);
        pw_hash(b, "Zz09", again);
        CHECK(!strcmp(field, again), "only 24 characters count");
        b[23] = 'z';
        pw_hash(b, "Zz09", again);
        CHECK(strcmp(field, again), "the 24th does");
    }
    for (i = 0; i < 26; i++) {          /* every length, one block and two */
        char pw[32];

        memset(pw, 'a' + i % 26, (size_t)i);
        pw[i] = 0;
        pw_hash(pw, "LnTs", field);
        CHECK(pw_check(field, pw), "length %d", i);
    }

    /* reading */
    put("# comment\n"
        "root:$rT.0abcdefghijk:0:0:Super User:/root:/bin/msh\n"
        "\n"
        "bin:*:1:1:System:/bin:/bin/false\n"
        "apple::1000:100:Apple User:/home/apple:/bin/msh\n"
        "short:x:5\n"
        "last:x:7:7:L:/l:/bin/msh");    /* no newline at the end */
    CHECK(pwdb_load() == 0, "load");
    CHECK(pwdb_find("root", &e) == 0 && e.uid == 0 && e.gid == 0 &&
          !strcmp(e.hash, "$rT.0abcdefghijk") && !strcmp(e.dir, "/root") &&
          !strcmp(e.shell, "/bin/msh"), "root");
    CHECK(pwdb_find("apple", &e) == 0 && e.uid == 1000 && e.gid == 100 &&
          !e.hash[0] && e.hash_len == 0 && !strcmp(e.shell, "/bin/msh"), "apple");
    CHECK(pwdb_find("bin", &e) == 0 && !strcmp(e.hash, "*"), "bin");
    CHECK(pwdb_find("last", &e) == 0 && e.uid == 7 && !strcmp(e.shell, "/bin/msh"),
          "the last line, no newline");
    CHECK(pwdb_find("short", &e) == -1 && pwdb_find("nobody", &e) == -1 &&
          pwdb_find("#", &e) == -1 && pwdb_find("", &e) == -1, "no such user");

    /* writing: first, middle (shorter and longer), last, and empty */
    CHECK(pwdb_set_hash("root", "$NEW0123456789A") == 0, "set root");
    CHECK(strstr(get(), "root:$NEW0123456789A:0:0:Super User:/root:/bin/msh\n") &&
          strstr(get(), "# comment\n") && strstr(get(), "bin:*:1:1:") &&
          strstr(get(), "last:x:7:7:L:/l:/bin/msh") && !strstr(get(), "rT.0"),
          "root's hash replaced, the rest kept:\n%s", get());
    CHECK(pwdb_set_hash("apple", "$aP.1qrstuvwxyz0") == 0 &&
          strstr(get(), "apple:$aP.1qrstuvwxyz0:1000:100:Apple User:"),
          "an empty field becomes a hash");
    CHECK(pwdb_set_hash("apple", "") == 0 &&
          strstr(get(), "apple::1000:100:Apple User:"), "and back to none");
    CHECK(pwdb_set_hash("last", "*") == 0 &&
          strstr(get(), "last:*:7:7:L:/l:/bin/msh") &&
          !strcmp(get() + strlen(get()) - 8, "/bin/msh"), "the last line:\n%s", get());
    CHECK(pwdb_set_hash("nobody", "x") == -1, "no such user: -1");
    CHECK(!exists(".lock") && !exists(".new"), "no lock or new file left");

    /* the lock: held, then released */
    {
        char before[4096];
        FILE *f;
        char p[300];

        strcpy(before, get());
        strcpy(p, pwfile);
        strcat(p, ".lock");
        f = fopen(p, "w");
        fclose(f);
        CHECK(pwdb_set_hash("root", "x") == -2, "a held lock: -2");
        CHECK(!strcmp(before, get()) && exists(".lock"),
              "and the file and the other's lock are untouched");
        unlink(p);
        CHECK(pwdb_set_hash("root", "x") == 0, "after it is released");
    }

    /* a file too big to edit is left alone */
    {
        char big[4096];
        size_t n = 0;

        while (n < 2100)
            n += (size_t)sprintf(big + n, "u%zu:x:%zu:1:U:/h:/s\n", n, n);
        put(big);
        CHECK(pwdb_set_hash("u0", "x") == -2 && !strcmp(get(), big) &&
              !exists(".lock"), "too big: -2, untouched, unlocked");
    }

    printf("pwdb: %s (%d checks, %d failed)\n", failed ? "FAIL" : "PASS", checks, failed);
    return failed != 0;
}
