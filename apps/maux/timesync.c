/* timesync -- RFC 868 time client (and SNTP query builder) for maux.
 *
 *   timesync [-s] [-p port] <host>   RFC 868 Time Protocol over TCP (default 37);
 *                                    -s sets the system clock to it (root)
 *   timesync --sntp-query <host>     print a 48-byte SNTP client request (hex)
 *
 * RFC 868 returns 4 big-endian bytes = seconds since 1900-01-01 UTC; it works
 * today because the maux gateway (a2netgw v3 over the SSC) is TCP-only, with
 * no UDP sendto. The matching RFC 5905 SNTP 48-byte builder/parser lives in
 * lanfmt.h (lan_sntp_build/lan_sntp_parse) and is exercised by the host test,
 * ready for the future Uthernet II UDP/123 path. Printing the time is enough
 * to set the maux clock from /etc/rc; maux has no RT clock syscall to call.
 *
 * A2-1361: `--cogs [--cogs-slot N]` reads the A2CoGS card's NTP clock instead
 * (TIME $05, else LOCALTIME $0F with the PREFS $06 timezone) and needs no
 * network on the Apple II. The resident cogs.drv exposes no userland entry,
 * so the card is talked to directly, exactly like /bin/cogsctl but disjoint
 * from it. A missing card is a fast, clean no-op for the boot path.
 */
#include <errno.h>
#include <fcntl.h>
#include <maux.h>
#include <net.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lanfmt.h"
#include "cogs_time.h"

#define RFC868_1970_1900 2208988800UL

static void usage(void)
{
    fprintf(stderr, "usage: timesync [-s] [-p port] <host>\n"
                    "       timesync --sntp-query <host>\n"
                    "       timesync --cogs [--cogs-slot 1..7] [-s] [host]\n");
}

/* --- A2CoGS card access -------------------------------------------------
 * The Technical Reference places the sixteen registers at $C080 + slot*16
 * and moves frames over two FIFOs. A read of DATA pops the card, so every
 * access is one absolute lda/sta (never indexed: an indexed access adds a
 * dummy read that would pop twice). The card is shared with interrupt code,
 * so a round trip masks interrupts and the caller restores the flags.
 * --------------------------------------------------------------------- */
static unsigned char cogs_slot;

#define CR(h) case 0x##h: __asm__ volatile("php\n\tlda $C0" #h "\n\tplp" : "=a"(v) :: "memory"); break;
#define CW(h) case 0x##h: __asm__ volatile("sta $C0" #h :: "a"(v) : "memory"); break;
#define SLOTR(x) CR(x##0) CR(x##1) CR(x##2) CR(x##3) CR(x##4) CR(x##5) CR(x##6) CR(x##A)
#define SLOTW(x) CW(x##0) CW(x##4)

static __attribute__((noinline)) unsigned char cogs_rd(unsigned char reg)
{
    unsigned char v = 0;
    switch ((unsigned char)(0x80 + (cogs_slot << 4) + reg)) {
    SLOTR(9) SLOTR(A) SLOTR(B) SLOTR(C) SLOTR(D) SLOTR(E) SLOTR(F)
    }
    return v;
}

static __attribute__((noinline)) void cogs_wr(unsigned char reg, unsigned char v)
{
    switch ((unsigned char)(0x80 + (cogs_slot << 4) + reg)) {
    SLOTW(9) SLOTW(A) SLOTW(B) SLOTW(C) SLOTW(D) SLOTW(E) SLOTW(F)
    }
}

enum { COGS_DATA = 0, COGS_STATUS = 1, COGS_CONTROL = 4, COGS_ID = 5,
       COGS_VERSION = 6, COGS_SYNC = 10 };

static unsigned char cogs_irq_off(void)
{
    unsigned char flags;
    __asm__ volatile("php\n\tpla\n\tsei" : "=a"(flags) :: "cc", "memory");
    return flags;
}

static void cogs_irq_restore(unsigned char flags)
{
    __asm__ volatile("pha\n\tplp" :: "a"(flags) : "cc", "memory");
}

/* The read-only presence test: ID $A2, a steady VERSION other than the
 * empties, and a STATUS that is not $FF. Nothing is written to a slot that
 * does not pass, so a foreign card is never poked. */
static int cogs_present(void)
{
    unsigned char i, v = 0;
    for (i = 0; i < 4; ++i) {
        unsigned char now;
        if (cogs_rd(COGS_ID) != 0xA2)
            return 0;
        now = cogs_rd(COGS_VERSION);
        if (i == 0)
            v = now;
        if (now != v || v == 0 || v == 0xFF || v == 0xA2 || cogs_rd(COGS_STATUS) == 0xFF)
            return 0;
    }
    return 1;
}

/* CONTROL bit 3 resets the parser, bit 2 flushes what the card queued; SYNC
 * moves when the parser re-arms. The FIFOs may not start at a frame boundary
 * (the kernel's mouse probe writes slot 5 DATA), so the first round trip and
 * every round trip after a timeout resynchronises. */
static int cogs_flush(void)
{
    unsigned char was = cogs_rd(COGS_SYNC);
    unsigned n = 0;
    cogs_wr(COGS_CONTROL, 0x08);
    cogs_wr(COGS_CONTROL, 0x04);
    if (cogs_rd(COGS_VERSION) < 4)
        return 1;                      /* pre-SYNC firmware maps */
    while (--n)
        if (cogs_rd(COGS_SYNC) != was)
            return 1;
    return 0;
}

static int cogs_wait(unsigned char mask)
{
    unsigned char outer = 2;
    unsigned n = 0;
    do {
        do {
            if (cogs_rd(COGS_STATUS) & mask)
                return 1;
        } while (--n);
    } while (--outer);
    return 0;
}

#define COGS_RXMAX 40
static unsigned char cogs_reply[COGS_RXMAX];
static unsigned cogs_reply_len;
static unsigned char cogs_reply_op;
static unsigned char cogs_clean;

/* Read one whole frame (RX_AVAIL before every byte); bytes past RXMAX are
 * consumed and discarded, as the protocol requires. -1 on a late byte. */
static int cogs_read_frame(void)
{
    unsigned char h[3];
    unsigned i;
    for (i = 0; i < 3; ++i) {
        if (!cogs_wait(0x80))
            return -1;
        h[i] = cogs_rd(COGS_DATA);
    }
    cogs_reply_op = h[0];
    cogs_reply_len = (unsigned)h[1] | ((unsigned)h[2] << 8);
    for (i = 0; i < cogs_reply_len; ++i) {
        unsigned char b;
        if (!cogs_wait(0x80))
            return -1;
        b = cogs_rd(COGS_DATA);
        if (i < COGS_RXMAX)
            cogs_reply[i] = b;
    }
    return 0;
}

/* Send a payload-free command and wait for its reply opcode. 0 = reply in
 * cogs_reply, 1 = the card refused it ($93/$FF error), 2 = no room/late
 * byte, 3 = the parser did not re-arm. */
static int cogs_round_trip(unsigned char op)
{
    unsigned char flags = cogs_irq_off();
    unsigned skipped = 0;
    int result = 2;

    if (!cogs_clean) {
        if (!cogs_flush()) { result = 3; goto out; }
        cogs_clean = 1;
    }
    while ((cogs_rd(COGS_STATUS) & 0x80) && skipped < 200) {
        if (cogs_read_frame())
            goto out;
        ++skipped;
    }
    if (!cogs_wait(0x40)) { result = 2; goto out; }   /* TX_READY */
    cogs_wr(COGS_DATA, op);
    cogs_wr(COGS_DATA, 0);
    cogs_wr(COGS_DATA, 0);
    while (skipped < 250) {
        if (cogs_read_frame())
            goto out;
        if (cogs_reply_op == (unsigned char)(op | 0x80)) { result = 0; goto out; }
        if (cogs_reply_op == COGS_EVENT_ERROR && cogs_reply_len >= 1 && cogs_reply[0] == 0xFF) {
            result = 1; goto out;
        }
        ++skipped;
    }
out:
    cogs_irq_restore(flags);
    return result;
}

/* Ask the card for a wall clock: TIME, else LOCALTIME with the PREFS tz. */
static int cogs_get_time(unsigned long *out)
{
    unsigned long u;
    int tz = 0, have_tz = 0;

    if (cogs_round_trip(COGS_OP_TIME) == 0 && cogs_reply_op == COGS_REPLY_TIME &&
        cogs_time_payload(cogs_reply, cogs_reply_len, &u) == 0) {
        *out = u;
        return 1;
    }
    if (cogs_round_trip(COGS_OP_PREFS) == 0 && cogs_reply_op == COGS_REPLY_PREFS)
        have_tz = cogs_prefs_tz(cogs_reply, cogs_reply_len, &tz) == 0;
    if (cogs_round_trip(COGS_OP_LOCALTIME) == 0 && cogs_reply_op == COGS_REPLY_LOCALTIME &&
        cogs_localtime_payload(cogs_reply, cogs_reply_len, have_tz ? tz : 0, &u) == 0) {
        *out = u;
        return 1;
    }
    return 0;
}

/* The kernel's driver loader skips a driver named on /boot/cmdline as
 * `nodrv=cogs`. A boot that opted the driver out must not have timesync
 * poke the card either; an explicit --cogs-slot ignores this. */
static int cogs_nodrv(void)
{
    static const char word[] = "nodrv=cogs";
    char buf[128];
    int fd, n;
    const char *p;

    fd = open("/boot/cmdline", O_RDONLY);
    if (fd < 0)
        return 0;
    n = (int)read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    for (p = buf; *p;) {
        const char *w;
        unsigned i;
        while (*p && (unsigned char)*p <= ' ')
            ++p;
        w = p;
        while (*p && (unsigned char)*p > ' ')
            ++p;
        i = (unsigned)(p - w);
        if (i == sizeof word - 1 && memcmp(w, word, sizeof word - 1) == 0)
            return 1;
    }
    return 0;
}

/* Read the card's clock. The owner's bench keeps A2CoGS in slot 6, so that
 * is the default; --cogs-slot selects another slot. 1 = *out set, 0 = no
 * card, driver opted out, or no NTP clock yet. Probing only the one slot
 * keeps a CoGS elsewhere from being touched (and leaves the fixed-cycle
 * boot gates undisturbed). */
static int cogs_time_now(unsigned long *out)
{
    if (!cogs_slot) {
        if (cogs_nodrv())
            return 0;
        cogs_slot = 6;
    }
    cogs_clean = 0;
    if (!cogs_present())
        return 0;
    return cogs_get_time(out);
}

int main(int argc, char *argv[])
{
    const char *host = 0;
    unsigned port = 37;
    int want_sntp = 0, set = 0, use_cogs = 0, i;
    char spec[LAN_HOST_MAX + 16], out[40];
    unsigned char buf[48];

    for (i = 1; i < argc; ++i) {
        char *a = argv[i];
        if (strcmp(a, "--sntp-query") == 0)
            want_sntp = 1;
        else if (strcmp(a, "-s") == 0)
            set = 1;
        else if (strcmp(a, "--cogs") == 0)
            use_cogs = 1;
        else if (strcmp(a, "--cogs-slot") == 0 && i + 1 < argc) {
            long s = atol(argv[++i]);
            if (s < 1 || s > 7) {
                usage();
                return 2;
            }
            cogs_slot = (unsigned char)s;   /* --cogs-slot implies --cogs */
            use_cogs = 1;
        }
        else if (strcmp(a, "-p") == 0 && i + 1 < argc) {
            long given = atol(argv[++i]);       /* int is 16 bits (A2-992) */
            if (given < 1 || given > 65535L) {
                usage();
                return 2;
            }
            port = (unsigned)given;
        }
        else if (a[0] == '-' && a[1] != '\0') {
            usage();
            return 2;
        } else if (!host)
            host = a;
        else {
            usage();
            return 2;
        }
    }
    if (!host && (!use_cogs || want_sntp)) {
        usage();
        return 2;
    }

    if (want_sntp) {
        /* Build the RFC 5905 client request (no UDP transport yet: this is a
         * diagnostic so the packet builder has a call site on the guest). */
        int k;
        lan_sntp_build(buf, 0);            /* RFC 5905 allows a zero transmit ts */
        for (k = 0; k < 48; ++k)
            printf("%02X", buf[k]);
        printf("\n");
        return 0;
    }

    if (use_cogs) {
        unsigned long u;
        if (cogs_time_now(&u)) {
            if (lan_format_unix(u, 0, out, sizeof out) == 0)
                printf("%s\n", out);
            if (set && maux_settime(u) != 0) {
                fprintf(stderr, "timesync: cannot set the clock (%s)\n", strerror(errno));
                return 1;
            }
            return 0;
        }
        if (!host) {
            /* Absent card, or the card has no NTP time yet: a boot must
             * neither stall nor fail, so this is a clean no-op. */
            fprintf(stderr, "timesync: no A2CoGS clock available\n");
            return 0;
        }
        /* else fall through to the RFC 868 host. */
    }

    snprintf(spec, sizeof spec, "tcp://%s:%u", host, port);
    net_prefer_ksock(1);
    if (net_open(spec) < 0) {
        fprintf(stderr, "timesync: connect %s:%u failed (%u)\n", host, port, net_error());
        return 1;
    }
    {
        int got = 0;
        while (got < 4) {
            int r = net_read(buf + got, (unsigned)(4 - got));
            if (r < 0) {
                fprintf(stderr, "timesync: read failed (%u)\n", net_error());
                net_close();
                return 1;
            }
            if (r == 0)
                break;
            got += r;
        }
        net_close();
        if (got < 4) {
            fprintf(stderr, "timesync: short time reply (%d/4 bytes)\n", got);
            return 1;
        }
    }
    {
        unsigned long secs1900 = ((unsigned long)buf[0] << 24) |
                                 ((unsigned long)buf[1] << 16) |
                                 ((unsigned long)buf[2] << 8) |
                                 (unsigned long)buf[3];
        if (lan_format_unix(secs1900, 1, out, sizeof out) != 0) {
            fprintf(stderr, "timesync: time reply out of range\n");
            return 1;
        }
        printf("%s\n", out);
        if (set && maux_settime(secs1900 - RFC868_1970_1900) != 0) {
            fprintf(stderr, "timesync: cannot set the clock (%s)\n", strerror(errno));
            return 1;
        }
    }
    return 0;
}
