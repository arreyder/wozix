/* prodoscp -- read a ProDOS 8 volume and copy files out (A2-1153).
 *
 *   prodoscp ls  <dev|img> [dir]     list a directory (default /)
 *   prodoscp cat <dev|img> <path>    stream one file to stdout
 *   prodoscp get <dev|img> <src> <dst>  copy one file out (O_EXCL)
 *
 * 512-byte blocks. Seedling, sapling and tree files, subdirectories,
 * case-insensitive names (the high bit is masked), sparse index pointers
 * read as zero blocks. Read-only: no writer, no kernel bytes, static
 * buffers only so the soft stack stays flat. The directory layout follows
 * internal/prodos/prodos.go: block [0:2] prev, [2:4] next, entries from
 * +4, entry length/entries-per-block in the header entry's +0x1F/+0x20.
 */
#include <ctype.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define BLK   512
#define EOFF  0x27                 /* directory entry length */
#define SUBD  0xD                  /* storage type: subdirectory */
/* header (entry 0) fields */
#define H_ENTL  0x1F
#define H_PER   0x20
/* file entry fields */
#define E_STOR  0x00
#define E_NAME  0x01
#define E_TYPE  0x10
#define E_KEY   0x11
#define E_USED  0x13
#define E_EOF   0x15
#define E_AUX   0x1F

static unsigned char dir[BLK], idx[BLK], sub[BLK], dat[BLK], ent[EOFF];
static int fd;
static char vol[16];

static unsigned le16(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static int rd(unsigned long block, unsigned char *p) {
    long at = (long)block * BLK;
    unsigned n = 0;
    if (lseek(fd, at, SEEK_SET) != at) return -1;
    while (n < BLK) {
        int k = read(fd, p + n, BLK - n);
        if (k <= 0) return -1;
        n += (unsigned)k;
    }
    return 0;
}

static void name_of(const unsigned char *e, char *out) {
    unsigned i, n = e[0] & 0x0F;
    if (n > 15) n = 15;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)(e[E_NAME + i] & 0x7F);
        out[i] = (char)(c ? c : '?');
    }
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

static int same(const char *a, const char *b) {
    while (*a && *b) {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

static const char *kind_of(const unsigned char *e) {
    static char code[5];
    if ((e[E_STOR] >> 4) == SUBD) return "DIR";
    switch (e[E_TYPE]) {           /* the standard ProDOS file types */
    case 0x00:
    case 0x04: return "TXT";
    case 0x06: return "BIN";
    case 0x0F: return "DIR";
    case 0x19: return "EXE";
    case 0xB3:
    case 0xFF: return "SYS";
    case 0xFA: return "INT";
    case 0xFC: return "BAS";
    default:
        sprintf(code, "T$%02X", e[E_TYPE]);
        return code;
    }
}

static unsigned long eof_of(const unsigned char *e) {
    return (unsigned long)e[E_EOF] | ((unsigned long)e[E_EOF + 1] << 8) |
           ((unsigned long)e[E_EOF + 2] << 16);
}

/* header entry of a directory block: entry length and entries per block */
static int meta(const unsigned char *b, unsigned *per) {
    unsigned entl = b[4 + H_ENTL], p = b[4 + H_PER];
    if (entl != EOFF || p == 0 || 4u + entl * p > BLK) return -1;
    *per = p;
    return 0;
}

/* Walk the directory whose key block is key; on a name match copy the
 * entry to ent and return 0, 1 when absent, -1 on a bad image. */
static int find_in(unsigned key, const char *want) {
    unsigned blk = key, steps = 0, per = 0, i;
    int first = 1;
    while (blk) {
        if (steps++ > 512 || rd(blk, dir)) return -1;
        if (first) {
            if (meta(dir, &per)) return -1;   /* only block one has a header */
            first = 0;
        }
        for (i = 0; i < per; i++) {
            const unsigned char *e = dir + 4 + i * EOFF;
            unsigned st = e[E_STOR] >> 4;
            char name[16];
            if (st == 0 || st == SUBD + 1 || st == SUBD + 2) continue;
            name_of(e, name);
            if (same(name, want)) { memcpy(ent, e, EOFF); return 0; }
        }
        blk = le16(dir + 2);
    }
    return 1;
}

/* Resolve a '/'-separated path from the volume directory (key 2). */
static int resolve(const char *path, unsigned char *out) {
    char comp[16];
    unsigned key = 2;
    while (*path == '/') path++;
    if (!*path) return -1;
    for (;;) {
        unsigned n = 0, rc;
        while (*path && *path != '/' && n < 15) comp[n++] = *path++;
        comp[n] = 0;
        while (*path == '/') path++;
        rc = find_in(key, comp);
        if (rc) return (int)rc;
        if (*path) {
            if ((ent[E_STOR] >> 4) != SUBD) return -1;
            key = le16(ent + E_KEY);
            if (!key) return -1;
        } else {
            memcpy(out, ent, EOFF);
            return 0;
        }
    }
}

static int list_dir(unsigned key) {
    unsigned blk = key, steps = 0, per = 0, i;
    int first = 1;
    while (blk) {
        if (steps++ > 512 || rd(blk, dir)) return -1;
        if (first) {
            if (meta(dir, &per)) return -1;   /* only block one has a header */
            first = 0;
        }
        for (i = 0; i < per; i++) {
            const unsigned char *e = dir + 4 + i * EOFF;
            unsigned st = e[E_STOR] >> 4;
            char name[16];
            if (st == 0 || st == SUBD + 1 || st == SUBD + 2) continue;
            name_of(e, name);
            printf("%-3s %5u %8lu %s\n", kind_of(e), le16(e + E_USED),
                   (unsigned long)eof_of(e), name);
        }
        blk = le16(dir + 2);
    }
    return 0;
}

static int put_blk(const unsigned char *p, unsigned n, int out) {
    if (out < 0) {
        if (fwrite(p, 1, n, stdout) != n) return -1;
        return 0;
    }
    while (n) {
        int k = write(out, p, n);
        if (k <= 0) return -1;
        p += k; n -= (unsigned)k;
    }
    return 0;
}

/* One data block at ptr; a zero pointer is 512 sparse bytes. */
static int leaf(unsigned ptr, unsigned long *rem, int out) {
    unsigned n = *rem < BLK ? (unsigned)*rem : BLK;
    if (!ptr) {
        static const unsigned char zero[BLK];
        if (put_blk(zero, n, out)) return -1;
    } else {
        if (rd(ptr, dat) || put_blk(dat, n, out)) return -1;
    }
    *rem -= n;
    return 0;
}

static int index_block(unsigned blk, unsigned long *rem, int out, int tree) {
    unsigned i;
    if (!blk) {                    /* sparse: 256 zero pointers */
        for (i = 0; i < 256 && *rem; i++)
            if (tree) { unsigned j; unsigned long r2 = *rem;
                for (j = 0; j < 256 && r2; j++)
                    if (leaf(0, &r2, out)) return -1;
                *rem = r2;
            } else if (leaf(0, rem, out)) return -1;
        return 0;
    }
    {
        /* the tree and index levels need their own buffers: the recursive
         * call would otherwise overwrite the pointer list being walked */
        unsigned char *tab = tree ? idx : sub;
        if (rd(blk, tab)) return -1;
        for (i = 0; i < 256 && *rem; i++) {
            unsigned ptr = (unsigned)tab[i] | ((unsigned)tab[256 + i] << 8);
            if (tree) {
                if (index_block(ptr, rem, out, 0)) return -1;
            } else if (leaf(ptr, rem, out)) return -1;
        }
    }
    return 0;
}

static int emit(const unsigned char *e, int out) {
    unsigned st = e[E_STOR] >> 4, key = le16(e + E_KEY);
    unsigned long rem = eof_of(e);
    if (st != 1 && st != 2 && st != 3) return -2;
    if (!rem) return 0;
    if (st == 1) return leaf(key, &rem, out);
    if (st == 2) return index_block(key, &rem, out, 0);
    return index_block(key, &rem, out, 1);
}

int main(int argc, char **argv) {
    unsigned char e[EOFF];
    const char *cmd, *dev, *path = "", *dirarg = "";
    int out = -1, rc = 1;
    if (argc < 3 || (strcmp(argv[1], "ls") && strcmp(argv[1], "cat") &&
                     strcmp(argv[1], "get"))) {
        fprintf(stderr, "usage: prodoscp ls <dev|img> [dir] | "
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
    while (*dirarg == '/') dirarg++;
    if (*dirarg) path = dirarg;
    fd = open(dev, O_RDONLY);
    if (fd < 0) { perror(dev); return 1; }
    if (rd(2, dir) || (dir[4 + E_STOR] >> 4) != 0xF) {
        fprintf(stderr, "prodoscp: not a ProDOS volume: %s\n", dev);
        goto done;
    }
    name_of(dir + 4, vol);
    if (!strcmp(cmd, "ls")) {
        unsigned key = 2;
        if (*path) {
            if (resolve(path, e)) {
                fprintf(stderr, "prodoscp: not found: %s\n", dirarg);
                goto done;
            }
            if ((e[E_STOR] >> 4) != SUBD || !(key = le16(e + E_KEY))) {
                fprintf(stderr, "prodoscp: not a directory: %s\n", dirarg);
                goto done;
            }
            printf("/%s/%s\n", vol, dirarg);
        } else {
            printf("/%s/\n", vol);
        }
        if (list_dir(key)) { fprintf(stderr, "prodoscp: bad directory\n"); goto done; }
        rc = 0;
    } else if (!strcmp(cmd, "cat")) {
        if (resolve(path, e)) {
            fprintf(stderr, "prodoscp: not found: %s\n", path);
            goto done;
        }
        rc = emit(e, -1) == 0 ? 0 : 1;
        if (rc) fprintf(stderr, "prodoscp: cannot read %s\n", path);
    } else {
        if (resolve(path, e)) {
            fprintf(stderr, "prodoscp: not found: %s\n", path);
            goto done;
        }
        if ((e[E_STOR] >> 4) < 1 || (e[E_STOR] >> 4) > 3) {
            fprintf(stderr, "prodoscp: %s: storage type %u is not a plain file\n",
                    path, e[E_STOR] >> 4);
            goto done;
        }
        out = open(argv[4], O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (out < 0) { perror(argv[4]); goto done; }
        if (emit(e, out)) {
            fprintf(stderr, "prodoscp: cannot read %s\n", path);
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
