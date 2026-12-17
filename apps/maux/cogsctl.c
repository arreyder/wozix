/* Look at an A2CoGS card and talk to it: registers, PING, status, one raw
 * command, resync, Wi-Fi scan/join/save, and the card's hardware and network
 * introspection (A2-1360). The card is the one __init found (or --slot);
 * nothing is written to a card that does not first answer as a CoGS.
 *
 * The wire contract (opcodes, reply layouts) is docs/hardware/a2cogs/techref.md.
 * Everything that can be checked without a card -- request framing, reply
 * parsing, the RSSI meter and the no-echo passphrase reader -- lives in
 * cogsctl_core.h and is exercised by cogsctl_host_test.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>

#include "cogsctl_core.h"

static unsigned char slot;

/* Every access has a constant address in its instruction: a read of DATA pops the card's
 * FIFO, so it must be exactly one bus read, which an indexed or computed access need not be.
 * php/plp keep the flags the compiler may be holding. */
#define R(h) case 0x##h: __asm__ volatile("php\n\tlda $C0" #h "\n\tplp" : "=a"(v) :: "memory"); break;
#define W(h) case 0x##h: __asm__ volatile("sta $C0" #h :: "a"(v) : "memory"); break;
#define SLOTR(x) R(x##0) R(x##1) R(x##2) R(x##3) R(x##4) R(x##5) R(x##6) R(x##A)
#define SLOTW(x) W(x##0) W(x##4)

enum { DATA = 0, STATUS = 1, RXLO = 2, RXHI = 3, CONTROL = 4, ID = 5, VERSION = 6, SYNC = 10 };

static __attribute__((noinline)) unsigned char rd(unsigned char reg) {
    unsigned char v = 0;
    switch ((unsigned char)(0x80 + (slot << 4) + reg)) {
    SLOTR(9) SLOTR(A) SLOTR(B) SLOTR(C) SLOTR(D) SLOTR(E) SLOTR(F)
    }
    return v;
}
static __attribute__((noinline)) void wr(unsigned char reg, unsigned char v) {
    switch ((unsigned char)(0x80 + (slot << 4) + reg)) {
    SLOTW(9) SLOTW(A) SLOTW(B) SLOTW(C) SLOTW(D) SLOTW(E) SLOTW(F)
    }
}

/* The card is shared with anything an interrupt might run, so a round trip is masked. The
 * flags travel in a variable: nothing is left on the hardware stack between statements. */
static unsigned char irq_off(void) {
    unsigned char flags;
    __asm__ volatile("php\n\tpla\n\tsei" : "=a"(flags) :: "cc", "memory");
    return flags;
}
static void irq_restore(unsigned char flags) {
    __asm__ volatile("pha\n\tplp" :: "a"(flags) : "cc", "memory");
}

/* The presence test of the Technical Reference, repeated: reads only, never DATA. */
static int present(void) {
    unsigned char i, v = 0;
    for (i = 0; i < 4; i++) {
        unsigned char now;
        if (rd(ID) != 0xA2) return 0;
        now = rd(VERSION);
        if (i == 0) v = now;
        if (now != v || v == 0 || v == 0xFF || v == 0xA2 || rd(STATUS) == 0xFF) return 0;
    }
    return 1;
}

/* Wait budget in units of 256 STATUS polls. Immediate commands reply before the dispatcher
 * returns; the deferred ones (WIFI_SCAN, WIFI_JOIN) can take seconds and the card has no
 * protocol timeout, so the tool waits far longer for those. */
#define WAIT_FAST 2u
#define WAIT_DEFERRED 4000u
static unsigned wait_rounds = WAIT_FAST;

static int wait_status(unsigned char mask) {
    unsigned outer = wait_rounds;
    unsigned char n;
    do {
        n = 0;
        do {
            if (rd(STATUS) & mask) return 1;
        } while (--n);
    } while (--outer);
    return 0;
}

/* A whole WIFI_SCAN reply fits: count plus 64 records of rssi+auth+len+32. */
#define RXMAX COGS_SCAN_BUF
static unsigned char reply[RXMAX];
static unsigned reply_len;
static unsigned char reply_op, card_code, skipped;

/* One whole frame into reply[] (what does not fit is consumed); -1 if a byte is late. */
static int read_frame(void) {
    unsigned char h[3];
    unsigned i;
    for (i = 0; i < 3; i++) {
        if (!wait_status(0x80)) return -1;
        h[i] = rd(DATA);
    }
    reply_op = h[0];
    reply_len = h[1] | (unsigned)h[2] << 8;
    for (i = 0; i < reply_len; i++) {
        unsigned char b;
        if (!wait_status(0x80)) return -1;
        b = rd(DATA);
        if (i < RXMAX) reply[i] = b;
    }
    return 0;
}

/* CONTROL bit 3 (flush what we sent, reset the card's parser), then bit 2 (flush what it
 * queued for us); SYNC moves when the parser has re-armed (register maps before 4 have no
 * SYNC). The FIFOs may not be at a frame boundary: the kernel's mouse probe writes to slot
 * 5's +0, which on a CoGS is DATA. Call with interrupts masked. */
static int flush_card(void) {
    unsigned char was = rd(SYNC);
    unsigned n = 0;
    wr(CONTROL, 0x08);
    wr(CONTROL, 0x04);
    if (rd(VERSION) < 4) return 1;
    while (--n)
        if (rd(SYNC) != was) return 1;
    return 0;
}

enum { OK = 0, NOROOM, NOREPLY, REFUSED, NOSYNC };
static unsigned char clean;     /* flush_card done this run */

/* Send one command and wait for its reply opcode, with interrupts masked. The first time,
 * both FIFOs are flushed; after that anything already queued (an event, a reply nobody took)
 * is read away first, so it cannot pass for ours. */
static int round_trip(unsigned char op, const unsigned char *p, unsigned n) {
    unsigned char flags;
    unsigned i;
    int result = NOREPLY;
    flags = irq_off();
    skipped = 0;
    if (!clean) {
        if (!flush_card()) { result = NOSYNC; goto out; }
        clean = 1;
    }
    while ((rd(STATUS) & 0x80) && skipped < 200) {
        if (read_frame()) goto out;
        skipped++;
    }
    if (!wait_status(0x40)) { result = NOROOM; goto out; }
    wr(DATA, op);
    wr(DATA, n);
    wr(DATA, n >> 8);
    for (i = 0; i < n; i++) wr(DATA, p[i]);
    while (skipped < 250) {
        if (read_frame()) goto out;
        if (reply_op == (unsigned char)(op | 0x80)) { result = OK; goto out; }
        if (reply_op == 0x93 && reply_len >= 2 && reply[0] == 0xFF) {
            card_code = reply[1];
            result = REFUSED;
            goto out;
        }
        skipped++;
    }
out:
    irq_restore(flags);
    if (result != OK) clean = 0;    /* the next call resynchronizes */
    return result;
}

static int report(int r) {
    if (r == OK) return 0;
    if (r == REFUSED) fprintf(stderr, "cogsctl: the card refused the command, code %u\n", card_code);
    else if (r == NOSYNC) fputs("cogsctl: the card did not re-arm\n", stderr);
    else fputs(r == NOROOM ? "cogsctl: the card takes no bytes\n"
                           : "cogsctl: no reply (only commands answered at once can be used here)\n", stderr);
    return 1;
}

/* Run one command that takes no request payload and keep the reply in reply[]. */
static int simple(unsigned char op) {
    if (report(round_trip(op, reply, 0))) return 1;
    if (reply_len > RXMAX) {
        fputs("cogsctl: the reply was larger than the tool keeps\n", stderr);
        return 1;
    }
    return 0;
}

static void show_registers(void) {
    unsigned char id = rd(ID), ver = rd(VERSION), st = rd(STATUS), lo = rd(RXLO), hi = rd(RXHI),
                  linkq = rd(CONTROL);
    printf("slot %u id %02x version %02x status %02x%s%s%s%s rx %u linkq %u\n", slot, id, ver, st,
           st & 0x80 ? " RX" : "", st & 0x40 ? " TX" : "", st & 0x10 ? " LINK" : "",
           st & 0x08 ? " ERROR" : "", lo | (unsigned)hi << 8, linkq);
}

static int show_ping(void) {
    if (simple(COGS_OP_PING)) return 1;
    if (reply_len < 4) { fputs("cogsctl: short PING reply\n", stderr); return 1; }
    printf("firmware %u.%u protocol %u capabilities %02x\n", reply[0], reply[1], reply[2], reply[3]);
    return 0;
}

static unsigned le16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }

/* Print the 9/11/17-byte STATUS reply as one line (shared with watch). */
static void status_line(void) {
    static const char *const link[] = {"down", "joining", "up"};
    printf("link %s ip %u.%u.%u.%u rssi %d heap %u KB sockets %u",
           reply[0] < 3 ? link[reply[0]] : "?", reply[1], reply[2], reply[3], reply[4],
           (signed char)reply[5], le16(reply + 6), reply[8]);
    if (reply_len >= 11) {
        int t = (int)le16(reply + 9);
        printf(" temp %s%d.%d C", t < 0 ? "-" : "", abs(t) / 10, abs(t) % 10);
    }
    if (reply_len >= 17)
        printf(" supply %u mV uptime %lu s", le16(reply + 11),
               le16(reply + 13) | (unsigned long)le16(reply + 15) << 16);
}

static int show_status(void) {
    if (simple(COGS_OP_STATUS)) return 1;
    if (reply_len < 9) { fputs("cogsctl: short STATUS reply\n", stderr); return 1; }
    status_line();
    putchar('\n');
    return 0;
}

/* ---- Wi-Fi --------------------------------------------------------------- */

/* The passphrase is read a byte at a time with echo off, so it never reaches the console,
 * the shell's history or a log. The card's own request carries the key; the tool keeps it
 * only until the round trip is done, then wipes it. */
static int tty_next(void *ctx) {
    unsigned char c;
    int n;
    (void)ctx;
    n = read(0, &c, 1);
    return n == 1 ? c : -1;
}

static int read_secret(char *out, unsigned cap) {
    struct termios saved, quiet;
    int tty = isatty(0) && tcgetattr(0, &saved) == 0;
    int r;
    if (tty) {
        quiet = saved;
        quiet.c_lflag &= (tcflag_t)~ECHO;
        tcsetattr(0, TCSANOW, &quiet);
    }
    r = cogs_secret_read(out, cap, tty_next, NULL);
    if (tty) tcsetattr(0, TCSANOW, &saved);
    return r;
}

static void wipe(char *p, unsigned n) {
    while (n--) *p++ = 0;
}

static int cmd_scan(void) {
    static struct cogs_scan_net nets[COGS_SCAN_MAX];
    int n, i;
    wait_rounds = WAIT_DEFERRED;
    if (simple(COGS_OP_WIFI_SCAN)) { wait_rounds = WAIT_FAST; return 1; }
    wait_rounds = WAIT_FAST;
    n = cogs_scan_parse(reply, reply_len, nets, COGS_SCAN_MAX);
    if (n < 0) { fputs("cogsctl: malformed Wi-Fi scan reply\n", stderr); return 1; }
    if (n == 0) { puts("no networks found"); return 0; }
    for (i = 0; i < n; i++) {
        char m[COGS_METER_LEN];
        cogs_meter(cogs_rssi_bars(nets[i].rssi), m);
        printf("%4d dBm [%s] %-4s %s\n", nets[i].rssi, m,
               cogs_auth_name(nets[i].auth), nets[i].ssid);
    }
    return 0;
}

/* WIFI_JOIN ($03) and WIFI_SAVE ($04) take the same request: ssid, then psk. The passphrase
 * is prompted without echo. */
static int cmd_wifi_store(unsigned char op, const char *ssid) {
    unsigned char payload[2 + COGS_SSID_MAX + 1 + COGS_PSK_MAX];
    char psk[COGS_PSK_MAX + 2];
    int n, r;
    fputs("Passphrase (empty for an open network): ", stderr);
    fflush(stderr);
    if (read_secret(psk, sizeof psk) < 0) {
        fputs("\ncogsctl: no passphrase read\n", stderr);
        return 1;
    }
    fputc('\n', stderr);
    n = cogs_join_build(ssid, psk, payload, sizeof payload);
    wipe(psk, sizeof psk);
    if (n < 0) { fputs("cogsctl: ssid must be 1..32 and the key 0..63 bytes\n", stderr); return 2; }
    wait_rounds = WAIT_DEFERRED;
    r = round_trip(op, payload, (unsigned)n);
    wait_rounds = WAIT_FAST;
    if (report(r)) return 1;
    printf(op == COGS_OP_WIFI_JOIN ? "joining %s\n" : "saved %s\n", ssid);
    return 0;
}

/* ---- introspection ------------------------------------------------------- */

static int cmd_netinfo(void) {
    struct cogs_netinfo ni;
    if (simple(COGS_OP_NETINFO)) return 1;
    if (cogs_netinfo_parse(reply, reply_len, &ni)) {
        fputs("cogsctl: malformed NETINFO reply\n", stderr);
        return 1;
    }
    printf("link %s ip %u.%u.%u.%u mask %u.%u.%u.%u gw %u.%u.%u.%u\n",
           ni.link_state == 0 ? "down" : ni.link_state == 1 ? "joining" : "up",
           ni.ip[0], ni.ip[1], ni.ip[2], ni.ip[3],
           ni.mask[0], ni.mask[1], ni.mask[2], ni.mask[3],
           ni.gw[0], ni.gw[1], ni.gw[2], ni.gw[3]);
    printf("dns %u.%u.%u.%u / %u.%u.%u.%u mac %02x:%02x:%02x:%02x:%02x:%02x rssi %d dBm\n",
           ni.dns1[0], ni.dns1[1], ni.dns1[2], ni.dns1[3],
           ni.dns2[0], ni.dns2[1], ni.dns2[2], ni.dns2[3],
           ni.mac[0], ni.mac[1], ni.mac[2], ni.mac[3], ni.mac[4], ni.mac[5], ni.rssi);
    if (ni.ssid_len)
        printf("interface wi-fi ssid %s\n", ni.ssid);
    else
        printf("interface wired\n");
    if (ni.has_ll)
        printf("link-layer active %u mode %u%s gs-ip %u.%u.%u.%u\n",
               ni.ll_active, ni.ll_mode & 0x7F, ni.ll_mode & 0x80 ? " (poll)" : "",
               ni.gs_ip[0], ni.gs_ip[1], ni.gs_ip[2], ni.gs_ip[3]);
    return 0;
}

static int cmd_cardinfo(void) {
    struct cogs_cardinfo ci;
    unsigned i;
    if (simple(COGS_OP_CARD_INFO)) return 1;
    if (cogs_cardinfo_parse(reply, reply_len, &ci)) {
        fputs("cogsctl: malformed CARD_INFO reply\n", stderr);
        return 1;
    }
    fputs("serial", stdout);
    for (i = 0; i < sizeof ci.serial; i++) printf(" %02x", ci.serial[i]);
    printf("\nreset reason %u clock %lu Hz\n", ci.reset_reason, ci.clock_hz);
    return 0;
}

static int cmd_tlsinfo(void) {
    struct cogs_tlsinfo t;
    if (simple(COGS_OP_TLS_INFO)) return 1;
    if (cogs_tlsinfo_parse(reply, reply_len, &t)) {
        fputs("cogsctl: malformed TLS_INFO reply\n", stderr);
        return 1;
    }
    if (!t.valid) { puts("no TLS session since power-on"); return 0; }
    printf("verified %u version %s cipher %s cn %s\n", t.verified, t.version, t.cipher, t.cn);
    return 0;
}

/* Parse a decimal count for rand/watch. Returns 0, or -1 on a non-number. */
static int parse_uint(const char *s, unsigned *out) {
    unsigned long v = 0;
    if (!s || !*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (unsigned long)(*s - '0');
        if (v > 65535UL) return -1;
    }
    *out = (unsigned)v;
    return 0;
}

static int cmd_time(void) {
    char buf[24];
    unsigned long utc = 0;
    struct cogs_localtime lt;
    int have_utc = 0, have_lt = 0;

    if (!simple(COGS_OP_TIME) && !cogs_time_parse(reply, reply_len, &utc))
        have_utc = 1;
    if (!simple(COGS_OP_LOCALTIME) && !cogs_localtime_parse(reply, reply_len, &lt))
        have_lt = 1;
    if (!have_utc && !have_lt) { fputs("cogsctl: no time from the card\n", stderr); return 1; }
    if (have_utc) {
        if (utc == 0) puts("utc   not synchronized (NTP pending)");
        else if (cogs_format_time(utc, 0, buf, sizeof buf) == 0) printf("utc   %s UTC\n", buf);
    }
    if (have_lt) {
        if (!lt.valid) puts("local no wall clock yet");
        else if (cogs_format_time(lt.secs1904, 1, buf, sizeof buf) == 0)
            printf("local %s local\n", buf);
    }
    return 0;
}

static int cmd_rand(const char *arg) {
    unsigned char payload[1];
    unsigned n = 16, v, i;
    if (arg) {
        if (parse_uint(arg, &v) || v < 1 || v > 255) {
            fputs("cogsctl: rand takes a count 1..255\n", stderr);
            return 2;
        }
        n = v;
    }
    payload[0] = (unsigned char)n;
    if (report(round_trip(COGS_OP_RANDOM, payload, 1))) return 1;
    if (reply_len < n) { fputs("cogsctl: short RANDOM reply\n", stderr); return 1; }
    for (i = 0; i < n; i++)
        printf("%02x%c", reply[i], (i & 15) == 15 || i + 1 == n ? '\n' : ' ');
    return 0;
}

static int cmd_sha256(int argc, char **argv) {
    static unsigned char data[COGS_HASH_MAX];
    static unsigned char payload[3 + COGS_HASH_MAX];
    unsigned n = 0;
    int i, len;
    if (argc > 0) {
        for (i = 0; i < argc; i++) {
            unsigned l = (unsigned)strlen(argv[i]);
            if (i && n < COGS_HASH_MAX) data[n++] = ' ';
            if (n + l > COGS_HASH_MAX) { fputs("cogsctl: sha256 takes at most 2045 bytes\n", stderr); return 2; }
            memcpy(data + n, argv[i], l);
            n += l;
        }
    } else {
        int c;
        while (n < COGS_HASH_MAX && (c = tty_next(NULL)) >= 0 && c != '\n' && c != '\r')
            data[n++] = (unsigned char)c;
        if (n == 0) { fputs("cogsctl: no input\n", stderr); return 1; }
    }
    len = cogs_hash_build(data, n, payload, sizeof payload);
    if (len < 0) { fputs("cogsctl: sha256 takes at most 2045 bytes\n", stderr); return 2; }
    if (report(round_trip(COGS_OP_HASH, payload, (unsigned)len))) return 1;
    if (reply_len < 32) { fputs("cogsctl: short HASH reply\n", stderr); return 1; }
    for (i = 0; i < 32; i++) printf("%02x", reply[i]);
    putchar('\n');
    return 0;
}

static int cmd_watch(const char *arg) {
    unsigned long usec = 1000000UL;
    unsigned v;
    if (arg) {
        if (parse_uint(arg, &v) || v < 1 || v > 3600) {
            fputs("cogsctl: watch takes 1..3600 seconds\n", stderr);
            return 2;
        }
        usec = (unsigned long)v * 1000000UL;
    }
    for (;;) {
        if (simple(COGS_OP_STATUS)) return 1;
        if (reply_len < 9) { fputs("cogsctl: short STATUS reply\n", stderr); return 1; }
        fputs("\033[2J\033[H", stdout);
        printf("cogsctl watch  slot %u\n", slot);
        status_line();
        putchar('\n');
        fflush(stdout);
        usleep(usec);
    }
}

/* ---- raw command and resync --------------------------------------------- */

static int hexbyte(const char *s) {
    int v = 0, i;
    for (i = 0; s[i]; i++) {
        char c = s[i];
        if (i > 1) return -1;
        if (c >= '0' && c <= '9') v = v * 16 + c - '0';
        else if (c >= 'a' && c <= 'f') v = v * 16 + c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = v * 16 + c - 'A' + 10;
        else return -1;
    }
    return i ? v : -1;
}

static int raw_command(int argc, char **argv) {
    static unsigned char payload[64];
    int op = hexbyte(argv[0]), i, v;
    unsigned char n = 0;
    unsigned k;
    for (i = 1; i < argc && n < sizeof payload; i++) {
        if ((v = hexbyte(argv[i])) < 0) break;
        payload[n++] = (unsigned char)v;
    }
    if (op < 0 || op > 0x7F || i != argc) {
        fputs("cogsctl: cmd takes an opcode $00-$7F and up to 64 bytes, all in hex\n", stderr);
        return 2;
    }
    if (report(round_trip((unsigned char)op, payload, n))) return 1;
    printf("reply %02x, %u bytes, %u frames skipped\n", reply_op, reply_len, skipped);
    for (k = 0; k < reply_len && k < RXMAX; k++)
        printf("%02x%c", reply[k], (k & 15) == 15 || k + 1 == reply_len || k + 1 == RXMAX ? '\n' : ' ');
    return 0;
}

static int resync(void) {
    unsigned char flags;
    int ok;
    flags = irq_off();
    ok = flush_card();
    irq_restore(flags);
    if (!ok) { fputs("cogsctl: the card did not re-arm\n", stderr); return 1; }
    puts("resynchronized");
    return 0;
}

/* __init records the slot it found in dmesg; the resident driver has no userland entry. */
static unsigned char detected_slot(void) {
    static const char tag[] = "Driver cogs: CoGS slot ";
    unsigned char buf[96];
    unsigned matched = 0, i;
    int fd = open("/var/log/dmesg", O_RDONLY), n;
    if (fd < 0) return 0;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        for (i = 0; i < (unsigned)n; i++) {
            unsigned char c = buf[i] & 127;
            if (matched == sizeof tag - 1) {
                close(fd);
                return c >= '1' && c <= '7' ? c - '0' : 0;
            }
            matched = c == (unsigned char)tag[matched] ? matched + 1 : c == (unsigned char)tag[0];
        }
    }
    close(fd);
    return 0;
}

static int usage(void) {
    /* A2-1366: keep the usage text at its A2-1360 line count -- the direct
       gate's 24-line scrollback (check-cogs-boot.py) is what holds the
       `--slot 9` error; the bare form is documented in drv/cogs-abi.md. */
    fputs("usage: cogsctl [--slot 1..7] VERB [args]\n"
          "  regs | ping | status | resync | cmd OP [BYTE...]\n"
          "  wifi scan | wifi join SSID | wifi save SSID\n"
          "  netinfo | cardinfo | tlsinfo | time | rand [N] | sha256 [TEXT...] | watch [SECS]\n",
          stderr);
    return 2;
}

/* Verbs that change the card's state ask for root, as raw commands do. */
static int needs_root(const char *v, const char *sub) {
    if (!strcmp(v, "cmd") || !strcmp(v, "resync")) return 1;
    if (!strcmp(v, "wifi") && sub && (!strcmp(sub, "join") || !strcmp(sub, "save"))) return 1;
    return 0;
}

int main(int argc, char **argv) {
    const char *what, *sub = NULL;
    if (argc >= 3 && !strcmp(argv[1], "--slot")) {
        if (strlen(argv[2]) != 1 || argv[2][0] < '1' || argv[2][0] > '7') {
            fputs("cogsctl: slot must be 1..7\n", stderr);
            return 2;
        }
        slot = (unsigned char)(argv[2][0] - '0');
        argv += 2;
        argc -= 2;
    }
    what = argc > 1 ? argv[1] : "";
    sub = argc > 2 ? argv[2] : NULL;
    /* A2-1366: a bare `cogsctl` keeps its A2-1351 summary (registers, ping,
       status) that check-cogs-boot.py and the bench rely on; only an unknown
       verb is a usage error. */
    if (!strcmp(what, "wifi")) {
        if (!sub || (strcmp(sub, "scan") && strcmp(sub, "join") && strcmp(sub, "save"))) return usage();
        if (strcmp(sub, "scan") ? argc != 4 : argc != 3) return usage();
    } else if (!strcmp(what, "cmd")) {
        if (argc < 3) return usage();
    } else if (!strcmp(what, "netinfo") || !strcmp(what, "cardinfo") || !strcmp(what, "tlsinfo") ||
               !strcmp(what, "time")) {
        if (argc != 2) return usage();
    } else if (!strcmp(what, "rand") || !strcmp(what, "watch")) {
        if (argc > 3) return usage();
    } else if (!strcmp(what, "sha256")) {
        /* any number of text arguments, or none */
    } else if (!strcmp(what, "regs") || !strcmp(what, "ping") || !strcmp(what, "status") ||
               !strcmp(what, "resync")) {
        if (argc != 2) return usage();
    } else if (*what) {
        return usage();
    }
    if (needs_root(what, sub) && geteuid() != 0) {
        fputs("cogsctl: root required\n", stderr);
        return 1;
    }
    if (!slot) slot = detected_slot();
    if (!slot || !present()) {
        fputs("cogsctl: no CoGS found\n", stderr);
        return 1;
    }
    if (!strcmp(what, "regs")) { show_registers(); return 0; }
    if (!strcmp(what, "ping")) return show_ping();
    if (!strcmp(what, "status")) return show_status();
    if (!strcmp(what, "resync")) return resync();
    if (!strcmp(what, "cmd")) return raw_command(argc - 2, argv + 2);
    if (!strcmp(what, "wifi")) {
        if (!strcmp(sub, "scan")) return cmd_scan();
        return cmd_wifi_store(!strcmp(sub, "join") ? COGS_OP_WIFI_JOIN : COGS_OP_WIFI_SAVE, argv[3]);
    }
    if (!strcmp(what, "netinfo")) return cmd_netinfo();
    if (!strcmp(what, "cardinfo")) return cmd_cardinfo();
    if (!strcmp(what, "tlsinfo")) return cmd_tlsinfo();
    if (!strcmp(what, "time")) return cmd_time();
    if (!strcmp(what, "rand")) return cmd_rand(argc > 2 ? argv[2] : NULL);
    if (!strcmp(what, "sha256")) return cmd_sha256(argc - 2, argv + 2);
    if (!strcmp(what, "watch")) return cmd_watch(argc > 2 ? argv[2] : NULL);
    show_registers();
    if (show_ping()) return 1;
    return show_status();
}
