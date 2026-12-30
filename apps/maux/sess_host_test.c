/* sess_host_test.c -- sess_core.h and msg_core.h on the host (A2-896). */
#include <stdio.h>
#include <string.h>

#include "sess_core.h"
#include "msg_core.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

int main(void)
{
    /* a getty (4, session 4) -> msh (5) -> job (6) -> its child (7); an orphan job (9, parent 1,
     * still session 4); a zombie (8) and a stranger (10, session 0) and another session's (11) */
    static const struct sess_proc t[] = {
        { 1, 3, 0, 0 }, { 2, 1, 0, 0 }, { 3, 3, 0, 1 },
        { 4, 3, 4, 3 }, { 5, 3, 4, 4 }, { 6, 3, 4, 5 }, { 7, 1, 4, 6 },
        { 8, SESS_ZOMBIE, 4, 5 }, { 9, 3, 4, 1 }, { 10, 3, 0, 3 }, { 11, 3, 11, 3 },
    };
    const int n = (int)(sizeof t / sizeof t[0]);
    sess_id_t out[16];
    int k, i;
    char buf[100];

    k = sess_pick(t, n, 4, 4, out);
    CHECK(k == 4, "members of session 4 but getty and the zombie: %d", k);
    CHECK(out[0] == 5 && out[1] == 6 && out[2] == 7 && out[3] == 9,
          "they are 5 6 7 9 (%d %d %d %d)", out[0], out[1], out[2], out[3]);
    CHECK(sess_pick(t, n, 0, 4, out) == 0, "session 0 is no session");
    CHECK(sess_pick(t, n, 11, 4, out) == 1 && out[0] == 11, "another session has its own");
    CHECK(sess_pick(t, n, 4, 5, out) == 4 && out[0] == 4, "self is left out: 4 is in, 5 is not");
    CHECK(sess_pick(t, n, 4, 4, out) == 4 && out[3] == 9, "an orphan is found by its session");
    CHECK(sess_depth(t, n, 4, 5) == -1, "depth: the leader is above the shell");
    CHECK(sess_depth(t, n, 5, 5) == 0 && sess_depth(t, n, 6, 5) == 1 && sess_depth(t, n, 7, 5) == 2,
          "depth: shell 0, job 1, its child 2");
    CHECK(sess_depth(t, n, 9, 5) == -1, "depth: an orphan does not lead to the shell");
    /* msh directly under getty: jobs are everything below the shell (5), and orphans */
    k = sess_pick_jobs(t, n, 4, 4, 5, 0, out);
    CHECK(k == 3 && out[0] == 6 && out[1] == 7 && out[2] == 9,
          "^C reaches the job, its child and the orphan, not the shell: %d", k);
    /* under login: the user's shell is one generation below login (5 -> 6): spine 1 */
    k = sess_pick_jobs(t, n, 4, 4, 5, 1, out);
    CHECK(k == 2 && out[0] == 7 && out[1] == 9,
          "with a login above the shell, the spine is two deep: %d", k);
    CHECK(sess_pick_jobs(t, n, 0, 4, 5, 0, out) == 0, "no session: no jobs");

    /* the message header */
    i = msg_header(buf, sizeof buf, "apple", "tty2", 0);
    CHECK(i > 0 && !memcmp(buf, "\r\nMessage from apple@tty2\r\n", 27) && i == 27, "header: %d", i);
    i = msg_header(buf, sizeof buf, "root", "tty1", 14 * 3600 + 5 * 60 + 9);
    CHECK(i > 0 && strstr(buf, "Message from root@tty1 at 14:05\r\n"), "header with the time");
    i = msg_header(buf, sizeof buf, "a-very-long-user-name-that-goes-on-and-on-and-on", "ttya0", 0);
    CHECK(i > 0 && i < 100 && buf[i - 1] == '\n', "a long name is cut: %d", i);
    CHECK(msg_header(buf, 10, "a", "b", 0) == 0, "no room: 0");
    /* a line of text */
    i = msg_line(buf, sizeof buf, "hello\tthere", 11);
    CHECK(i == 13 && !memcmp(buf, "hello\tthere\r\n", 13), "a line, tab kept");
    i = msg_line(buf, sizeof buf, "a\x01\x1b[2Jb\x7f", 8);
    CHECK(!memchr(buf, 0x1b, (size_t)i) && !memchr(buf, 1, (size_t)i) && buf[0] == 'a' &&
          buf[i - 2] == '\r', "control characters (and an escape sequence) are made '?'");
    i = msg_line(buf, sizeof buf, "x\ny", 3);
    CHECK(i == 3 && !memcmp(buf, "x\r\n", 3), "a line ends at a newline");
    i = msg_line(buf, 10, "abcdefghijklmnop", 16);
    CHECK(i <= 10, "cut to the room (%d)", i);
    i = msg_line(buf, sizeof buf, "\xC1\xC2", 2);
    CHECK(!memcmp(buf, "AB", 2), "high-bit text is shown as 7-bit");
    /* terminal names */
    CHECK(msg_line_ok("tty1") && msg_line_ok("tty4") && msg_line_ok("ttya0"), "terminal names");
    CHECK(!msg_line_ok("") && !msg_line_ok("tty") && !msg_line_ok("null") && !msg_line_ok("tty/../x") &&
          !msg_line_ok("../tty1") && !msg_line_ok("ttyA") && !msg_line_ok("tty1234567890"),
          "nothing else goes into /dev/NAME");
    CHECK(msg_allowed(0, 0) && !msg_allowed(1, 0) && msg_allowed(1, 1) && msg_allowed(0, 1),
          "messages: allowed unless off; root may always");
    printf("sess: %s (%d checks, %d failed)\n", failed ? "FAIL" : "PASS", checks, failed);
    return failed != 0;
}
