/* dir_host_test.c -- host test for the SDK directory reader
 * (sdk/maux/common/dir.c) against the synthesized ProDOS directory blocks a
 * direct-boot kernel serves (os/maux/direct/pdos.c).  A2-1920.
 *
 * The blocks are built by hand in a temp file and read through the real
 * opendir()/readdir()/closedir() and maux_opendir()/maux_readdir() paths:
 *
 *   * narrow: the standard 39-byte entry, 13 per block, names up to 15
 *     characters (a real ProDOS volume, or a Minix directory of short names);
 *   * wide: the A2-1920 extension -- a directory holding a Minix name longer
 *     than 15 characters is synthesized with 56-byte entries, e[39] = full
 *     length (16..30), e[40..54] = characters 16..30, 9 per block;
 *   * boundary lengths 1, 14, 15, 16, 17 ("cogs-ab-bench.msh"), 29, 30;
 *   * multi-block walking with the wide geometry (block 0 holds 8 entries,
 *     every later block 9).
 *
 * Exit 0 with "dir-host: PASS (N checks)" only when every name comes back
 * whole; the A2-1920 driver script also runs this binary against the base
 * revision of dir.c and requires it to fail there (the pre-fix reader
 * truncates every wide name at 15 characters).
 */
#include <dirent.h>
#include <maux.h>       /* maux_opendir()/maux_readdir(): the same reader */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The SDK internal symbols dir.c references.  By default maux_mkpath
 * reports failure (a nonzero error), so ordinary fixture opens never take
 * the synthetic-directory path.  The A2-3139 check turns it on and drives
 * SYS_VROOT op 5 both ways. */
unsigned char maux_path[65];
int _errno;                     /* the SDK errno.h maps errno to this */
static int fake_mkpath;
static unsigned fake_syscall_a_ret = 0x100;     /* error bit set by default */
unsigned char maux_mkpath(unsigned char *dst, const char *name)
{
    size_t n;
    if (!fake_mkpath)
        return 0x01;
    n = strlen(name);
    if (n > 64)
        n = 64;
    dst[0] = (unsigned char)n;
    memcpy(dst + 1, name, n);
    return 0;
}
/* A2-3765: optional fake PD_GETDENTS ($DC) backend. plus records are
 * synthesized from gd_table; gd_cursor is the mock's pd-cursor (the
 * test resets it across rewinddir, whose lseek is host-libc here). */
static int fake_gd;
static unsigned gd_cursor;
static int gd_fake_mode;      /* 0 normal, 1 truncated, 2 namelen 31,
                                 3 oversize count, 4 error code */
static int gd_err;
static unsigned gd_per_call;  /* max rows per batch (0 = all) */
struct gd_row {
    unsigned ino, mode, gid, size, blocks;
    const char *name;
};
static const struct gd_row gd_table[] = {
    { 42, 0100755, 7, 513, 2, "alpha" },                    /* reg+exec */
    { 43, 0040755, 0, 0, 1, "dir1" },                       /* dir */
    { 44, 0010644, 3, 0, 1, "abcdefghijklmnopqrstuvwxyz1234" }, /* fifo, 30 */
};
#define GD_NROW ((int)(sizeof(gd_table) / sizeof(gd_table[0])))

static void gd_put16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static unsigned char fake_getdents(unsigned char *parm)
{
    unsigned char *buf;
    unsigned off = 0;
    unsigned start = gd_cursor;
    if (!fake_gd)
        return 0xE2;                /* ERR_NOSYS: legacy fallback */
    if (gd_fake_mode == 4)
        return (unsigned char)gd_err;
    if (gd_fake_mode == 3) {          /* transferred count over buffer */
        parm[7] = 0x58;               /* 600 > 512 */
        parm[8] = 0x02;
        return 0;
    }
    if (gd_fake_mode == 1) {          /* truncated record: 10 bytes */
        unsigned char *buf;
        memcpy(&buf, parm + 2, sizeof buf);
        gd_put16(buf, 99);
        gd_put16(buf + 2, 0100644);
        gd_put16(buf + 6, 0);
        parm[7] = 10;
        parm[8] = 0;
        gd_cursor++;
        return 0;
    }
    if (gd_fake_mode == 2) {          /* namelen 31 record */
        unsigned char *buf;
        unsigned i;
        memcpy(&buf, parm + 2, sizeof buf);
        gd_put16(buf, 99);
        gd_put16(buf + 2, 0100644);
        gd_put16(buf + 6, 0);
        buf[20] = 31;
        for (i = 0; i < 31; i++)
            buf[21 + i] = 'x';
        parm[7] = 52;
        parm[8] = 0;
        gd_cursor++;
        return 0;
    }
    memcpy(&buf, parm + 2, sizeof buf);   /* LP64 host-test bridge */
    while (gd_cursor < (unsigned)GD_NROW &&
           (!gd_per_call || gd_cursor - start < gd_per_call)) {
        const struct gd_row *r = &gd_table[gd_cursor];
        unsigned nl = (unsigned)strlen(r->name);
        unsigned char *p = buf + off;
        gd_put16(p, r->ino);
        gd_put16(p + 2, r->mode);
        gd_put16(p + 4, 0);         /* uid */
        gd_put16(p + 6, r->gid);
        gd_put16(p + 8, 1);         /* nlink */
        p[10] = (unsigned char)r->size;
        p[11] = (unsigned char)(r->size >> 8);
        p[12] = (unsigned char)(r->size >> 16);
        p[13] = (unsigned char)(r->size >> 24);
        gd_put16(p + 14, r->blocks);
        p[16] = p[17] = p[18] = p[19] = 0;  /* mtime */
        p[20] = (unsigned char)nl;
        memcpy(p + 21, r->name, nl);
        off += 21 + nl;
        gd_cursor++;
    }
    parm[7] = (unsigned char)off;
    parm[8] = (unsigned char)(off >> 8);
    return 0;
}

unsigned char maux_syscall(unsigned char call, void *parm)
{
    if (call == 0xDC)
        return fake_getdents((unsigned char *)parm);
    return 0xE2;                /* ERR_NOSYS */
}
unsigned maux_syscall_a(unsigned char call, void *parm)
{
    (void)call;
    (void)parm;
    return fake_syscall_a_ret;
}

static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    if (ok) {
        printf("  ok   %s\n", what);
    } else {
        failures++;
        printf("  FAIL %s\n", what);
    }
}

#define BLK 512
#define NARROW_ENTRY 39
#define NARROW_PER 13
#define WIDE_ENTRY 56
#define WIDE_PER 9

/* Entry names used by the fixtures; the wide list mixes the boundary lengths
 * with five more long names so the second block is exercised. */
static const char *wide_names[] = {
    "a",
    "abcdefghijklmn",               /* 14 */
    "abcdefghijklmno",              /* 15 */
    "abcdefghijklmnop",             /* 16 */
    "cogs-ab-bench.msh",            /* 17: the live //e failure */
    "abcdefghijklmnopqrstuvwxyz123",  /* 29 */
    "abcdefghijklmnopqrstuvwxyz1234", /* 30 */
    "longname-00-tail.dat",
    "longname-01-tail.dat",
    "longname-02-tail.dat",
    "longname-03-tail.dat",
    "longname-04-tail.dat",
};
#define NWIDE ((int)(sizeof(wide_names) / sizeof(wide_names[0])))

/* One synthesized entry at e.  The kernel writes the same fields:
 * storage/name-length, name, type, blocks, EOF, case word, aux; the wide
 * continuation is e[39] (full length) and e[40..] (chars 16..). */
static void put_entry(unsigned char *e, int entry, const char *name, int idx)
{
    unsigned len = (unsigned)strlen(name), i;
    unsigned n = len > 15u ? 15u : len;

    for (i = 0; i < n; i++)
        e[1 + i] = (unsigned char)name[i];
    e[0] = (unsigned char)(0x10 | n);            /* storage 1, name length */
    e[0x10] = 0x04;                              /* file type */
    e[0x13] = 1;                                 /* blocks */
    e[0x14] = 0;
    e[0x15] = (unsigned char)(idx + 1);          /* EOF, distinct per entry */
    e[0x1D] = 0x80;                              /* case word valid, verbatim */
    e[0x1F] = (unsigned char)idx;
    if (entry >= 40 && len > 15u) {
        e[39] = (unsigned char)len;
        for (i = 15; i < len; i++)
            e[40 + i - 15] = (unsigned char)name[i];
    }
}

/* Write a directory of nnames entries with the given geometry (entry length
 * and entries per block); the first block holds per-1 entries after its
 * header, later blocks per.  Returns the number of 512-byte blocks. */
static int write_dir(const char *path, const char **names, int nnames,
                     int entry, int per)
{
    FILE *f = fopen(path, "wb");
    unsigned char blk[BLK];
    int done = 0, k = 0;

    if (!f)
        return -1;
    while (done < nnames) {
        int slot = k ? 0 : 1, cap = k ? per : per - 1, i;

        memset(blk, 0, sizeof blk);
        blk[4] = 0xE4;                           /* header: storage $E, "ROOT" */
        memcpy(blk + 5, "ROOT", 4);
        blk[4 + 0x1F] = (unsigned char)entry;    /* header entry length */
        blk[4 + 0x20] = (unsigned char)per;      /* entries per block */
        blk[4 + 0x21] = (unsigned char)nnames;
        blk[4 + 0x22] = (unsigned char)(nnames >> 8);
        blk[4 + 0x1D] = 0x80;
        for (i = 0; i < cap && done < nnames; i++, done++, slot++)
            put_entry(blk + 4 + (unsigned)entry * (unsigned)slot,
                      entry, names[done], done);
        if (fwrite(blk, 1, sizeof blk, f) != sizeof blk) {
            fclose(f);
            return -1;
        }
        k++;
    }
    fclose(f);
    return k;
}

/* Read every name through the POSIX entry points and join them with '\n'. */
static int read_names(const char *path, char *out, unsigned cap)
{
    DIR *d = opendir(path);
    struct dirent *de;
    unsigned used = 0;

    out[0] = 0;
    if (!d)
        return -1;
    while ((de = readdir(d)) != 0) {
        unsigned n = (unsigned)strlen(de->d_name);

        if (used + n + 2 > cap) {
            closedir(d);
            return -2;
        }
        memcpy(out + used, de->d_name, n);
        used += n;
        out[used++] = '\n';
        out[used] = 0;
    }
    closedir(d);
    return 0;
}

int main(void)
{
    char path[256], got[4096];
    const char *narrow[] = { "abc", "abcdefghijklmno", "a2345678901234" };
    char expect[4096];
    unsigned i;
    int n;

    snprintf(path, sizeof path, "%s/dir-host-%ld.dat", "/tmp",
             (long)getpid());

    /* --- narrow geometry: standard ProDOS entries --------------------- */
    n = write_dir(path, narrow, 3, NARROW_ENTRY, NARROW_PER);
    check(n == 1, "narrow fixture is one block");
    check(read_names(path, got, sizeof got) == 0, "narrow directory opens");
    check(!strcmp(got, "abc\nabcdefghijklmno\na2345678901234\n"),
          "narrow names (1, 15, 14) come back whole");
    {
        DIR *d = opendir(path);
        struct dirent *de;

        if (d) {
            de = readdir(d);
            check(de && strlen(de->d_name) == 3 && !strcmp(de->d_name, "abc"),
                  "narrow d_name is NUL-terminated");
            while ((de = readdir(d)) != 0)
                ;
            rewinddir(d);
            de = readdir(d);
            check(de && !strcmp(de->d_name, "abc"), "rewinddir restarts");
            closedir(d);
        } else {
            check(0, "narrow directory reopens");
        }
    }

    /* --- A2-3139: a successful op 5 answer of 0 is ordinary ----------- */
    {
        DIR *d;
        struct dirent *de;

        fake_mkpath = 1;
        fake_syscall_a_ret = 0;         /* SYS_VROOT op 5: ordinary path */
        d = opendir("/");
        if (d)
            closedir(d);
        check(d == 0, "op 5 success 0 for / is ordinary, not synthetic root");
        fake_syscall_a_ret = 0x100;     /* error bit: stock-kernel fallback */
        d = opendir("/");
        de = d ? readdir(d) : 0;
        check(d != 0 && de == 0, "op 5 error keeps the synthetic-root fallback");
        if (d)
            closedir(d);
        fake_mkpath = 0;
    }

    /* --- wide geometry: the A2-1920 long-name extension ---------------- */
    n = write_dir(path, wide_names, NWIDE, WIDE_ENTRY, WIDE_PER);
    check(n == 2, "wide fixture spans two blocks");
    check(read_names(path, got, sizeof got) == 0, "wide directory opens");
    expect[0] = 0;
    for (i = 0; i < (unsigned)NWIDE; i++) {
        strcat(expect, wide_names[i]);
        strcat(expect, "\n");
    }
    check(!strcmp(got, expect), "wide names come back whole (all 12)");
    check(strstr(got, "cogs-ab-bench.msh\n") != 0,
          "the live //e 17-character name is whole");
    check(strstr(got, "abcdefghijklmnopqrstuvwxyz1234\n") != 0,
          "a 30-character name is whole");
    check(strstr(got, "abcdefghijklmnop\n") != 0,
          "a 16-character name is whole");

    /* --- maux_readdir shares the reader -------------------------------- */
    {
        MAUX_DIR *d = maux_opendir(path);
        struct maux_dirent *me;
        int count = 0, ok = 1;

        if (d) {
            while ((me = maux_readdir(d)) != 0) {
                if (count >= NWIDE || strcmp(me->d_name, wide_names[count]))
                    ok = 0;
                count++;
            }
            maux_closedir(d);
        }
        check(d != 0 && ok && count == NWIDE,
              "POSIX and maux dirents carry the same names");
    }

    /* --- the extension is only honoured when the geometry says so ------ */
    {
        /* 16-char name in a 39-byte entry (a reader that does not check the
         * entry length would read past the entry): must stay 15 chars. */
        static const char *one[] = { "abcdefghijklmnop" };
        unsigned char e[64];

        memset(e, 0, sizeof e);
        put_entry(e, 0, one[0], 0);
        check(e[39] == 0 && (e[0] & 15) == 15 && e[40] == 0,
              "a narrow entry never carries the continuation");
    }

    /* --- A2-3765: PD_GETDENTS fast path (mock $DC backend) ------------- */
    {
        struct dirent *de;
        DIR *d;
        struct maux_dirent *me;
        MAUX_DIR *md;

        fake_gd = 1;
        gd_cursor = 0;
        d = opendir(path);
        check(d != 0, "getdents directory opens");
        de = d ? readdir(d) : 0;
        check(de && !strcmp(de->d_name, "alpha") && de->d_ino == 42 &&
                  de->d_type == DT_REG && de->d_ptype == 0x06 &&
                  de->d_storage == 2 && de->d_auxtype == 7 &&
                  de->d_size == 513 && de->d_blocks == 2,
              "getdents reg record: ino/type/ptype/storage/aux/size/blocks");
        de = d ? readdir(d) : 0;
        check(de && !strcmp(de->d_name, "dir1") && de->d_ino == 43 &&
                  de->d_type == DT_DIR && de->d_ptype == 0x0F &&
                  de->d_storage == 0x0D && de->d_auxtype == 0,
              "getdents dir record derives ptype/storage");
        de = d ? readdir(d) : 0;
        check(de && strlen(de->d_name) == 30 && de->d_type == DT_FIFO &&
                  de->d_ptype == 0x04 && de->d_storage == 1 &&
                  de->d_auxtype == 3,
              "getdents 30-char fifo record whole");
        de = d ? readdir(d) : 0;
        check(de == 0, "getdents EOF after the batch");
        if (d) {
            gd_cursor = 0;          /* mock pd-cursor; host lseek is libc */
            rewinddir(d);
            de = readdir(d);
            check(de && !strcmp(de->d_name, "alpha"),
                  "getdents rewinddir restarts");
            closedir(d);
        }
        gd_cursor = 0;
        md = maux_opendir(path);
        me = md ? maux_readdir(md) : 0;
        check(me && !strcmp(me->d_name, "alpha") && me->d_type == 0x06 &&
                  me->d_storage == 2 && me->d_aux == 7 && me->d_size == 513,
              "getdents maux_readdir shares the fast reader");
        me = md ? maux_readdir(md) : 0;
        me = md ? maux_readdir(md) : 0;
        check(me && strlen(me->d_name) == 30 &&
                  !strcmp(me->d_name, "abcdefghijklmnopqrstuvwxyz1234"),
              "getdents maux_readdir 30-char entry whole");
        if (md)
            maux_closedir(md);
        fake_gd = 0;
    }

    /* --- A2-3837: $DC negative controls + multi-batch refill ---------- */
    {
        struct dirent *de;
        DIR *d;
        int en;

        fake_gd = 1;
        /* truncated batch (<21 bytes remain): EIO, no OOB read */
        gd_fake_mode = 1; gd_cursor = 0; errno = 0;
        d = opendir(path); de = d ? readdir(d) : 0; en = errno;
        check(de == 0 && en == EIO, "getdents truncated batch: EIO");
        if (d) closedir(d);
        /* namelen 31 > 30: EIO */
        gd_fake_mode = 2; gd_cursor = 0; errno = 0;
        d = opendir(path); de = d ? readdir(d) : 0; en = errno;
        check(de == 0 && en == EIO, "getdents namelen 31: EIO");
        if (d) closedir(d);
        /* transferred count 600 > 512 buffer: EIO, no overflow */
        gd_fake_mode = 3; gd_cursor = 0; errno = 0;
        d = opendir(path); de = d ? readdir(d) : 0; en = errno;
        check(de == 0 && en == EIO, "getdents oversize count: EIO");
        if (d) closedir(d);
        /* error mapping: ENOTDIR / EIO / EINVAL from pd codes */
        gd_fake_mode = 4;
        gd_err = 0xEC; gd_cursor = 0; errno = 0;
        d = opendir(path); de = d ? readdir(d) : 0; en = errno;
        check(de == 0 && en == ENOTDIR, "getdents $EC maps ENOTDIR");
        if (d) closedir(d);
        gd_err = 0x27; gd_cursor = 0; errno = 0;
        d = opendir(path); de = d ? readdir(d) : 0; en = errno;
        check(de == 0 && en == EIO, "getdents $27 maps EIO");
        if (d) closedir(d);
        gd_err = 0x53; gd_cursor = 0; errno = 0;
        d = opendir(path); de = d ? readdir(d) : 0; en = errno;
        check(de == 0 && en == EINVAL, "getdents $53 maps EINVAL");
        if (d) closedir(d);
        gd_fake_mode = 0;
        /* multi-batch: one row per batch forces refill walks */
        gd_per_call = 1; gd_cursor = 0;
        d = opendir(path);
        de = d ? readdir(d) : 0;
        check(de && !strcmp(de->d_name, "alpha"),
              "getdents multi-batch row 1");
        de = d ? readdir(d) : 0;
        check(de && !strcmp(de->d_name, "dir1"),
              "getdents multi-batch refill row 2");
        de = d ? readdir(d) : 0;
        check(de && strlen(de->d_name) == 30,
              "getdents multi-batch refill row 3");
        de = d ? readdir(d) : 0;
        check(de == 0, "getdents multi-batch EOF");
        if (d) closedir(d);
        gd_per_call = 0;
        fake_gd = 0;
    }

    unlink(path);
    printf("dir-host: %s (%d checks, %d failures)\n",
           failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
