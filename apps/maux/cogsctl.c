/* Look at an A2CoGS card and talk to it: registers, PING, status, one command, resync.
 * The card is the one __init found (or --slot); nothing is written to a card that does not
 * first answer as a CoGS. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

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

/* About a second of polling: long enough for any reply the card queues at once. */
static int wait_status(unsigned char mask) {
    unsigned char outer = 2;
    unsigned n = 0;
    do {
        do {
            if (rd(STATUS) & mask) return 1;
        } while (--n);
    } while (--outer);
    return 0;
}

#define RXMAX 256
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
static int round_trip(unsigned char op, const unsigned char *p, unsigned char n) {
    unsigned char flags, i;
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
    wr(DATA, 0);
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

static void show_registers(void) {
    unsigned char id = rd(ID), ver = rd(VERSION), st = rd(STATUS), lo = rd(RXLO), hi = rd(RXHI),
                  linkq = rd(CONTROL);
    printf("slot %u id %02x version %02x status %02x%s%s%s%s rx %u linkq %u\n", slot, id, ver, st,
           st & 0x80 ? " RX" : "", st & 0x40 ? " TX" : "", st & 0x10 ? " LINK" : "",
           st & 0x08 ? " ERROR" : "", lo | (unsigned)hi << 8, linkq);
}

static int show_ping(void) {
    if (report(round_trip(0x00, reply, 0))) return 1;
    if (reply_len < 4) { fputs("cogsctl: short PING reply\n", stderr); return 1; }
    printf("firmware %u.%u protocol %u capabilities %02x\n", reply[0], reply[1], reply[2], reply[3]);
    return 0;
}

static unsigned le16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }

static int show_status(void) {
    static const char *const link[] = {"down", "joining", "up"};
    if (report(round_trip(0x01, reply, 0))) return 1;
    if (reply_len < 9) { fputs("cogsctl: short STATUS reply\n", stderr); return 1; }
    printf("link %s ip %u.%u.%u.%u rssi %d heap %u KB sockets %u\n",
           reply[0] < 3 ? link[reply[0]] : "?", reply[1], reply[2], reply[3], reply[4],
           (signed char)reply[5], le16(reply + 6), reply[8]);
    if (reply_len >= 11) {
        int t = (int)le16(reply + 9);
        printf("temperature %s%d.%d C\n", t < 0 ? "-" : "", abs(t) / 10, abs(t) % 10);
    }
    if (reply_len >= 17)
        printf("supply %u mV uptime %lu s\n", le16(reply + 11),
               le16(reply + 13) | (unsigned long)le16(reply + 15) << 16);
    return 0;
}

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
    fputs("usage: cogsctl [--slot 1..7] [regs | ping | status | resync | cmd OP [BYTE...]]\n", stderr);
    return 2;
}

int main(int argc, char **argv) {
    const char *what;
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
    if (argc > 2 ? strcmp(what, "cmd") != 0
                 : argc == 2 && strcmp(what, "regs") && strcmp(what, "ping") &&
                       strcmp(what, "status") && strcmp(what, "resync"))
        return usage();
    if ((!strcmp(what, "cmd") || !strcmp(what, "resync")) && geteuid() != 0) {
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
    show_registers();
    if (show_ping()) return 1;
    return show_status();
}
