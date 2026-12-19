/* fatcp -- read a FAT16 or FAT32 volume and copy files out (A2-1153).
 *
 *   fatcp ls  <dev|img> [dir]       list a directory (default \)
 *   fatcp cat <dev|img> <path>      stream one file to stdout
 *   fatcp get <dev|img> <src> <dst> copy one file out (O_EXCL)
 *
 * One 512-byte sector at a time from a static buffer; MBR or superfloppy
 * BPB; 8.3 names (NT lower-case bits applied, LFN entries skipped),
 * subdirectories, multi-cluster files, cluster-chain cycle detection.
 * Read-only: no writer, no kernel bytes, no heap, no big frames.
 */
#include <ctype.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SEC      512
#define ATTR_DIR 0x10
#define ATTR_VOL 0x08
#define ATTR_LFN 0x0F
#define EOC16    0xFFF8UL
#define EOC32    0x0FFFFFF8UL

static unsigned char sec[SEC];
static int fd;
static unsigned long part;
static unsigned bps, spc, root_ents;
static unsigned long reserved, fatsz, nfats, root_secs, dsk, data_lba, clusters;
static unsigned long root_cluster;
static int is32;

static unsigned le16(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}
static unsigned long le32(const unsigned char *p) {
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) |
           ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

static int rd(unsigned long lba, unsigned char *p) {
    unsigned n = 0;
    long at = (long)lba * SEC;
    if (lseek(fd, at, SEEK_SET) != at) return -1;
    while (n < SEC) {
        int k = read(fd, p + n, SEC - n);
        if (k <= 0) return -1;
        n += (unsigned)k;
    }
    return 0;
}

/* A2-1797: one-sector FAT cache.  fat_next used to lseek+read the FAT
 * sector on every hop (256 entries share a sector on FAT16); the chain
 * walk now re-reads only when the entry's sector changes.  The cache
 * lives in its own buffer (the shared `sec` holds directory/data), and
 * mount() invalidates it. */
static unsigned char fatbuf[SEC];
static unsigned long fatbuf_lba;
static int fatbuf_ok;

/* next cluster in the chain; 0 error, else the entry (EOC included) */
static unsigned long fat_next(unsigned long c) {
    unsigned long off, val, flba;
    if (c < 2 || c >= clusters + 2) return 0;
    off = (unsigned long)reserved * SEC + (is32 ? c * 4 : c * 2);
    flba = part + off / SEC;
    if (!fatbuf_ok || fatbuf_lba != flba) {
        if (rd(flba, fatbuf)) return 0;
        fatbuf_lba = flba;
        fatbuf_ok = 1;
    }
    off %= SEC;
    val = is32 ? (le32(fatbuf + off) & 0x0FFFFFFFUL) : le16(fatbuf + off);
    if (is32 ? val >= EOC32 : val >= EOC16) return 1;     /* end of chain */
    if (is32 ? val == 0x0FFFFFF7UL : val == 0xFFF7UL) return 0; /* bad */
    if (val < 2 || val >= clusters + 2) return 0;
    return val;
}

static int mount(void) {
    unsigned long i, tmp1, tmp2;
    unsigned t16;
    if (rd(0, sec)) return -1;
    part = 0;
    if (sec[510] == 0x55 && sec[511] == 0xAA) {
        for (i = 0; i < 4; i++) {
            const unsigned char *p = sec + 0x1BE + i * 16;
            unsigned t = p[4];
            if ((t == 0x01 || t == 0x04 || t == 0x06 || t == 0x0B ||
                 t == 0x0C || t == 0x0E) && le32(p + 8)) {
                part = le32(p + 8);
                break;
            }
        }
        if (part && rd(part, sec)) return -1;
    }
    bps = le16(sec + 11);
    spc = sec[13];
    reserved = le16(sec + 14);
    nfats = sec[16];
    root_ents = le16(sec + 17);
    t16 = le16(sec + 19);
    dsk = t16 ? t16 : le32(sec + 32);
    if (bps != SEC || !spc || (spc & (spc - 1)) || !reserved || !nfats || !dsk)
        return -1;
    root_secs = ((unsigned long)root_ents * 32 + SEC - 1) / SEC;
    i = le16(sec + 22);                          /* FATSz16 */
    if (i) {
        fatsz = i;
    } else if (le32(sec + 36)) {
        fatsz = le32(sec + 36);
    } else {                                     /* the FAT spec's fallback */
        tmp1 = dsk - (reserved + root_secs);
        tmp2 = 256UL * spc + nfats;
        fatsz = (tmp1 + (tmp2 / 2) - 1) / (tmp2 / 2);
    }
    if (fatsz * nfats + reserved + root_secs >= dsk) return -1;
    is32 = !root_ents && !le16(sec + 22) && le32(sec + 36);
    root_cluster = le32(sec + 44);
    if (is32 && (root_cluster < 2)) return -1;
    data_lba = part + reserved + nfats * fatsz + root_secs;
    clusters = (dsk - (reserved + nfats * fatsz + root_secs)) / spc;
    if (!is32 && clusters < 4085) return -1;     /* FAT12: not supported */
    if (clusters < 2) return -1;
    fatbuf_ok = 0;                               /* A2-1797: see fat_next */
    return 0;
}

struct walk {
    unsigned long cluster, lba, steps;
    unsigned sec_i, ent_i;
    int root16;
};

static void walk_first(struct walk *w, unsigned long first, int root) {
    memset(w, 0, sizeof *w);
    if (root && !is32) {
        w->root16 = 1;
        w->lba = part + reserved + nfats * fatsz;
        return;
    }
    w->cluster = root ? root_cluster : first;
    w->lba = data_lba + (w->cluster - 2) * spc;
}

/* 0 = entry, 1 = end, -1 = bad image */
static int walk_next(struct walk *w, unsigned char *e) {
    if (w->steps++ > (clusters + 2) * spc * 16 + root_secs * 16) return -1;
    if (w->root16) {
        if (w->sec_i >= root_secs) return 1;
        if (rd(w->lba + w->sec_i, sec)) return -1;
        memcpy(e, sec + 32 * w->ent_i, 32);
        if (++w->ent_i == 16) { w->ent_i = 0; w->sec_i++; }
        return 0;
    }
    if (w->ent_i == 16) {
        w->ent_i = 0;
        if (++w->sec_i == spc) {
            unsigned long n = fat_next(w->cluster);
            if (!n) return -1;
            if (n == 1) return 1;
            w->cluster = n;
            w->sec_i = 0;
            w->lba = data_lba + (n - 2) * spc;
        }
    }
    if (rd(w->lba + w->sec_i, sec)) return -1;
    memcpy(e, sec + 32 * w->ent_i, 32);
    w->ent_i++;
    return 0;
}

static void name_of(const unsigned char *e, char *out) {
    unsigned i, n = 0;
    for (i = 0; i < 8; i++) {
        unsigned char c = e[i];
        if (c == ' ') break;
        out[n++] = (char)((e[12] & 0x08) ? tolower(c) : c);
    }
    if (e[8] != ' ') {
        out[n++] = '.';
        for (i = 8; i < 11; i++) {
            unsigned char c = e[i];
            if (c == ' ') break;
            out[n++] = (char)((e[12] & 0x10) ? tolower(c) : c);
        }
    }
    out[n] = 0;
}

static int same(const char *a, const char *b) {
    while (*a && *b) {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

static int live(const unsigned char *e) {
    if (!e[0] || e[0] == 0xE5 || e[11] == ATTR_LFN || (e[11] & ATTR_VOL))
        return 0;
    if ((e[11] & ATTR_DIR) && e[0] == '.' &&          /* "." and ".." */
        (e[1] == ' ' || (e[1] == '.' && e[2] == ' ')))
        return 0;
    return 1;
}

static unsigned long first_cluster(const unsigned char *e) {
    unsigned long c = le16(e + 26);
    if (is32) c |= (unsigned long)le16(e + 20) << 16;
    return c;
}

/* find name in the directory first/root; 0 found (e is the entry) */
static int find_in(unsigned long first, int root, const char *want,
                   unsigned char *e) {
    struct walk w;
    int rc;
    char nm[13];
    walk_first(&w, first, root);
    while ((rc = walk_next(&w, e)) == 0) {
        if (!live(e)) continue;
        name_of(e, nm);
        if (same(nm, want)) return 0;
    }
    return rc ? rc : 1;
}

static int resolve(const char *path, unsigned char *e) {
    char comp[13];
    unsigned long first = 0;
    int root = 1, rc;
    while (*path == '/' || *path == '\\') path++;
    if (!*path) return -1;
    for (;;) {
        unsigned n = 0;
        while (*path && *path != '/' && *path != '\\' && n < 12)
            comp[n++] = *path++;
        comp[n] = 0;
        while (*path == '/' || *path == '\\') path++;
        rc = find_in(first, root, comp, e);
        if (rc) return rc;
        if (*path) {
            if (!(e[11] & ATTR_DIR)) return -1;
            first = first_cluster(e);
            if (!first) return -1;
            root = 0;
        } else {
            return 0;
        }
    }
}

/* A2-1797: ls lines assembled in a 512 B buffer (one write per flush)
 * instead of a printf per entry; byte-identical to "%c %8lu %s\n". */
static char lsbuf[512];
static unsigned lslen;

static void ls_flush(void) {
    /* fwrite (not raw write): main's printf("\\%s\n") header is still
     * in the stdio buffer when list_dir runs; a raw write would jump
     * ahead of it and reorder the output. */
    if (lslen) {
        if (fwrite(lsbuf, 1, lslen, stdout) != lslen) {}
        lslen = 0;
    }
}

static int list_dir(unsigned long first, int root) {
    struct walk w;
    unsigned char e[32];
    int rc;
    char nm[13];
    walk_first(&w, first, root);
    while ((rc = walk_next(&w, e)) == 0) {
        unsigned long sz;
        char dig[11];
        int nd = 0, i;
        unsigned nl;
        if (!live(e)) continue;
        name_of(e, nm);
        if (lslen > sizeof lsbuf - 24)
            ls_flush();
        lsbuf[lslen++] = (e[11] & ATTR_DIR) ? 'd' : '-';
        lsbuf[lslen++] = ' ';
        sz = (unsigned long)le32(e + 28);
        do {
            dig[nd++] = (char)('0' + (int)(sz % 10UL));
            sz /= 10UL;
        } while (sz);
        for (i = nd; i < 8; ++i)
            lsbuf[lslen++] = ' ';
        while (nd > 0)
            lsbuf[lslen++] = dig[--nd];
        lsbuf[lslen++] = ' ';
        nl = 0;
        while (nm[nl])
            lsbuf[lslen++] = nm[nl++];
        lsbuf[lslen++] = '\n';
    }
    ls_flush();
    return rc < 0 ? -1 : 0;
}

static int put(const unsigned char *p, unsigned n, int out) {
    if (out < 0) return fwrite(p, 1, n, stdout) == n ? 0 : -1;
    while (n) {
        int k = write(out, p, n);
        if (k <= 0) return -1;
        p += k; n -= (unsigned)k;
    }
    return 0;
}

static int emit(const unsigned char *e, int out) {
    unsigned long rem = le32(e + 28), c = first_cluster(e), hops = 0;
    if (!rem) return 0;
    if (!c) return -1;                          /* nonzero size, no cluster */
    while (rem) {
        unsigned long chunk = rem < spc * SEC ? rem : spc * SEC, off = 0;
        if (!c || c >= clusters + 2 || hops++ > clusters + 2) return -1;
        while (off < chunk) {
            unsigned k = (unsigned)((chunk - off) < SEC ? (chunk - off) : SEC);
            if (rd(data_lba + (c - 2) * spc + off / SEC, sec)) return -1;
            if (put(sec, k, out)) return -1;
            off += k;
        }
        rem -= chunk;
        if (!rem) {
            /* the chain must end where the file size does: a longer chain
             * or a loop is a corrupt image, not silently duplicated data */
            return fat_next(c) == 1 ? 0 : -1;
        }
        c = fat_next(c);
        if (c == 1) return -1;                  /* chain ended early */
    }
    return 0;
}

int main(int argc, char **argv) {
    unsigned char e[32];
    const char *cmd, *dev, *path = "", *dirarg = "";
    int out = -1, rc = 1;
    if (argc < 3 || (strcmp(argv[1], "ls") && strcmp(argv[1], "cat") &&
                     strcmp(argv[1], "get"))) {
        fprintf(stderr, "usage: fatcp ls <dev|img> [dir] | "
                        "cat <dev|img> <path> | get <dev|img> <src> <dst>\n");
        return 2;
    }
    cmd = argv[1];
    dev = argv[2];
    if (!strcmp(cmd, "ls")) {
        if (argc == 4) dirarg = argv[3];
        else if (argc != 3) return 2;
    } else if (!strcmp(cmd, "cat")) {
        if (argc != 4) return 2;
        path = argv[3];
    } else {
        if (argc != 5) return 2;
        path = argv[3];
    }
    while (*dirarg == '/' || *dirarg == '\\') dirarg++;
    if (*dirarg) path = dirarg;
    fd = open(dev, O_RDONLY);
    if (fd < 0) { perror(dev); return 1; }
    if (mount()) {
        fprintf(stderr, "fatcp: not a FAT16/FAT32 volume: %s\n", dev);
        goto done;
    }
    if (!strcmp(cmd, "ls")) {
        unsigned long first = 0;
        int root = 1;
        if (*path) {
            if (resolve(path, e)) {
                fprintf(stderr, "fatcp: not found: %s\n", dirarg);
                goto done;
            }
            if (!(e[11] & ATTR_DIR)) {
                fprintf(stderr, "fatcp: not a directory: %s\n", dirarg);
                goto done;
            }
            first = first_cluster(e);
            if (!first) { fprintf(stderr, "fatcp: bad directory\n"); goto done; }
            root = 0;
        }
        printf("\\%s\n", dirarg);
        if (list_dir(first, root)) { fprintf(stderr, "fatcp: bad directory\n"); goto done; }
        rc = 0;
    } else if (!strcmp(cmd, "cat")) {
        if (resolve(path, e)) {
            fprintf(stderr, "fatcp: not found: %s\n", path);
            goto done;
        }
        if (e[11] & ATTR_DIR) {
            fprintf(stderr, "fatcp: is a directory: %s\n", path);
            goto done;
        }
        rc = emit(e, -1) ? 1 : 0;
        if (rc) fprintf(stderr, "fatcp: cannot read %s\n", path);
    } else {
        if (resolve(path, e)) {
            fprintf(stderr, "fatcp: not found: %s\n", path);
            goto done;
        }
        if (e[11] & ATTR_DIR) {
            fprintf(stderr, "fatcp: is a directory: %s\n", path);
            goto done;
        }
        out = open(argv[4], O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (out < 0) { perror(argv[4]); goto done; }
        if (emit(e, out)) {
            fprintf(stderr, "fatcp: cannot read %s\n", path);
            close(out); unlink(argv[4]); goto done;
        }
        if (close(out)) { perror(argv[4]); unlink(argv[4]); goto done; }
        out = -1;
        rc = 0;
    }
done:
    if (out >= 0) close(out);
    close(fd);
    return rc;
}
