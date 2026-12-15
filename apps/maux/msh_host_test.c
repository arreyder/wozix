/* msh child fdaction-list host regression (A2-1160).
 *
 * The guest kernel resolves a FDACT_DUP's SOURCE against the PARENT's fd
 * table as of spawn() time -- never against a fd an earlier record in the
 * same list just created (third_party/src/maux-patched/inc/sc.fdact.equ;
 * PRC_FDACTIONS in src/kernel/procfile2.s). msh must therefore translate
 * `N>&M` through the parent fd M names at that point in the walk: a naive
 * `CMD > FILE 2>&1` emitted DUP(target=2, source=1), which copied the
 * shell's own stdout, and stderr went to the console (A2-1158).
 *
 * This drives msh's real parser (parse_scmd) and fdaction builder
 * (build_fdacts) and compares the emitted records. It is host-compiled with
 * ASan/UBSan by scripts/test-msh-redir-host.sh; fd 3 is the first open()
 * here (0, 1 and 2 are the only fds open at start), so the opened-file
 * records are deterministic.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
 *       -DMSH_HOST -DMSH_TEST_MAIN -Dmain=msh_main -I apps/maux \
 *       apps/maux/msh_host_test.c apps/maux/msh.c -o msh-redir-host
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int msh_test_fdacts(const char *cmd, int out_fd, unsigned char *buf, int buflen);

#define FDACT_END   0
#define FDACT_DUP   1
#define FDACT_CLOSE 2

static int checks, fails;

static void check(const char *what, const char *cmd, int out_fd, const char *want)
{
    unsigned char rec[128];
    char got[256];
    int n, i;
    size_t o = 0;

    n = msh_test_fdacts(cmd, out_fd, rec, (int)sizeof(rec));
    if (n < 0) {
        snprintf(got, sizeof(got), "<build failed>");
    } else {
        got[0] = 0;
        for (i = 0; i < n; ++i) {
            const char *op = rec[i * 3] == FDACT_DUP ? "DUP"
                           : rec[i * 3] == FDACT_CLOSE ? "CLOSE" : "?";
            o += (size_t)snprintf(got + o, sizeof(got) - o, "%s%s %d %d",
                                  i ? " " : "", op, (int)rec[i * 3 + 1], (int)rec[i * 3 + 2]);
        }
        if (!n) snprintf(got, sizeof(got), "(none)");
    }
    ++checks;
    if (strcmp(got, want) != 0) {
        ++fails;
        printf("FAIL: %s\n  cmd:  %s\n  want: %s\n  got:  %s\n", what, cmd, want, got);
    } else {
        printf("ok: %s\n", what);
    }
}

int main(void)
{
    /* `> FILE 2>&1` and `>> FILE 2>&1`: stderr must follow stdout to the
     * file, so the second record names fd 3 (FILE), not fd 1 (the console). */
    check("> FILE 2>&1 puts both on FILE", "> /tmp/msh-redir-f1 2>&1",
          -1, "DUP 1 3 CLOSE 3 0 DUP 2 3");
    check(">> FILE 2>&1 puts both on FILE", ">> /tmp/msh-redir-f1 2>&1",
          -1, "DUP 1 3 CLOSE 3 0 DUP 2 3");

    /* Ordering is the feature: the dup sees the table as of its own point. */
    check("2>&1 before > FILE keeps stderr on the console", "2>&1 > /tmp/msh-redir-f1",
          -1, "DUP 2 1 DUP 1 3 CLOSE 3 0");
    check("a later > FILE moves stdout only", "> /tmp/msh-redir-f1 2>&1 > /tmp/msh-redir-f2",
          -1, "DUP 1 3 CLOSE 3 0 DUP 2 3 DUP 1 4 CLOSE 4 0");
    check("3>&1 1>&2 2>&3 swaps stdout and stderr", "3>&1 1>&2 2>&3",
          -1, "DUP 3 1 DUP 1 2 DUP 2 1");
    check("bare 2>&1 is the parent's stdout", "2>&1",
          -1, "DUP 2 1");
    check("1>&2 after 2>&1 follows the mapping", "> /tmp/msh-redir-f1 2>&1 1>&2",
          -1, "DUP 1 3 CLOSE 3 0 DUP 2 3 DUP 1 3");
    check("N>&- closes the child fd", "> /tmp/msh-redir-f1 2>&-",
          -1, "DUP 1 3 CLOSE 3 0 CLOSE 2 0");
    check("a dup of a closed fd reaches the kernel as bad", "2>&- 1>&2",
          -1, "CLOSE 2 0 DUP 1 255");
    check("an out-of-range dup source reaches the kernel as bad", "> /tmp/msh-redir-f1 2>&9",
          -1, "DUP 1 3 CLOSE 3 0 DUP 2 9");

    /* A pipeline's fd 1 is the parent's pipe write end: `AS 2>&1 | GREP`
     * has to put the diagnostics in the pipe (sh's ordering rule,
     * docs/SH-FEATURES.md sec 15). */
    check("CMD 2>&1 | NEXT dups the pipe, not the console", "2>&1",
          4, "DUP 1 4 CLOSE 4 0 DUP 2 4");

    unlink("/tmp/msh-redir-f1");
    unlink("/tmp/msh-redir-f2");
    printf("msh-redir-host: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
