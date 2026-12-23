/* netd -- userland IP-over-Serial daemon (A2-663).
 *
 *   netd [-b 9600|19200] [-d <dev>] [-n <rounds>] [-t]
 *
 * Runs in one RamWorks bank over /dev/ttya0 (or any byte device/FIFO via -d),
 * linking the A2-661 cores (slip_crc + vjhc + ipv4_core) and reading/writing
 * its state as text under /var/run so ifconfig/route/nslookup/a2dump work with
 * 0 new syscalls (see os/maux/netd/netd_ipc.h). It answers ICMP Echo and UDP
 * port 7, delivers anything else, and sends what it finds in /var/run/netd.req
 * (consuming the file). With -t it appends "RX/TX <hex>" lines to
 * /var/run/netd.tap, bounded to the last NETD_TAP_KEEP lines.
 *
 * -n <rounds> stops after that many read timeouts/rounds, which is what the
 * host loopback test uses; without it the daemon runs until it is killed.
 * There is deliberately no self-detach flag: a `-b` that forked and returned
 * in the parent made msh report "oom" before the smoke ran a single tool
 * (A2-684 run 3), so the daemon is started by the shell instead.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../os/maux/netd/slip_crc.h"
#include "../../os/maux/netd/vjhc.h"
#include "../../os/maux/netd/ipv4_core.h"
#include "../../os/maux/netd/netd_ipc.h"

#define NETD_FRAME_MAX 600
#define NETD_TAP_KEEP  64
#define NETD_RX_CAP    5120

/* A2-922: ONE text scratch for everything that formats or reads a line, and
 * nothing else of this size: the soft stack. The linker script gives a program
 * everything between __bss_end and $BF00 for its soft stack (the heap start is
 * the guard), and netd's image left 636 bytes of it while main()'s frame alone
 * was 1,415 (a 512-byte text[] and every function LTO folded into main): the
 * frame ran down over .bss, _errno, the environment table and the .data save
 * area. A cold start survived by luck (the stat text landed on dead bytes). A
 * warm respawn -- the kernel's lazyfree restarts a program in its old bank --
 * restores .data from that save area, so netd_state_dir()'s cached directory
 * index and the tap fd came back as ASCII ("re", "ss"): every state file open
 * failed with no message, and `netd -t -n 1` followed by `service netd start`
 * left a daemon that polled and never wrote (A2-917's SLIP failure).
 *
 * Who uses it, and why no two live at once: main() reads netd.conf into it at
 * start and formats netd.stat from it at the bottom of each round; publish_conf
 * runs once at start; send_request reads netd.req and is done with the text by
 * the time it has built its packet; tap_write formats its line, writes it and
 * returns. None calls another while its own text is live (the round's order is
 * the for-loop of service()/tap_write, send_request, stat). */
static char scratch[2048];
#define NETD_TEXT_CAP 512
_Static_assert(NETD_TAP_MAXLEN <= sizeof scratch, "tap line fits the scratch");

static slip_rx rx;
static vjhc_comp comp;
static vjhc_decomp decomp;
static ip4_core ip;
static netd_stat nstat;
static netd_conf conf;
static unsigned char fbuf[NETD_FRAME_MAX];
static unsigned char input[NETD_RX_CAP];
/* A2-1029: RX ring cursors (a2zp-advisor: 20/24 refs, address never
 * taken); clang-only so the host loopback test build is unchanged. */
#if defined(__clang__)
#define NETD_ZP __attribute__((section(".zp.bss")))
#else
#define NETD_ZP
#endif
static NETD_ZP unsigned rx_first, rx_end;
static unsigned long tap_lines;
static NETD_ZP unsigned dbg_loops, dbg_polls, dbg_ready, dbg_ptimo, dbg_perr;  /* A2-1073 */
static unsigned dbg_reads, dbg_reqs, dbg_bad, dbg_sent;
static int dbg_fd = -1, dbg_errno;
static NETD_ZP unsigned dbg_rbytes;      /* total RX bytes the framer saw (A2-1073: 8 refs) */
static int dbg_rlast, dbg_rmax;          /* last and largest read() */
static unsigned char dbg_rhex[16];       /* the first bytes, for comparison */
static int dbg_rhex_n;


/* The play volume has no /var/run, so a fresh card would silently lose every
 * state/tap/req write (A2-680: a2dump found no netd.tap and nslookup never
 * saw its reply). Create it once at startup; both calls are idempotent, and
 * an existing directory reports MLI_DUPLICATE, which is ignored. */
static void ensure_run_dir(void)
{
    /* The directory itself is staged on the card's writable Minix volume;
     * this only resolves (and caches) which candidate the VFS can create a
     * file in. mkdir() must not be used for this: it is a ProDOS MLI call,
     * so it succeeds on the read-only ProDOS play volume and hides the
     * difference that kept every state write failing silently (A2-684). */
    (void)netd_state_dir();
}

/* SYS_NET op 0 (INIT): program the 6551 CONTROL register for 8N1 and
 * enable the kernel's serial receive path. This is the exact call the gateway
 * client makes in sdk/maux/common/net.c's init_line(); netd opened
 * /dev/ttya0 without it, so the ACIA stayed at its power-up divisor 0000 --
 * 115200 in MAME -- while the host side keeps its own rate, and a burst SLIP
 * frame lost bytes (A2-680: a2slipd counted frames=5 crc=3 dropped=5). Only
 * the SSC gets this; a -d FIFO/pipe loopback never touches the ACIA. */
#define SYS_NET           28
#define NET_OP_INIT       0
#define NET_OP_AVAIL      1
#define NET_BAUD_9600_8N1 0x1E
#define NET_BAUD_19200_8N1 0x1F
#define NETD_DRAIN_PASSES 16
/* TX holds RTS low (COMMAND $09 also enables the transmitter), so the
 * peer sends at line rate for the whole write and every byte lands in
 * the 255-byte kernel ring. Drain between chunks bounds growth to one
 * chunk plus the depth at write start; 128 once reached 255 and dropped
 * bytes mid-frame on some card layouts (A2-3441). */
#define NETD_TX_CHUNK      32
/* A queued ring above the kernel's 48-byte receive-window watermark
 * keeps the tick from opening another RX window between TX chunks.
 * Drain at half capacity: frequent small reads admit extra input until
 * the userland staging buffer fills, leaving no room to drain the ring
 * (A2-3459, 19200 baud). Leave room for a full TX chunk and in-flight RX. */
#define NETD_TX_DRAIN_AT   128
#define NETD_SERVICE_INTERVAL 16
static int net_serial_init(unsigned char baud_ctl)
{
    unsigned char parm[6] = {0};
    unsigned r;
    parm[0] = NET_OP_INIT;
    parm[1] = baud_ctl;
    /* A2-960: RTS high except while the kernel is reading the line. With the SSC's IRQ
     * jumper off nothing else takes a byte while this program runs. */
    parm[2] = 16;               /* the release threshold, exclusive-or 16: none */
    r = maux_syscall_a(SYS_NET, parm);
    return (r & 0x100) ? -1 : (int)r;
}

/* Query only bytes already in the SSC ring. Unlike poll, this never
 * opens a new receive window while a backlog is waiting to be framed. */
static int serial_pending(void)
{
    unsigned char parm[6] = {NET_OP_AVAIL};
    unsigned result = maux_syscall_a(SYS_NET, parm);
    return (result & 0x100) ? -1 : (int)result;
}

static int receive(int fd, unsigned cap)
{
    unsigned room;
    int i, n;

    if (rx_end == sizeof input) {
        if (!rx_first)
            return 0;
        rx_end -= rx_first;
        memmove(input, input + rx_first, rx_end);
        rx_first = 0;
    }
    room = sizeof input - rx_end;
    n = read(fd, input + rx_end, room < cap ? room : cap);
    if (n <= 0)
        return 0;
    dbg_reads++;
    dbg_rbytes += (unsigned)n;
    dbg_rlast = n;
    if (n > dbg_rmax)
        dbg_rmax = n;
    for (i = 0; i < n && dbg_rhex_n < (int)sizeof dbg_rhex; i++)
        dbg_rhex[dbg_rhex_n++] = input[rx_end + i];
    rx_end += (unsigned)n;
    return 1;
}

/* A long SSC write can itself receive a whole ring of data. Give the
 * receiver a chance between writes without opening fresh receive windows. */
static int transmit(int fd, int len, int serial)
{
    int sent = 0;

    if (!serial)
        return write(fd, fbuf, (unsigned)len) == len;
    while (sent < len) {
        int n = len - sent;

        if (serial_pending() >= NETD_TX_DRAIN_AT)
            (void)receive(fd, sizeof input);
        if (n > NETD_TX_CHUNK)
            n = NETD_TX_CHUNK;
        if (write(fd, fbuf + sent, (unsigned)n) != n)
            return 0;
        sent += n;
    }
    return 1;
}

static int read_file(const char *path, char *buf, int cap)
{
    int fd = open(path, O_RDONLY), n = 0;
    if (fd < 0)
        return -1;
    n = read(fd, buf, (unsigned)cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

static void write_file(const char *path, const char *buf, int len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    (void)write(fd, buf, (unsigned)len);
    close(fd);
}

/* State files live on /mnt/MINIX, and the kernel's seek family has no
 * OFT_VFS arm: PRC_SETMARK (src/kernel/procfile3.s:642) handles OFT_BLK and
 * otherwise delegates to the ProDOS MLI path with the caller's fd, so
 * lseek()/O_APPEND on a VFS fd goes out with a VFS refnum. A2-690's two
 * builds both added a seek here and both killed the daemon. NOTHING in this
 * file may seek on a state file until the kernel routes SET_MARK.
 *
 * The stat is therefore opened without O_TRUNC and written from offset 0
 * (which is where a fresh open starts) with a fixed-size, space-padded
 * record, so the file is never short and never ahead of the record. */
static char stat_prev[256];
static int stat_prev_len;

static void stat_write(const char *text, int len)
{
    char buf[256];
    int fd;

    if (len <= 0 || len > (int)sizeof buf)
        return;
    memcpy(buf, text, (size_t)len);
    memset(buf + len, ' ', sizeof buf - (size_t)len);
    if (len == stat_prev_len && memcmp(buf, stat_prev, sizeof buf) == 0)
        return;
    memcpy(stat_prev, buf, sizeof buf);
    stat_prev_len = len;
    fd = open(NETD_STAT_PATH, O_WRONLY | O_CREAT, 0644);
    if (fd < 0)
        return;
    (void)write(fd, buf, sizeof buf);
    close(fd);
}

/* Write netd.dbg when something happened, not once a round: it is an open, a write and a
 * close (A2-960). The round counters alone do not count; FORCE writes them anyway: at the
 * start and the end, and on rounds 1, 2, 4, 8 ... so that an idle daemon is seen to loop. */
static void write_dbg(int force)
{
    static unsigned seen;
    char text[192];
    char hex[40];
    int n, i;
    /* each of these only grows, so their sum changes when one of them does */
    unsigned now = dbg_ready + dbg_perr + dbg_reads + dbg_reqs + dbg_bad + dbg_sent + dbg_rbytes;
    if (!force && now == seen)
        return;
    seen = now;
    for (i = 0; i < dbg_rhex_n; i++)
        snprintf(hex + i * 2, 3, "%02x", dbg_rhex[i]);
    if (dbg_rhex_n == 0)
        hex[0] = 0;
    n = snprintf(text, sizeof text,
                 "l%u p%u r%u t%u e%u d%u q%u b%u s%u f%d x%d R%u L%d M%d h%s\n",
                 dbg_loops, dbg_polls, dbg_ready, dbg_ptimo, dbg_perr,
                 dbg_reads, dbg_reqs, dbg_bad, dbg_sent, dbg_fd, dbg_errno,
                 dbg_rbytes, dbg_rlast, dbg_rmax, hex);
    if (n > 0)
        write_file(netd_state_path("netd.dbg"), text, n);
}

/* Publish the default configuration where the tools look for it. ping,
 * nslookup, a2dump and linkmon decide whether netd is present by reading
 * /var/run/netd.conf (netd_ipc.h), and on the play volume nothing else ever
 * creates it. Without this probe every tool silently took the gateway path --
 * net.c's client framing -- and the SLIP peer dropped the frame, so ping and
 * nslookup never became netd requests at all (A2-683). An operator's file
 * always wins. */
static void publish_conf(void)
{
    char *const text = scratch;
    int n;
    if (read_file(NETD_CONF_PATH, text, NETD_TEXT_CAP) > 0)
        return;
    n = netd_conf_format(&conf, text, NETD_TEXT_CAP);
    if (n > 0)
        write_file(NETD_CONF_PATH, text, n);
}

/* The tap is one line per datagram. It is appended with O_APPEND (no read
 * buffer) and re-created once it passes NETD_TAP_KEEP lines' worth of bytes,
 * so the file stays bounded without loading it into RAM. */
static unsigned long tap_bytes;
static int tap_fd = -1;

static void tap_write(int tx, const unsigned char *pkt, int len)
{
    char *const line = scratch;
    int n, fd;

    if (!tap_lines)
        return;
    n = netd_tap_line(tx, pkt, len, line, NETD_TAP_MAXLEN);
    if (n <= 0)
        return;
    /* No O_APPEND and no lseek (see stat_write's comment): the record stream
     * is one open fd written sequentially, and the bounded wrap is a truncate
     * plus a fresh fd at offset 0. */
    if (tap_bytes + (unsigned long)n > (unsigned long)NETD_TAP_MAXLEN * (unsigned long)NETD_TAP_KEEP) {
        if (tap_fd >= 0) {
            close(tap_fd);
            tap_fd = -1;
        }
        tap_fd = open(NETD_TAP_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        tap_bytes = 0;
    }
    if (tap_fd < 0)
        tap_fd = open(NETD_TAP_PATH, O_WRONLY | O_CREAT, 0644);
    if (tap_fd < 0)
        return;
    if (write(tap_fd, line, (unsigned)n) != n)
        return;
    tap_bytes += (unsigned long)n;
    tap_bytes += (unsigned long)n;
}

/* The daemon services RX and queued requests serially. */
static unsigned char pkt[NETD_FRAME_MAX];

static void service(int tx_dev, unsigned char type, const unsigned char *body, int blen, int serial)
{
    int reply;

    if (type == SLIP_T_CREDIT)
        return;
    if (type == SLIP_T_IPV4 || type == SLIP_T_COMPRESSED_TCP ||
        type == SLIP_T_UNCOMPRESSED_TCP) {
        static unsigned char obody[NETD_FRAME_MAX];
        const unsigned char *packet = body;
        int plen = blen;
        nstat.rx_packets++;
        nstat.rx_bytes += (unsigned long)blen;
        /* The framer keeps body intact until the next slip_rx_byte().
         * transmit() can refill input, but does not feed the framer. */
        if (type != SLIP_T_IPV4) {
            int rc;
            if (type == SLIP_T_UNCOMPRESSED_TCP)
                nstat.vj_uncompressed++;
            else
                nstat.vj_compressed++;
            rc = vjhc_decompress(&decomp, type, body, blen, pkt, sizeof pkt);
            if (rc == VJHC_ERR_TOSS || rc == VJHC_ERR_BAD) {
                nstat.crc_errors++;
                return;
            }
            if (rc < 0)
                return;
            packet = pkt;
            plen = rc;
        }
        tap_write(0, packet, plen);
        reply = ip4_handle(&ip, packet, plen, obody, sizeof obody);
        if (reply > 0) {
            int olen = 0;
            olen = slip_encode(SLIP_T_IPV4, obody, reply, fbuf, sizeof fbuf);
            if (olen > 0 && transmit(tx_dev, olen, serial)) {
                nstat.tx_packets++;
                nstat.tx_bytes += (unsigned long)olen;
                tap_write(1, obody, reply);
            }
        }
    }
}

static int send_request(int dev, int serial)
{
    char *const text = scratch;
    int n = read_file(NETD_REQ_PATH, text, (int)sizeof scratch);
    netd_req r;
    int plen;

    if (n <= 0)
        return 0;
    if (!netd_req_parse_inplace(text, n, &r)) {
        dbg_bad++;
        write_file(NETD_REQ_PATH, "", 0);
        return 0;
    }
    write_file(NETD_REQ_PATH, "", 0);
    dbg_reqs++;
    if (r.kind == NETD_REQ_PING)
        plen = icmp_echo_request(&ip, r.dst, (unsigned short)r.id, (unsigned short)r.seq, 0, 0, pkt, sizeof pkt);
    else
        plen = ip4_send_udp(&ip, r.dst, (unsigned short)r.sport, (unsigned short)r.dport, r.payload, r.plen, pkt, sizeof pkt);
    if (plen > 0) {
        int olen = slip_encode(SLIP_T_IPV4, pkt, plen, fbuf, sizeof fbuf);
        if (olen > 0 && transmit(dev, olen, serial)) {
            dbg_sent++;
            nstat.tx_packets++;
            nstat.tx_bytes += (unsigned long)olen;
            tap_write(1, pkt, plen);
        }
    }
    return 1;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: netd [-b 9600|19200] [-d <dev>] [-n <rounds>] [-t]\n");
        return 0;
    }
    const char *dev = "/dev/ttya0";
    int serial;
    unsigned char baud_ctl = NET_BAUD_9600_8N1;
    int fd, i, rounds = -1, round = 0, tap = 0;
    char *const text = scratch;
    int n;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-b") == 0 && i + 1 < argc &&
            (strcmp(argv[i + 1], "9600") == 0 || strcmp(argv[i + 1], "19200") == 0))
            baud_ctl = argv[++i][0] == '9' ? NET_BAUD_9600_8N1 : NET_BAUD_19200_8N1;
        else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc)
            dev = argv[++i];
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            rounds = atoi(argv[++i]);
        else if (strcmp(argv[i], "-t") == 0)
            tap = 1;
        else {
            fprintf(stderr, "usage: netd [-b 9600|19200] [-d <dev>] [-n <rounds>] [-t]\n");
            return 2;
        }
    }

    netd_conf_default(&conf);
    ensure_run_dir();
    if ((n = read_file(NETD_CONF_PATH, text, NETD_TEXT_CAP)) > 0)
        (void)netd_conf_parse(text, n, &conf);
    publish_conf();
    netd_stat_zero(&nstat);
    ip4_init(&ip, conf.ip, conf.mask, conf.gw, (unsigned short)conf.mtu);
    vjhc_comp_init(&comp);
    vjhc_decomp_init(&decomp);
    slip_rx_init(&rx);
    tap_lines = (unsigned long)tap;

    serial = strcmp(dev, "/dev/ttya0") == 0;
    if (serial && net_serial_init(baud_ctl) < 0) {
        fprintf(stderr, "netd: cannot initialize %s\n", dev);
        return 1;
    }

    fd = open(dev, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "netd: cannot open %s: %s\n", dev, strerror(errno));
        return 1;
    }
    dbg_fd = fd;
    write_dbg(1);

    for (;;) {
        struct maux_tickinfo tick;
        int readymask = -1;
        int pass, progress, frame = 0;

        /* A blocking read would starve queued TX requests. Use a short
         * poll deadline when idle and check only queued bytes in a burst. */
        dbg_loops++;
        if (netd_fd_pollable(fd)) {
            dbg_polls++;
            if (serial && rx_first != rx_end)
                readymask = serial_pending();
            else if (maux_tick(&tick) == 0)
                readymask = maux_poll((unsigned char)(1u << fd), tick.ticks + 6);
            if (readymask > 0)
                dbg_ready++;
            else if (readymask == 0)
                dbg_ptimo++;
            else {
                dbg_perr++;
                dbg_errno = errno;
            }
        }
        /* Drain queued ring bytes before framing. With bytes already
         * staged, do not open a fresh SSC receive window just to prefetch. */
        for (pass = 0; readymask > 0 && pass < NETD_DRAIN_PASSES; pass++) {
            if (!receive(fd, serial ? sizeof input : NETD_FRAME_MAX) || !serial)
                break;
            readymask = serial_pending();
        }

        /* Sending a reply can admit more wire bytes. Drain again between
         * replies and bound how long a sustained burst delays requests. */
        progress = rx_first != rx_end;
        while (rx_first != rx_end) {
            int rc = slip_rx_byte(&rx, input[rx_first++]);
            if (rc == 1) {
                if (serial) {
                    frame = 1;
                    break;
                }
                service(fd, rx.type, slip_rx_payload(&rx), slip_rx_payload_len(&rx), 0);
            } else if (rc == -1) {
                vjhc_link_error(&decomp);
                nstat.crc_errors++;
                if (rx.oversize)
                    nstat.oversize = rx.oversize;
            }
        }
        if (rx_first == rx_end)
            rx_first = rx_end = 0;
        if (frame)
            service(fd, rx.type, slip_rx_payload(&rx), slip_rx_payload_len(&rx), 1);
        /* A reply can put new bytes in the SSC ring. Return to RX before
         * sending the next reply or doing filesystem work. Bound the delay
         * to outbound requests and diagnostics under sustained traffic. */
        if (serial && rx_first != rx_end && dbg_loops % NETD_SERVICE_INTERVAL)
            continue;
        (void)send_request(fd, serial);
        n = netd_stat_format(&nstat, text, NETD_TEXT_CAP);
        if (n > 0)
            stat_write(text, n);
        write_dbg(!(dbg_loops & (dbg_loops - 1)));
        if (!progress && rx_first == rx_end) {
            /* Count a round whenever no byte moved -- a poll timeout, or a
             * read that returned 0. The latter would otherwise spin: a
             * readable fd that keeps returning 0 never lets -n finish. */
            /* rounds < 0 (no -n) means "until killed", which is what the
             * header promises and what a service-started daemon needs: the
             * old break here made every backgrounded netd exit after its
             * first poll timeout, so the tools waiting on it never got a
             * reply (A2-687). -n N still bounds the host loopback test. */
            if (rounds >= 0 && ++round >= rounds)
                break;
        }
    }
    write_dbg(1);
    close(fd);
    return 0;
}
