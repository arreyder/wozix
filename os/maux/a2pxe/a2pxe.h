/* a2pxe.h -- A2-935: the A2PXE network boot protocol and what the boot image, the host
 * server (tools/a2pxed.py) and the tests agree on. Header-only: the code here is plain C
 * that the host test compiles with gcc and the loader with LLVM-MOS.
 *
 * WIRE FORMAT. One UDP datagram is one packet; every multi-byte field is little-endian
 * (the 65C02's order). The loader sends from UDP port local_port to server_port on the
 * server's IP; the server answers to the sender's address.
 *
 *     +0   'A'  +1 '2'     magic
 *     +2   type            PX_*
 *     +3   0               flags, reserved: sent as 0, ignored on receipt
 *     +4   seq             u16: the request's number, echoed by the answer
 *     +6   len             u16: bytes of body
 *     +8   body[len]
 *     +8+len  crc16        u16: CRC-16/CCITT-FALSE (poly $1021, init $FFFF, no xor-out)
 *                          of bytes +0 .. +8+len-1
 *
 *   PX_HELLO    (1) client -> server  seq 0.  body: version (1), name_len (1), name
 *                   (up to PX_NAME_MAX bytes; empty names the server's default payload)
 *   PX_MANIFEST (2) server -> client  seq 0.  body (PX_MANIFEST_LEN = 16):
 *                   version u8, flags u8, chunk u16 (bytes per DATA, at most PX_CHUNK_MAX),
 *                   length u32 (payload bytes), load u16, entry u16, crc32 u32
 *                   (CRC-32/IEEE of the payload: what zlib.crc32 gives)
 *   PX_GET      (3) client -> server  seq = chunk index (0 .. ceil(length / chunk) - 1).
 *                   body empty
 *   PX_DATA     (4) server -> client  seq = the chunk index asked for; body = that chunk
 *                   (chunk bytes, fewer for the last)
 *   PX_ERROR    (5) server -> client  seq echoed; body: code u8, then a text
 *   PX_DONE     (6) client -> server  seq 0; body: status u8 (0 = the payload checked and
 *                   was entered), crc32 u32 of what the client holds. No answer
 *   PX_BLKGET   (7) client -> server  seq: any; body: block u32, count u8 (1..PX_BLK_MAX).
 *                   a2nbd (A2-938) asks; the loader does not
 *   PX_BLKDATA  (8) server -> client  seq echoed; body: block u32, then count * 512 bytes
 *   PX_BLKINFO  (9) client -> server  seq: any; body empty: how big is the block device?
 *   PX_BLKINFOR (10) server -> client seq echoed; body: blocks u32 (of 512 bytes), flags u8
 *                   (bit 0: read-only: always set, there is no write)
 *   A request the server cannot satisfy is answered with PX_ERROR (PXE_RANGE for a block
 *   outside the device, PXE_IO for a read that failed, PXE_NODEV for no device).
 *
 * The client is stop-and-wait: one request, then it waits for the answer with the same
 * type family and seq, throws away what is not that (stale answers, other senders, bad
 * CRCs, wrong lengths) and asks again after PX_REPLY_FRAMES 60 Hz frames, up to PX_TRIES
 * times a request.
 *
 * WHAT THE PAYLOAD GETS. Interrupts off, decimal clear, the stack at $01FF, X = the boot
 * slot * 16, main RAM and the ROM as the firmware left them, the screen in 80-column text
 * (when there is aux memory), the W5100 up with socket 0 an open UDP socket. At $0300 the
 * a2boot boot-info block (magic 'A2BI', the slot and the SmartPort entries stage 1 found),
 * and at PX_INFO ($0380) the netboot block below. Payloads load at PX_LOAD_MIN..PX_LOAD_MAX:
 * the loader itself lives in $0800-$2FFF.
 */
#ifndef A2PXE_H
#define A2PXE_H

typedef unsigned char u8;
typedef unsigned short u16;
#ifdef A2PXE_HOST
typedef unsigned int u32;
#else
typedef unsigned long u32;
#endif

#define PX_VERSION      1
#define PX_HEADER       8
#define PX_TRAILER      2
#define PX_CHUNK_MAX    1024    /* the W5100's 2 KiB receive buffer holds one of these */
#define PX_CHUNK_DEF    1024
#define PX_NAME_MAX     32
#define PX_MANIFEST_LEN 16
#define PX_BLK_MAX      1
#define PX_ERRTEXT      24

#define PX_HELLO        1
#define PX_MANIFEST     2
#define PX_GET          3
#define PX_DATA         4
#define PX_ERROR        5
#define PX_DONE         6
#define PX_BLKGET       7
#define PX_BLKDATA      8
#define PX_BLKINFO      9
#define PX_BLKINFOR     10
#define PX_BLK_LEN      512

/* PX_ERROR codes */
#define PXE_NOPAYLOAD   1       /* no payload of that name */
#define PXE_BADREQ      2       /* a request the server cannot parse */
#define PXE_RANGE       3       /* a chunk or block outside the payload */
#define PXE_VERSION     4
#define PXE_IO          5       /* reading the block device failed */
#define PXE_NODEV       6       /* no block device is being served */

/* where a payload may load: above the loader, below ProDOS' global page */
#define PX_LOAD_MIN     0x3000u
#define PX_LOAD_MAX     0xBF00u /* the last byte is below this */

/* the netboot block at $0380 left for the payload: the configuration (slot, our IP, mask,
 * gateway, the server, our MAC: px_cfg from w5100_slot on, 23 bytes), then what was fetched */
#define PX_INFO         0x0380
#define PXI_MAGIC       0       /* 'A' '2' 'P' 'X' */
#define PXI_W5100_SLOT  4       /* the slot of the Uthernet II */
#define PXI_IP          5       /* our IP (4) */
#define PXI_MASK        9       /* 4 */
#define PXI_GW          13      /* 4 */
#define PXI_SERVER      17      /* the server's IP (4) */
#define PXI_MAC         21      /* 6 */
#define PXI_LOAD        27      /* u16 */
#define PXI_ENTRY       29      /* u16 */
#define PXI_LENGTH      31      /* u32 */
#define PXI_CRC32       35      /* u32 */
#define PXI_SIZE        39
#define PXI_CFG_LEN     23

/* The configuration the image builder patches (scripts/a2pxe_image.py finds PXCF).
 * Byte arrays: nothing here depends on alignment or byte order. */
typedef struct {
    u8 mark[4];                 /* 'P' 'X' 'C' 'F' */
    u8 w5100_slot;              /* 1..7: where the Uthernet II is */
    u8 ip[4];                   /* this machine */
    u8 mask[4];
    u8 gw[4];
    u8 server[4];               /* where the payload comes from */
    u8 mac[6];
    u8 server_port[2];          /* little-endian */
    u8 local_port[2];
    u8 name[PX_NAME_MAX + 1];   /* the payload to ask for; "" = the server's default */
} px_cfg;

/* ---- CRC-16/CCITT-FALSE and CRC-32/IEEE, table driven -------------------
 * The loader keeps its tables split a byte a table (crc16_hi/crc16_lo, crc32_tab[4][256]):
 * that is what its assembly loops (rx_pull_crc, crc32_run in crt.S) index. */
static inline u16 px_crc16_entry(u8 i)
{
    u16 c = (u16)(i << 8);
    u8 k;

    for (k = 0; k < 8; k++)
        c = (c & 0x8000u) ? (u16)((c << 1) ^ 0x1021u) : (u16)(c << 1);
    return c;
}

static inline void px_crc16_table(u8 *hi, u8 *lo)
{
    u16 i;

    for (i = 0; i < 256; i++) {
        u16 c = px_crc16_entry((u8)i);

        hi[i] = (u8)(c >> 8);
        lo[i] = (u8)c;
    }
}

static inline u16 px_crc16_step(const u8 *hi, const u8 *lo, u16 crc, u8 b)
{
    u8 i = (u8)((crc >> 8) ^ b);

    return (u16)((crc << 8) ^ (u16)((u16)hi[i] << 8 | lo[i]));
}

static inline u16 px_crc16(const u8 *hi, const u8 *lo, u16 crc, const u8 *p, u16 n)
{
    while (n--)
        crc = px_crc16_step(hi, lo, crc, *p++);
    return crc;
}

static inline u32 px_crc32_entry(u8 i)
{
    u32 c = i;
    u8 k;

    for (k = 0; k < 8; k++)
        c = (c & 1) ? (c >> 1) ^ 0xEDB88320ul : c >> 1;
    return c;
}

/* T[k][i] is byte k of the table entry i */
static inline void px_crc32_table(u8 t[4][256])
{
    u16 i;

    for (i = 0; i < 256; i++) {
        u32 c = px_crc32_entry((u8)i);

        t[0][i] = (u8)c;
        t[1][i] = (u8)(c >> 8);
        t[2][i] = (u8)(c >> 16);
        t[3][i] = (u8)(c >> 24);
    }
}

static inline u32 px_crc32_step(u8 t[4][256], u32 crc, u8 b)
{
    u8 i = (u8)(crc ^ b);

    return (crc >> 8) ^ ((u32)t[0][i] | (u32)t[1][i] << 8 | (u32)t[2][i] << 16 | (u32)t[3][i] << 24);
}

/* ---- packets -------------------------------------------------------------
 * Build one into BUF (room for PX_HEADER + len + PX_TRAILER); returns its size. */
static inline u16 px_build(const u8 *hi, const u8 *lo, u8 *buf, u8 type, u16 seq, const u8 *body, u16 len)
{
    u16 i, crc;

    buf[0] = 'A';
    buf[1] = '2';
    buf[2] = type;
    buf[3] = 0;
    buf[4] = (u8)seq;
    buf[5] = (u8)(seq >> 8);
    buf[6] = (u8)len;
    buf[7] = (u8)(len >> 8);
    for (i = 0; i < len; i++)
        buf[PX_HEADER + i] = body[i];
    crc = px_crc16(hi, lo, 0xFFFFu, buf, (u16)(PX_HEADER + len));
    buf[PX_HEADER + len] = (u8)crc;
    buf[PX_HEADER + len + 1] = (u8)(crc >> 8);
    return (u16)(PX_HEADER + len + PX_TRAILER);
}

/* Is BUF (N bytes: one whole datagram) a packet? 0 = yes; else why not:
 * 1 short, 2 magic, 3 length does not match the datagram, 4 CRC. */
static inline u8 px_check(const u8 *hi, const u8 *lo, const u8 *buf, u16 n)
{
    u16 len, crc;

    if (n < PX_HEADER + PX_TRAILER)
        return 1;
    if (buf[0] != 'A' || buf[1] != '2')
        return 2;
    len = (u16)(buf[6] | buf[7] << 8);
    if ((u16)(PX_HEADER + len + PX_TRAILER) != n)
        return 3;
    crc = px_crc16(hi, lo, 0xFFFFu, buf, (u16)(PX_HEADER + len));
    if (buf[PX_HEADER + len] != (u8)crc || buf[PX_HEADER + len + 1] != (u8)(crc >> 8))
        return 4;
    return 0;
}

#endif
