/* core.c -- see core.h. Sector numbers are 16 bit: the boot volume is at
 * most 32 MiB, one SmartPort unit. */
#include "core.h"

static u16 get16(const u8 *p)
{
    return (u16)(p[0] | ((u16)p[1] << 8));
}

/* ---- boot options ------------------------------------------------------ */

/* The word at s[0..n) equals w? */
static u8 word_is(const char *s, u8 n, const char *w)
{
    while (n && *w && *s == *w)
        s++, w++, n--;
    return !n && !*w;
}

/* Rates a 6551 on the SSC can make, by control-register code. The words
 * are parsed numerically (A2-1155: drops the baud_words table so the
 * 128K-image selection fits Stage-2); only the exact rates above are
 * accepted, leading zeros rejected as before. */
static const u32 bauds[16] = {
    115200UL, 50, 75, 109, 134, 150, 300, 600,
    1200, 1800, 2400, 3600, 4800, 7200, 9600, 19200
};

static u8 set_baud(const char *s, u8 n, struct bootopts *o)
{
    u32 v = 0;
    u8 i;

    if (!n || (n > 1 && s[0] == '0'))
        return 0;
    for (; n; n--, s++) {
        if ((u8)*s < '0' || (u8)*s > '9')
            return 0;
        v = v * 10 + (u32)((u8)*s - '0');
    }
    for (i = 0; i < 16; i++) {
        if (bauds[i] == v) {
            o->baud = v;
            o->baud_code = i;
            return 1;
        }
    }
    return 0;
}

void opts_parse(const char *line, struct bootopts *o)
{
    while (*line) {
        const char *w = line;
        u8 n = 0;

        if ((u8)*line <= ' ') {
            line++;
            continue;
        }
        while ((u8)*line > ' ') {
            line++;
            if (n < 255)
                n++;
        }
        if (word_is(w, n, "single"))
            o->flags |= BIF_SINGLE;
        else if (word_is(w, n, "quiet"))
            o->flags = (u8)((o->flags & ~BIF_VERBOSE) | BIF_QUIET);
        else if (word_is(w, n, "verbose"))
            o->flags = (u8)((o->flags & ~BIF_QUIET) | BIF_VERBOSE);
        else if (word_is(w, n, "console=serial"))
            o->flags |= BIF_SERIAL;
        else if (word_is(w, n, "console=crt"))
            o->flags &= (u8)~BIF_SERIAL;
        else if (word_is(w, n, "cols=80"))
            o->cols = 80;
        else if (word_is(w, n, "cols=40"))
            o->cols = 40;
        else if (word_is(w, n, "timer=off"))
            o->flags |= BIF_TIMER_OFF;
        else if (word_is(w, n, "timer=auto"))
            o->flags &= (u8)~BIF_TIMER_OFF;
        else if (n > 6 && word_is(w, 6, "nodrv="))
            ; /* the kernel's (__init's loader): nodrv=NAME, nodrv=all; the line
               * travels in BI_CMDLINE (A2-928, A2-929) */
        else if (!(n > 5 && word_is(w, 5, "baud=") &&
                   set_baud(w + 5, (u8)(n - 5), o)))
            o->unknown++;
    }
}

/* ---- Minix v2 ----------------------------------------------------------- */

#define SUPER_SECTOR 2          /* 1 KiB block 1 */
#define ROOT_INO     1
#define S_IFMT       0xF000
#define S_IFDIR      0x4000
#define S_IFREG      0x8000

static u16 itab;                /* first sector of the inode table */
static u16 ninodes;
static u8 dirsize;              /* 16 or 32 */

u8 mx_mount(u8 *meta)
{
    u16 magic;

    if (a2b_read(SUPER_SECTOR, meta))
        return MX_EREAD;
    magic = get16(meta + 16);
    if (magic == 0x2468)
        dirsize = 16;
    else if (magic == 0x2478)
        dirsize = 32;
    else
        return MX_ENOFS;
    if (get16(meta + 10))               /* zone size other than 1 KiB */
        return MX_ENOFS;
    ninodes = get16(meta);
    itab = (u16)((2 + get16(meta + 4) + get16(meta + 6)) << 1);
    return MX_OK;
}

/* Inode `ino` into *f. */
static u8 mx_inode(u16 ino, struct mxfile *f, u8 *meta)
{
    const u8 *d;
    u8 i;

    if (!ino || ino > ninodes)
        return MX_ENOENT;
    ino--;
    if (a2b_read((u16)(itab + (ino >> 3)), meta))       /* 8 to a sector */
        return MX_EREAD;
    d = meta + (u16)((ino & 7) << 6);
    f->mode = get16(d);
    {
        u16 lo = get16(d + 8), hi = get16(d + 10);

        if (hi >= 0x01FF)                               /* 32 MiB */
            return MX_ENOFS;
        f->last = (u16)(((lo - 1) & 511) + 1);
        f->sectors = (u16)((hi << 7) + (lo >> 9) + ((lo & 511) != 0));
    }
    for (i = 0; i < 8; i++) {
        if (get16(d + 24 + 4 * i + 2))                  /* past 32 MiB */
            return MX_ENOFS;
        f->zone[i] = get16(d + 24 + 4 * i);
    }
    return MX_OK;
}

u8 mx_sector(const struct mxfile *f, u16 n, u8 *buf, u8 *meta)
{
    u16 block = n >> 1, zone;

    if (block < 7) {
        zone = f->zone[block];
    } else {
        block -= 7;
        if (block >= 256)
            return MX_ETOOBIG;
        zone = 0;
        if (f->zone[7]) {               /* 128 pointers to a sector */
            if (a2b_read((u16)((f->zone[7] << 1) + (block >> 7)), meta))
                return MX_EREAD;
            zone = get16(meta + (u16)((block & 127) << 2));
        }
    }
    if (!zone) {                        /* a hole */
        u16 i;

        for (i = 0; i < 512; i++)
            buf[i] = 0;
        return MX_OK;
    }
    return a2b_read((u16)((zone << 1) + (n & 1)), buf) ? MX_EREAD : MX_OK;
}

/* Replace *dir with the entry `name[0..len)` inside it. */
static u8 mx_step(struct mxfile *dir, const char *name, u8 len, u8 *meta)
{
    u16 sector;

    if ((dir->mode & S_IFMT) != S_IFDIR)
        return MX_ENOTDIR;
    if (len > (u8)(dirsize - 2))
        return MX_ENOENT;
    for (sector = 0; sector < dir->sectors; sector++) {
        u16 at, end = sector + 1 == dir->sectors ? dir->last : 512;
        u8 e;

        /* the directory sector and the indirect block share one buffer, so
         * an entry is acted on before anything else is read */
        e = mx_sector(dir, sector, meta, meta);
        if (e)
            return e;
        for (at = 0; at < end; at += dirsize) {
            const u8 *d = meta + at;
            u8 i;

            if (!get16(d))
                continue;
            for (i = 0; i < len && d[2 + i] == (u8)name[i]; i++)
                ;
            if (i == len && (len == (u8)(dirsize - 2) || !d[2 + len]))
                return mx_inode(get16(d), dir, meta);
        }
    }
    return MX_ENOENT;
}

u8 mx_open(const char *path, struct mxfile *f, u8 *meta)
{
    u8 e = mx_inode(ROOT_INO, f, meta);

    while (!e && *path) {
        u8 len = 0;

        if (*path == '/') {
            path++;
            continue;
        }
        while (path[len] && path[len] != '/')
            len++;
        e = mx_step(f, path, len, meta);
        path += len;
    }
    return e;
}

/* ---- kernel images ------------------------------------------------------ */

u8 a2k_check(const u8 *hdr, u8 banks, u16 sectors, u8 lc)
{
    const u8 *s = hdr + A2K_SEGS;
    u16 entry = get16(hdr + 6), need = 1, parked = 0;
    u16 lo = A2K_STAGE_LO(banks);            /* parking start: always $0800 */
    u8 n = hdr[5], inside = 0, park = A2K_PARK_BANK(banks);

    if (hdr[0] != 'A' || hdr[1] != '2' || hdr[2] != 'K' || hdr[3] != '1' ||
        hdr[4] < A2K_VERSION_1 || hdr[4] > A2K_VERSION ||
        !n || n > A2K_MAXSEG ||
        /* A version-3/4 image places its VFS and tmpfs top-relative and
         * needs four banks; a literal image (version 1/2) can boot one
         * aux bank, which is how /boot/wozix128 runs on a stock 128 KB
         * enhanced //e (P6.10). */
        (hdr[4] >= A2K_VERSION_3 ? banks < A2K_MIN_BANKS :
                                   banks != 1 && banks < A2K_MIN_BANKS))
        return MX_EBADK;
    for (; n; n--, s += A2K_SEGSIZE) {
        u16 addr = get16(s + 2), len = get16(s + 4);

        if (!len)
            return MX_EBADK;
        if (s[0] == A2K_LC1) {
            /* Apple bank 1, $D000-$DFFF: version 2 only, bank byte 0, and
             * the has_lc probe must have found the card (probe -> load). */
            if (hdr[4] < A2K_VERSION_2 || !lc || s[1] ||
                addr < A2K_LC_LO || len > (u16)(A2K_LC_HI - addr))
                return MX_EBADK;
        } else if (addr >= A2K_HI || len > (u16)(A2K_HI - addr)) {
            return MX_EBADK;
        } else if (s[0] == A2K_MAIN) {
            if (addr < A2K_MAIN_LO ||
                len > (u16)(A2K_HI - lo - parked))
                return MX_EBADK;
            parked += len;
            if (entry >= addr && entry < (u16)(addr + len))
                inside = 1;
        } else if (s[0] != A2K_AUX || addr < A2K_AUX_LO ||
                   /* Version 3: 1 VFS, 2 tmpfs; version 4 adds the last
                    * record, 3, the dedicated kernel bank (A2-4230). */
                   (hdr[4] >= A2K_VERSION_3 ?
                        ((u8)(s[1] - A2K_AUX_VFS) >
                             (hdr[4] >= A2K_VERSION_4 ? 2 : 1) ||
                         (s[1] == A2K_AUX_KEXT && n != 1)) :
                        s[1] >= park)) {
            return MX_EBADK;
        }
        need += (len + 511) >> 9;
    }
    return inside && need <= sectors ? MX_OK : MX_EBADK;
}

u8 a2k_load(const struct mxfile *f, u8 banks, u16 *entry,
            struct a2k_move *moves, u8 *data, u8 *meta, u8 lc)
{
    static u8 head[A2K_MAXSEG * A2K_SEGSIZE];
    u16 sector = 1, park = A2K_STAGE_LO(banks);
    u8 i, e, n, m = 0, version;

    if ((f->mode & S_IFMT) != S_IFREG || !f->sectors)
        return MX_EBADK;
    e = mx_sector(f, 0, data, meta);
    if (e)
        return e;
    if (a2k_check(data, banks, f->sectors, lc))
        return MX_EBADK;
    *entry = get16(data + 6);
    n = data[5];
    version = data[4];
    for (i = 0; i < sizeof head; i++)
        head[i] = data[A2K_SEGS + i];
    for (i = 0; i < n; i++) {
        const u8 *s = head + i * A2K_SEGSIZE;
        u16 addr = get16(s + 2), left = get16(s + 4);
        u8 bank = s[1];

        if (s[0] == A2K_MAIN) {
            moves[m].src = park;
            moves[m].dst = addr;
            moves[m].len = left;
            m++;
            bank = A2K_PARK_BANK(banks);
            addr = park;
            park += left;
        } else if (s[0] == A2K_LC1) {
            bank = 0xFF;            /* aux_copy latches $C08B */
        } else if (version >= A2K_VERSION_3) {
            /* Top-relative (A2-1108): 1 the VFS (the top bank, banks-1),
             * 2 the tmpfs (banks-3), 3 the dedicated kernel bank (banks-4,
             * version 4, A2K_KEXT_MIN_BANKS floor).  The optional segments
             * are last, so a card without room simply stops here. */
            if (s[1] == A2K_AUX_KEXT) {
                if (banks < A2K_KEXT_MIN_BANKS)
                    break;
                bank = (u8)(banks - 4);
            } else {
                if (banks < A2K_TMPFS_BANKS && s[1] == A2K_AUX_TMPFS)
                    break;
                bank = (u8)(banks - 1 - (s[1] == A2K_AUX_TMPFS ? 2 : 0));
            }
        }
        while (left) {
            u16 now = left < 512 ? left : 512;

            e = mx_sector(f, sector++, data, meta);
            if (e)
                return e;
            a2b_copy(bank, addr, data, now);
            addr += now;
            left -= now;
        }
    }
    moves[m].len = 0;
    return MX_OK;
}
