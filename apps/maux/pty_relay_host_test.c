/* pty_relay_host_test.c -- A2-1383 HOST tests for Step 2 PTY clients:
 * pty_open_any allocation/exhaustion (mock open/close over the real
 * sdk pty.c) and the pty_relay_core wire<->master discipline the
 * inetd telnet bridge, a2xterm keys and getty -P all share:
 * CRLF/CR/LF -> one $8D commit byte, ^C/^D/erase stay plain (the
 * kernel recognises only the plain controls), CR LF split across
 * chunks still folds, NULs drop, slave maux text folds to 7-bit LF.
 * -echo is kernel behaviour (A2-1381, check-direct-pty): the relay
 * adds no echo of its own, asserted here by the exact byte counts.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I sdk/maux/include \
 *       apps/maux/pty_relay_host_test.c -o pty_relay_host_test
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* --- mock open/close for the real pty.c -------------------------------
 * pty.c is linked as its own TU (script) against the SDK headers:
 * its errno is _errno (EBUSY 16 / EINVAL 22 there, matching glibc's
 * numbers, asserted in main). This TU provides open() itself. */
int _errno;
int pty_open_any(int *master_out, int *slave_out, int *index_out);
int pty_open_pair(int n, int *master_out, int *slave_out);

static unsigned char busy_mask;         /* bit n: pair n busy */
static char seen[32][16];
static int ncalls;
static int mock_next_fd;

int open(const char *path, int flags, ...)
{
    int n;

    (void)flags;
    strcpy(seen[ncalls], path);
    ncalls++;
    n = path[strlen(path) - 1] - '0';
    if (busy_mask & (1u << n)) {
        errno = EBUSY;
        _errno = EBUSY;
        return -1;
    }
    return 100 + mock_next_fd++;
}
int pty_mock_close(int fd) { (void)fd; return 0; }

#include "pty_relay_core.h"

static int checks, bad;
static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        bad++;
        printf("  BAD %s\n", what);
    }
}

static unsigned to_master(struct pr_state *s, const char *in, unsigned char *out)
{
    return pr_to_master(s, (const unsigned char *)in, (unsigned)strlen(in), out);
}

int main(void)
{
    int m = -1, s = -1, idx = -1;
    unsigned char out[64];
    unsigned n;
    struct pr_state pr;

    /* --- pty_open_any: first free, paths, exhaustion --- */
    busy_mask = 0x3;                    /* pairs 0,1 busy */
    ncalls = 0;
    check(pty_open_any(&m, &s, &idx) == 0 && idx == 2, "first-free skips busy 0,1");
    check(strcmp(seen[ncalls - 2], "/dev/ptym2") == 0 &&
          strcmp(seen[ncalls - 1], "/dev/pty2") == 0, "pair 2 paths opened");
    busy_mask = 0xF;                    /* all four busy */
    errno = 0;
    check(EBUSY == 16 && EINVAL == 22, "host/SDK errno numbers agree");
    check(pty_open_any(&m, &s, &idx) < 0 && _errno == EBUSY, "exhaustion fails EBUSY");
    busy_mask = 0xE;                    /* only pair 0 free */
    check(pty_open_any(&m, &s, &idx) == 0 && idx == 0, "first-free takes pair 0");
    check(pty_open_any(0, &s, &idx) < 0 && _errno == EINVAL, "NULL master EINVAL");
    check(pty_open_pair(4, &m, &s) < 0 && _errno == EINVAL, "named pair 4 EINVAL");

    /* --- pr_to_master: line endings fold to the $8D commit --- */
    memset(&pr, 0, sizeof pr);
    n = to_master(&pr, "hi\r\n", out);
    check(n == 3 && out[0] == 'h' && out[1] == 'i' && out[2] == 0x8D, "CRLF -> one $8D");
    n = to_master(&pr, "a\n", out);
    check(n == 2 && out[1] == 0x8D, "bare LF commits");
    n = to_master(&pr, "b\r", out);
    check(n == 2 && out[1] == 0x8D, "bare CR commits");

    /* CR at a chunk end still swallows the LF of the next chunk */
    memset(&pr, 0, sizeof pr);
    n = to_master(&pr, "x\r", out);
    check(n == 2 && out[1] == 0x8D, "split CRLF first chunk");
    n = to_master(&pr, "\ny", out);
    check(n == 1 && out[0] == 'y', "split CRLF swallows LF");

    /* --- controls stay plain for the kernel --- */
    memset(&pr, 0, sizeof pr);
    n = to_master(&pr, "\x03", out);    /* ^C */
    check(n == 1 && out[0] == 0x03, "^C stays plain 03 (kernel SIGINT)");
    n = to_master(&pr, "\x04", out);    /* ^D */
    check(n == 1 && out[0] == 0x04, "^D stays plain 04 (EOF/commit)");
    n = to_master(&pr, "\x7f\x08", out);
    check(n == 2 && out[0] == 0x7F && out[1] == 0x08, "erase stays plain");
    n = to_master(&pr, "a\t\x1b[A", out);   /* raw-mode passage: TAB, arrows */
    check(n == 5 && memcmp(out, "a\t\x1b[A", 5) == 0, "raw bytes pass through");

    /* NULs drop; high bits mask (telnet wire is 7-bit) */
    memset(&pr, 0, sizeof pr);
    n = pr_to_master(&pr, (const unsigned char *)"a\0\xe2", 3, out);
    check(n == 2 && out[0] == 'a' && out[1] == 'b', "NUL dropped, high bit masked");

    /* --- pr_to_wire: slave maux text -> 7-bit LF --- */
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"hi\x8d", 3, out);
    check(n == 3 && memcmp(out, "hi\n", 3) == 0, "maux CR -> LF");
    n = pr_to_wire(&pr, (const unsigned char *)"\x8a\x8d\nzz", 5, out);
    check(n == 3 && memcmp(out, "\nzz", 3) == 0, "out_cr carries across chunks (LF swallowed)");

    /* A2-3525: the old test_untext() assertions were deleted when the
     * maux wire encoder replaced that helper; restore the same contract
     * against pr_to_wire() so the line-ending coverage is not lost. */
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"HELLO\x8d", 6, out);
    check(n == 6 && memcmp(out, "HELLO\n", 6) == 0,
          "wire: high-bit text + CR -> ASCII LF");
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"\x8d\x8a", 2, out);
    check(n == 1 && out[0] == '\n', "wire: CR LF pair -> one LF");
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"\x00\xc1", 2, out);
    check(n == 1 && out[0] == 'A', "wire: NUL dropped");

    /* A2-3716: only CR arms the LF swallow; consecutive LFs are blank
     * lines, not one folded line (byte-identical to main untext()). */
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"\n\n", 2, out);
    check(n == 2 && memcmp(out, "\n\n", 2) == 0,
          "wire: consecutive LFs stay two blank lines");
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"\n\n\n", 3, out);
    check(n == 3 && memcmp(out, "\n\n\n", 3) == 0,
          "wire: three LFs stay three lines");
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"\r\n\n", 3, out);
    check(n == 2 && memcmp(out, "\n\n", 2) == 0,
          "wire: CRLF then LF is CRLF plus blank line");
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"\n\r\n", 3, out);
    check(n == 2 && memcmp(out, "\n\n", 2) == 0,
          "wire: LF then CRLF is two lines");
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"\n", 1, out);
    check(n == 1 && out[0] == '\n', "split blank: first LF");
    n = pr_to_wire(&pr, (const unsigned char *)"\n", 1, out);
    check(n == 1 && out[0] == '\n', "split blank: second LF preserved");
    memset(&pr, 0, sizeof pr);
    n = pr_to_wire(&pr, (const unsigned char *)"\r", 1, out);
    check(n == 1 && out[0] == '\n', "split CRLF: CR");
    n = pr_to_wire(&pr, (const unsigned char *)"\n\n", 2, out);
    check(n == 1 && out[0] == '\n', "split CRLF: only paired LF swallowed");

    printf("pty_relay_host_test: %s (%d checks)\n", bad ? "FAIL" : "PASS", checks);
    return bad != 0;
}
