/* spflash_core.h -- pure protocol/guard core for spflash (A2-1296).
 *
 * No SDK calls: the host tests drive exactly what the target builds.
 * Wire-compatible with tools/a2flash.py and the bare-metal receiver in
 * os/maux/a2flash/a2flash.s (A2-958):
 *
 *   frame = 'A' 'F' kind 0 seq<LE16 len<LE16 body crc<LE16
 *   crc   = CRC-16/CCITT-FALSE (poly $1021, init $FFFF, no reflection,
 *           crc_hqx(pkt, 0xFFFF) in a2flash.py) over head+body, little-endian.
 *   kinds: 'S' START, 'D' DATA, 'F' FINISH in; 'A' ACK, 'E' error out.
 *   START body: unit(1) flags(1) first_block<LE16 blocks<LE16
 *             flags: FL_UNIT1=1 (legacy), FL_NOCRC=2 (skip CRC after START),
 *                    FL_CHUNK=4 (chunked DATA, below)
 *   Chunked DATA (A2-1298, for transports that cap a datagram at 255 bytes,
 *   e.g. the w5100.drv mailbox path): with FL_CHUNK set, each DATA frame
 *   carries SP_CHUNK=128 body bytes (138 on the wire, comfortably under
 *   255), seq = global chunk index (4 chunks = one 512-byte block).
 *   The receiver ACKs every chunk, reassembles blocks in blockbuf, and
 *   the caller writes each completed block. Unset FL_CHUNK keeps the
 *   original 1024-byte DATA frames byte-compatible with a2flash.py.
 *   The duplicate/ahead handling is the same: a repeated chunk is
 *   re-ACKed unappended, an ahead chunk gets E_SEQ naming the wanted one.
 *   START ACK body: 0, unit_blocks<LE24, version=1
 *   DATA body: up to 1024 bytes = two 512-byte SmartPort blocks, in order.
 *   FINISH ACK body: 0, written<LE16
 *   Error body: code(1) detail(1); codes match a2flash.py ERRORS.
 *
 * Guard (the point of this tool): a write is refused when the target unit
 * is out of 1..8, when it is the mounted root unit, or when the root unit
 * cannot be determined (root_unit < 0: fail closed). There is no override.
 */
#ifndef SPFLASH_CORE_H
#define SPFLASH_CORE_H

#include <string.h>

#define SP_PORT       6504
#define SP_BLOCK      512
#define SP_DATA_MAX   1024              /* body bytes per DATA datagram */
#define SP_FRAME_MAX  (SP_DATA_MAX + 10)
#define SP_HDR        8                   /* magic..len */
#define SP_OVERHEAD   10                  /* hdr + crc */

#define SP_FL_UNIT1   1
#define SP_FL_NOCRC   2
#define SP_FL_CHUNK   4

#define SP_CHUNK      128                 /* body bytes per chunked DATA frame */
#define SP_FRAME_CHUNK_MAX (SP_CHUNK + SP_OVERHEAD)

/* wire error codes (a2flash.py ERRORS); root/range refusals ride E_UNIT so
 * an unpatched a2flash.py still reports a sensible refusal. */
#define SP_E_FRAME    1
#define SP_E_UNIT     2
#define SP_E_NODEV    3
#define SP_E_SIZE     4
#define SP_E_WRITE    5
#define SP_E_SEQ      6
#define SP_E_CRC      7
#define SP_E_PROT     8
#define SP_E_STATE    9
#define SP_E_ABORT    10

#define SP_ST_IDLE    0
#define SP_ST_DATA    1
#define SP_ST_DONE    2

/* guard verdicts */
#define SP_GUARD_OK           0
#define SP_GUARD_RANGE        1   /* target outside 1..8 */
#define SP_GUARD_ROOT         2   /* target is the mounted root unit */
#define SP_GUARD_ROOT_UNKNOWN 3   /* root unit unknown: fail closed */

struct spflash_session {
    unsigned char state;
    unsigned char unit;
    /* volatile: flags comes from the wire (body[1] of a frame read()
     * filled). Whole-program LTO otherwise proves the receive buffer
     * all-zero (the syscall asm does not declare the write) and folds
     * flags&FL_CHUNK / flags&FL_NOCRC to false, deleting live paths
     * (observed in the guest link, A2-1298). */
    volatile unsigned char flags;
    unsigned char sticky;           /* first write failed: code/detail held */
    unsigned char sticky_detail;
    unsigned short first_block;
    unsigned short blocks;
    unsigned short expected;        /* next DATA (or chunk) seq wanted */
    unsigned short written;         /* blocks written so far */
    unsigned short npkts;           /* frames total: packets, or chunks if FL_CHUNK */
    unsigned short assembled;       /* chunked mode: bytes in blockbuf so far */
    unsigned char blockbuf[SP_BLOCK]; /* chunked mode: block being reassembled */
};

struct spflash_frame {
    unsigned char kind;
    unsigned short seq;
    unsigned short len;
    const unsigned char *body;
};

/* CRC-16/CCITT-FALSE, bitwise (no table: small and host-testable). */
static inline unsigned short spflash_crc16(const unsigned char *p, unsigned n)
{
    unsigned short crc = 0xFFFF;
    unsigned i;
    int b;
    for (i = 0; i < n; i++) {
        crc = (unsigned short)(crc ^ ((unsigned short)p[i] << 8));
        for (b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (unsigned short)((crc << 1) ^ 0x1021)
                                 : (unsigned short)(crc << 1);
    }
    return crc;
}

static inline unsigned short sp_rd16(const unsigned char *p)
{
    return (unsigned short)(p[0] | ((unsigned short)p[1] << 8));
}

static inline void sp_wr16(unsigned char *p, unsigned short v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

/* Build one frame. Returns total length, or 0 if cap too small / no mem. */
static inline unsigned spflash_build(unsigned char kind, unsigned short seq,
                                     const unsigned char *body, unsigned short len,
                                     unsigned char *out, unsigned cap)
{
    unsigned total = SP_OVERHEAD + len;
    if (cap < total)
        return 0;
    out[0] = 'A'; out[1] = 'F'; out[2] = kind; out[3] = 0;
    sp_wr16(out + 4, seq);
    sp_wr16(out + 6, len);
    if (len)
        memcpy(out + SP_HDR, body, len);
    sp_wr16(out + SP_HDR + len, spflash_crc16(out, SP_HDR + len));
    return total;
}

/* Parse one whole frame. check_crc!=0 verifies the trailer.
 * Returns 0 ok, -1 not a frame of this protocol, -2 bad CRC. */
static inline int spflash_parse(const unsigned char *f, unsigned n, int check_crc,
                                struct spflash_frame *out)
{
    unsigned short len;
    if (!f || n < SP_OVERHEAD || f[0] != 'A' || f[1] != 'F' || f[3] != 0)
        return -1;
    len = sp_rd16(f + 6);
    if ((unsigned)len + SP_OVERHEAD != n)
        return -1;
    if (check_crc && spflash_crc16(f, n - 2) != sp_rd16(f + n - 2))
        return -2;
    out->kind = f[2];
    out->seq = sp_rd16(f + 4);
    out->len = len;
    out->body = f + SP_HDR;
    return 0;
}

static inline int spflash_unit_valid(int unit)
{
    return unit >= 1 && unit <= 8;
}

/* The hard guard. root_unit: mounted root SmartPort unit 1..8, or <0 when
 * it cannot be determined (fail closed). No bypass exists by design. */
static inline int spflash_guard_write(int target_unit, int root_unit)
{
    if (!spflash_unit_valid(target_unit))
        return SP_GUARD_RANGE;
    if (!spflash_unit_valid(root_unit))
        return SP_GUARD_ROOT_UNKNOWN;
    if (target_unit == root_unit)
        return SP_GUARD_ROOT;
    return SP_GUARD_OK;
}

/* Decode a ProDOS-style unit byte as used by maux /dev/sNdM device numbers
 * (slot in bits 4-6, drive bit 7: 0 -> unit 1, 1 -> unit 2). Returns the
 * SmartPort unit number, or -1 when the byte names no slot-5 unit. Used to
 * read the mounted root unit out of stat("/")'s st_dev when the kernel
 * encodes it there; anything unrecognised stays unknown (fail closed). */
/* Match the boot volume name (first component of the raw ProDOS prefix,
 * e.g. "/MAUX/" -> "MAUX") against the ONLINE volume names of slot-5
 * units 1 and 2. Case-insensitive exact match (ProDOS names are
 * upper-case, prefixes may not be). name1/name2 may be NULL or empty.
 * Returns 1, 2, or -1 when neither matches (caller fails closed). */
static inline int spflash_match_root_volume(const char *vol, const char *name1,
                                            const char *name2)
{
    const char *names[2];
    int u;
    names[0] = name1;
    names[1] = name2;
    if (!vol || !*vol)
        return -1;
    for (u = 0; u < 2; u++) {
        const char *a = vol, *b = names[u];
        if (!b || !*b)
            continue;
        while (*a && *b) {
            char ca = *a, cb = *b;
            if (ca >= 'a' && ca <= 'z')
                ca = (char)(ca - 'a' + 'A');
            if (cb >= 'a' && cb <= 'z')
                cb = (char)(cb - 'a' + 'A');
            if (ca != cb)
                break;
            a++;
            b++;
        }
        if (!*a && !*b)
            return u + 1;
    }
    return -1;
}

static inline int spflash_unit_from_devbyte(unsigned devbyte)
{
    unsigned b = devbyte & 0xFF;
    if (((b >> 4) & 7) != 5)
        return -1;
    return (b & 0x80) ? 2 : 1;
}

static inline void spflash_session_init(struct spflash_session *s)
{
    memset(s, 0, sizeof *s);
    s->state = SP_ST_IDLE;
}

/* Reply builders: return frame length written to out, or 0. */
static inline unsigned spflash_reply_ack(unsigned short seq, const unsigned char *body,
                                         unsigned short len, unsigned char *out, unsigned cap)
{
    return spflash_build('A', seq, body, len, out, cap);
}

/* Error body is always 4 bytes: code, detail, expected<LE16> (a2flash.s
 * send_error; a2flash.py rewinds on E_SEQ from body[2..3]). */
static inline unsigned spflash_reply_error(unsigned short seq, unsigned char code,
                                           unsigned char detail, unsigned short expected,
                                           unsigned char *out, unsigned cap)
{
    unsigned char body[4];
    body[0] = code;
    body[1] = detail;
    sp_wr16(body + 2, expected);
    return spflash_build('E', seq, body, 4, out, cap);
}

/* START. unit_blocks: 24-bit capacity of the target unit (0 = unknown,
 * the size check is then skipped by the caller supplying a probed value;
 * callers must probe for real: 0 here means unbounded only in tests).
 * writable!=0 required. Returns SP_GUARD_* (0 on accept) or an SP_E_* code
 * negated? No: returns 0 accept, else the wire error code to send. The
 * guard verdict is folded: range/root/root-unknown all refuse as E_UNIT,
 * matching a2flash.s behaviour for unit 0 / untold unit 1. */
static inline int spflash_start(struct spflash_session *s, const unsigned char *body,
                                unsigned short len, int root_unit,
                                unsigned long unit_blocks, int writable,
                                unsigned char *out, unsigned cap)
{
    unsigned unit, fblk, nblk;
    unsigned long end;
    unsigned char ack[5];

    if (len != 6)
        return SP_E_FRAME;
    unit = body[0];
    if (spflash_guard_write((int)unit, root_unit) != SP_GUARD_OK)
        return SP_E_UNIT;
    if (!writable)
        return SP_E_PROT;
    fblk = sp_rd16(body + 2);
    nblk = sp_rd16(body + 4);
    end = (unsigned long)fblk + nblk;
    if (unit_blocks != 0 && end > unit_blocks)
        return SP_E_SIZE;
    if (end > 0xFFFFFFUL)
        return SP_E_SIZE;
    /* chunk seq is 16 bits: at most 65535 chunks = 16383 whole blocks */
    if ((body[1] & SP_FL_CHUNK) && nblk > (0xFFFF / (SP_BLOCK / SP_CHUNK)))
        return SP_E_SIZE;

    s->unit = (unsigned char)unit;
    s->flags = body[1];
    s->first_block = (unsigned short)fblk;
    s->blocks = (unsigned short)nblk;
    if (s->flags & SP_FL_CHUNK)
        s->npkts = (unsigned short)(nblk * (SP_BLOCK / SP_CHUNK));
    else
        s->npkts = (unsigned short)((nblk + 1) / 2);
    s->expected = 0;
    s->written = 0;
    s->assembled = 0;
    s->sticky = 0;
    s->sticky_detail = 0;
    s->state = SP_ST_DATA;

    ack[0] = 0;
    ack[1] = (unsigned char)unit_blocks;
    ack[2] = (unsigned char)(unit_blocks >> 8);
    ack[3] = (unsigned char)(unit_blocks >> 16);
    ack[4] = 1;                     /* protocol version, as a2flash.s */
    spflash_reply_ack(0, ack, 5, out, cap);
    return 0;
}

/* DATA verdicts. The caller ACKs before writing (a2flash.s does the same:
 * the next datagram crosses the wire while the disk is busy), then writes
 * sp_data_blocks() blocks from body to first+written and calls
 * spflash_wrote() / spflash_write_failed(). */
#define SP_DATA_ACCEPT      0   /* in-order: ACK(seq), then write */
#define SP_DATA_DUPLICATE   1   /* already written: re-ACK(seq), write nothing */
#define SP_DATA_SEQ         2   /* ahead: E_SEQ with expected in body[2..3] */
#define SP_DATA_ERR         3   /* refuse with *errcode */

static inline int spflash_data(struct spflash_session *s, unsigned short seq,
                               const unsigned char *body, unsigned short len,
                               unsigned char *out, unsigned cap, int *errcode)
{
    unsigned remain, want;

    (void)body;
    if (s->state != SP_ST_DATA) {
        *errcode = SP_E_STATE;
        return SP_DATA_ERR;
    }
    if (s->sticky) {
        *errcode = SP_E_WRITE;
        return SP_DATA_ERR;
    }
    if (seq < s->expected)
        return SP_DATA_DUPLICATE;
    if (seq > s->expected) {
        /* a2flash.py reads the wanted seq from body[2..3] of the E_SEQ
         * answer and rewinds to it; carry it there (a2flash.s does). */
        unsigned char eb[4];
        eb[0] = SP_E_SEQ; eb[1] = 0;
        sp_wr16(eb + 2, s->expected);
        spflash_build('E', seq, eb, 4, out, cap);
        return SP_DATA_SEQ;
    }
    remain = (unsigned)(s->blocks - s->written);
    want = remain <= 1 ? SP_BLOCK : SP_DATA_MAX;
    if (len != want) {
        *errcode = SP_E_FRAME;
        return SP_DATA_ERR;
    }
    return SP_DATA_ACCEPT;
}

static inline unsigned spflash_data_blocks(const struct spflash_session *s)
{
    /* blocks in the datagram just accepted: 2 except a final lone block */
    return ((unsigned)(s->blocks - s->written) <= 1) ? 1 : 2;
}

/* Chunked DATA verdicts. SP_DATA_ACCEPT (0) = chunk appended, ACK only;
 * SP_CHUNK_BLOCK_READY (4) = block complete in blockbuf: ACK, then write
 * blockbuf to first+written and call spflash_chunk_block_done() (or
 * spflash_chunk_write_failed()). SP_DATA_DUPLICATE/SP_DATA_SEQ/SP_DATA_ERR
 * behave exactly as in full-frame mode. */
#define SP_CHUNK_BLOCK_READY 4

static inline int spflash_data_chunk(struct spflash_session *s, unsigned short seq,
                                     const unsigned char *body, unsigned short len,
                                     unsigned char *out, unsigned cap, int *errcode)
{
    unsigned long image_bytes, offset, want;

    if (s->state != SP_ST_DATA) {
        *errcode = SP_E_STATE;
        return SP_DATA_ERR;
    }
    if (s->sticky) {
        *errcode = SP_E_WRITE;
        return SP_DATA_ERR;
    }
    if (seq < s->expected)
        return SP_DATA_DUPLICATE;
    if (seq > s->expected) {
        unsigned char eb[4];
        eb[0] = SP_E_SEQ; eb[1] = 0;
        sp_wr16(eb + 2, s->expected);
        spflash_build('E', seq, eb, 4, out, cap);
        return SP_DATA_SEQ;
    }
    image_bytes = (unsigned long)s->blocks * SP_BLOCK;
    offset = (unsigned long)seq * SP_CHUNK;
    want = SP_CHUNK;
    if (offset + want > image_bytes)
        want = (unsigned)(image_bytes - offset);
    if (len != want || s->assembled + len > SP_BLOCK) {
        *errcode = SP_E_FRAME;
        return SP_DATA_ERR;
    }
    memcpy(s->blockbuf + s->assembled, body, len);
    s->assembled = (unsigned short)(s->assembled + len);
    s->expected = (unsigned short)(s->expected + 1);
    if (s->assembled == SP_BLOCK)
        return SP_CHUNK_BLOCK_READY;
    return SP_DATA_ACCEPT;
}

/* After a completed chunked block reached the disk. */
static inline void spflash_chunk_block_done(struct spflash_session *s)
{
    s->written = (unsigned short)(s->written + 1);
    s->assembled = 0;
}

/* Chunked write failure: held like spflash_write_failed, but expected
 * already advanced when the chunk was appended, so it does not move. */
static inline void spflash_chunk_write_failed(struct spflash_session *s, unsigned char detail)
{
    if (!s->sticky)
        s->sticky_detail = detail;
    s->sticky = SP_E_WRITE;
    s->assembled = 0;
}

/* After a successful write of the accepted datagram. */
static inline void spflash_wrote(struct spflash_session *s)
{
    s->written = (unsigned short)(s->written + spflash_data_blocks(s));
    s->expected = (unsigned short)(s->expected + 1);
}

/* After a failed write: held and reported with the next answer, as in
 * a2flash.s (the ACK for this datagram already went out). */
static inline void spflash_write_failed(struct spflash_session *s, unsigned char detail)
{
    if (!s->sticky)
        s->sticky_detail = detail;
    s->sticky = SP_E_WRITE;
    s->expected = (unsigned short)(s->expected + 1);
}

/* FINISH. 0 and ACK(body=0,written<LE16) in out on success, else wire code. */
static inline int spflash_finish(struct spflash_session *s, unsigned char *out, unsigned cap)
{
    unsigned char ack[3];

    if (s->state == SP_ST_DONE) {
        /* a repeated FINISH is answered again, as in a2flash.s */
    } else if (s->state != SP_ST_DATA) {
        return SP_E_STATE;
    } else if (s->sticky) {
        return SP_E_WRITE;
    } else if (s->expected != s->npkts || s->assembled != 0) {
        return SP_E_SEQ;        /* short, or a chunked block never written */
    }
    s->state = SP_ST_DONE;
    ack[0] = 0;
    sp_wr16(ack + 1, s->written);
    spflash_reply_ack(s->npkts, ack, 3, out, cap);
    return 0;
}

/* Progress in whole percent (0..100); packets==0 means nothing to send. */
static inline unsigned spflash_percent(unsigned short seq, unsigned short packets)
{
    if (!packets)
        return 100;
    return (unsigned)seq * 100 / packets;
}

/* CRC is checked unless the accepted START set FL_NOCRC. Before any START
 * the CRC is always required (there is no session to have waived it). */
static inline int spflash_check_crc(const struct spflash_session *s)
{
    if (s->state != SP_ST_IDLE && (s->flags & SP_FL_NOCRC))
        return 0;
    return 1;
}

#endif /* SPFLASH_CORE_H */
