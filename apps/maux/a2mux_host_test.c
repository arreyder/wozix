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
    struct a2mux_ring r;
    unsigned char outb = 0;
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
    check(feed_str(&c, "\x01" "2", &arg) == A2MUX_ACT_SWITCH && arg == 2,
          "^A 2 switch arg=2");
    check(feed_str(&c, "\x01" "0", &arg) == A2MUX_ACT_SWITCH && arg == 0,
          "^A 0 switch arg=0");
    check(feed_str(&c, "\x01\x01", &arg) == A2MUX_ACT_FORWARD && arg == 0x01,
          "^A ^A forwards literal prefix");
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

    /* ---- ring buffering ---- */
    memset(&r, 0, sizeof(r));
    check(a2mux_ring_len(&r) == 0, "ring starts empty");
    check(a2mux_ring_pop(&r, &outb) == 0, "pop empty ring");
    check(a2mux_ring_push(&r, 'a') == 1 && a2mux_ring_push(&r, 'b') == 1,
          "ring push");
    check(a2mux_ring_pop(&r, &outb) == 1 && outb == 'a', "ring FIFO first");
    check(a2mux_ring_pop(&r, &outb) == 1 && outb == 'b', "ring FIFO second");
    check(a2mux_ring_pop(&r, &outb) == 0, "ring drained");
    /* wraparound preserves order */
    for (i = 0; i < A2MUX_RING_SIZE; i++)
        (void)a2mux_ring_push(&r, (unsigned char)i);
    check(a2mux_ring_len(&r) == A2MUX_RING_SIZE, "ring full at capacity");
    check(a2mux_ring_push(&r, 0xEE) == 0, "ring full drops newest");
    check(a2mux_ring_len(&r) == A2MUX_RING_SIZE, "ring len stays at capacity");
    check(a2mux_ring_pop(&r, &outb) == 1 && outb == 0, "ring oldest byte 0");
    check(a2mux_ring_push(&r, 0xEE) == 1, "push after pop wraps");
    for (i = 1; i < A2MUX_RING_SIZE; i++) {
        if (a2mux_ring_pop(&r, &outb) != 1 || outb != (unsigned char)i)
            break;
    }
    check(i == A2MUX_RING_SIZE, "ring order preserved across wrap");
    check(a2mux_ring_pop(&r, &outb) == 1 && outb == 0xEE,
          "ring wrapped byte last");
    a2mux_ring_clear(&r);
    check(a2mux_ring_len(&r) == 0 && a2mux_ring_pop(&r, &outb) == 0,
          "ring clear empties");

    printf("a2mux_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
