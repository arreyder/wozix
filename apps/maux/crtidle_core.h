/* crtidle_core.h -- pure, host-testable core for CRT auto-blanking (A2-1494).
 *
 * No SDK calls and no I/O: apps/maux/msh.c includes this for the guest idle
 * hook and apps/maux/crtidle_host_test.c drives exactly the same code on
 * the host (scripts/test-host-scripts.sh, the crtidle section).  It holds
 *
 *   - the CRTBLANK_TIMEOUT value parser (default 300 s, 0 disables,
 *     values above one day clamp to 86400, anything invalid falls back
 *     to the default),
 *   - a byte-wise /etc/rc.conf scanner for the CRTBLANK_TIMEOUT= key
 *     (fed one byte at a time, so msh needs no stdio and no file buffer),
 *   - the local-console test: SYS_FDSTAT on an Apple IIe console fd
 *     returns its device byte, $80-$83 for the four console ttys; the
 *     serial port is $85 and PTY ends are $86-$8D, so those can never
 *     be mistaken for the local 80-column console (A2-1381, patch 0039),
 *   - the idle-deadline arithmetic on the 60 Hz tick (wrap-safe).
 *
 * The blanker itself is /bin/crtblank (A2-1468): msh only decides when
 * to launch it, with -n -m -c, and redraws the prompt after it exits.
 */
#ifndef CRTIDLE_CORE_H
#define CRTIDLE_CORE_H

#include <stdint.h>

#define CI_DEFAULT_TIMEOUT 300UL
#define CI_MAX_TIMEOUT     86400UL     /* one day */
#define CI_TICKS_PER_SEC   60UL        /* the maux tick rate */

/* Console fd device bytes (SYS_FDSTAT, inc/sc.devfd.equ): FD_TTY0..3. */
#define CI_FDST_CON0 0x80
#define CI_FDST_CON3 0x83

/* ---- graphics-mode guard and inhibit file (A2-4135) -------------------- */

#define CI_INHIBIT_PATH "/tmp/crtblank.inhibit"
#define CI_INHIBIT_MAX_BYTES 32u

/* Apple //e $C01A RDTEXT: bit 7 is 1 in text mode and 0 in every
 * graphics mode (Lo-Res, Double Lo-Res, HGR, DHGR).  Bits 0..6 are
 * the floating bus and must be ignored. */
static int ci_is_graphics_mode(uint8_t rdtext_byte)
{
    return (rdtext_byte & 0x80u) == 0u;
}

/* Parse /tmp/crtblank.inhibit contents (explicit length, no NUL needed).
 * Raw fd reads are Apple II maux text: fds >= 3 are not normalized, so
 * every byte is masked with 0x7F before matching whitespace or digits
 * (e.g. $B4 $B2 $8D is "42\n").  Returns 0 for an empty/whitespace-only
 * file (manual inhibit; *pid_out 0), 1 for a valid decimal PID 1..32767
 * with optional surrounding whitespace (*pid_out set), and -1 for
 * malformed or oversize (> CI_INHIBIT_MAX_BYTES) content (so a junk file
 * cannot silently wedge phosphor protection forever). */
static int ci_parse_inhibit_pid(const char *buf, unsigned len, int *pid_out)
{
    unsigned i = 0;
    int pid = 0, digits = 0;

    if (pid_out)
        *pid_out = 0;
    if (!buf || !pid_out || len > CI_INHIBIT_MAX_BYTES)
        return -1;
    while (i < len) {
        unsigned char c = (unsigned char)buf[i] & 0x7Fu;
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
            break;
        ++i;
    }
    if (i == len)
        return 0;
    while (i < len) {
        unsigned char c = (unsigned char)buf[i] & 0x7Fu;
        int d;
        if (c < '0' || c > '9')
            break;
        d = c - '0';
        if (pid > 32767 / 10 || (pid == 32767 / 10 && d > 32767 % 10))
            return -1;
        pid = pid * 10 + d;
        ++digits;
        ++i;
    }
    if (!digits || pid < 1)
        return -1;
    while (i < len) {
        unsigned char c = (unsigned char)buf[i++] & 0x7Fu;
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
            return -1;
    }
    *pid_out = pid;
    return 1;
}

/* ---- value parsing ----------------------------------------------------- */

/* "SECONDS" as digits only (leading zeros allowed).  0 is valid and means
 * disabled; values above CI_MAX_TIMEOUT clamp to it.  Returns 1 on
 * success (*out set); on any invalid input (NULL, empty, a sign, spaces,
 * trailing junk) returns 0 and sets *out to the default, so a bad knob
 * can never disable blanking or blank instantly. */
static int ci_parse_timeout(const char *s, unsigned long *out)
{
    unsigned long v = 0;
    unsigned i;

    if (!s || !s[0]) {
        *out = CI_DEFAULT_TIMEOUT;
        return 0;
    }
    for (i = 0; s[i]; ++i) {
        unsigned long d;
        if (s[i] < '0' || s[i] > '9') {
            *out = CI_DEFAULT_TIMEOUT;
            return 0;
        }
        d = (unsigned long)(s[i] - '0');
        if (v > CI_MAX_TIMEOUT / 10UL ||
            (v == CI_MAX_TIMEOUT / 10UL && d > CI_MAX_TIMEOUT % 10UL))
            v = CI_MAX_TIMEOUT;         /* clamp, keep consuming digits */
        else
            v = v * 10UL + d;
    }
    *out = v;
    return 1;
}

/* ---- /etc/rc.conf key scanner ------------------------------------------ */

/* Byte-at-a-time matcher for a CRTBLANK_TIMEOUT= assignment at the start
 * of a line (start of text or just after '\n').  phase: 0 = matching the
 * key at a line start, 1 = reading the value, 2 = done.  The first
 * assignment wins. */
struct ci_scan {
    unsigned char idx;      /* matched key bytes so far (phase 0) */
    unsigned char phase;
    unsigned char ndigits;  /* value digits seen (phase 1) */
    unsigned char bad;      /* value had no digits before a non-digit */
    unsigned char found;    /* a complete assignment was seen */
    unsigned long val;      /* clamped value */
};

#define CI_KEY "CRTBLANK_TIMEOUT="
#define CI_KEY_LEN 17u

static void ci_scan_init(struct ci_scan *s)
{
    s->idx = 0;
    s->phase = 0;
    s->ndigits = 0;
    s->bad = 0;
    s->found = 0;
    s->val = 0;
}

static void ci_scan_feed(struct ci_scan *s, char c)
{
    /* Guest text files may arrive as raw maux text (high bit set, CR line
     * endings): normalize so the matcher sees plain ASCII lines. */
    c &= 0x7F;
    if (s->phase == 2)
        return;
    if (s->phase == 3) {                /* skipping to the end of a line */
        if (c == '\n' || c == '\r') {
            s->phase = 0;
            s->idx = 0;
        }
        return;
    }
    if (s->phase == 1) {
        if (c >= '0' && c <= '9') {
            unsigned long d = (unsigned long)(c - '0');
            if (s->val > CI_MAX_TIMEOUT / 10UL ||
                (s->val == CI_MAX_TIMEOUT / 10UL &&
                 d > CI_MAX_TIMEOUT % 10UL))
                s->val = CI_MAX_TIMEOUT;
            else
                s->val = s->val * 10UL + d;
            ++s->ndigits;
            return;
        }
        if (!s->ndigits)
            s->bad = 1;
        s->found = 1;
        s->phase = 2;
        return;
    }
    /* phase 0: at a line start, match the key byte for byte */
    if (c == CI_KEY[s->idx]) {
        if (++s->idx == CI_KEY_LEN) {
            s->phase = 1;
            s->idx = 0;
        }
        return;
    }
    /* mismatch: this line cannot be the assignment; skip to its end */
    s->idx = 0;
    if (c == '\n' || c == '\r')
        return;
    s->phase = 3;
}

/* End-of-input: a value running to EOF (no trailing newline) counts. */
static void ci_scan_finish(struct ci_scan *s)
{
    if (s->phase == 1) {
        if (!s->ndigits)
            s->bad = 1;
        s->found = 1;
        s->phase = 2;
    }
}

/* The scanned timeout: the clamped value when a valid assignment was
 * found, else the default.  Returns 1 iff a valid assignment was found. */
static int ci_scan_timeout(const struct ci_scan *s, unsigned long *out)
{
    if (s->found && !s->bad && s->ndigits) {
        *out = s->val;
        return 1;
    }
    *out = CI_DEFAULT_TIMEOUT;
    return 0;
}

/* ---- console kind and idle deadline ------------------------------------ */

/* SYS_FDSTAT kind of the local Apple IIe console (fd device byte
 * FD_TTY0..FD_TTY3).  Serial ($85), PTY master/slave ($86-$8D), pipes,
 * files and sockets are all not the local console. */
static int ci_is_local_console(int fdstat_kind)
{
    return fdstat_kind >= CI_FDST_CON0 && fdstat_kind <= CI_FDST_CON3;
}

/* Idle ticks elapsed since `since`, wrap-safe on the 32-bit tick (the
 * mask is a no-op where unsigned long is 32 bits and keeps the host
 * test, where it is 64, honest). */
static unsigned long ci_idle_ticks(unsigned long since, unsigned long now)
{
    return (now - since) & 0xFFFFFFFFUL;
}

/* 1 when the idle deadline has passed.  A zero timeout disables
 * blanking entirely and is never due. */
static int ci_expired(unsigned long timeout_s, unsigned long since,
                      unsigned long now)
{
    if (!timeout_s)
        return 0;
    return ci_idle_ticks(since, now) >= timeout_s * CI_TICKS_PER_SEC;
}

/* Largest poll() timeout handed to the guest: comfortably inside
 * int16_t, so a 16-bit int can never wrap it negative (P1-MSHWRAP-
 * 16BIT-POLL-OVERFLOW: the old clamp only bounded at 2e9, so the
 * production 300 s default narrowed to -27680 on the guest and poll()
 * blocked forever).  Callers re-loop on a 0 return and re-check the
 * deadline, so chunking at 30 s is invisible. */
#define CI_POLL_MS_MAX 30000

/* Milliseconds until the deadline (0 once due), as an int16_t-safe
 * value in [0, CI_POLL_MS_MAX]; -1 when blanking is disabled.  The
 * tick comparison happens before any wide multiply, so even a
 * one-day timeout cannot overflow a 32-bit unsigned long here. */
static int16_t ci_poll_ms(unsigned long timeout_s, unsigned long since,
                          unsigned long now)
{
    unsigned long left;

    if (!timeout_s)
        return -1;
    left = timeout_s * CI_TICKS_PER_SEC;
    if (ci_idle_ticks(since, now) >= left)
        return 0;
    left -= ci_idle_ticks(since, now);
    if (left >= (unsigned long)CI_POLL_MS_MAX * CI_TICKS_PER_SEC / 1000UL)
        return CI_POLL_MS_MAX;
    left = (left * 1000UL + CI_TICKS_PER_SEC - 1UL) / CI_TICKS_PER_SEC;
    return (int16_t)left;
}

/* Absolute tick deadline for SYS_POLL (call 30), wrap-safe by the same
 * subtraction in ci_expired. */
static unsigned long ci_deadline(unsigned long timeout_s, unsigned long since)
{
    return (since + timeout_s * CI_TICKS_PER_SEC) & 0xFFFFFFFFUL;
}

/* ---- relay tail (A2-1921) --------------------------------------------- */

/* mshwrap keeps the last CI_TAIL_MAX bytes of shell output to recognise a
 * clean prompt.  The rule is the byte-at-a-time one -- drop the oldest byte
 * when full, append the new one with the maux text bit masked off -- applied
 * in bulk: the same tail for any chunk split, one shift per chunk instead of
 * a 63-byte memmove per byte.  crtidle_host_test.c checks the two agree for
 * every split. */
#define CI_TAIL_MAX 64

static void ci_tail_feed(char *tail, unsigned *len, const char *buf, unsigned n)
{
    unsigned drop, i;

    if (n >= CI_TAIL_MAX) {
        for (i = 0; i < CI_TAIL_MAX; ++i)
            tail[i] = (char)(buf[n - CI_TAIL_MAX + i] & 0x7F);
        *len = CI_TAIL_MAX;
        return;
    }
    drop = *len + n > CI_TAIL_MAX ? *len + n - CI_TAIL_MAX : 0;
    if (drop) {
        for (i = drop; i < *len; ++i)
            tail[i - drop] = tail[i];
        *len -= drop;
    }
    for (i = 0; i < n; ++i)
        tail[(*len)++] = (char)(buf[i] & 0x7F);
}

/* Prompt detection for the wrapper relay (A2-1494): 1 when the last
 * tail_len output bytes (the tail buffer holds the most recent output)
 * end with the shell prompt.  The wrapper only blanks at a clean
 * prompt, so echoed partial lines and command output never match. */
static int ci_tail_is_prompt(const char *tail, unsigned tail_len,
                             const char *prompt)
{
    unsigned plen = 0, i;

    if (!tail || !prompt)
        return 0;
    while (prompt[plen])
        ++plen;
    if (!plen || tail_len < plen)
        return 0;
    for (i = 0; i < plen; ++i)
        if (tail[tail_len - plen + i] != prompt[i])
            return 0;
    return 1;
}

/* The full gate: blank only on the local console, only when enabled,
 * only once idle past the deadline. */
static int ci_should_blank(unsigned long timeout_s, int fdstat_kind,
                           unsigned long since, unsigned long now)
{
    return timeout_s != 0 && ci_is_local_console(fdstat_kind) &&
           ci_expired(timeout_s, since, now);
}

#endif /* CRTIDLE_CORE_H */
