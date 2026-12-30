/* Host test for apps/maux/vidmode_common.h (M6 vidmode CLI/decision core).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -o /tmp/vidmode_host_test \
 *       apps/maux/vidmode_host_test.c && /tmp/vidmode_host_test
 */
#include <stdio.h>
#include <string.h>

#include "vidmode_common.h"

static int failures;

static void check(int cond, const char *what)
{
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++failures;
    }
}

static int parse_verb(const char *a, const char *b, struct vm_req *r)
{
    char *argv[3];
    int argc = 0, rc;
    argv[argc++] = (char *)"vidmode";
    if (a) argv[argc++] = (char *)a;
    if (b) argv[argc++] = (char *)b;
    rc = vm_parse(argc, argv, r);
    return rc;
}

int main(void)
{
    struct vm_req r;
    char seq[24], msg[32];

    /* CLI parsing. */
    check(parse_verb(NULL, NULL, &r) == 0 && r.verb == VM_REPORT, "no args -> report");
    check(parse_verb("status", NULL, &r) == 0 && r.verb == VM_REPORT, "status -> report");
    check(parse_verb("40", NULL, &r) == 0 && r.verb == VM_SET && r.cols == 40, "40 -> set 40");
    check(parse_verb("80", NULL, &r) == 0 && r.verb == VM_SET && r.cols == 80, "80 -> set 80");
    check(parse_verb("-h", NULL, &r) == 0 && r.verb == VM_HELP, "-h -> help");
    check(parse_verb("--help", NULL, &r) == 0 && r.verb == VM_HELP, "--help -> help");
    check(parse_verb("99", NULL, &r) != 0 && r.verb == VM_BAD, "99 -> usage error");
    check(parse_verb("vt", NULL, &r) != 0 && r.verb == VM_BAD, "vt -> usage error");
    check(parse_verb("40", "80", &r) != 0 && r.verb == VM_BAD, "40 80 contradiction -> usage");
    check(r.rows == 24, "default rows = 24");

    /* Setter sequence bytes. */
    vm_build_seq(seq, sizeof seq, 80, 24, 0);
    check(strcmp(seq, "\033[80;24;0v") == 0, "sequence 80x24 keep-disc");
    vm_build_seq(seq, sizeof seq, 40, 24, 0);
    check(strcmp(seq, "\033[40;24;0v") == 0, "sequence 40x24 keep-disc");

    /* Decision: request succeeded only when the read-back matches. */
    check(vm_verify(80, 80) == 1, "80-col pass (read-back 80)");
    check(vm_verify(40, 40) == 1, "40-col pass (read-back 40)");
    check(vm_verify(80, 40) == 0, "80 refused on a 40-col-only console");
    check(vm_verify(40, 80) == 0, "40 refused on an 80-only console");
    check(vm_verify(0, 80) == 0, "no geometry request never 'succeeds'");

    /* Status formatting. */
    vm_format_status(80, 24, 1, msg, sizeof msg);
    check(strcmp(msg, "80x24 vt") == 0, "status 80x24 vt");
    vm_format_status(40, 24, 2, msg, sizeof msg);
    check(strcmp(msg, "40x24 apple") == 0, "status 40x24 apple");
    vm_format_status(80, 24, 0, msg, sizeof msg);
    check(strcmp(msg, "80x24") == 0, "status geometry-only for unknown discipline");

    if (failures)
        printf("vidmode-host-test: %d FAILURES\n", failures);
    else
        printf("vidmode-host-test: ALL PASS\n");
    return failures != 0;
}
