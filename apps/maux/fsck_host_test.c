/* Host driver + unit tests for fsck_core (A2-699).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux fsck_host_test.c
 *
 * No arguments: run the in-memory unit checks (inode parse, zone_at over
 * synthetic indirect blocks, verdict clean/dirty on a synthetic image
 * served by a RAM zone reader).
 * One argument: check that image file like fsck(1) would; prints
 * "clean" or "dirty mask=0x... faults=N" and exits 0/1. The differential
 * script (scripts/test-maux-minix-userland.sh) runs this side by side
 * with `go run ./cmd/a2minix fsck` on clean and corrupted images.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#include "fsck_core.h"

static struct fsck_ctx ctx;

/* ---- RAM image for unit checks ---- */
static unsigned char ram[64 * 1024];

static int ram_read_zone(void *v, unsigned long zone, unsigned char *buf)
{
    (void)v;
    if (zone * 1024UL + 1024UL > sizeof ram)
        return -1;
    memcpy(buf, ram + zone * 1024UL, 1024);
    return 0;
}

static int ram_write_zone(void *v, unsigned long zone, const unsigned char *buf)
{
    (void)v;
    if (zone * 1024UL + 1024UL > sizeof ram)
        return -1;
    memcpy(ram + zone * 1024UL, buf, 1024);
    return 0;
}

static unsigned char ram_snapshot[64 * 1024];
static void ram_snap(void) { memcpy(ram_snapshot, ram, sizeof ram); }
static int ram_unchanged(void) { return memcmp(ram_snapshot, ram, sizeof ram) == 0; }

static int run_ram_repair(unsigned *repaired_out, struct fsck_result *res_out)
{
    unsigned rep = 0;
    int rc = fsck_repair(&ctx, ram_read_zone, (void *)0, ram_write_zone,
                         (void *)0, ram + 1024, res_out, &rep);
    if (repaired_out)
        *repaired_out = rep;
    return rc;
}

static void put16(unsigned char *b, int off, unsigned v)
{
    b[off] = (unsigned char)v;
    b[off + 1] = (unsigned char)(v >> 8);
}

static void put32(unsigned char *b, int off, unsigned long v)
{
    put16(b, off, (unsigned)v);
    put16(b, off + 2, (unsigned)(v >> 16));
}

static int checks, fails;
static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

/* Build a tiny clean image in RAM: zones=48, ninodes=48
 * (imap 1, zmap 1, inode tab 3 zones -> firstdata = 7). Root dir inode 1
 * in zone 7 with ".", "..", "HELLO" -> inode 2 (file, one data zone 8). */
static void build_ram_image(void)
{
    unsigned char *sb, *imap, *zmap, *itab, *dir, *data;
    memset(ram, 0, sizeof ram);
    sb = ram + 1024;
    put16(sb, 0, 48);
    put16(sb, 4, 1);
    put16(sb, 6, 1);
    put16(sb, 8, 7);
    put16(sb, 10, 0);
    put16(sb, 16, 0x2478);
    put16(sb, 18, 1);
    put32(sb, 20, 48);
    imap = ram + 2 * 1024;              /* bit0 + inodes 1,2 */
    imap[0] = 0x07;
    zmap = ram + 3 * 1024;              /* bit0 + zones 7,8 (bits 1,2) */
    zmap[0] = 0x07;
    itab = ram + 4 * 1024;
    /* inode 1: directory, mode 040755, nlinks 2, size 96, zone[0]=7 */
    {
        unsigned char *in = itab;
        put16(in, 0, 0040755);
        put16(in, 2, 2);
        put32(in, 8, 96);
        put32(in, 24, 7);
    }
    /* inode 2: regular 0100644, nlinks 1, size 5, zone[0]=8 */
    {
        unsigned char *in = itab + 64;
        put16(in, 0, 0100644);
        put16(in, 2, 1);
        put32(in, 8, 5);
        put32(in, 24, 8);
    }
    dir = ram + 7 * 1024;
    put16(dir, 0, 1);
    memcpy(dir + 2, ".", 1);
    put16(dir, 32, 1);
    memcpy(dir + 34, "..", 2);
    put16(dir, 64, 2);
    memcpy(dir + 66, "HELLO", 5);
    data = ram + 8 * 1024;
    memcpy(data, "hello", 5);
}

static int run_ram(unsigned long *mask_out)
{
    struct fsck_result r;
    if (fsck_run(&ctx, ram_read_zone, (void *)0, ram + 1024, &r) != 0)
        return -99;
    if (mask_out)
        *mask_out = r.mask;
    return (int)r.faults;
}

static void test_depth(void);

static void test_units(void)
{
    struct fsck_inode in;
    unsigned char raw[64];
    unsigned long mask = 0;
    int f;

    memset(raw, 0, sizeof raw);
    put16(raw, 0, 0100644);
    put16(raw, 2, 3);
    put16(raw, 4, 1000);
    put32(raw, 8, 123456);
    put32(raw, 24, 42);
    fsck_parse_inode(raw, &in);
    check(in.mode == 0100644 && in.nlinks == 3 && in.uid == 1000 &&
          in.size == 123456 && in.zone[0] == 42, "fsck parses a 64-byte inode");

    build_ram_image();
    f = run_ram(&mask);
    check(f == 0 && mask == 0, "fsck clean on the synthetic RAM image");

    build_ram_image();
    put16(ram + 1024, 16, 0x1234);                 /* bad magic */
    f = run_ram(&mask);
    check(f > 0 && (mask & FSCK_F_MAGIC), "fsck flags bad magic");

    build_ram_image();
    ram[2 * 1024] &= (unsigned char)~0x04u;        /* imap bit2 clear, inode used */
    f = run_ram(&mask);
    check(f > 0 && (mask & FSCK_F_IMAP), "fsck flags imap mismatch");

    build_ram_image();
    /* inode 2 nlinks 1 -> 2 (wrong) */
    put16(ram + 4 * 1024 + 64, 2, 2);
    f = run_ram(&mask);
    check(f > 0 && (mask & FSCK_F_NLINKS), "fsck flags wrong nlinks");

    build_ram_image();
    /* inode 2 data zone 8 -> 999 (out of range) */
    put32(ram + 4 * 1024 + 64, 24, 999);
    f = run_ram(&mask);
    check(f > 0 && (mask & FSCK_F_ZONE), "fsck flags out-of-range zone pointer");

    build_ram_image();
    /* dirent name HELLO -> /ELLO */
    ram[7 * 1024 + 66] = '/';
    f = run_ram(&mask);
    check(f > 0 && (mask & FSCK_F_DIRENT), "fsck flags bad dirent name");

    build_ram_image();
    put16(ram + 1024, 18, 0);                      /* s_state dirty */
    f = run_ram(&mask);
    check(f > 0 && (mask & FSCK_F_STATE), "fsck flags dirty s_state");

    build_ram_image();
    /* root '..' -> 2 */
    put16(ram + 7 * 1024 + 32, 0, 2);
    f = run_ram(&mask);
    check(f > 0 && (mask & FSCK_F_DOTDOT), "fsck flags bad root ..");

    build_ram_image();
    /* zmap bit1 (zone 7) cleared while root dir uses it */
    ram[3 * 1024] &= (unsigned char)~0x02u;
    f = run_ram(&mask);
    check(f > 0 && (mask & FSCK_F_ZMAP), "fsck flags zmap mismatch");


    /* ---- A2-710 safe repair ---- */
    {
        struct fsck_result rr;
        unsigned rep = 0;
        int rc;

        build_ram_image();
        ram_snap();
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_CLEAN && rep == 0 && ram_unchanged(),
              "repair: clean image is a no-write pass");

        build_ram_image();
        put16(ram + 1024, 18, 0);                      /* dirty s_state only */
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_FIXED && (rep & FSCK_R_STATE) &&
              ram[1024 + 18] == 1 && ram[1024 + 19] == 0,
              "repair: dirty s_state marked clean");
        ram_snap();
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_CLEAN && rep == 0 && ram_unchanged(),
              "repair: second pass is idempotent no-write");

        build_ram_image();
        ram[2 * 1024] &= (unsigned char)~0x04u;        /* imap bit2 clear */
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_FIXED && (rep & FSCK_R_IMAP) &&
              (ram[2 * 1024] & 0x04u) != 0 && run_ram(&mask) == 0 && mask == 0,
              "repair: missing imap bit restored, image clean");

        build_ram_image();
        ram[3 * 1024] |= 0x08u;                        /* zmap bit3 stale (zone 9) */
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_FIXED && (rep & FSCK_R_ZMAP) &&
              (ram[3 * 1024] & 0x08u) == 0 && run_ram(&mask) == 0 && mask == 0,
              "repair: stale zmap bit cleared, image clean");

        build_ram_image();
        put16(ram + 4 * 1024 + 64, 2, 7);              /* inode2 nlinks 1 -> 7 */
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_FIXED && (rep & FSCK_R_NLINKS) &&
              ram[4 * 1024 + 64 + 2] == 1 && ram[4 * 1024 + 64 + 3] == 0 &&
              run_ram(&mask) == 0 && mask == 0,
              "repair: nlinks reconciled to dirent count");

        /* Orphan: imap bit3 set + a plausible inode 3 with zone 9 (zmap
         * bit for zone 9 = bit 3), unreachable from /. */
        build_ram_image();
        ram[2 * 1024] |= 0x08u;                        /* imap bit3 */
        ram[3 * 1024] |= 0x08u;                        /* zmap bit3 -> zone 9 */
        {
            unsigned char *in3 = ram + 4 * 1024 + 128;
            put16(in3, 0, 0100644);
            put16(in3, 2, 1);
            put32(in3, 8, 10);
            put32(in3, 24, 9);
        }
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_FIXED && (rep & FSCK_R_ORPHAN) &&
              (ram[2 * 1024] & 0x08u) == 0 && (ram[3 * 1024] & 0x08u) == 0 &&
              ram[4 * 1024 + 128] == 0 && ram[4 * 1024 + 128 + 2] == 0 &&
              run_ram(&mask) == 0 && mask == 0,
              "repair: orphan inode zeroed and released");

        /* Combined: state + nlinks + imap + zmap in one image. */
        build_ram_image();
        put16(ram + 1024, 18, 0);
        put16(ram + 4 * 1024 + 64, 2, 3);
        ram[2 * 1024] &= (unsigned char)~0x02u;        /* imap bit1 clear */
        ram[3 * 1024] |= 0x10u;                        /* zmap bit4 stale */
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_FIXED && run_ram(&mask) == 0 && mask == 0,
              "repair: combined multi-fault image repaired clean");
        ram_snap();
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_CLEAN && ram_unchanged(),
              "repair: combined image idempotent");

        /* Fail-closed: duplicate zone claim (inode2 data zone := root zone 7). */
        build_ram_image();
        put32(ram + 4 * 1024 + 64, 24, 7);
        ram_snap();
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_UNFIX && ram_unchanged(),
              "repair: duplicate zone claim fails closed, zero writes");

        /* Fail-closed: bad magic. */
        build_ram_image();
        put16(ram + 1024, 16, 0x1234);
        ram_snap();
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_UNFIX && ram_unchanged(),
              "repair: bad magic fails closed, zero writes");

        /* Fail-closed: corrupt root '..'. */
        build_ram_image();
        put16(ram + 7 * 1024 + 32, 0, 2);
        ram_snap();
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_UNFIX && ram_unchanged(),
              "repair: corrupt root fails closed, zero writes");

        /* Fail-closed: bad zone pointer on a live inode. */
        build_ram_image();
        put32(ram + 4 * 1024 + 64, 24, 999);
        ram_snap();
        rc = run_ram_repair(&rep, &rr);
        check(rc == FSCK_RC_UNFIX && ram_unchanged(),
              "repair: out-of-range zone fails closed, zero writes");
    }

    test_depth();
    printf("%d checks, %d failures\n", checks, fails);
}

/* ---- file driver ---- */
static int file_read_zone(void *v, unsigned long zone, unsigned char *buf)
{
    int fd = *(int *)v;
    unsigned got = 0;
    if (lseek(fd, (long)(zone * 1024UL), SEEK_SET) < 0)
        return -1;
    while (got < 1024u) {
        int r = (int)read(fd, buf + got, 1024u - got);
        if (r <= 0)
            return -1;
        got += (unsigned)r;
    }
    return 0;
}

static int file_write_zone(void *v, unsigned long zone, const unsigned char *buf)
{
    int fd = *(int *)v;
    unsigned done = 0;
    if (lseek(fd, (long)(zone * 1024UL), SEEK_SET) < 0)
        return -1;
    while (done < 1024u) {
        int r = (int)write(fd, buf + done, 1024u - done);
        if (r <= 0)
            return -1;
        done += (unsigned)r;
    }
    return 0;
}

/* A2-924: a chain of n directories under the root (inode k+1 lives in zone
 * 7+k, entry "D" -> the next one). fc_walk recurses one level per directory,
 * on a 244-byte soft stack frame on the 65C02, so the depth it follows is a cap
 * (FSCK_MAX_DEPTH; fsck.c sets its own) and a chain past it is reported, never
 * repaired and never walked. */
static void build_dir_chain(int n)
{
    unsigned char *sb, *imap, *zmap, *itab;
    int k, b;
    memset(ram, 0, sizeof ram);
    sb = ram + 1024;
    put16(sb, 0, 48);
    put16(sb, 4, 1);
    put16(sb, 6, 1);
    put16(sb, 8, 7);
    put16(sb, 10, 0);
    put16(sb, 16, 0x2478);
    put16(sb, 18, 1);
    put32(sb, 20, 64);
    imap = ram + 2 * 1024;
    zmap = ram + 3 * 1024;
    for (b = 0; b <= n + 1; b++) {          /* bit 0 + inodes 1..n+1 / zones 7..7+n */
        imap[b / 8] |= (unsigned char)(1u << (b % 8));
        zmap[b / 8] |= (unsigned char)(1u << (b % 8));
    }
    itab = ram + 4 * 1024;
    for (k = 0; k <= n; k++) {              /* k = 0 is the root */
        unsigned char *in = itab + 64 * k;
        unsigned char *dir = ram + (7 + k) * 1024;
        int haschild = k < n;
        put16(in, 0, 0040755);
        put16(in, 2, (k == 0 || haschild) ? (haschild ? 3 : 2) : 2);
        put32(in, 8, haschild ? 96 : 64);
        put32(in, 24, 7 + k);
        put16(dir, 0, (unsigned)(k + 1));
        memcpy(dir + 2, ".", 1);
        put16(dir, 32, (unsigned)(k == 0 ? 1 : k));
        memcpy(dir + 34, "..", 2);
        if (haschild) {
            put16(dir, 64, (unsigned)(k + 2));
            memcpy(dir + 66, "D", 1);
        }
    }
}

static void test_depth(void)
{
    unsigned long mask = 0;
    unsigned rep = 0;
    struct fsck_result res;

    build_dir_chain(FSCK_MAX_DEPTH);
    check(run_ram(&mask) == 0 && mask == 0,
          "depth: a chain of exactly FSCK_MAX_DEPTH directories is clean");
    build_dir_chain(FSCK_MAX_DEPTH + 1);
    check(run_ram(&mask) > 0 && (mask & FSCK_F_DEPTH) != 0,
          "depth: one directory past FSCK_MAX_DEPTH is FSCK_F_DEPTH");
    check((mask & FSCK_F_DIRSIZE) == 0,
          "depth: and no longer reported as a malformed directory size");
    ram_snap();
    check(run_ram_repair(&rep, &res) == FSCK_RC_UNFIX && rep == 0 && ram_unchanged(),
          "depth: a too-deep chain is never repaired, zero writes");
    check((FSCK_REPAIRABLE_MASK & FSCK_F_DEPTH) == 0,
          "depth: FSCK_F_DEPTH is outside the repairable set");
}

int main(int argc, char **argv)
{
    static unsigned char sb[1024];
    struct fsck_result r;
    int fd;

    if (argc < 2) {
        test_units();
        return fails != 0;
    }
    if (strcmp(argv[1], "-p") == 0 && argc == 3) {
        unsigned rep = 0;
        int rc;
        fd = open(argv[2], O_RDWR);
        if (fd < 0) {
            printf("oper (cannot open)\n");
            return FSCK_RC_OPER;
        }
        if (lseek(fd, 1024L, SEEK_SET) < 0 || read(fd, sb, 1024) != 1024) {
            printf("oper (short superblock)\n");
            close(fd);
            return FSCK_RC_OPER;
        }
        rc = fsck_repair(&ctx, file_read_zone, &fd, file_write_zone, &fd,
                         sb, &r, &rep);
        close(fd);
        printf("rc=%d repaired=0x%x mask=0x%lx\n", rc, rep, r.mask);
        return rc;
    }
    fd = open(argv[1], O_RDONLY);
    if (fd < 0) {
        printf("dirty mask=0x%x faults=1 (cannot open)\n", FSCK_F_IO);
        return 1;
    }
    if (lseek(fd, 1024L, SEEK_SET) < 0 || read(fd, sb, 1024) != 1024) {
        printf("dirty mask=0x%x faults=1 (short superblock)\n", FSCK_F_GEOMETRY);
        close(fd);
        return 1;
    }
    if (fsck_run(&ctx, file_read_zone, &fd, sb, &r) != 0) {
        printf("dirty mask=0x%x faults=1 (internal)\n", FSCK_F_IO);
        close(fd);
        return 1;
    }
    close(fd);
    if (r.mask == 0) {
        printf("clean\n");
        return 0;
    }
    printf("dirty mask=0x%lx faults=%u\n", r.mask, r.faults);
    return 1;
}
