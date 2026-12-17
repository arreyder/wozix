/* Host unit tests for the /bin/mount + /bin/umount pure core (A2-1391).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I os/maux/direct -I sdk/maux/include \
 *       -o build/mount_tool_host_test apps/maux/mount_host_test.c
 *   ./build/mount_tool_host_test
 *
 * Covers /etc/fstab parsing (fields, comments, noauto, malformed) and the
 * exact `mount` output rows the acceptance samples.
 */
#include <stdio.h>
#include <string.h>

#include "mount_tool.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

static int line(const char *s, struct mnt_fstab *e)
{
    return mnt_fstab_line(s, (unsigned)strlen(s), e);
}

static void test_fstab(void)
{
    struct mnt_fstab e;

    check(line("", &e) == 1, "blank line skipped");
    check(line("   \t  \n", &e) == 1, "spaces skipped");
    check(line("# a comment\n", &e) == 1, "comment skipped");
    check(line("  # indented comment\n", &e) == 1, "indented comment skipped");

    check(line("/dev/s7d1 / minix2 rw\n", &e) == 0 &&
          strcmp(e.dev, "/dev/s7d1") == 0 && strcmp(e.point, "/") == 0 &&
          strcmp(e.type, "minix2") == 0 && !e.noauto, "root row");
    check(line("/dev/s7d2\t/mnt\tminix2\trw,noauto\n", &e) == 0 &&
          strcmp(e.dev, "/dev/s7d2") == 0 && strcmp(e.point, "/mnt") == 0 &&
          e.noauto, "tabs and noauto");
    check(line("/dev/s7d3 /home minix2 defaults\r\n", &e) == 0 &&
          !e.noauto, "CRLF row");
    check(line("/dev/s7d3 /home minix2", &e) == 0 &&
          strcmp(e.point, "/home") == 0, "a 3-field row is an entry");
    check(line("x", &e) == -1, "a one-field row is malformed");
    check(line("/dev/s7d2 /mnt", &e) == 0 && e.type[0] == 0,
          "a 2-field row defaults the type");
    check(line("a b c d e", &e) == -1, "five fields are malformed");
    check(line("/dev/s7d2 /verylongpoint minix2 rw", &e) == -1,
          "an over-long point is malformed");
    check(line("/dev/with/a/very/long/device /mnt minix2 rw", &e) == -1,
          "an over-long device is malformed");
    check(line("/dev/s7d2 /mnt minix2 noauto,ro", &e) == 0 && e.noauto,
          "noauto among other options");
    check(line("/dev/s7d2 /mnt minix2 rwnoauto", &e) == 0 && !e.noauto,
          "noauto inside a word is not an option");
}

static void test_rows(void)
{
    char row[64];
    unsigned n;

    n = mnt_row(row, 7, 1, 0, 1);
    check(strcmp(row, "/dev/s7d1 on / type minix2 (rw)\n") == 0 &&
          n == strlen(row), "row: root unit 1");
    printf("row: %s", row);
    n = mnt_row(row, 7, 2, 1, 1);
    check(strcmp(row, "/dev/s7d2 on /mnt type minix2 (rw)\n") == 0 &&
          n == strlen(row), "row: /mnt unit 2");
    printf("row: %s", row);
    n = mnt_row(row, 7, 5, 2, 0);
    check(strcmp(row, "/dev/s7u5 on /home type minix2 (ro)\n") == 0 &&
          n == strlen(row), "row: /home unit 5 read-only");
    printf("row: %s", row);
}

int main(void)
{
    test_fstab();
    test_rows();
    printf("mount_tool: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
