/* spflash -- in-OS receiver for the a2flash.py UDP protocol (A2-1296).
 *
 *   spflash --unit N --peer A.B.C.D:PORT [--port 6504] [--status]
 *
 * Listens (ksock UDP on the W5100) for a host running a2flash.py, ACKs each
 * checked datagram, and writes the blocks to the SmartPort unit N of the
 * card's discovered slot via /dev/sNdN. The wire format, sequence handling
 * and the active-root-unit guard live in spflash_core.h (host-tested
 * there).
 *
 * Hard guard: the target unit must be 1..8, must not be the mounted root
 * unit, and the root unit must be determinable. Detection (A2-1299,
 * A2-1337, A2-1355): first the kernel-stamped identity in
 * maux_vstatfs("/")'s reserved word (the actual mounted SmartPort
 * (slot, unit), set at mount from the boot-info block -- the only
 * source that stays unambiguous when two A/B units hold identical
 * cloned images, and the only one that can name a root unit above 2,
 * which SYS_DEVLIST never lists). An absent/invalid stamp (old kernel)
 * falls through fail-closed to the A2-1337 chain: SYS_DEVLIST names the
 * card's slot and its online units (no device I/O), then (1) the raw
 * ProDOS prefix (MLI_GETPFX) volume is matched against the MLI_ONLINE
 * names of that slot when the prefix is a real ProDOS name (hosted world);
 * (2) otherwise, a slot with exactly one online unit makes that unit the
 * root (the direct-Minix card); (3) otherwise the mounted fs's
 * maux_vstatfs("/") signature is matched against each online unit's
 * on-disk Minix superblock and exactly one match must win. Anything
 * ambiguous leaves the root unit -1 and every write is refused. There is
 * no --force. Unit 1 (the usual A/B slot of the boot drive) is refused
 * whenever it is the root unit, which is exactly the live-`/` case.
 *
 * Transport (A2-1296 follow-up, in this tree): w5100.drv moves one whole
 * UDP datagram up to 2048 bytes, so a full 1024-byte DATA frame (1034 on
 * the wire) transits ksock UDP, and a read points the socket's destination
 * at the datagram's sender, so ACKs reply to a2flash.py's ephemeral
 * source port. --peer is the destination before the first datagram is
 * learned. The chip's 2 KiB socket ring bounds queued datagrams: the
 * host's retries cover a momentarily full ring, as with a2flash.s.
 *
 * Chunked mode (A2-1298, for older drivers whose UDP mailbox caps a
 * datagram at 255 bytes and whose replies go only to the fixed peer):
 * scripts/spflash-send.py --chunk binds a fixed source port matching
 * --peer and streams 128-byte DATA chunks (138-byte frames); this side
 * reassembles them into 512-byte blocks (spflash_data_chunk). Full-size
 * 1024-byte frames remain the default and are byte-compatible.
 */
#include <errno.h>
#include <fcntl.h>
#include <ksock.h>
#include <maux.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "spflash_core.h"

static unsigned char txbuf[SP_FRAME_MAX];
static unsigned char rxbuf[SP_FRAME_MAX];
/* Mirrors ses.flags&SP_FL_CHUNK from the accepted START; the DATA branch
 * tests this instead of ses.flags directly. */
volatile unsigned char spflash_chunk_mode;

static void usage(void)
{
    fputs("usage: spflash --unit 1..8 --peer A.B.C.D:PORT [--port N]\n"
          "       spflash --status\n", stderr);
}

#define SP_MLI_ONLINE 0xC5
#define SP_MLI_GETPFX 0xC7

/* The largest imap+zmap region read_unit_sig computes a signature from.
 * The workstation card needs three zones (1 imap + 2 zmap); a bigger
 * superblock is reported unknown, so the caller fails closed. */
#define SP_SIG_MAPS_MAX 4096u

/* Pascal string (len byte, bytes with bit7 possibly set) -> C string. */
static void pascal_cstr(const unsigned char *p, char *out, unsigned cap)
{
    unsigned n = p[0] & 0x7F, i;
    if (n >= cap)
        n = cap - 1;
    for (i = 0; i < n; i++)
        out[i] = (char)(p[1 + i] & 0x7F);
    out[n] = 0;
}

/* Read the raw ProDOS prefix and return its first path component, or ""
 * when the prefix is synthetic (a direct-Minix root is just "/"). */
static void read_prefix_volume(char *vol, unsigned cap)
{
    static unsigned char pfx[32], parm[4];
    unsigned i, n, v = 0;

    vol[0] = 0;
    parm[0] = 1;
    parm[1] = (unsigned char)(unsigned)pfx;
    parm[2] = (unsigned char)((unsigned)pfx >> 8);
    if (maux_syscall(SP_MLI_GETPFX, parm) != 0)
        return;
    n = pfx[0] & 0x7F;
    if (n > sizeof pfx - 1)
        n = sizeof pfx - 1;
    i = 1;
    while (i <= n && (pfx[i] & 0x7F) == '/')
        i++;
    while (i <= n && (pfx[i] & 0x7F) != '/' && v < cap - 1)
        vol[v++] = (char)(pfx[i++] & 0x7F);
    vol[v] = 0;
}

/* MLI_ONLINE names of the discovered slot's units 1 and 2 ("" when the
 * call is unavailable, matching the fail-closed rule-1 name match). */
static void read_online_names(unsigned slot, char *name1, char *name2)
{
    static unsigned char onbuf[24], parm[4];
    unsigned i;
    char *names[2];

    names[0] = name1;
    names[1] = name2;
    names[0][0] = names[1][0] = 0;
    for (i = 0; i < 2; i++) {
        parm[0] = 2;
        parm[1] = (unsigned char)((slot << 4) | (i ? 0x80u : 0u));
        parm[2] = (unsigned char)(unsigned)onbuf;
        parm[3] = (unsigned char)((unsigned)onbuf >> 8);
        if (maux_syscall(SP_MLI_ONLINE, parm) == 0)
            pascal_cstr(onbuf, names[i], 16);
    }
}

/* Signature of unit `unit` on slot `slot` from its on-disk Minix v2
 * superblock and bitmaps (read-only; no write ever happens here). Returns
 * 1 and fills *out when the unit carries a valid Minix fs whose map region
 * fits the read buffer, else 0 with out->valid == 0. */
static int read_unit_sig(unsigned slot, unsigned unit, struct spflash_sig *out)
{
    static unsigned char sb[1024], maps[SP_SIG_MAPS_MAX];
    struct spflash_sbgeo geo;
    unsigned need, got = 0;
    char path[16];
    int fd, n;

    out->valid = 0;
    strcpy(path, "/dev/s0d0");
    path[6] = (char)('0' + slot);
    path[8] = (char)('0' + unit);
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    do {
        if (lseek(fd, 1024, SEEK_SET) != 1024)
            break;
        n = (int)read(fd, sb, sizeof sb);
        if (n != (int)sizeof sb)
            break;
        if (!spflash_sb_parse(sb, &geo))
            break;
        need = spflash_sig_maps_bytes(&geo);
        if (need == 0 || need > sizeof maps)
            break;
        if (lseek(fd, 2048, SEEK_SET) != 2048)
            break;
        while (got < need) {
            n = (int)read(fd, maps + got, need - got);
            if (n <= 0)
                break;
            got += (unsigned)n;
        }
        if (got != need)
            break;
        spflash_sig_fill(&geo, maps, need, out);
    } while (0);
    close(fd);
    return out->valid;
}

/* Discover the card's slot from SYS_DEVLIST and resolve the mounted root
 * unit with the fail-closed precedence in spflash_core.h. No destructive
 * I/O: the only device touches are read-only signature probes. */
static struct spflash_root resolve_root(void)
{
    static unsigned char devs[16];
    static struct spflash_sig sigs[SP_MAX_UNITS];
    struct spflash_devset set;
    struct spflash_sig mounted;
    struct spflash_root r;
    char vol[16], name1[16], name2[16];
    int ndev, named;
    unsigned i;

    read_prefix_volume(vol, sizeof vol);
    named = vol[0] != 0;
    ndev = maux_devlist(devs, sizeof devs);
    if (ndev < 0)
        ndev = 0;
    spflash_devset(devs, (unsigned)ndev, 5u, &set);

    if (named)
        read_online_names(set.slot, name1, name2);
    else
        name1[0] = name2[0] = 0;

    memset(&mounted, 0, sizeof mounted);
    {
        struct maux_vstatfs vf;
        if (maux_vstatfs("/", &vf) == 0) {
            unsigned kslot, kunit;
            /* A2-1355 rule 0: a valid kernel stamp is authoritative --
             * it names the mounted root even when SYS_DEVLIST lists
             * only units 1/2 or a sibling unit is an identical clone. */
            if (spflash_kernel_root_decode(vf.reserved, &kslot, &kunit)) {
                r.slot = kslot;
                r.unit = (int)kunit;
                r.via = SP_ROOT_KERNEL;
                return r;
            }
            if (!named) {
                mounted.valid = 1;
                mounted.total_blocks = vf.total_blocks;
                mounted.free_blocks = vf.free_blocks;
                mounted.total_inodes = vf.total_inodes;
                mounted.free_inodes = vf.free_inodes;
                mounted.block_size = vf.block_size;
                mounted.first_data_zone = (unsigned)vf.first_data_zone;
                mounted.state = vf.s_state;
            }
        }
    }
    /* Only a multi-unit slot needs the on-disk signatures; a single online
     * unit resolves by rule 2 with no device I/O at all. */
    if (!named && set.n > 1)
        for (i = 0; i < set.n; i++)
            read_unit_sig(set.slot, set.unit[i], &sigs[i]);

    r = spflash_resolve_root(named ? vol : "", named ? name1 : "",
                             named ? name2 : "", &set, &mounted, sigs);
    return r;
}

/* Parse "A.B.C.D:PORT" into addr[4] (wire order) and *port. */
static int parse_peer(const char *s, unsigned char addr[4], unsigned *port)
{
    unsigned v[4], p = 0;
    const char *c;
    int i;

    if (!s)
        return -1;
    c = strchr(s, ':');
    if (!c || c == s)
        return -1;
    for (i = 0; i < 4; i++) {
        char *e;
        long n = strtol(s, &e, 10);
        if (n < 0 || n > 255)
            return -1;
        v[i] = (unsigned)n;
        s = e;
        if (i < 3) {
            if (*s != '.')
                return -1;
            s++;
        }
    }
    if (s != c)
        return -1;
    {
        char *e;
        long n = strtol(c + 1, &e, 10);
        if (n < 1 || n > 65535 || *e)
            return -1;
        p = (unsigned)n;
    }
    for (i = 0; i < 4; i++)
        addr[i] = (unsigned char)v[i];
    *port = p;
    return 0;
}

/* Unit capacity in blocks via SEEK_END on the block device; 0 = unknown. */
static unsigned long unit_blocks(int fd)
{
    off_t end = lseek(fd, 0, SEEK_END);
    if (end <= 0)
        return 0;
    return (unsigned long)end / SP_BLOCK;
}

static int write_block(int fd, unsigned short block, const unsigned char *body, unsigned n)
{
    unsigned off;
    for (off = 0; off < n; off += SP_BLOCK) {
        if (lseek(fd, (off_t)(block + off / SP_BLOCK) * SP_BLOCK, SEEK_SET) < 0)
            return -1;
        if (write(fd, body + off, SP_BLOCK) != SP_BLOCK)
            return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    static struct spflash_session ses;    /* blockbuf lives here, not on the stack */
    unsigned char peer[4];
    unsigned peer_port = 0, lport = SP_PORT;
    int unit = 0, status_only = 0, i, fd = -1, sock = -1, rc = 1;
    struct spflash_root root;     /* discovered slot + resolved root unit */

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--unit") == 0 && i + 1 < argc)
            unit = atoi(argv[++i]);
        else if (strcmp(argv[i], "--peer") == 0 && i + 1 < argc) {
            if (parse_peer(argv[++i], peer, &peer_port) != 0) {
                fputs("spflash: --peer must be A.B.C.D:PORT\n", stderr);
                return 2;
            }
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc)
            lport = (unsigned)atoi(argv[++i]);
        else if (strcmp(argv[i], "--status") == 0)
            status_only = 1;
        else {
            usage();
            return 2;
        }
    }

    root = resolve_root();
    if (status_only) {
        printf("spflash: root unit %d (slot %u); writable units 1..8 except root\n",
               root.unit, root.slot);
        if (root.unit < 0)
            fputs("spflash: root unit undeterminable: all writes refused\n", stderr);
        return root.unit > 0 ? 0 : 1;
    }
    if (!peer_port || !lport) {
        usage();
        return 2;
    }
    if (!spflash_unit_valid(unit)) {
        fputs("spflash: --unit must be 1..8\n", stderr);
        return 2;
    }
    /* Refuse before touching the network or the disk. */
    switch (spflash_guard_write(unit, root.unit)) {
    case SP_GUARD_ROOT:
        fprintf(stderr, "spflash: unit %d is the mounted root: refusing to write live /\n", unit);
        return 1;
    case SP_GUARD_ROOT_UNKNOWN:
        fputs("spflash: mounted root unit cannot be determined: refusing (fail closed)\n", stderr);
        return 1;
    default:
        break;
    }

    {
        char path[16];
        strcpy(path, "/dev/s0d0");
        path[6] = (char)('0' + root.slot);
        path[8] = (char)('0' + unit);
        fd = open(path, O_WRONLY);
        if (fd < 0) {
            fprintf(stderr, "spflash: cannot open %s: %s\n", path, strerror(errno));
            return 1;
        }
    }
    sock = ksock_open(KSOCK_UDP, peer, peer_port, lport);
    if (sock < 0) {
        fprintf(stderr, "spflash: ksock_open failed: %s\n", strerror(errno));
        close(fd);
        return 1;
    }

    printf("spflash: unit %d (root %d, slot %u), listening udp/%u, peer %u.%u.%u.%u:%u\n",
           unit, root.unit, root.slot, lport, peer[0], peer[1], peer[2], peer[3], peer_port);

    spflash_session_init(&ses);
    for (;;) {
        struct spflash_frame fr;
        int n = read(sock, rxbuf, sizeof rxbuf), pr, err = 0;
        unsigned rn = 0;


        if (n < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "spflash: read: %s\n", strerror(errno));
            break;
        }
        if (n == 0)
            continue;
        pr = spflash_parse(rxbuf, (unsigned)n, spflash_check_crc(&ses), &fr);
        if (pr == -2) {
            /* damaged frame: answer E_CRC so the host sends it again */
            rn = spflash_reply_error(0, SP_E_CRC, 0, ses.expected, txbuf, sizeof txbuf);
        } else if (pr != 0) {
            continue;               /* not one of ours */
        } else if (fr.kind == 'S') {
            /* START must name the --unit the operator chose; anything else
             * is refused as E_UNIT. spflash_start framed its ACK in txbuf. */
            int e;
            if (fr.len != 6 || fr.body[0] != (unsigned char)unit)
                e = SP_E_UNIT;
            else
                e = spflash_start(&ses, fr.body, fr.len, root.unit,
                                  unit_blocks(fd), 1, txbuf, sizeof txbuf);
            if (e) {
                rn = spflash_reply_error(fr.seq, (unsigned char)e, 0,
                                         ses.expected, txbuf, sizeof txbuf);
                fprintf(stderr, "spflash: START refused (error %d)\n", e);
                spflash_session_init(&ses);
            } else {
                rn = sp_rd16(txbuf + 6) + SP_OVERHEAD;
                spflash_chunk_mode = (ses.flags & SP_FL_CHUNK) ? 1 : 0;
                printf("spflash: unit %d holds %lu blocks; writing %u from block %u\n",
                       ses.unit, unit_blocks(fd), ses.blocks, ses.first_block);
            }
        } else if (fr.kind == 'D' && spflash_chunk_mode) {
            int verdict = spflash_data_chunk(&ses, fr.seq, fr.body, fr.len,
                                             txbuf, sizeof txbuf, &err);
            if (verdict == SP_DATA_ACCEPT || verdict == SP_CHUNK_BLOCK_READY) {
                rn = spflash_reply_ack(fr.seq, 0, 0, txbuf, sizeof txbuf);
                if (verdict == SP_CHUNK_BLOCK_READY) {
                    if (write_block(fd, (unsigned short)(ses.first_block + ses.written),
                                    ses.blockbuf, SP_BLOCK) != 0)
                        spflash_chunk_write_failed(&ses, (unsigned char)errno);
                    else
                        spflash_chunk_block_done(&ses);
                }
                printf("spflash: %u%%\n", spflash_percent(ses.expected, ses.npkts));
            } else if (verdict == SP_DATA_DUPLICATE) {
                rn = spflash_reply_ack(fr.seq, 0, 0, txbuf, sizeof txbuf);
            } else if (verdict == SP_DATA_SEQ) {
                rn = sp_rd16(txbuf + 6) + SP_OVERHEAD;
            } else {
                rn = spflash_reply_error(fr.seq, (unsigned char)err, ses.sticky_detail,
                                         ses.expected, txbuf, sizeof txbuf);
            }
        } else if (fr.kind == 'D') {
            int verdict = spflash_data(&ses, fr.seq, fr.body, fr.len,
                                       txbuf, sizeof txbuf, &err);
            if (verdict == SP_DATA_ACCEPT) {
                rn = spflash_reply_ack(fr.seq, 0, 0, txbuf, sizeof txbuf);
                if (write_block(fd, (unsigned short)(ses.first_block + ses.written),
                                fr.body, fr.len) != 0)
                    spflash_write_failed(&ses, (unsigned char)errno);
                else
                    spflash_wrote(&ses);
                printf("spflash: %u%%\n", spflash_percent(ses.expected, ses.npkts));
            } else if (verdict == SP_DATA_DUPLICATE) {
                rn = spflash_reply_ack(fr.seq, 0, 0, txbuf, sizeof txbuf);
            } else if (verdict == SP_DATA_SEQ) {
                rn = sp_rd16(txbuf + 6) + SP_OVERHEAD;
            } else {
                rn = spflash_reply_error(fr.seq, (unsigned char)err, ses.sticky_detail,
                                         ses.expected, txbuf, sizeof txbuf);
            }
        } else if (fr.kind == 'F') {
            int e = spflash_finish(&ses, txbuf, sizeof txbuf);
            if (e) {
                rn = spflash_reply_error(fr.seq, (unsigned char)e, ses.sticky_detail,
                                         ses.expected, txbuf, sizeof txbuf);
            } else {
                rn = sp_rd16(txbuf + 6) + SP_OVERHEAD;
                rc = 0;
            }
        }
        if (rn)
            (void)write(sock, txbuf, rn);
        if (rc == 0 && ses.state == SP_ST_DONE)
            break;
    }
    close(sock);
    close(fd);
    return rc;
}

