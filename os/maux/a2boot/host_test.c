/* host_test.c -- a2boot's core on the host (A2-878): options, the Minix v2
 * reader and the kernel loader, against a volume built by a2boot_image.py.
 *
 *   host_test VOLUME STUB.a2k STUB-OLD.a2k */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"

static int fails, checks;
#define CHECK(c, ...)                                           \
    do {                                                        \
        checks++;                                               \
        if (!(c)) {                                             \
            fails++;                                            \
            printf("  FAIL line %d: ", __LINE__);               \
            printf(__VA_ARGS__);                                \
            printf("\n");                                       \
        }                                                       \
    } while (0)

static u8 *volume;
static long volume_len;
static int bad_sector = -1;

u8 a2b_read(u16 sector, u8 *buf)
{
    if (sector == bad_sector || (long)(sector + 1) * 512 > volume_len)
        return 0x27;
    memcpy(buf, volume + (long)sector * 512, 512);
    return 0;
}

static u8 aux[128][65536];
static u8 lc1[4096];

void a2b_copy(u8 bank, u16 dst, const u8 *src, u16 len)
{
    if (bank == 0xFF)
        memcpy(lc1 + dst - A2K_LC_LO, src, len);
    else
        memcpy(aux[bank] + dst, src, len);
}

static u8 *slurp(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    u8 *p;

    if (!f) {
        perror(path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    rewind(f);
    p = malloc((size_t)*len);
    if (fread(p, 1, (size_t)*len, f) != (size_t)*len)
        exit(2);
    fclose(f);
    return p;
}

static struct bootopts opts(const char *line)
{
    struct bootopts o = { 0, 0, 14, 0, 9600 };

    opts_parse(line, &o);
    return o;
}

static void test_options(void)
{
    struct bootopts o;

    o = opts("");
    CHECK(!o.flags && !o.cols && o.baud == 9600 && !o.unknown, "empty");
    o = opts("single quiet");
    CHECK(o.flags == (BIF_SINGLE | BIF_QUIET), "flags %u", o.flags);
    o = opts("  verbose\t console=serial  baud=19200 cols=40 ");
    CHECK(o.flags == (BIF_VERBOSE | BIF_SERIAL) && o.baud == 19200 &&
          o.baud_code == 15 && o.cols == 40 && !o.unknown, "all");
    o = opts("quiet verbose");
    CHECK(o.flags == BIF_VERBOSE, "the later of quiet and verbose");
    o = opts("console=serial console=crt cols=40 cols=80");
    CHECK(!o.flags && o.cols == 80, "later words win");
    o = opts("baud=115200");
    CHECK(o.baud == 115200 && o.baud_code == 0, "115200");
    o = opts("timer=off nodrv=ssc,mouse");
    CHECK((o.flags & BIF_TIMER_OFF) && !o.unknown, "timer off and driver list");
    o = opts("timer=off timer=auto");
    CHECK(!(o.flags & BIF_TIMER_OFF) && !o.unknown, "timer later option wins");
    o = opts("baud=300 baud=9601 baud= baud=x cols=132 root=/dev/x sing");
    CHECK(o.baud == 300 && o.baud_code == 6 && o.unknown == 6,
          "bad words are counted: %u", o.unknown);
    o = opts("baud=1200000000000");
    CHECK(o.baud == 9600 && o.unknown == 1, "a huge rate");
    o = opts("nodrv=nsc quiet nodrv=all cols=40");
    CHECK(o.flags == BIF_QUIET && o.cols == 40 && o.baud == 9600 && !o.unknown,
          "nodrv=NAME is the kernel's, not an unknown word");
    o = opts("nodrv= nodrv nodrvx=nsc");
    CHECK(o.unknown == 3 && !o.flags, "nodrv= with no name, nodrv, nodrvx=: unknown");
}

static int file_is(const struct mxfile *f, const u8 *want, long len)
{
    u8 buf[512], meta[512];
    u16 s;
    long sectors = (len + 511) / 512;

    if (f->sectors != sectors || (len && f->last != len - (sectors - 1) * 512))
        return 0;
    for (s = 0; s < f->sectors; s++) {
        long n = s + 1 == f->sectors ? f->last : 512;

        if (mx_sector(f, s, buf, meta) ||
            memcmp(buf, want + (long)s * 512, (size_t)n))
            return 0;
    }
    return 1;
}

static void test_minix(const u8 *stub, long stub_len, const u8 *old,
                       long old_len)
{
    struct mxfile f, a;
    u8 meta[512], buf[512];
    long sector = -1;

    CHECK(mx_mount(meta) == MX_OK, "mount");
    CHECK(mx_open("/boot/maux", &f, meta) == MX_OK, "open maux");
    CHECK(stub_len > 7 * 1024, "the stub must need an indirect block");
    CHECK(file_is(&f, stub, stub_len), "maux reads back, indirect included");
    CHECK(mx_open("/boot/maux.old", &f, meta) == MX_OK &&
          file_is(&f, old, old_len), "maux.old");
    CHECK(mx_open("/boot/a2boot", &a, meta) == MX_OK && a.sectors <= 17 &&
          !mx_sector(&a, 0, buf, meta) && !memcmp(buf, "A2S2", 4), "a2boot");
    CHECK(mx_open("//boot///maux", &f, meta) == MX_OK, "extra slashes");
    CHECK(mx_open("/boot", &f, meta) == MX_OK, "a directory");
    CHECK(mx_open("/boot/mau", &f, meta) == MX_ENOENT, "prefix");
    CHECK(mx_open("/boot/mauxx", &f, meta) == MX_ENOENT, "longer");
    CHECK(mx_open("/nope/maux", &f, meta) == MX_ENOENT, "no directory");
    CHECK(mx_open("/boot/maux/x", &f, meta) == MX_ENOTDIR, "not a directory");
    CHECK(mx_open("/boot/abcdefghijklmnopqrstuvwxyz01234", &f, meta) ==
          MX_ENOENT, "name too long");

    mx_open("/boot/maux", &f, meta);
    f.zone[0] = 0;                      /* a hole reads as zeros */
    memset(buf, 0xFF, sizeof buf);
    CHECK(!mx_sector(&f, 0, buf, meta) && !buf[0] && !buf[511], "hole");
    CHECK(mx_sector(&f, (7 + 256) * 2, buf, meta) == MX_ETOOBIG,
          "double indirect refused");

    sector = (long)f.zone[1] * 2;
    bad_sector = (int)sector;
    CHECK(mx_sector(&f, 2, buf, meta) == MX_EREAD, "read error");
    bad_sector = 2;
    CHECK(mx_mount(meta) == MX_EREAD, "superblock unreadable");
    bad_sector = -1;
    volume[1024 + 16] = 0;              /* not Minix */
    CHECK(mx_mount(meta) == MX_ENOFS, "magic");
    volume[1024 + 16] = 0x78;
    CHECK(mx_mount(meta) == MX_OK, "restored");
}

static void put16(u8 *p, unsigned v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

/* A header with one main segment and one aux segment. */
static void header(u8 *h, unsigned addr, unsigned len, unsigned entry,
                   unsigned bank)
{
    memset(h, 0, 512);
    memcpy(h, "A2K1", 4);
    h[4] = 1;
    h[5] = 2;
    put16(h + 6, entry);
    put16(h + 16 + 2, addr);
    put16(h + 16 + 4, len);
    h[24] = A2K_AUX;
    h[25] = (u8)bank;
    put16(h + 24 + 2, 0x4000);
    put16(h + 24 + 4, 100);
}

/* A version-2 header with main + LC bank 1 + aux segments. */
static void lc1_header(u8 *h, unsigned addr, unsigned len, unsigned version)
{
    memset(h, 0, 512);
    memcpy(h, "A2K1", 4);
    h[4] = (u8)version;
    h[5] = 3;
    put16(h + 6, 0x2000);
    put16(h + 16 + 2, 0x2000);
    put16(h + 16 + 4, 0x100);
    h[24] = A2K_LC1;
    h[25] = 0;
    put16(h + 24 + 2, addr);
    put16(h + 24 + 4, len);
    h[32] = A2K_AUX;
    h[33] = 1;
    put16(h + 32 + 2, 0x4000);
    put16(h + 32 + 4, 0x100);
}

static void test_check(void)
{
    u8 h[512];

#define OK(...)  (header(h, __VA_ARGS__), a2k_check(h, 64, 200, 1) == MX_OK)
    CHECK(OK(0x2000, 0x1000, 0x2000, 1), "plain");
    CHECK(OK(0x0800, 0x1000, 0x0800, 1), "low main");
    CHECK(OK(0x2000, 0xA000, 0x2000, 1) == 1 &&
          !OK(0x2000, 0xA001, 0x2000, 1), "top of main");
    CHECK(!OK(0x07FF, 16, 0x07FF, 1), "below $0800");
    CHECK(!OK(0xC000, 16, 0xC000, 1), "I/O");
    CHECK(!OK(0x2000, 0, 0x2000, 1), "empty segment");
    CHECK(!OK(0x2000, 0x100, 0x2100, 1), "entry past the segment");
    CHECK(!OK(0x2000, 0x100, 0x1FFF, 1), "entry before it");
    CHECK(OK(0x2000, 0x100, 0x2000, 61), "bank 61 of 64");
    CHECK(!OK(0x2000, 0x100, 0x2000, 62), "the parking bank");
    CHECK(!OK(0x2000, 0x100, 0x2000, 63), "the VFS bank, top of RAM");
    CHECK(!OK(0x2000, 0x100, 0x2000, 64), "no such bank");
    header(h, 0x2000, 0x100, 0x2000, 0);
    CHECK(a2k_check(h, 1, 200, 1) == MX_EBADK, "one bank: no aux segments");
    CHECK(a2k_check(h, 0, 200, 1) == MX_EBADK, "no aux memory");
    CHECK(a2k_check(h, 64, 3, 1) == MX_OK &&
          a2k_check(h, 64, 2, 1) == MX_EBADK, "truncated file");
    header(h, 0x2000, 0x100, 0x2000, 1);
    h[0] = 'x';
    CHECK(a2k_check(h, 64, 200, 1), "magic");
    header(h, 0x2000, 0x100, 0x2000, 1);
    h[4] = 2;                       /* version 2 without LC segments: fine */
    CHECK(a2k_check(h, 64, 200, 1) == MX_OK, "version 2");
    h[4] = 3;                       /* version 3, literal bank still fine */
    CHECK(a2k_check(h, 64, 200, 1) == MX_OK, "version 3");
    header(h, 0x2000, 0x100, 0x2000, 1);
    h[5] = 0;
    CHECK(a2k_check(h, 64, 200, 1), "no segments");
    h[5] = 13;
    CHECK(a2k_check(h, 64, 200, 1), "too many");
    header(h, 0x2000, 0x100, 0x2000, 1);
    h[24] = 3;
    CHECK(a2k_check(h, 64, 200, 1), "unknown type");
    {   /* two main segments that together outgrow the parking bank */
        header(h, 0x0800, 0x7000, 0x0800, 1);
        h[24] = A2K_MAIN;
        put16(h + 24 + 2, 0x4000);
        put16(h + 24 + 4, 0x7000);
        CHECK(a2k_check(h, 64, 200, 1), "parking bank overflow");
    }
#undef OK
    /* ---- LC bank 1 (type 2): version 2 only, probe first, $D000-$DFFF */
    lc1_header(h, 0xD000, 0x1000, 2);
    CHECK(a2k_check(h, 64, 200, 1) == MX_OK, "LC bank 1");
    CHECK(a2k_check(h, 64, 200, 0) == MX_EBADK, "LC segment without the probe");
    lc1_header(h, 0xD000, 0x1000, 1);
    CHECK(a2k_check(h, 64, 200, 1) == MX_EBADK, "LC segment in version 1");
    lc1_header(h, 0xCFFF, 0x1000, 2);
    CHECK(a2k_check(h, 64, 200, 1) == MX_EBADK, "LC segment below $D000");
    lc1_header(h, 0xE000, 0x100, 2);
    CHECK(a2k_check(h, 64, 200, 1) == MX_EBADK, "LC segment at $E000");
    lc1_header(h, 0xDF00, 0x200, 2);
    CHECK(a2k_check(h, 64, 200, 1) == MX_EBADK, "LC segment past $DFFF");
    lc1_header(h, 0xD000, 0x100, 2);
    h[25] = 1;
    CHECK(a2k_check(h, 64, 200, 1) == MX_EBADK, "LC segment with a bank byte");
}

/* Version 3's top-relative aux banks and the placement a2boot publishes
 * (A2-1108): the VFS in banks-2, the tmpfs in banks-3 or left out below
 * 8 banks, and everything below 4 banks refused.  That 4 is the
 * STRUCTURAL floor: such a card loads but cannot schedule a shell -- the
 * OPERATIONAL floor is 7 banks (448 KiB), 8 (512 KiB) with the tmpfs
 * (A2-1122). */
static void test_banks(void)
{
    u8 h[512];

    CHECK(A2K_VFS_BANK(64) == 63 && A2K_TMPFS_BANK(64) == 61 &&
          A2K_PARK_BANK(64) == 62, "64 banks: VFS 63, tmpfs 61, park 62");
    CHECK(A2K_VFS_BANK(16) == 15 && A2K_TMPFS_BANK(16) == 13 &&
          A2K_PARK_BANK(16) == 14, "16 banks");
    CHECK(A2K_VFS_BANK(8) == 7 && A2K_TMPFS_BANK(8) == 5 &&
          A2K_PARK_BANK(8) == 6, "8 banks");
    CHECK(A2K_VFS_BANK(4) == 3 && A2K_TMPFS_BANK(4) == A2K_TMPFS_NONE &&
          A2K_PARK_BANK(4) == 2, "4 banks: VFS 3, no tmpfs, park 2");
    CHECK(A2K_VFS_BANK(6) == 5 && A2K_TMPFS_BANK(6) == A2K_TMPFS_NONE,
          "6 banks: no tmpfs");
    /* A2-1122: the disabled value must not collide with the P1 vector
     * indices (COPYIN 0, COPYOUT 2, SPREAD 4, SPWRITE 6) nor look like a
     * bank number -- bulkio's `cpx $53` is how the crash happened. */
    CHECK(A2K_TMPFS_NONE > 0x7F && A2K_TMPFS_NONE != 0 &&
          A2K_TMPFS_NONE != 2 && A2K_TMPFS_NONE != 4 && A2K_TMPFS_NONE != 6,
          "the no-tmpfs sentinel is not a P1 vector index");

    header(h, 0x2000, 0x100, 0x2000, 0);
    h[4] = A2K_VERSION;
    h[5] = 3;                               /* main, VFS, then the tmpfs */
    h[25] = A2K_AUX_VFS;
    h[32] = A2K_AUX;
    h[33] = A2K_AUX_TMPFS;
    put16(h + 32 + 2, 0x4000);
    put16(h + 32 + 4, 0x100);
    CHECK(a2k_check(h, 64, 300, 1) == MX_OK, "v3 VFS+tmpfs on 64 banks");
    CHECK(a2k_check(h, 16, 300, 1) == MX_OK, "v3 on 16 banks");
    CHECK(a2k_check(h, 8, 300, 1) == MX_OK, "v3 on 8 banks");
    CHECK(a2k_check(h, 4, 300, 1) == MX_OK, "v3 tmpfs skipped on 4 banks");
    CHECK(a2k_check(h, 7, 300, 1) == MX_OK, "v3 on 7 banks (operational floor)");
    CHECK(a2k_check(h, 3, 200, 1) == MX_EBADK, "v3 needs 4 banks");
    h[33] = 3;
    CHECK(a2k_check(h, 64, 200, 1) == MX_EBADK, "v3 code 3");
    h[33] = 0;
    CHECK(a2k_check(h, 64, 200, 1) == MX_EBADK, "v3 code 0");
    header(h, 0x2000, 0x100, 0x2000, 61);
    h[4] = 2;                               /* version 2 keeps literal banks */
    CHECK(a2k_check(h, 64, 200, 1) == MX_OK, "v2 literal bank 61");
    header(h, 0x2000, 0x100, 0x2000, 63);
    h[4] = 2;
    CHECK(a2k_check(h, 64, 200, 1) == MX_EBADK, "v2 literal bank 63");
    header(h, 0x2000, 0x100, 0x2000, 62);
    h[4] = A2K_VERSION;
    CHECK(a2k_check(h, 64, 200, 1) == MX_EBADK, "v3 code 62");
    /* the tmpfs is last: a2boot_image.py rejects any segment after it, so
     * the loader only ever sees a tmpfs it can stop at */
}

/* Version 3 loading into a private volume.  zone[k] = k+1 maps file sector
 * n to volume sector n+2 (zone 0 is a hole), so the header is at sector 2
 * and segment data follows from sector 3. */
static void test_top_load(void)
{
    u8 h[512];
    struct mxfile f;
    struct a2k_move moves[A2K_MAXSEG + 1];
    u8 data[512], meta[512];
    u8 *save = volume;
    long save_len = volume_len;
    u16 entry = 0;
    unsigned i;

    memset(h, 0, sizeof h);
    memcpy(h, "A2K1", 4);
    h[4] = A2K_VERSION;
    h[5] = 3;
    put16(h + 6, 0x2000);
    h[16] = A2K_MAIN;
    put16(h + 16 + 2, 0x2000);
    put16(h + 16 + 4, 0x100);
    h[24] = A2K_AUX;
    h[25] = A2K_AUX_VFS;                    /* VFS at $0200 */
    put16(h + 24 + 2, 0x0200);
    put16(h + 24 + 4, 0x100);
    h[32] = A2K_AUX;
    h[33] = A2K_AUX_TMPFS;                  /* tmpfs at $0400, last */
    put16(h + 32 + 2, 0x0400);
    put16(h + 32 + 4, 0x100);
    volume = calloc(6, 512);
    volume_len = 6 * 512;
    memcpy(volume + 1024, h, 512);
    for (i = 0; i < 512; i++) {
        volume[1536 + i] = 0x11;
        volume[2048 + i] = 0x22;
        volume[2560 + i] = 0x33;
    }
    f.mode = 0x8000;                        /* S_IFREG */
    f.sectors = 4;
    f.last = 512;
    memset(f.zone, 0, sizeof f.zone);
    f.zone[0] = 1;
    f.zone[1] = 2;
    CHECK(a2k_check(h, 8, 4, 1) == MX_OK, "v3 header checks");
    memset(aux, 0, sizeof aux);
    CHECK(a2k_load(&f, 8, &entry, moves, data, meta, 1) == MX_OK, "8-bank load");
    CHECK(aux[7][0x0200] == 0x22 && aux[7][0x02FF] == 0x22 && !aux[7][0x0300],
          "VFS in the top bank of 8");
    CHECK(aux[5][0x0400] == 0x33 && aux[5][0x04FF] == 0x33 && !aux[5][0x0500],
          "tmpfs in bank 5 of 8");
    CHECK(aux[6][0x0200] == 0x11, "main parked in bank 6");
    memset(aux, 0, sizeof aux);
    CHECK(a2k_load(&f, 64, &entry, moves, data, meta, 1) == MX_OK, "64-bank load");
    CHECK(aux[63][0x0200] == 0x22 && aux[61][0x0400] == 0x33,
          "VFS 63 and tmpfs 61 of 64");
    memset(aux, 0, sizeof aux);
    CHECK(a2k_load(&f, 4, &entry, moves, data, meta, 1) == MX_OK, "4-bank load");
    CHECK(aux[3][0x0200] == 0x22, "VFS in the top bank of 4");
    CHECK(!aux[1][0x0400] && !aux[2][0x0400], "tmpfs left out on 4 banks");
    volume = save;
    volume_len = save_len;
}

static void test_load(const u8 *stub)
{
    struct mxfile f;
    struct a2k_move moves[A2K_MAXSEG + 1];
    u8 data[512], meta[512];
    u16 entry = 0;

    memset(aux, 0, sizeof aux);
    memset(lc1, 0, sizeof lc1);
    CHECK(mx_open("/boot/maux", &f, meta) == MX_OK, "open");
    CHECK(a2k_load(&f, 64, &entry, moves, data, meta, 1) == MX_OK, "load");
    CHECK(entry == 0x2000, "entry %04X", entry);
    CHECK(moves[0].src == 0x0200 && moves[0].dst == 0x2000 &&
          moves[0].len == 12288 && !moves[1].len, "one move");
    CHECK(!memcmp(aux[62] + 0x0200, stub + 512, 12288),
          "main segment parked below the VFS");
    CHECK(!memcmp(aux[1] + 0x4000, stub + 512 + 12288, 2048),
          "aux segment in bank 1");
    CHECK(!memcmp(lc1, stub + 512 + 12288 + 2048, 256),
          "LC bank 1 segment");
    CHECK(!aux[1][0x4000 + 2048] && !aux[62][0x0200 + 12288] &&
          !lc1[256], "no overrun");
    mx_open("/boot/a2boot", &f, meta);
    CHECK(a2k_load(&f, 64, &entry, moves, data, meta, 1) == MX_EBADK,
          "not a kernel");
    mx_open("/boot", &f, meta);
    CHECK(a2k_load(&f, 64, &entry, moves, data, meta, 1) == MX_EBADK,
          "a directory");
    /* the probe must gate the load, not just the check */
    mx_open("/boot/maux", &f, meta);
    CHECK(a2k_load(&f, 64, &entry, moves, data, meta, 0) == MX_EBADK,
          "LC segment without the probe at load");
}

int main(int argc, char **argv)
{
    u8 *stub, *old;
    long stub_len, old_len;

    if (argc != 4)
        return 2;
    volume = slurp(argv[1], &volume_len);
    stub = slurp(argv[2], &stub_len);
    old = slurp(argv[3], &old_len);
    test_options();
    test_minix(stub, stub_len, old, old_len);
    test_check();
    test_banks();
    test_top_load();
    test_load(stub);
    printf("a2boot core: %s (%d checks, %d failed)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    return fails != 0;
}
