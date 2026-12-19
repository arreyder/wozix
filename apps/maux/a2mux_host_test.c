/* a2mux host test (A2-1550 Phase 1): drives the pure core in
 * a2mux_core.h -- the same header the guest /bin/a2mux links.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I apps/maux \
 *       apps/maux/a2mux_host_test.c -o /tmp/a2mux_host_test
 *
 * Covers: plain forwarding (incl. high-bit masking and chunk-
 * boundary pending prefix), ^A c/n/p/0..3/w/?/^A command decoding,
 * unknown-command swallow, -e prefix parsing (^A, ^B, ^?, single
 * char, malformed), window add/select/step/close bookkeeping with
 * active-window repair on EOF cleanup, and per-window ring
 * buffering (order, wraparound, full-drop, pop-empty). The guest
 * relay's poll/spawn paths are exercised on-target (MAME smoke /
 * Agent 6 qualification); -h/--help exit-0 is a guest-main path
 * checked by actually running the built binary's usage path in
 * the smoke, and its parse rules mirror a2mux_parse_prefix here.
 * Deterministic: no clock, no randomness, no I/O beyond stdout.
 */
#include <stdio.h>
#include <string.h>

#include "a2mux_core.h"
#include "a2mux_session.h"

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

/* Feed a NUL-free byte string; record last action/arg per byte via
 * the caller's arrays when non-NULL. Returns action of last byte. */
static enum a2mux_action feed_str(struct a2mux_core *c, const char *s,
                                  int *last_arg)
{
    enum a2mux_action act = A2MUX_ACT_NONE;
    int arg = 0;
    unsigned i;

    for (i = 0; s[i]; i++)
        act = a2mux_feed(c, (unsigned char)s[i], &arg);
    if (last_arg)
        *last_arg = arg;
    return act;
}

int main(void)
{
    struct a2mux_core c;
    struct a2mux_tail r;
    unsigned char outb = 0;
    unsigned char rb[8];
    unsigned char prefix = 0;
    int arg = -1, i;

    /* ---- prefix parsing (-e spellings) ---- */
    check(a2mux_parse_prefix("^A", &prefix) == 0 && prefix == 0x01,
          "parse ^A");
    check(a2mux_parse_prefix("^B", &prefix) == 0 && prefix == 0x02,
          "parse ^B");
    check(a2mux_parse_prefix("^?", &prefix) == 0 && prefix == 0x7F,
          "parse ^?");
    check(a2mux_parse_prefix("x", &prefix) == 0 && prefix == 'x',
          "parse single char");
    check(a2mux_parse_prefix("", &prefix) < 0, "parse empty rejected");
    check(a2mux_parse_prefix("^", &prefix) < 0, "parse bare ^ rejected");
    check(a2mux_parse_prefix("^AB", &prefix) < 0, "parse ^AB rejected");
    check(a2mux_parse_prefix("ab", &prefix) < 0, "parse ab rejected");
    check(a2mux_parse_prefix(0, &prefix) < 0, "parse NULL rejected");

    /* ---- plain forwarding ---- */
    a2mux_init(&c, 0x01);
    check(c.prefix == 0x01 && c.active == -1 && c.nwin == 0 && !c.pending,
          "init state");
    check(a2mux_feed(&c, 'h', &arg) == A2MUX_ACT_FORWARD && arg == 'h',
          "forward plain byte");
    check(a2mux_feed(&c, 0xE9, &arg) == A2MUX_ACT_FORWARD && arg == 0x69,
          "forward masks high bit");
    check(a2mux_feed(&c, '\r', &arg) == A2MUX_ACT_FORWARD && arg == '\r',
          "forward CR untouched (guest folds)");

    /* ---- prefix commands ---- */
    a2mux_init(&c, 0x01);
    check(feed_str(&c, "\x01", 0) == A2MUX_ACT_NONE && c.pending,
          "prefix alone arms pending, forwards nothing");
    check(feed_str(&c, "c", 0) == A2MUX_ACT_CREATE && !c.pending,
          "^A c create");
    check(feed_str(&c, "\x01" "n", 0) == A2MUX_ACT_NEXT, "^A n next");
    check(feed_str(&c, "\x01" "p", 0) == A2MUX_ACT_PREV, "^A p prev");
    check(feed_str(&c, "\x01" "w", 0) == A2MUX_ACT_LIST, "^A w list");
    check(feed_str(&c, "\x01" "?", 0) == A2MUX_ACT_HELP, "^A ? help");
    check(feed_str(&c, "\x01" "d", 0) == A2MUX_ACT_DETACH, "^A d detach");
    check(feed_str(&c, "\x01" "2", &arg) == A2MUX_ACT_SWITCH && arg == 2,
          "^A 2 switch arg=2");
    check(feed_str(&c, "\x01" "0", &arg) == A2MUX_ACT_SWITCH && arg == 0,
          "^A 0 switch arg=0");
    check(feed_str(&c, "\x01\x01", &arg) == A2MUX_ACT_LASTWIN,
          "A2-1611: ^A ^A toggles the last window");
    check(feed_str(&c, "\x01" "a", &arg) == A2MUX_ACT_FORWARD && arg == 0x01,
          "A2-1611: ^A a sends a literal ^A");
    check(feed_str(&c, "\x01" "\"", &arg) == A2MUX_ACT_PICKER,
          "A2-1611: ^A \" opens the picker");
    check(feed_str(&c, "\x01" "z", 0) == A2MUX_ACT_NONE && !c.pending,
          "^A z unknown command swallowed");
    check(feed_str(&c, "\x01" "4", 0) == A2MUX_ACT_NONE,
          "^A 4 out of range swallowed");
    /* pending carries across chunk boundaries */
    check(a2mux_feed(&c, 0x01, &arg) == A2MUX_ACT_NONE, "prefix at chunk end");
    check(a2mux_feed(&c, 'c', &arg) == A2MUX_ACT_CREATE,
          "command in next chunk still decoded");
    /* ordinary text after commands still forwards */
    check(feed_str(&c, "ls", &arg) == A2MUX_ACT_FORWARD && arg == 's',
          "text after prefix sequences forwards");

    /* ---- custom prefix (^B): ^A becomes ordinary data ---- */
    a2mux_init(&c, 0x02);
    check(a2mux_feed(&c, 0x01, &arg) == A2MUX_ACT_FORWARD && arg == 0x01,
          "custom prefix: ^A forwards");
    check(feed_str(&c, "\x02" "c", 0) == A2MUX_ACT_CREATE,
          "custom prefix: ^B c create");

    /* ---- window bookkeeping: add/select/step/close ---- */
    a2mux_init(&c, 0x01);
    check(a2mux_add(&c) == 0 && c.active == 0 && c.nwin == 1, "add win0");
    check(a2mux_add(&c) == 1 && c.active == 1 && c.nwin == 2, "add win1");
    check(a2mux_add(&c) == 2 && c.active == 2 && c.nwin == 3, "add win2");
    check(a2mux_add(&c) == 3 && c.active == 3 && c.nwin == 4, "add win3");
    check(a2mux_add(&c) == -1 && c.nwin == 4, "add 5th refused");
    check(a2mux_select(&c, 1) == 1 && c.active == 1, "select win1");
    check(a2mux_select(&c, 9) < 0 && c.active == 1, "select bad idx no-op");
    check(a2mux_step(&c, 1) == 2, "step next 1->2");
    check(a2mux_step(&c, 1) == 3, "step next 2->3");
    check(a2mux_step(&c, 1) == 0, "step next wraps 3->0");
    check(a2mux_step(&c, -1) == 3, "step prev wraps 0->3");
    /* EOF cleanup: closing the active window repairs active to the
     * next alive window; closing an inactive one leaves active. */
    check(a2mux_close(&c, 3) == 0 && c.active == 0 && c.nwin == 3,
          "close active wraps to next alive");
    check(a2mux_select(&c, 9) < 0, "select dead slot refused");
    check(a2mux_close(&c, 1) == 0 && c.active == 0 && c.nwin == 2,
          "close inactive keeps active");
    check(a2mux_step(&c, 1) == 2, "step skips dead slot");
    check(a2mux_close(&c, 2) == 0 && c.active == 0 && c.nwin == 1,
          "close win2 leaves win0");
    check(a2mux_step(&c, 1) == 0 && a2mux_step(&c, -1) == 0,
          "single window steps stay put");
    check(a2mux_close(&c, 0) == -1 && c.active == -1 && c.nwin == 0,
          "close last window: none active");
    check(a2mux_step(&c, 1) == -1, "step with no windows");
    check(a2mux_close(&c, 0) == -1 && c.nwin == 0, "double close no-op");
    /* freed slots are reused first-fit */
    check(a2mux_add(&c) == 0, "slot reuse after drain");

    /* ---- A2-1611: last_active + activity tracking ---- */
    a2mux_init(&c, 0x01);
    check(a2mux_add(&c) == 0 && c.active == 0 && c.last_active == -1,
          "first window has no last_active");
    check(a2mux_add(&c) == 1 && c.active == 1 && c.last_active == 0,
          "add remembers the previous active as last_active");
    check(a2mux_select(&c, 0) == 0 && c.active == 0 && c.last_active == 1,
          "select swaps last_active");
    c.activity[1] = 1;
    check(a2mux_select(&c, 1) == 1 && c.active == 1 && c.activity[1] == 0,
          "activating a window clears its activity flag");
    check(c.last_active == 0, "last_active after the toggle back");
    c.activity[0] = 1;
    check(a2mux_step(&c, 1) == 0 && c.active == 0 && c.activity[0] == 0 &&
          c.last_active == 1, "step clears activity and tracks last_active");

    /* ---- redraw tail buffering (A2-1575: keep recent, drop oldest) ---- */
    memset(&r, 0, sizeof(r));
    check(a2mux_tail_len(&r) == 0, "tail starts empty");
    check(a2mux_tail_pop(&r, &outb) == 0, "pop empty tail");
    check(a2mux_tail_push(&r, 'a') == 1 && a2mux_tail_push(&r, 'b') == 1,
          "tail push");
    check(a2mux_tail_pop(&r, &outb) == 1 && outb == 'a', "tail FIFO first");
    check(a2mux_tail_pop(&r, &outb) == 1 && outb == 'b', "tail FIFO second");
    check(a2mux_tail_pop(&r, &outb) == 0, "tail drained");
    /* overrun keeps the newest A2MUX_TAIL_SIZE bytes in order */
    for (i = 0; i < A2MUX_TAIL_SIZE + 5; i++)
        (void)a2mux_tail_push(&r, (unsigned char)i);
    check(a2mux_tail_len(&r) == A2MUX_TAIL_SIZE, "tail full at capacity");
    check(a2mux_tail_pop(&r, &outb) == 1 && outb == 5,
          "tail dropped the 5 oldest bytes");
    for (i = 1; i < A2MUX_TAIL_SIZE; i++) {
        if (a2mux_tail_pop(&r, &outb) != 1 || outb != (unsigned char)(i + 5))
            break;
    }
    check(i == A2MUX_TAIL_SIZE, "tail order preserved across overrun");
    /* replay is non-consuming, oldest-first, bounded by max */
    a2mux_tail_clear(&r);
    for (i = 0; i < 5; i++)
        (void)a2mux_tail_push(&r, (unsigned char)('A' + i));
    check(a2mux_tail_replay(&r, rb, sizeof(rb)) == 5 &&
          !memcmp(rb, "ABCDE", 5), "tail replay oldest-first");
    check(a2mux_tail_len(&r) == 5, "tail replay does not consume");
    check(a2mux_tail_replay(&r, rb, 3) == 3 && !memcmp(rb, "ABC", 3),
          "tail replay bounded by max");
    check(a2mux_tail_replay(&r, rb, 0) == 0, "tail replay zero max");
    a2mux_tail_clear(&r);
    check(a2mux_tail_len(&r) == 0 && a2mux_tail_pop(&r, &outb) == 0,
          "tail clear empties");

    /* ---- session name validation and record round-trip (A2-1575) ---- */
    check(a2mux_name_ok("main"), "name main ok");
    check(a2mux_name_ok("a.b-c_D9"), "name charset ok");
    check(!a2mux_name_ok(""), "empty name rejected");
    check(!a2mux_name_ok("a/b"), "slash rejected");
    check(!a2mux_name_ok(".") && !a2mux_name_ok(".."), "A2-1608: . and .. rejected");
    check(!a2mux_name_ok("has space"), "space rejected");
    check(a2mux_name_ok("0123456789abcdef"), "A2-1608: 16-char name ok");
    check(!a2mux_name_ok("0123456789abcdefg"), "17-char name rejected");
    check(a2mux_name_ok("0123456789abcde"), "15-char name ok");
    check(a2mux_name_ok("a-b.c_9"), "name charset a-b.c_9 ok");
    {
        char path[64];
        char name2[16];

        check(a2mux_sess_path("main", path, sizeof path) == 0 &&
              !strcmp(path, "/var/run/a2mux-main"), "session path");
        check(a2mux_sess_path("a/b", path, sizeof path) < 0,
              "session path rejects slash");
        check(a2mux_sess_path("main", path, 8) < 0, "session path small buf");
        /* A2-1585: records are a2mux-<name> files in a staged dir, not a
         * subdirectory (guest mkdir() cannot create Minix dirs). */
        check(a2mux_sess_file_ok("a2mux-main") == 1, "record entry accepted");
        check(a2mux_sess_file_ok("a2mux-s1") == 1, "record entry s1 accepted");
        check(a2mux_sess_file_ok("main") == 0, "unprefixed entry rejected");
        check(a2mux_sess_file_ok("a2mux-") == 0, "empty-name record rejected");
        check(a2mux_sess_file_ok("a2mux-a/b") == 0, "slash-name record rejected");
        check(a2mux_sess_file_ok(".ctl.sock") == 0, "control socket rejected");
        check(a2mux_sess_strip("a2mux-s1", name2, sizeof name2) == 0 &&
              !strcmp(name2, "s1"), "record entry name strip");
        check(a2mux_sess_strip("main", name2, sizeof name2) < 0,
              "strip rejects unprefixed");
    }
    {
        struct a2mux_sess s, t;
        char line[A2MUX_SESS_LINE_MAX];
        int n;

        strcpy(s.name, "main");
        s.pid = 4321;
        s.pair = 0;
        s.nwin = 2;
        s.cols = 80;
        s.rows = 24;
        s.attached = 0;
        n = a2mux_sess_encode(&s, line, sizeof line);
        check(n > 0 && !strcmp(line, "A2MUX2 main 4321 0 2 80 24 D\n"),
              "session record encode");
        check(a2mux_sess_decode(line, &t) == 0 &&
              !strcmp(t.name, "main") && t.pid == 4321 && t.pair == 0 &&
              t.nwin == 2 && t.cols == 80 && t.rows == 24 &&
              t.attached == 0, "session record decode");
        s.attached = 1;
        s.nwin = 3;
        s.pair = 2;
        s.cols = 132;
        s.rows = 40;
        (void)a2mux_sess_encode(&s, line, sizeof line);
        check(a2mux_sess_decode(line, &t) == 0 && t.attached == 1 &&
              t.nwin == 3 && t.pair == 2 && t.cols == 132 && t.rows == 40,
              "session decode attached + 132x40 geometry");
        check(a2mux_sess_decode("A2MUX2 x 1 0 1 80 24 D\n", &t) == 0 &&
              !strcmp(t.name, "x"), "short name decodes");
        check(a2mux_sess_decode("A2MUX2 main 4321 0 2 80 24 D", &t) == 0,
              "decode tolerates no trailing newline");
        check(a2mux_sess_decode("A2MUX2 main 4321 0 2 80 24 X\n", &t) < 0,
              "bad status rejected");
        check(a2mux_sess_decode("A2MUX2 main 4321 0 2 80\n", &t) < 0,
              "missing field rejected");
        check(a2mux_sess_decode("A2MUX2 main x 0 2 80 24 D\n", &t) < 0,
              "non-numeric field rejected");
        check(a2mux_sess_decode("A2MUX1 main 1 0 1 80 24 D\n", &t) < 0,
              "old magic rejected");
        check(a2mux_sess_decode("A2MUX2 ma/in 1 0 1 80 24 D\n", &t) < 0,
              "bad name in record rejected");
        check(a2mux_sess_encode(&s, line, 8) < 0, "encode small buf rejected");
    }

    /* ---- A2-1600: geometry clamping + window titles ---- */
    check(a2mux_geom_cols(132) == 132 && a2mux_geom_rows(40) == 40,
          "geometry 132x40 accepted");
    check(a2mux_geom_cols(80) == 80 && a2mux_geom_rows(24) == 24,
          "geometry 80x24 accepted");
    check(a2mux_geom_cols(0) == A2MUX_COLS_DEF &&
          a2mux_geom_cols(39) == A2MUX_COLS_DEF &&
          a2mux_geom_cols(201) == A2MUX_COLS_DEF,
          "cols out of range falls back to 80");
    check(a2mux_geom_rows(0) == A2MUX_ROWS_DEF &&
          a2mux_geom_rows(11) == A2MUX_ROWS_DEF &&
          a2mux_geom_rows(81) == A2MUX_ROWS_DEF,
          "rows out of range falls back to 24");
    check(a2mux_geom_cols(A2MUX_COLS_MIN) == A2MUX_COLS_MIN &&
          a2mux_geom_cols(A2MUX_COLS_MAX) == A2MUX_COLS_MAX,
          "cols bounds are inclusive");
    check(a2mux_geom_rows(A2MUX_ROWS_MIN) == A2MUX_ROWS_MIN &&
          a2mux_geom_rows(A2MUX_ROWS_MAX) == A2MUX_ROWS_MAX,
          "rows bounds are inclusive");
    {
        struct a2mux_title ti;

        a2mux_title_set(&ti, "sh");
        check(!strcmp(ti.buf, "sh") && ti.len == 2, "title default");
        check(a2mux_title_put(&ti, 'v', "sh") == 0 &&
              !strcmp(ti.buf, "shv"), "title append");
        check(a2mux_title_put(&ti, 0x08, "sh") == 0 &&
              !strcmp(ti.buf, "sh"), "title backspace");
        check(a2mux_title_put(&ti, '\r', "sh") == 1 &&
              !strcmp(ti.buf, "sh"), "title CR commits");
        check(a2mux_title_put(&ti, 0x1B, "sh") == -1 &&
              !strcmp(ti.buf, "sh"), "title ESC cancels to default");
        a2mux_title_set(&ti, "");
        { unsigned k; for (k = 0; k < 40; k++) (void)a2mux_title_put(&ti, 'x', "sh"); }
        check(ti.len == A2MUX_TITLE_MAX - 1,
              "title is bounded to A2MUX_TITLE_MAX-1");
        a2mux_title_set(&ti, "0123456789abcdefghij");
        check(ti.len == A2MUX_TITLE_MAX - 1 &&
              !strcmp(ti.buf, "0123456789abcde"),
              "title_set truncates to the buffer");
    }
    a2mux_init(&c, 0x01);
    check(a2mux_feed(&c, '\x01', &arg) == A2MUX_ACT_NONE && c.pending,
          "^A arms pending for the rename test");
    check(a2mux_feed(&c, ',', &arg) == A2MUX_ACT_RENAME, "^A , rename");
    a2mux_init(&c, 0x01);
    check(a2mux_feed(&c, '\x01', &arg) == A2MUX_ACT_NONE && c.pending,
          "^A arms pending for the kill test");
    check(a2mux_feed(&c, 'k', &arg) == A2MUX_ACT_KILLWIN, "^A k kill window");

    /* ---- attach handshake DFA ---- */
    {
        struct a2mux_hs h;
        const char *mg = A2MUX_ATTACH_MAGIC;
        unsigned sw = 0;
        int k;

        a2mux_hs_init(&h);
        for (k = 0; k < A2MUX_ATTACH_MAGIC_LEN; k++)
            check(a2mux_hs_feed(&h, (unsigned char)mg[k], &sw) == 1 &&
                  sw == 0, k == A2MUX_ATTACH_MAGIC_LEN - 1 ?
                  "handshake completes" : "handshake byte consumed");
        check(h.state == A2MUX_HS_DONE, "handshake DONE state");
        /* once done, further bytes are data */
        check(a2mux_hs_feed(&h, 'x', &sw) == 0, "post-handshake byte is data");
        /* a false start mid-magic reports the swallowed prefix */
        a2mux_hs_init(&h);
        check(a2mux_hs_feed(&h, 'A', &sw) == 1, "false start: A matches");
        check(a2mux_hs_feed(&h, 'Z', &sw) == 0 && sw == 1,
              "false start reports 1 swallowed");
        check(a2mux_hs_feed(&h, 'A', &sw) == 1 && sw == 0,
              "DFA resets and rematches");
        /* a first byte that is not the magic is plain data */
        a2mux_hs_init(&h);
        check(a2mux_hs_feed(&h, 'q', &sw) == 0 && sw == 0,
              "non-magic first byte is data");
    }

    printf("a2mux_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
