/* bsort -- sort lines of files bigger than a process's 64 KiB, using the
 * kernel's data pool (bankmem.h) as run storage.
 *
 *   bsort [-r] [-T] [-v] [file...]
 *
 * Phase 1 reads the input into a main-memory buffer, sorts it (pointer
 * array, qsort) and stores each sorted run in pool memory (records: length
 * byte, bytes). Phase 2 merges the runs with a small read buffer per run.
 * -T keeps the runs in a temporary file instead (/tmp/bsortNNN), so the
 * same program compares pool against disk. -r reverses. -v prints
 * statistics to stderr. Order is plain byte order (GNU sort with LC_ALL=C).
 * Input may be Unix text (LF) or maux text (bit 7 set, $8D/$0D line ends);
 * output is ordinary SDK stdout. Lines longer than 255 bytes are an error.
 * If the whole input fits the buffer it is sorted in memory, no runs. */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../../sdk/maux/include/bankmem.h"

#define BUFMAX 14000u           /* run buffer: lines + their bytes; smaller if the heap is */
#define MAXLINES 1200
#define MAXRUNS 28              /* one merge pass: ~28 x 14 KB of input */
#define RUNBUF 256
#define MAXLINE 255

static unsigned char *buf;
static unsigned blen, bufbytes;
static unsigned char *lines[MAXLINES];
static unsigned nlines;
static char rev, disk, verbose;

/* run storage: pool allocation or temp file */
static bm_handle pool = -1;
static int tfd = -1;
static unsigned long stored;    /* bytes of runs written */
static unsigned long runoff[MAXRUNS + 1];
static unsigned char nruns;
static unsigned long poolcap;
static char tname[20];

static unsigned long nin, nout, rio;    /* lines in/out, run I/O calls */

static void die(const char *what)
{
    fprintf(stderr, "bsort: %s: %s\n", what, strerror(errno));
    exit(2);
}

static int cmp(const void *a, const void *b)
{
    const unsigned char *x = *(unsigned char *const *)a, *y = *(unsigned char *const *)b;
    unsigned char lx = x[0], ly = y[0];
    int c = memcmp(x + 1, y + 1, lx < ly ? lx : ly);
    if (!c)
        c = (int)lx - (int)ly;
    return rev ? -c : c;
}

static void store(const void *p, unsigned n)
{
    if (disk) {
        if (write(tfd, p, n) != (int)n)
            die("temp write");
    } else {
        if (stored + n > poolcap) {
            errno = ENOMEM;
            die("data pool full");
        }
        if (bm_write(pool, stored, p, n) < 0)
            die("pool write");
    }
    ++rio;
    stored += n;
}

/* run storage, opened on the first run: a temp file (-T), or every free
 * pool bank */
static void open_store(void)
{
    struct bm_stat st;
    if (disk) {
        sprintf(tname, "/tmp/bsort%d", getpid());
        if ((tfd = open(tname, O_RDWR | O_CREAT | O_TRUNC)) < 0)
            die(tname);
        return;
    }
    if (bm_stat(&st) < 0)
        die("data pool (needs the patched maux kernel)");
    if (!st.free) {
        errno = ENOMEM;
        die("data pool empty (try -T)");
    }
    if ((pool = bm_alloc(st.free * BM_BANK_BYTES)) < 0)
        die("data pool");
    poolcap = bm_size(pool);
}

/* Input/run staging ends before output/merge starts. Reuse the first
 * 512 bytes of the output block while forming runs. */
static unsigned char obuf[2048];
#define STAGE_SIZE 512u

/* sorted buffer -> one run, written through a staging block */
static void flush_run(void)
{
    unsigned i, k = 0, n;
    if (!nlines)
        return;
    if (nruns == MAXRUNS) {
        errno = E2BIG;
        die("too many runs");
    }
    if (!nruns)
        open_store();
    qsort(lines, nlines, sizeof lines[0], cmp);
    runoff[nruns++] = stored;
    for (i = 0; i < nlines; ++i) {
        n = lines[i][0] + 1u;
        if (k + n > STAGE_SIZE) {
            store(obuf, k);
            k = 0;
        }
        memcpy(obuf + k, lines[i], n);
        k += n;
    }
    if (k)
        store(obuf, k);
    runoff[nruns] = stored;
    nlines = 0;
    blen = 0;
}

/* output through one 2 KiB block: one write() per block, not per line
 * (each write is a maux WRITE, i.e. a ProDOS MLI call) */
static unsigned olen;

static void oflush(void)
{
    if (olen && write(1, obuf, olen) != (int)olen)
        die("write");
    olen = 0;
}

static void emit(const unsigned char *rec)
{
    if (olen + rec[0] + 1 > sizeof obuf)
        oflush();
    memcpy(obuf + olen, rec + 1, rec[0]);
    olen += rec[0];
    obuf[olen++] = '\n';
    ++nout;
}

/* add one line (len bytes at p) to the buffer, flushing a run when full */
static void add(const unsigned char *p, unsigned len)
{
    if (len > MAXLINE) {
        errno = EINVAL;
        die("line longer than 255 bytes");
    }
    if (blen + len + 1 > bufbytes || nlines == MAXLINES)
        flush_run();
    lines[nlines++] = buf + blen;
    buf[blen] = (unsigned char)len;
    memcpy(buf + blen + 1, p, len);
    blen += len + 1;
    ++nin;
}

static void readfd(int fd)
{
    static unsigned char in[2048], line[MAXLINE + 1];   /* A2-1770: 4x read-ahead blocks (sort replacement measured slower, see playbook) */
    unsigned len = 0;
    int n, i;
    unsigned char c;
    while ((n = read(fd, in, sizeof in)) > 0) {
        /* A2-1787: run-copy plain bytes with memcpy; only line ends
         * and high-bit bytes (masked to 7 bits, as before) take the
         * per-byte path.  Overflow/die points match the old loop. */
        i = 0;
        while (i < n) {
            int j = i;
            while (j < n) {
                c = in[j];
                if ((c & 0x80) || c == '\n' || c == '\r')
                    break;
                ++j;
            }
            if (j > i) {
                unsigned run = (unsigned)(j - i);
                if (len + run > MAXLINE + 1u) {
                    errno = EINVAL;
                    die("line longer than 255 bytes");
                }
                memcpy(line + len, in + i, run);
                len += run;
                i = j;
            }
            if (i < n) {
                c = in[i] & 0x7F;
                if (c == '\n' || c == '\r') {
                    add(line, len);
                    len = 0;
                } else if (len <= MAXLINE)
                    line[len++] = c;
                else {
                    errno = EINVAL;
                    die("line longer than 255 bytes");
                }
                ++i;
            }
        }
    }
    if (n < 0)
        die("read");
    if (len)
        add(line, len);
}

/* ---- merge ------------------------------------------------------------- */
struct run {
    unsigned long pos, end;     /* next unread byte, end of run */
    unsigned char *b;
    unsigned have, at;          /* bytes in b, read position */
    unsigned char rec[MAXLINE + 1];
    unsigned char live;
};
static struct run *rs;

static void fetch(struct run *r, unsigned char *dst, unsigned n)
{
    if (disk) {
        if (lseek(tfd, (off_t)r->pos, SEEK_SET) < 0 || read(tfd, dst, n) != (int)n)
            die("temp read");
    } else if (bm_read(pool, r->pos, dst, n) < 0)
        die("pool read");
    ++rio;
    r->pos += n;
}

static unsigned char getb(struct run *r)
{
    if (r->at == r->have) {
        unsigned long left = r->end - r->pos;
        r->have = left < RUNBUF ? (unsigned)left : RUNBUF;
        fetch(r, r->b, r->have);
        r->at = 0;
    }
    return r->b[r->at++];
}

static void next(struct run *r)
{
    unsigned char n, got = 0, k;
    if (r->pos == r->end && r->at == r->have) {
        r->live = 0;
        return;
    }
    n = getb(r);
    r->rec[0] = n;
    while (got < n) {           /* bulk copy out of the run buffer */
        if (r->at == r->have)
            getb(r), --r->at;   /* refill (getb consumes one byte: put it back) */
        k = (unsigned char)(r->have - r->at < (unsigned)(n - got) ? r->have - r->at : n - got);
        memcpy(r->rec + 1 + got, r->b + r->at, k);
        r->at += k;
        got += k;
    }
}

static void merge(void)
{
    unsigned char i, best;
    unsigned char *pb;
    free(buf);                  /* phase 1 is over: room for the run buffers */
    if (nruns == 1) {
        /* A2-1787: single run -- stream it straight from fetch blocks
         * to the output buffer, skipping next()'s per-record copy
         * into rec[] and the merge selection loop.  Records split by
         * a block boundary are carried to the block front and topped
         * up, as in next(). */
        static unsigned char blk[512];
        struct run r0;
        unsigned have = 0, at = 0;
        r0.pos = runoff[0];
        r0.end = runoff[1];
        for (;;) {
            unsigned n, want;
            if (at == have) {
                if (r0.pos == r0.end)
                    break;
                want = (unsigned)(r0.end - r0.pos < sizeof blk
                                  ? r0.end - r0.pos : sizeof blk);
                fetch(&r0, blk, want);
                have = want;
                at = 0;
            }
            n = blk[at];
            if (at + 1u + n > have && r0.pos < r0.end) {
                unsigned rem = have - at;
                memmove(blk, blk + at, rem);
                at = 0;
                want = sizeof blk - rem;
                if (want > r0.end - r0.pos)
                    want = (unsigned)(r0.end - r0.pos);
                fetch(&r0, blk + rem, want);
                have = rem + want;
                n = blk[0];
                if (1u + n > have)
                    n = have - 1;
            }
            if (at + 1u + n > have)       /* truncated tail record */
                n = have - at - 1;
            if (olen + n + 1u > sizeof obuf)
                oflush();
            memcpy(obuf + olen, blk + at + 1, n);
            olen += n;
            obuf[olen++] = '\n';
            ++nout;
            at += 1u + n;
        }
        return;
    }
    if ((rs = calloc(nruns, sizeof *rs)) == 0 || (pb = malloc((unsigned)nruns * RUNBUF)) == 0)
        die("merge buffers");
    for (i = 0; i < nruns; ++i) {
        rs[i].pos = runoff[i];
        rs[i].end = runoff[i + 1];
        rs[i].b = pb + (unsigned)i * RUNBUF;
        rs[i].live = 1;
        next(&rs[i]);
    }
    for (;;) {
        unsigned char *bp = 0, *cp;
        best = 0xFF;
        for (i = 0; i < nruns; ++i)
            if (rs[i].live) {
                cp = rs[i].rec;
                if (!bp || cmp(&cp, &bp) < 0) {
                    bp = cp;
                    best = i;
                }
            }
        if (best == 0xFF)
            break;
        emit(rs[best].rec);
        next(&rs[best]);
    }
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: bsort [-r] [-T] [-v] [file...]\n");
        return 0;
    }
    int c, fd, i;
    clock_t t0 = clock(), t1;
    while ((c = getopt(argc, argv, "rTv")) != -1)
        if (c == 'r')
            rev = 1;
        else if (c == 'T')
            disk = 1;
        else if (c == 'v')
            verbose = 1;
        else {
            fprintf(stderr, "usage: bsort [-r] [-T] [-v] [file...]\n");
            return 2;
        }
    /* the biggest run buffer the heap allows, minus 1 KiB of headroom for
     * what is allocated later (bank handle tables, stdio) */
    for (bufbytes = BUFMAX + 1024; bufbytes >= 5120 && (buf = malloc(bufbytes)) == 0; bufbytes -= 512)
        ;
    if (!buf)
        die("buffer");
    free(buf);
    bufbytes -= 1024;
    if ((buf = malloc(bufbytes)) == 0)
        die("buffer");
    if (optind == argc)
        readfd(0);
    for (i = optind; i < argc; ++i) {
        if ((fd = open(argv[i], O_RDONLY)) < 0)
            die(argv[i]);
        readfd(fd);
        close(fd);
    }
    t1 = clock();
    if (!nruns) {               /* everything fit: sort in memory */
        qsort(lines, nlines, sizeof lines[0], cmp);
        for (i = 0; i < (int)nlines; ++i)
            emit(lines[i]);
    } else {
        flush_run();
        merge();
    }
    oflush();
    if (verbose) {
        struct bm_stat st;
        fprintf(stderr, "bsort: %u-byte run buffer\n", bufbytes);
        fprintf(stderr, "bsort: %lu lines, %u runs in %s, %lu run bytes, %lu run I/O calls, ticks read+runs %ld merge %ld\n",
                nin, nruns, disk ? "a temp file" : "the data pool", stored, rio, (long)(t1 - t0), (long)(clock() - t1));
        if (!disk && bm_stat(&st) == 0)
            fprintf(stderr, "bsort: pool %u banks, %u lent to bsort\n", st.banks, st.mine);
    }
    if (tfd >= 0) {
        close(tfd);
        unlink(tname);
    }
    return nout == nin ? 0 : 2;
}
