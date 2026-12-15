/* userdb_host_test.c -- userdb_core.h and pwdb_commit() on the host
 * (A2-1070): userdb_host_test DIR, with DIR an empty directory. */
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
#include "userdb_core.h"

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

int main(int argc, char **argv)
{
    struct pwdb_ent e;
    char line[160];
    int len;

    if (argc != 2)
        return 2;
    strcpy(pwfile, argv[1]);
    strcat(pwfile, "/passwd");
    strcpy(pwlock, pwfile);
    strcat(pwlock, ".lock");
    strcpy(pwnew, pwfile);
    strcat(pwnew, ".new");

    CHECK(udb_valid_name("apple") && udb_valid_name("_svc") &&
          udb_valid_name("a1-b_2"), "valid names");
    CHECK(!udb_valid_name("") && !udb_valid_name("Apple") &&
          !udb_valid_name("1apple") && !udb_valid_name("-apple") &&
          !udb_valid_name("app le") && !udb_valid_name("a:pple") &&
          !udb_valid_name("averyverylongname"), "invalid names");

    put("root:$aaaa:0:0:Super User:/root:/bin/msh\n"
        "bin:*:1:1:System Binaries:/bin:/bin/false\n"
        "apple:$bbbb:1000:100:Apple User:/home/apple:/bin/msh\n"
        "# a comment\n");
    CHECK(pwdb_load() == 0, "load");
    CHECK(udb_uid_used(1000) && udb_uid_used(0) && !udb_uid_used(1001),
          "uid in use");
    CHECK(udb_next_uid() == 1001, "the next uid is 1001 (got %u)",
          udb_next_uid());

    len = udb_line(line, sizeof line, "carol", "*", 1002, 100, "",
                   "/home/carol", "/bin/msh");
    CHECK(len > 0 && !strcmp(line, "carol:*:1002:100::/home/carol:/bin/msh\n"),
          "the new line is %s", line);
    CHECK(udb_line(line, 20, "carol", "*", 1002, 100, "", "/home/carol",
                   "/bin/msh") == -1, "a short buffer is refused");

    CHECK(udb_insert("carol:*:1002:100::/home/carol:/bin/msh\n") == 0, "insert");
    CHECK(pwdb_commit() == 0, "commit");
    CHECK(pwdb_load() == 0 && pwdb_find("carol", &e) == 0 && e.uid == 1002 &&
          e.gid == 100 && !strcmp(e.dir, "/home/carol") &&
          !strcmp(e.shell, "/bin/msh") && !strcmp(e.hash, "*"),
          "carol is in the file with her fields");
    CHECK(pwdb_find("apple", &e) == 0, "apple is still there");

    CHECK(pwdb_find("bin", &e) == 0, "bin is there");
    udb_remove(&e);
    CHECK(pwdb_commit() == 0, "commit after remove");
    CHECK(pwdb_load() == 0 && pwdb_find("bin", &e) != 0, "bin is gone");
    CHECK(pwdb_find("root", &e) == 0 && pwdb_find("apple", &e) == 0 &&
          pwdb_find("carol", &e) == 0, "the others survived");
    CHECK(strstr(get(), "# a comment") != 0, "the comment survived");
    CHECK(strstr(get(), "root:$aaaa:0:0:Super User:/root:/bin/msh") != 0,
          "root's line is byte-identical");
    CHECK(!strstr(get(), "bin:*"), "no leftover of the removed line");

    printf("userdb_core: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
