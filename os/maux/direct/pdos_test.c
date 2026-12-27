/* pdos_test.c -- host test of pdos.c: MLI calls against a real a2minix image,
 * with a fake 64 KiB Main memory. usage: pdos_test IMAGE (modified in place)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pdos.h"
#include "kbind.h"

static uint8_t mainm[0x10000];
static uint8_t *img;
static long img_len;
static uint8_t *img2;                 /* the second volume (mount tests) */
static long img2_len;
static int checks, failed;
static unsigned block_reads;
static uint32_t fail_read_block = UINT32_MAX;

/* A2-1391: the unit the VFS last published (vfsp1.up_args reads $12FC). The
 * block callbacks route it: 1 = the root image, 2..4 = the second image. */
#define TEST_SP_UNIT 0x12FC
static uint8_t *unit_img(void)
{
    uint8_t u = mainm[TEST_SP_UNIT];
    if (u == 0 || u == 1)
        return img;
    if (img2 && u >= 2 && u <= 4)
        return img2;
    return NULL;
}

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

static int rd(void *ctx, uint32_t blk, uint8_t *buf)
{
    uint8_t *im = unit_img();
    long len = im == img2 ? img2_len : img_len;
    (void)ctx;
    if (!im || blk == fail_read_block || (long)(blk + 1) * 512 > len)
        return -5;
    block_reads++;
    memcpy(buf, im + blk * 512, 512);
    return 0;
}

static int boot_writes;

static int wr(void *ctx, uint32_t blk, const uint8_t *buf)
{
    uint8_t *im = unit_img();
    long len = im == img2 ? img2_len : img_len;
    (void)ctx;
    if (!im)
        return -5;
    if (blk < 2) {
        boot_writes++;
        return 0;                   /* count them, keep the pattern */
    }
    if ((long)(blk + 1) * 512 > len)
        return -5;
    memcpy(im + blk * 512, buf, 512);
    return 0;
}

/* the 6502 side refuses I/O and language-card pages */
int pd_cin(void *dst, uint16_t src, uint16_t len)
{
    if ((uint32_t)src + len > 0xC000)
        return -1;
    memcpy(dst, mainm + src, len);
    return 0;
}

int pd_cout(uint16_t dst, const void *src, uint16_t len)
{
    if (src == PD_IN_XFER)
        return 0;
    if ((uint32_t)dst + len > 0xC000)
        return -1;
    memcpy(mainm + dst, src, len);
    return 0;
}

/* A2-2134/A2-2932/A2-3816: the bank stub's pd_zone_src (b59tb.s), the same
 * rules in C: xfer_blocks counts the blocks read straight into the caller's
 * buffer (two for the loader's 1 KB read, one for an ordinary 512 B block). */
extern uint16_t xbuf, xreq, xdone;
extern pd_fd_t *file;
static unsigned xfer_blocks;

const uint8_t *pd_zone_src(uint32_t z, uint16_t inblk, uint16_t want)
{
    unsigned i;
    uint32_t at32 = (uint32_t)xbuf + xdone;
    uint16_t at = (uint16_t)at32;
    int page_ok = !(xbuf & 0xFF) && !(xdone & 0xFF) &&
                  at32 >= 0x0200 && at32 <= 0xBE00;
    int loader = page_ok && at32 <= 0xBC00 && xreq - xdone >= 1024 && !inblk &&
                 (file->flags & 0x04) && z < 0x800000ul;
    int normal = page_ok && want == 512 && (inblk == 0 || inblk == 512) &&
                 z < 0x800000ul;

    if (loader || normal) {
        for (i = 0; i < MX_CACHE_SLOTS; i++)
            if (pd.fs.cache[i].valid && pd.fs.cache[i].zone == z)
                break;
        if (i == MX_CACHE_SLOTS) {
            if (loader) {
                if (rd(0, z * 2, mainm + at) || rd(0, z * 2 + 1, mainm + at + 512))
                    return NULL;
                xfer_blocks += 2;
            } else {
                if (rd(0, z * 2 + (inblk ? 1 : 0), mainm + at))
                    return NULL;
                xfer_blocks += 1;
            }
            return PD_IN_XFER - inblk;
        }
    }
    return mx_cache_get(&pd.fs, z);
}

/* -- the kernel's side: parameter lists at $1000, paths at $1100 --------- */

#define PARMS 0x1000
#define PATH1 0x1100
#define PATH2 0x1180
#define BUF   0x4000

static void pstr(uint16_t at, const char *s)
{
    mainm[at] = (uint8_t)strlen(s);
    memcpy(mainm + at + 1, s, strlen(s));
}

static void p16(uint16_t at, uint16_t v)
{
    mainm[at] = (uint8_t)v;
    mainm[at + 1] = (uint8_t)(v >> 8);
}

static uint16_t g16(uint16_t at)
{
    return (uint16_t)(mainm[at] | mainm[at + 1] << 8);
}

static uint8_t mli_path(uint8_t cmd, uint8_t count, const char *path)
{
    memset(mainm + PARMS, 0, 32);
    mainm[PARMS] = count;
    p16(PARMS + 1, PATH1);
    pstr(PATH1, path);
    return pd_call(cmd, PARMS);
}

static int op(const char *path)         /* ref, or -error */
{
    uint8_t e = mli_path(0xC8, 3, path);

    return e ? -e : mainm[PARMS + 5];
}

static uint8_t io(uint8_t cmd, int ref, uint16_t buf, uint16_t req,
                  uint16_t *done)
{
    uint8_t e;

    mainm[PARMS] = 4;
    mainm[PARMS + 1] = (uint8_t)ref;
    p16(PARMS + 2, buf);
    p16(PARMS + 4, req);
    p16(PARMS + 6, 0xAAAA);
    e = pd_call(cmd, PARMS);
    if (done)
        *done = g16(PARMS + 6);
    return e;
}

static uint8_t byref(uint8_t cmd, uint8_t count, int ref)
{
    mainm[PARMS] = count;
    mainm[PARMS + 1] = (uint8_t)ref;
    return pd_call(cmd, PARMS);
}

static uint8_t mark(uint8_t cmd, int ref, uint32_t *v)
{
    uint8_t e;

    mainm[PARMS] = 2;
    mainm[PARMS + 1] = (uint8_t)ref;
    mainm[PARMS + 2] = (uint8_t)*v;
    mainm[PARMS + 3] = (uint8_t)(*v >> 8);
    mainm[PARMS + 4] = (uint8_t)(*v >> 16);
    e = pd_call(cmd, PARMS);
    *v = g16(PARMS + 2) | (uint32_t)mainm[PARMS + 4] << 16;
    return e;
}

static uint8_t create(const char *path, uint8_t type, uint16_t aux,
                      uint8_t storage)
{
    memset(mainm + PARMS, 0, 32);
    mainm[PARMS] = 7;
    p16(PARMS + 1, PATH1);
    pstr(PATH1, path);
    mainm[PARMS + 3] = 0xC3;
    mainm[PARMS + 4] = type;
    p16(PARMS + 5, aux);
    mainm[PARMS + 7] = storage;
    return pd_call(0xC0, PARMS);
}

static uint8_t rename2(const char *a, const char *b)
{
    mainm[PARMS] = 2;
    p16(PARMS + 1, PATH1);
    p16(PARMS + 3, PATH2);
    pstr(PATH1, a);
    pstr(PATH2, b);
    return pd_call(0xC2, PARMS);
}

static uint8_t gfi(const char *path) { return mli_path(0xC4, 10, path); }

static uint8_t link2(const char *oldp, const char *newp)
{
    memset(mainm + PARMS, 0, 8);
    mainm[PARMS] = 2;
    p16(PARMS + 1, PATH1);
    p16(PARMS + 3, PATH2);
    pstr(PATH1, oldp);
    pstr(PATH2, newp);
    return pd_call(PD_LINK, PARMS);
}

/* A2-2465: GET_FILE_INFO with `count` parameters and $A5 preset at
 * +18..+20, so a reply past the 18-byte ProDOS list shows. */
static uint8_t gfi_n(uint8_t count, const char *path)
{
    memset(mainm + PARMS, 0, 32);
    mainm[PARMS] = count;
    p16(PARMS + 1, PATH1);
    pstr(PATH1, path);
    mainm[PARMS + 18] = mainm[PARMS + 19] = mainm[PARMS + 20] = 0xA5;
    return pd_call(0xC4, PARMS);
}

/* Force the ordinary zone cache cold without changing file metadata. */
static void evict_zones(void)
{
    for (unsigned i = 1; i <= MX_CACHE_SLOTS; i++)
        CHECK(mx_cache_get(&pd.fs, pd.fs.s_zones - i), "read unrelated zone");
    block_reads = 0;
}

static void check_failed_zone_fill(void)
{
    uint32_t old = pd.fs.s_zones - MX_CACHE_SLOTS;
    uint32_t incoming = old - 1;
    uint8_t *old_data = img + old * 1024;
    uint8_t *incoming_data = img + incoming * 1024;
    const uint8_t *data;

    memset(old_data, 0x6a, 1024);
    memset(incoming_data, 0x95, 1024);
    for (uint32_t zone = old; zone < pd.fs.s_zones; ++zone)
        CHECK(mx_cache_get(&pd.fs, zone), "warm zone %u", zone);
    fail_read_block = incoming * 2 + 1;
    CHECK(!mx_cache_get(&pd.fs, incoming), "second half read must fail");
    fail_read_block = UINT32_MAX;
    data = mx_cache_get(&pd.fs, old);
    CHECK(data && !memcmp(data, old_data, 1024),
          "old zone is never served under a partially overwritten cache tag");
    data = mx_cache_get(&pd.fs, incoming);
    CHECK(data && !memcmp(data, incoming_data, 1024),
          "retry loads both halves of the incoming zone");
}

static void check_lookup_cache(void)
{
    const char *old = "/tmp/cache-old", *new = "/tmp/cache-new";
    const char *dir = "/tmp/cache-dir";
    uint32_t size;
    uint16_t done;
    int fd;

    CHECK(gfi("/etc/motd") == 0 && gfi("/etc/rc") == 0, "warm alternating paths");
    evict_zones();
    CHECK(gfi("/etc/motd") == 0 && gfi("/etc/rc") == 0 && block_reads == 2,
          "two cached paths only read their shared inode zone: %u blocks", block_reads);

    fd = op("/etc/motd");
    CHECK(fd > 0 && io(0xCA, fd, BUF, 1, &done) == 0 && done == 1,
          "warm descriptor inode");
    evict_zones();
    CHECK(io(0xCA, fd, BUF, 1, &done) == 0 && done == 1 &&
          mainm[BUF] == 'e' && block_reads == 2,
          "cached inode only reads file data: %u blocks", block_reads);
    CHECK(byref(0xCC, 1, fd) == 0, "close warm descriptor");

    CHECK(create(old, 0x04, 0, 1) == 0, "create cached test file");
    fd = op(old);
    size = 99;
    CHECK(fd > 0 && mark(0xD1, fd, &size) == 0 && size == 0, "cache zero EOF");
    mainm[BUF] = 'x';
    CHECK(io(0xCB, fd, BUF, 1, &done) == 0 && done == 1, "extend via write");
    CHECK(mark(0xD1, fd, &size) == 0 && size == 1, "EOF refreshed after write");
    size = 0;
    CHECK(mark(0xD0, fd, &size) == 0, "truncate warm inode");
    CHECK(mark(0xD1, fd, &size) == 0 && size == 0, "EOF refreshed after truncate");
    CHECK(byref(0xCC, 1, fd) == 0, "close cache test file");

    CHECK(gfi(old) == 0 && gfi("/etc/rc") == 0, "warm source, then another path");
    CHECK(rename2(old, new) == 0 && gfi(old) == 0x46 && gfi(new) == 0,
          "rename invalidates non-last path");
    CHECK(mli_path(0xC1, 1, new) == 0 && gfi(new) == 0x46, "unlink invalidates path");
    CHECK(create(dir, 0x0F, 0, 0x0D) == 0 && gfi(dir) == 0, "mkdir visible");
    /* A2-3692: SYS_XUNLINK tags the count ($81 file only, $82 dir only). */
    CHECK(mli_path(0xC1, 0x81, dir) == 0xED && gfi(dir) == 0, "typed FILE keeps a dir");
    CHECK(mli_path(0xC1, 0x83, dir) == 0x53 && gfi(dir) == 0, "typed mode 3 refused");
    CHECK(gfi("/etc/motd") == 0 && mli_path(0xC1, 0x82, "/etc/motd") == 0xEC &&
          gfi("/etc/motd") == 0, "typed DIR keeps a file");
    CHECK(mli_path(0xC1, 0x82, dir) == 0 && gfi(dir) == 0x46, "rmdir invalidates path");
}

/* A2-2961: the parent-directory block hint.  A sequential walk of a
 * multi-zone directory must read each directory zone once rather than
 * rescanning from block 0 on every GET_FILE_INFO, and every mutation must
 * drop the hint so the next lookup still sees the new namespace. */
static void check_dircache(void)
{
    char p[40];
    unsigned i, seq, switch_reads, baseline_reads;

    for (i = 0; i < 40; i++) {
        sprintf(p, "/r%02u", i);
        CHECK(create(p, 0x04, 0, 1) == 0, "create %s", p);
    }
    /* warm the inodes and directory, then drop the ordinary zone cache */
    for (i = 0; i < 40; i++) {
        sprintf(p, "/r%02u", i);
        CHECK(gfi(p) == 0, "warm %s", p);
    }
    evict_zones();
    block_reads = 0;
    for (i = 0; i < 40; i++) {
        sprintf(p, "/r%02u", i);
        CHECK(gfi(p) == 0, "sequential %s", p);
    }
    seq = block_reads;
    /* Without the block hint the 40 lookups read 132 blocks (the second
     * root zone is rescanned on every call); the hinted walk reads 18. */
    CHECK(seq <= 48, "sequential lstat read %u blocks", seq);
    /* A2-3552: the cursor belongs to one caller.  Switching pid must drop
     * the hint so the new caller starts at block 0, not at another
     * process's stale tail block (which would scan it and still fall back). */
    evict_zones();
    block_reads = 0;
    pd_who(2, 0, 0);
    CHECK(gfi("/r00") == 0, "pid switch lookup /r00");
    switch_reads = block_reads;
    /* A2-3552 TEST-01: compare against an explicit drop_paths() baseline
     * (a uid change invokes drop_paths) so a stale tail cursor, which scans
     * the tail block and then falls back, is guaranteed to read more. */
    pd_who(2, 1, 0);
    pd_who(2, 0, 0);
    evict_zones();
    block_reads = 0;
    CHECK(gfi("/r00") == 0, "cleared-cursor baseline lookup /r00");
    baseline_reads = block_reads;
    CHECK(switch_reads <= baseline_reads,
          "pid switch read %u blocks (cleared baseline %u)",
          switch_reads, baseline_reads);
    CHECK(switch_reads == baseline_reads,
          "pid switch block-read equality %u == %u",
          switch_reads, baseline_reads);
    /* invalidation on create/unlink/rename/rmdir */
    CHECK(create("/rnew", 0x04, 0, 1) == 0, "create /rnew");
    CHECK(gfi("/rnew") == 0, "/rnew visible");
    CHECK(mli_path(0xC1, 1, "/r07") == 0, "unlink /r07");
    CHECK(gfi("/r07") == 0x46, "unlink invalidates /r07");
    CHECK(rename2("/r20", "/g20") == 0, "rename /r20 /g20");
    CHECK(gfi("/r20") == 0x46 && gfi("/g20") == 0, "rename invalidates");
    CHECK(create("/rsub", 0x0F, 0, 0x0D) == 0, "mkdir /rsub");
    CHECK(gfi("/rsub") == 0, "/rsub visible");
    CHECK(mli_path(0xC1, 1, "/rsub") == 0, "rmdir /rsub");
    CHECK(gfi("/rsub") == 0x46, "rmdir invalidates");
    /* take the test entries back out so inode use stays unchanged */
    for (i = 0; i < 40; i++) {
        if (i == 7 || i == 20)
            continue;
        sprintf(p, "/r%02u", i);
        CHECK(mli_path(0xC1, 1, p) == 0, "cleanup %s", p);
    }
    CHECK(mli_path(0xC1, 1, "/rnew") == 0, "cleanup /rnew");
    CHECK(mli_path(0xC1, 1, "/g20") == 0, "cleanup /g20");
}

/* A directory as maux's libc reads it: 512 bytes at a time, entry length and
 * count from the header. Fills names "a b c "; returns the file count.
 * A2-1920: every synthesized entry is the wide 56-byte shape (the standard
 * 39 plus the continuation); e[39] is the full name length and e[40..54]
 * the characters after the standard 15. */
static int listdir(const char *path, char *names, int *blocks)
{
    int ref = op(path), n = 0, count, slot = 1;
    uint16_t done;
    uint8_t entlen, epb;

    names[0] = 0;
    *blocks = 0;
    if (ref < 0)
        return ref;
    if (io(0xCA, ref, BUF, 512, &done) || done != 512)
        return -999;
    *blocks = 1;
    count = g16(BUF + 4 + 0x21);
    entlen = mainm[BUF + 4 + 0x1F];
    epb = mainm[BUF + 4 + 0x20];
    /* A2-1920: the synthesized entries are always the wide 56-byte shape
     * (the standard 39 plus the 30-char name continuation). */
    CHECK(entlen == 56 && epb == 9, "header geometry %u/%u", entlen, epb);
    while (n < count) {
        uint8_t *e, len, i;
        char *w;

        if (slot == epb) {
            if (io(0xCA, ref, BUF, 512, &done) || done != 512)
                return -998;
            (*blocks)++;
            slot = 0;
        }
        e = mainm + BUF + 4 + (int)entlen * slot++;
        if (!(e[0] >> 4))
            continue;
        w = names + strlen(names);
        len = (uint8_t)(e[0] & 15);
        for (i = 0; i < len; i++)
            *w++ = (char)e[1 + i];
        if (entlen >= 40 && e[39] > 15) {
            uint8_t full = e[39] > 30 ? 30 : e[39];

            for (i = 15; i < full; i++)
                *w++ = (char)e[40 + i - 15];
        }
        *w++ = ' ';
        *w = 0;
        CHECK(e[0x1D] == 0x80 && !e[0x1C], "case word: verbatim");
        n++;
    }
    CHECK(io(0xCA, ref, BUF, 512, &done) == 0x4C && !done, "directory EOF");
    byref(0xCC, 1, ref);
    return n;
}

/* STATFS free counts against a plain count of the image's bitmaps */
static void check_counts(void)
{
    mx_statfs_t sf;
    uint32_t k, imax = pd.fs.s_ninodes, zmax = pd.fs.s_zones - pd.fs.s_firstdatazone;
    uint32_t ifree = 0, zfree = 0;
    const uint8_t *imap = img + 2 * 1024u;
    const uint8_t *zmap = imap + (size_t)pd.fs.s_imap_blocks * 1024u;

    if (imax >= pd.fs.imap_bits)
        imax = pd.fs.imap_bits - 1;
    if (zmax >= pd.fs.zmap_bits)
        zmax = pd.fs.zmap_bits - 1;
    for (k = 1; k <= imax; k++)
        ifree += !(imap[k >> 3] >> (k & 7) & 1);
    for (k = 1; k <= zmax; k++)
        zfree += !(zmap[k >> 3] >> (k & 7) & 1);
    CHECK(mx_statfs(&pd.fs, &sf) == MX_OK &&
          sf.free_inodes == ifree && sf.free_blocks == zfree,
          "statfs counts %u/%u free, the bitmaps say %u/%u",
          (unsigned)sf.free_blocks, (unsigned)sf.free_inodes,
          (unsigned)zfree, (unsigned)ifree);
}

/* -- who is asking: uid, gid, rwx, sticky, set-user-ID (A2-893) ----------- */

/* the glue's credentials for each caller */
static uint16_t t_uid[16];
static uint8_t t_gid[16];

static void as(uint8_t pid, uint16_t uid, uint8_t gid)
{
    t_uid[pid] = uid;
    t_gid[pid] = gid;
}

static void who(uint8_t pid) { pd_who(pid, t_uid[pid], t_gid[pid]); }

static uint8_t setattr(const char *path, uint8_t mask, uint16_t mode,
                       uint16_t uid, uint16_t gid)
{
    memset(mainm + PARMS, 0, 32);
    mainm[PARMS] = 6;
    p16(PARMS + 1, PATH1);
    pstr(PATH1, path);
    mainm[PARMS + 3] = mask;
    p16(PARMS + 4, mode);
    p16(PARMS + 6, uid);
    p16(PARMS + 8, gid);
    return pd_call(0xD8, PARMS);
}

/* open for reading (the kernel's PRC_ROI says so) or for writing */
static int opn(const char *path, int ro)
{
    mainm[KB_ROI] = ro ? KB_OFTF_RO : 0;
    return op(path);
}

/* the loader's open: its own parameter list address */
static int run(const char *path)
{
    uint8_t e;

    memset(mainm + KB_LOADER, 0, 6);
    mainm[KB_LOADER] = 3;
    p16(KB_LOADER + 1, PATH1);
    pstr(PATH1, path);
    e = pd_call(0xC8, KB_LOADER);
    return e ? -e : mainm[KB_LOADER + 5];
}

static int owner_is(const char *path, uint16_t uid, uint16_t gid)
{
    uint16_t i;
    mx_inode_t in;
    uint16_t ou = mx_uid;
    uint16_t og = mx_gid;
    int e;

    mx_uid = 0;                             /* look as root */
    e = mx_lookup(&pd.fs, path, &i, &in);
    mx_uid = ou;
    mx_gid = og;
    return e == MX_OK && in.uid == uid && in.gid == gid;
}

static void check_perms(void)
{
    enum { ROOT = 1, ALICE = 5, BOB = 6, CAROL = 7 };
    uint16_t done;
    int ref;

    as(ROOT, 0, 0);
    as(ALICE, 1000, 100);
    as(BOB, 1001, 100);                     /* alice's group */
    as(CAROL, 1002, 200);                   /* neither */
    who(ROOT);
    CHECK(create("/pub", 0x0F, 0, 0x0D) == 0, "perm: mkdir /pub");
    CHECK(create("/pub/f", 0x04, 0, 1) == 0, "perm: create /pub/f");
    CHECK(create("/pub/g", 0x04, 0, 1) == 0, "perm: create /pub/g");
    CHECK(create("/pub/shared", 0x0F, 0, 0x0D) == 0, "perm: mkdir shared");
    CHECK(create("/pub/d", 0x0F, 0, 0x0D) == 0, "perm: mkdir d");
    CHECK(create("/pub/d/x", 0x04, 0, 1) == 0, "perm: create d/x");
    CHECK(owner_is("/pub/f", 0, 0), "perm: root owns what root creates");
    CHECK(setattr("/pub/f", 7, 0640, 1000, 100) == 0, "perm: chown+chmod f");
    CHECK(gfi_n(12, "/pub/f") == 0 && g16(PARMS + 18) == 0100640,
          "perm: GFI of 12 reports the real mode S_IFREG|0640");
    CHECK(setattr("/pub/g", 7, 0604, 1000, 100) == 0, "perm: chown+chmod g");
    CHECK(setattr("/pub/shared", 1, 0777, 0, 0) == 0, "perm: shared 0777");
    CHECK(setattr("/pub/d", 7, 0700, 1000, 100) == 0, "perm: d 0700 alice");

    /* owner, group, other, and root */
    who(ALICE);
    CHECK((ref = opn("/pub/f", 1)) >= 1, "perm: owner reads 0640");
    byref(0xCC, 1, ref);
    CHECK((ref = opn("/pub/f", 0)) >= 1 &&
          io(0xCB, ref, BUF, 1, &done) == 0, "perm: owner writes 0640");
    byref(0xCC, 1, ref);
    who(BOB);
    CHECK((ref = opn("/pub/f", 1)) >= 1, "perm: group reads 0640");
    byref(0xCC, 1, ref);
    CHECK((ref = opn("/pub/f", 0)) >= 1 && io(0xCB, ref, BUF, 1, &done) == 0x4E,
          "perm: group may not write 0640 (the open is for either)");
    byref(0xCC, 1, ref);
    CHECK(opn("/pub/f", 0) >= 1 && opn("/pub/f", 0) >= 1, "perm: open twice");
    byref(0xCC, 1, 0);
    mainm[KB_ROI] = KB_OFTF_AP;
    CHECK(op("/pub/f") == -0x4E, "perm: append intent is for writing");
    mainm[KB_ROI] = 0;
    who(CAROL);
    CHECK(opn("/pub/f", 1) == -0x4E, "perm: other may not read 0640");
    CHECK(opn("/pub/g", 1) >= 1, "perm: other reads 0604");
    byref(0xCC, 1, 0);
    who(BOB);
    CHECK(opn("/pub/g", 1) == -0x4E, "perm: the group's bits, not other's");
    who(ROOT);
    CHECK((ref = opn("/pub/f", 1)) >= 1 && opn("/pub/f", 0) >= 1 &&
          opn("/pub/g", 0) >= 1, "perm: root opens anything");
    byref(0xCC, 1, 0);

    /* a write that comes after the mode was taken away */
    who(ALICE);
    ref = opn("/pub/f", 0);
    who(ROOT);
    setattr("/pub/f", 1, 0440, 0, 0);
    who(ALICE);
    CHECK(io(0xCB, ref, BUF, 1, &done) == 0x4E, "perm: write after chmod 0440");
    CHECK(io(0xCA, ref, BUF, 1, &done) == 0, "perm: still reads");
    who(ROOT);
    setattr("/pub/f", 1, 0200, 0, 0);       /* write-only, owner alice */
    who(ALICE);
    CHECK(io(0xCA, ref, BUF, 1, &done) == 0x4E, "perm: read after chmod 0200");
    byref(0xCC, 1, 0);
    who(ROOT);
    setattr("/pub/f", 1, 0640, 0, 0);

    /* search permission on the way: the path cache must not hand a root
     * lookup to someone else */
    who(ROOT);
    CHECK((ref = opn("/pub/d/x", 1)) >= 1, "perm: root walks d");
    byref(0xCC, 1, ref);
    CHECK(gfi("/etc/motd") == 0, "perm: warm another root path before changing caller");
    who(BOB);
    CHECK(opn("/pub/d/x", 1) == -0x4E && opn("/pub/d/x", 0) == -0x4E,
          "perm: no search on d (cache)");
    CHECK(gfi("/pub/d/x") == 0x4E, "perm: no search on d (info)");
    who(ALICE);
    CHECK((ref = opn("/pub/d/x", 1)) >= 1, "perm: its owner walks d");
    byref(0xCC, 1, ref);
    CHECK(mli_path(0xC6, 1, "/pub/d") == 0, "perm: owner cd d");
    mli_path(0xC6, 1, "/");
    who(BOB);
    CHECK(mli_path(0xC6, 1, "/pub/d") == 0x4E, "perm: no cd d");
    CHECK(mli_path(0xC6, 1, "/pub") == 0, "perm: cd /pub");
    mli_path(0xC6, 1, "/");

    /* creating and removing needs write and search in the directory */
    CHECK(create("/pub/new", 0x04, 0, 1) == 0x4E, "perm: bob cannot create in /pub");
    CHECK(create("/pub/shared/b", 0x04, 0, 1) == 0, "perm: bob creates in shared");
    CHECK(owner_is("/pub/shared/b", 1001, 100), "perm: the new file is bob's");
    CHECK(create("/pub/shared/b2", 0x04, 0x0777, 1) == 0 &&
          owner_is("/pub/shared/b2", 1001, 100), "perm: aux is not a gid for a text file");
    CHECK(create("/pub/shared/b3", 0x06, 0x0800, 1) == 0 &&
          owner_is("/pub/shared/b3", 1001, 0x0800), "perm: but a program's load address");
    CHECK(create("/pub/d/y", 0x04, 0, 1) == 0x4E, "perm: no create in d");
    CHECK(mli_path(0xC1, 1, "/pub/d/x") == 0x4E, "perm: no destroy in d");
    CHECK(rename2("/pub/f", "/pub/h") == 0x4E, "perm: no rename in /pub");
    who(ROOT);
    CHECK(create("/pub/rd", 0x0F, 0, 0x0D) == 0, "perm: mkdir /pub/rd");
    who(BOB);
    CHECK(mli_path(0xC1, 1, "/pub/rd") == 0x4E, "perm: no rmdir in /pub");
    who(ROOT);
    CHECK(mli_path(0xC1, 1, "/pub/rd") == 0, "perm: root removes it");
    who(BOB);
    who(CAROL);
    CHECK(mli_path(0xC1, 1, "/pub/shared/b") == 0, "perm: not sticky: anyone removes");
    who(BOB);
    CHECK(mli_path(0xC1, 1, "/pub/shared/b2") == 0, "perm: and its owner");

    /* a sticky directory: /tmp is 01777 */
    who(ROOT);
    CHECK(setattr("/tmp", 1, 01777, 0, 0) == 0, "perm: /tmp sticky");
    who(BOB);
    CHECK(create("/tmp/bf", 0x04, 0, 1) == 0, "perm: bob creates in /tmp");
    who(ALICE);
    CHECK(mli_path(0xC1, 1, "/tmp/bf") == 0x4E, "perm: sticky: no destroy of bob's");
    CHECK(rename2("/tmp/bf", "/tmp/af") == 0x4E, "perm: sticky: no rename of bob's");
    CHECK(create("/tmp/af", 0x04, 0, 1) == 0, "perm: alice creates in /tmp");
    CHECK(rename2("/tmp/af", "/tmp/bf") == 0x4E, "perm: sticky: no rename over bob's");
    CHECK(rename2("/tmp/af", "/tmp/af2") == 0, "perm: sticky: rename her own");
    who(BOB);
    CHECK(mli_path(0xC1, 1, "/tmp/af2") == 0x4E, "perm: sticky: bob not alice's");
    CHECK(mli_path(0xC1, 1, "/tmp/bf") == 0, "perm: sticky: bob removes his own");
    who(ROOT);
    CHECK(mli_path(0xC1, 1, "/tmp/af2") == 0, "perm: sticky: root removes any");
    who(BOB);                           /* a move between directories */
    CHECK(create("/tmp/bx", 0x04, 0, 1) == 0, "perm: sticky: bob's file to move");
    who(ALICE);
    CHECK(rename2("/tmp/bx", "/pub/shared/bx") == 0x4E,
          "perm: sticky: not move bob's file out");
    who(BOB);
    CHECK(rename2("/tmp/bx", "/pub/bx") == 0x4E, "perm: not move into a directory it may not write");
    CHECK(rename2("/tmp/bx", "/pub/shared/bx") == 0, "perm: but his own into one he may");
    CHECK(mli_path(0xC1, 1, "/pub/shared/bx") == 0, "perm: and remove it");
    who(ALICE);
    CHECK(rename2("/pub/f", "/pub/shared/f2") == 0x4E,
          "perm: not move her own file out of a directory she may not write");
    who(BOB);
    CHECK(create("/pub/shared/bd", 0x0F, 0, 0x0D) == 0 &&
          owner_is("/pub/shared/bd", 1001, 100), "perm: a directory it makes is its own");
    CHECK(mli_path(0xC1, 1, "/pub/shared/bd") == 0, "perm: and removes");
    who(ROOT);
    CHECK(setattr("/tmp", 2, 0, 1000, 0) == 0, "perm: alice owns /tmp");
    who(BOB);
    create("/tmp/bf", 0x04, 0, 1);
    who(ALICE);
    CHECK(mli_path(0xC1, 1, "/tmp/bf") == 0, "perm: sticky: the directory's owner removes");
    who(ROOT);
    setattr("/tmp", 2, 0, 0, 0);

    /* chmod, chown, set file info */
    who(BOB);
    CHECK(setattr("/pub/f", 1, 0666, 0, 0) == 0x4E, "perm: bob cannot chmod alice's");
    CHECK(mli_path(0xC3, 7, "/pub/f") == 0x4E, "perm: bob cannot set its info");
    who(ALICE);
    CHECK(setattr("/pub/f", 1, 0660, 0, 0) == 0, "perm: alice chmods her own");
    CHECK(setattr("/pub/f", 2, 0, 1001, 0) == 0x4E, "perm: alice cannot give it away");
    CHECK(setattr("/pub/f", 4, 0, 0, 100) == 0 && owner_is("/pub/f", 1000, 100),
          "perm: but a gid (the aux type) is its owner's to set");
    CHECK(setattr("/pub/f", 6, 0, 1000, 100) == 0x4E, "perm: with a uid, root's");
    who(BOB);
    CHECK(setattr("/pub/f", 4, 0, 0, 100) == 0x4E, "perm: and not another's");
    who(ALICE);
    who(ROOT);
    CHECK(setattr("/pub/f", 2, 0, 1001, 0) == 0 && owner_is("/pub/f", 1001, 100),
          "perm: root gives it away");
    CHECK(setattr("/pub/f", 7, 0640, 1000, 100) == 0, "perm: and back");

    /* the loader: x, no r needed; set-user-ID goes to the kernel */
    CHECK(create("/pub/x", 0x06, 0x0800, 1) == 0, "perm: create /pub/x");
    CHECK((ref = opn("/pub/x", 0)) >= 1 && io(0xCB, ref, BUF, 4, &done) == 0,
          "perm: fill /pub/x");
    byref(0xCC, 1, ref);
    CHECK(setattr("/pub/x", 7, 0711, 1000, 100) == 0, "perm: x 0711");
    CHECK(create("/pub/su", 0x06, 0x0800, 1) == 0, "perm: create /pub/su");
    CHECK(setattr("/pub/su", 7, 04755, 0, 0) == 0, "perm: su 04755");
    CHECK(create("/pub/sg", 0x06, 0x0800, 1) == 0, "perm: create /pub/sg");
    CHECK(setattr("/pub/sg", 7, 02755, 0, 5) == 0, "perm: sg 02755 (not honoured: a gid is a load address)");
    who(CAROL);
    CHECK(run("/pub/f") == -0x4E, "perm: no x: not run");
    CHECK((ref = run("/pub/x")) >= 1, "perm: other runs 0711");
    CHECK(io(0xCA, ref, BUF, 4, &done) == 0 && done == 4,
          "perm: the loader reads without r (%u)", done);
    byref(0xCC, 1, ref);
    CHECK(opn("/pub/x", 1) == -0x4E, "perm: but nobody else reads it");
    /* the kernel's look at a program (the loader's, and the warm-spawn probe that
     * never opens the file): the same x, the same set-user-ID note */
    mainm[KB_XGFI] = 1;
    memset(mainm + KB_SUID, 0xEE, 4);
    CHECK(gfi("/pub/f") == 0x4E, "perm: a look at a program asks for x");
    CHECK(gfi("/pub/x") == 0 && mainm[KB_SUID] == 0xEE, "perm: x for other: ok, no note");
    CHECK(gfi("/pub/su") == 0 && mainm[KB_SUID] == CAROL && mainm[KB_SUID + 1] == 0 &&
          mainm[KB_SUID + 3] == 200, "perm: set-user-ID is noted by the look too");
    mainm[KB_XGFI] = 0;
    memset(mainm + KB_SUID, 0xEE, 4);
    CHECK(gfi("/pub/f") == 0 && gfi("/pub/su") == 0 && mainm[KB_SUID] == 0xEE,
          "perm: an ordinary stat asks for neither");
    memset(mainm + KB_SUID, 0xEE, 4);
    CHECK((ref = run("/pub/x")) >= 1 && mainm[KB_SUID] == 0xEE,
          "perm: a plain program leaves K_SUID alone");
    byref(0xCC, 1, ref);
    CHECK((ref = run("/pub/su")) >= 1 && mainm[KB_SUID] == CAROL &&
          mainm[KB_SUID + 1] == 0 && mainm[KB_SUID + 2] == 0 &&
          mainm[KB_SUID + 3] == 200, "perm: set-user-ID: root, her own gid");
    byref(0xCC, 1, ref);
    memset(mainm + KB_SUID, 0xEE, 4);
    CHECK((ref = run("/pub/sg")) >= 1 && mainm[KB_SUID] == 0xEE,
          "perm: set-group-ID does nothing");
    byref(0xCC, 1, 0);

    who(ROOT);
    byref(0xCC, 1, 0);
}


/* -- the clock and the volume's state (A2-902) ---------------------------- */

static uint16_t sb_state(void)          /* VALID, as the volume has it */
{
    return (uint16_t)(img[1024 + 18] | img[1024 + 19] << 8);
}

static void set_ticks(uint32_t t)
{
    for (int i = 0; i < 4; i++)
        mainm[KB_TICKS + i] = (uint8_t)(t >> (8 * i));
}

static uint8_t set_clock(uint32_t t)    /* SETATTR with the clock bit alone */
{
    memset(mainm + PARMS, 0, 32);
    mainm[PARMS] = 6;
    p16(PARMS + 1, PATH1);
    pstr(PATH1, "/");
    mainm[PARMS + 3] = PD_SA_CLOCK;
    p16(PARMS + 10, (uint16_t)t);
    p16(PARMS + 12, (uint16_t)(t >> 16));
    return pd_call(PD_SETATTR, PARMS);
}

static uint32_t times_of(const char *path, uint32_t *a, uint32_t *c)
{
    uint16_t i;
    mx_inode_t n;

    if (mx_lookup(&pd.fs, path, &i, &n) != MX_OK)
        return 0xFFFFFFFFu;
    if (a)
        *a = n.atime;
    if (c)
        *c = n.ctime;
    return n.mtime;
}

static void check_clock(void)
{
    const uint32_t T = 1797017455ul;     /* 2026-12-11 19:30:55 UTC */
    uint32_t a, c, m;
    uint16_t done;
    int ref;

    who(0);
    set_ticks(6000);                     /* 100 s since boot */
    CHECK(create("/tmp/c0", 0x04, 0, 1) == 0, "create before the clock");
    CHECK(times_of("/tmp/c0", &a, &c) == 0 && a == 0 && c == 0,
          "no clock: the times stay 0");
    CHECK(pd_call(0x82, PARMS) == 0 && !g16(0xBF90) && !g16(0xBF92),
          "no clock: GET_TIME leaves the global page empty");

    as(5, 1000, 100);
    who(5);
    CHECK(set_clock(T) == 0x4E, "an ordinary user may not set the clock");
    who(0);
    CHECK(set_clock(T) == 0, "root sets it");
    CHECK(create("/tmp/c1", 0x04, 0, 1) == 0, "create after the clock");
    m = times_of("/tmp/c1", &a, &c);
    CHECK(m == T && a == T && c == T, "a new file: all three times are now (%lu %lu %lu)",
          (unsigned long)a, (unsigned long)m, (unsigned long)c);
    CHECK(times_of("/tmp", 0, 0) == T, "its directory's mtime moved with the entry");

    set_ticks(6000 + 60 * 7);            /* 7 s later */
    ref = op("/tmp/c1");
    CHECK(ref >= 1, "open c1");
    memcpy(mainm + BUF, "x", 1);
    CHECK(io(0xCB, ref, BUF, 1, &done) == 0 && done == 1, "write one byte");
    byref(0xCC, 1, ref);
    m = times_of("/tmp/c1", &a, &c);
    CHECK(m == T + 7 && c == T + 7 && a == T, "a write: mtime and ctime move, atime stays (%lu %lu %lu)",
          (unsigned long)a, (unsigned long)m, (unsigned long)c);
    CHECK(g16(0xBF90) == (26 << 9 | 12 << 5 | 11) && mainm[0xBF92] == 31 && mainm[0xBF93] == 19,
          "CLOSE refreshed the global page: 2026-12-11 19:31 (%04X %u:%u)", g16(0xBF90),
          mainm[0xBF93], mainm[0xBF92]);

    set_ticks(6000 + 60 * 70);           /* a minute and a bit on */
    CHECK(setattr("/tmp/c1", 1, 0600, 0, 0) == 0, "chmod");
    m = times_of("/tmp/c1", &a, &c);
    CHECK(m == T + 7 && c == T + 70 && a == T, "chmod: ctime only (%lu %lu)", (unsigned long)m, (unsigned long)c);
    memset(mainm + PARMS, 0xA5, 8);
    CHECK(pd_call(0x82, PARMS) == 0 && mainm[0xBF92] == 32 &&
          mainm[PARMS] == 0xA5 && mainm[PARMS + 7] == 0xA5,
          "GET_TIME: ignores the parameter list and updates only the Global Page");
    CHECK(gfi("/tmp/c1") == 0 && g16(PARMS + 10) == (26 << 9 | 12 << 5 | 11) &&
          mainm[PARMS + 12] == 31 && mainm[PARMS + 13] == 19,
          "GET_FILE_INFO shows it: modified 19:31");
    CHECK(mx_setattr(&pd.fs, "/tmp/c1", MX_SA_MTIME, 0, 0, 0, 1000000000ul) == MX_OK &&
          times_of("/tmp/c1", &a, &c) == 1000000000ul && c == 1000000000ul,
          "an explicit mtime (touch) still wins");
}

static int write_text(const char *path, const char *text)
{
    uint16_t done = 0, n = (uint16_t)strlen(text);
    int ref = op(path);

    if (ref < 1)
        return -1;
    memcpy(mainm + BUF, text, n);
    if (io(0xCB, ref, BUF, n, &done) != 0 || done != n || byref(0xCC, 1, ref) != 0)
        return -1;
    return 0;
}

static int text_is(const char *path, const char *text)
{
    uint16_t done = 0, n = (uint16_t)strlen(text);
    int ref = op(path);

    if (ref < 1)
        return 0;
    if (io(0xCA, ref, BUF, n, &done) != 0 || done != n ||
        memcmp(mainm + BUF, text, n) != 0 || byref(0xCC, 1, ref) != 0)
        return 0;
    return 1;
}

/* A2-3646 (KERN-02): the A2-3624 alias sharing in minix_rw.c is only safe if
 * rename/link scratch lifetimes stay disjoint. Exercise those paths through
 * the MLI on the patched host VFS: cross-directory file overwrite, overwrite
 * of an empty directory (refused across directories, accepted within one),
 * rename of a directory under itself, and hard link/rename/unlink aliases.
 * test-direct-minix.sh runs fsck on the resulting image afterward. */
static void check_rename_link_aliases(void)
{
    uint16_t i1 = 0, i2 = 0;
    mx_inode_t st;

    /* Cross-directory rename over an existing file. */
    CHECK(create("/tmp/rl_src", 0x04, 0, 1) == 0 &&
          write_text("/tmp/rl_src", "source") == 0,
          "rename aliases: create cross-dir source");
    CHECK(create("/etc/rl_dst", 0x04, 0, 1) == 0 &&
          write_text("/etc/rl_dst", "target") == 0,
          "rename aliases: create cross-dir target");
    CHECK(rename2("/tmp/rl_src", "/etc/rl_dst") == 0,
          "rename aliases: cross-dir rename over existing file");
    CHECK(gfi("/tmp/rl_src") == 0x46 && gfi("/etc/rl_dst") == 0 &&
          text_is("/etc/rl_dst", "source"),
          "rename aliases: cross-dir overwrite leaves source content under new name");
    CHECK(mli_path(0xC1, 1, "/etc/rl_dst") == 0,
          "rename aliases: cleanup cross-dir target");

    /* Same-directory rename over an empty directory keeps the source tree. */
    CHECK(create("/tmp/rl_da", 0x0F, 0, 0x0D) == 0 &&
          create("/tmp/rl_da/child", 0x04, 0, 1) == 0 &&
          write_text("/tmp/rl_da/child", "child") == 0,
          "rename aliases: create dir source and child");
    CHECK(create("/tmp/rl_db", 0x0F, 0, 0x0D) == 0,
          "rename aliases: create empty dir target");
    CHECK(rename2("/tmp/rl_da", "/tmp/rl_db") == 0,
          "rename aliases: rename dir over empty dir");
    CHECK(gfi("/tmp/rl_da") == 0x46 && gfi("/tmp/rl_db") == 0 &&
          gfi("/tmp/rl_db/child") == 0 && text_is("/tmp/rl_db/child", "child"),
          "rename aliases: dir contents survive empty-dir overwrite");
    CHECK(mli_path(0xC1, 1, "/tmp/rl_db/child") == 0 &&
          mli_path(0xC1, 1, "/tmp/rl_db") == 0,
          "rename aliases: cleanup dir overwrite");

    /* Cross-directory directory moves (including over an empty dir) are
     * refused without touching either tree. */
    CHECK(create("/tmp/rl_xdir", 0x0F, 0, 0x0D) == 0 &&
          create("/etc/rl_ydir", 0x0F, 0, 0x0D) == 0,
          "rename aliases: create cross-dir dirs");
    CHECK(rename2("/tmp/rl_xdir", "/etc/rl_ydir") == 0x53,
          "rename aliases: cross-dir dir over empty dir refused");
    CHECK(gfi("/tmp/rl_xdir") == 0 && gfi("/etc/rl_ydir") == 0,
          "rename aliases: refused cross-dir dir leaves both trees");
    CHECK(mli_path(0xC1, 1, "/tmp/rl_xdir") == 0 &&
          mli_path(0xC1, 1, "/etc/rl_ydir") == 0,
          "rename aliases: cleanup cross-dir dirs");

    /* Rename a directory under itself: refused, original tree intact. */
    CHECK(create("/tmp/rl_self", 0x0F, 0, 0x0D) == 0 &&
          create("/tmp/rl_self/sub", 0x0F, 0, 0x0D) == 0,
          "rename aliases: create self-tree");
    CHECK(rename2("/tmp/rl_self", "/tmp/rl_self/sub/moved") == 0x53,
          "rename aliases: rename dir under itself refused");
    CHECK(gfi("/tmp/rl_self") == 0 && gfi("/tmp/rl_self/sub") == 0 &&
          gfi("/tmp/rl_self/sub/moved") == 0x46,
          "rename aliases: self-rename leaves original tree intact");
    CHECK(mli_path(0xC1, 1, "/tmp/rl_self/sub") == 0 &&
          mli_path(0xC1, 1, "/tmp/rl_self") == 0,
          "rename aliases: cleanup self-tree");

    /* Hard link across directories, rename the linked name, then unlink
     * one name and verify the survivor still resolves byte-exactly. */
    CHECK(create("/tmp/rl_lsrc", 0x04, 0, 1) == 0 &&
          write_text("/tmp/rl_lsrc", "linked") == 0,
          "rename aliases: create link source");
    CHECK(link2("/tmp/rl_lsrc", "/etc/rl_ldst") == 0,
          "rename aliases: cross-dir LINK");
    CHECK(mx_lookup(&pd.fs, "/tmp/rl_lsrc", &i1, &st) == MX_OK &&
          mx_lookup(&pd.fs, "/etc/rl_ldst", &i2, &st) == MX_OK &&
          i1 == i2 && st.nlinks == 2,
          "rename aliases: LINK shares one inode with two names");
    CHECK(gfi("/tmp/rl_lsrc") == 0 && gfi("/etc/rl_ldst") == 0 &&
          text_is("/etc/rl_ldst", "linked"),
          "rename aliases: LINK destination reads source content");
    CHECK(link2("/tmp/rl_lsrc", "/etc/rl_ldst") == 0x47,
          "rename aliases: LINK over existing name refused");
    CHECK(rename2("/etc/rl_ldst", "/tmp/rl_lren") == 0,
          "rename aliases: rename linked name across directories");
    CHECK(gfi("/etc/rl_ldst") == 0x46 && gfi("/tmp/rl_lsrc") == 0 &&
          gfi("/tmp/rl_lren") == 0 &&
          text_is("/tmp/rl_lsrc", "linked") && text_is("/tmp/rl_lren", "linked"),
          "rename aliases: linked names survive rename");
    CHECK(mli_path(0xC1, 1, "/tmp/rl_lsrc") == 0 &&
          gfi("/tmp/rl_lren") == 0 && text_is("/tmp/rl_lren", "linked"),
          "rename aliases: unlink leaves surviving link intact");
    CHECK(mli_path(0xC1, 1, "/tmp/rl_lren") == 0,
          "rename aliases: cleanup surviving link");
}

static void check_state(void)
{
    int ref;

    CHECK(sb_state() == 0, "mounted: the volume is dirty (%u)", sb_state());
    CHECK(create("/tmp/s1", 0x04, 0, 1) == 0 && sb_state() == 0,
          "a change leaves it dirty (not marked clean after every call)");
    ref = op("/tmp/s1");
    CHECK(ref >= 1, "open s1");
    CHECK(byref(0xCD, 1, ref) == 0 && sb_state() == 0, "FLUSH of one file: still dirty");
    CHECK(byref(0xCD, 1, 0) == 0 && sb_state() == 1, "FLUSH of all (sync): clean");
    CHECK(create("/tmp/s2", 0x04, 0, 1) == 0 && sb_state() == 0, "a change after it: dirty again");
    as(5, 1000, 100);
    who(5);
    memset(mainm + PARMS, 0, 32);               /* sync(2): SETATTR, the sync bit alone */
    mainm[PARMS] = 6;
    mainm[PARMS + 3] = PD_SA_SYNC;
    CHECK(pd_call(PD_SETATTR, PARMS) == 0 && sb_state() == 1, "sync(2), by anyone: clean");
    who(0);
    CHECK(create("/tmp/s2b", 0x04, 0, 1) == 0 && sb_state() == 0, "and dirty by the next change");
    CHECK(byref(0xCC, 1, 0) == 0 && sb_state() == 1, "CLOSE of all (bye, shutdown): clean");

    /* a volume left dirty is reported at the mount, a clean one is not */
    CHECK(create("/tmp/s3", 0x04, 0, 1) == 0 && sb_state() == 0, "dirty once more");
    pd_init(rd, wr);
    pd.slot = 7;
    memset(mainm + PARMS, 0, 4);
    mainm[PARMS + 4] = 63;                       /* A2-1385: vfs, no tmpfs */
    mainm[PARMS + 5] = 0xFF;
    CHECK(pd_call(PD_MOUNT, PARMS) == 0xDD && pd.mounted && sb_state() == 0 &&
          g16(PARMS + 6) == pd.fs.s_ninodes && mainm[PARMS + 8] == 63 &&
          mainm[PARMS + 9] == 0xFF && mainm[PARMS + 10] == 0,
          "mounting a dirty volume: mounted, and says so (E_DIRTY)");
    CHECK(gfi("/tmp/s3") == 0, "and it works");
    CHECK(byref(0xCC, 1, 0) == 0 && sb_state() == 1, "synced");
    pd_init(rd, wr);
    pd.slot = 7;
    mainm[PARMS + 4] = 63;
    mainm[PARMS + 5] = 61;
    CHECK(pd_call(PD_MOUNT, PARMS) == 0 && sb_state() == 0 &&
          g16(PARMS + 6) == pd.fs.s_ninodes && mainm[PARMS + 8] == 63 &&
          mainm[PARMS + 9] == 61 && mainm[PARMS + 10] == 1,
          "mounting a clean one: no word, and dirty from then on");
    CHECK(byref(0xCC, 1, 0) == 0 && sb_state() == 1, "and clean at the end (the fsck below wants it)");
}

/* -- A2-1391: the mount table, through the private MLI calls ------------ */

static uint8_t mnt_op(uint8_t op, const char *path, uint8_t unit)
{
    mainm[PARMS] = op;
    p16(PARMS + 1, PATH1);
    pstr(PATH1, path);
    mainm[PARMS + 3] = unit;
    return pd_call(op == 1 ? PD_MMOUNT : PD_UMOUNT, PARMS);
}

static uint8_t mnt_list(void)
{
    memset(mainm + PARMS, 0, 4);
    mainm[PARMS] = 6;
    p16(PARMS + 1, BUF);
    return pd_call(PD_MNTLST, PARMS);
}

static void check_mounts(void)
{
    uint16_t done;
    uint32_t res;
    int ref, ref2;

    mli_path(0xC6, 1, "/");                    /* a known cwd */
    /* A2-1412: a fixed point with no volume must fall back to the root */
    CHECK(create("/home/pre", 0x04, 0, 1) == 0,
          "create under an unmounted /home");
    ref = op("/home/pre");
    CHECK(ref >= 1, "open it back on the root: %d", ref);
    if (ref >= 1)
        byref(0xCC, 1, ref);
    CHECK(mli_path(0xC1, 1, "/home/pre") == 0, "drop it");
    CHECK(mnt_list() == 0, "PD_MNTLST works");
    CHECK(mainm[BUF] == 1 && !mainm[BUF + 1] && !mainm[BUF + 2],
          "root unit 1, /mnt and /home off");

    mainm[PARMS] = 2;
    p16(PARMS + 1, PATH1);
    pstr(PATH1, "/");
    p16(PARMS + 3, BUF);
    CHECK(pd_call(0xDB, PARMS) == 0, "statfs /");
    res = (uint32_t)mainm[BUF + 24] | (uint32_t)mainm[BUF + 25] << 8 |
          (uint32_t)mainm[BUF + 26] << 16 | (uint32_t)mainm[BUF + 27] << 24;
    CHECK(res == 0x50530107u, "statfs reserved = slot 7 unit 1 'SP' (%08lx)",
          (unsigned long)res);

    CHECK(mnt_op(1, "/mnt", 2) == 0, "mount unit 2 at /mnt");
    CHECK(mnt_list() == 0 && mainm[BUF] == 1 && mainm[BUF + 1] == 2,
          "the table shows root 1 and /mnt 2");
    ref = op("/mnt/b.txt");
    CHECK(ref >= 1, "open /mnt/b.txt: %d", ref);
    CHECK(io(0xCA, ref, BUF, 13, &done) == 0 && done == 13 &&
          !memcmp(mainm + BUF, "second volume", 13), "read the second volume");
    ref2 = op("/etc/motd");
    CHECK(ref2 >= 1, "open the root while /mnt is mounted");
    {
        uint32_t back = 0;
        CHECK(mark(0xCE, ref, &back) == 0, "rewind the mounted fd");
    }
    CHECK(io(0xCA, ref, BUF, 6, &done) == 0 && !memcmp(mainm + BUF, "second", 6),
          "the mounted fd reads its own volume after a switch");
    CHECK(io(0xCA, ref2, BUF, 5, &done) == 0 && !memcmp(mainm + BUF, "hello", 5),
          "the root fd reads the root after a switch");
    CHECK(byref(0xCC, 1, ref) == 0 && byref(0xCC, 1, ref2) == 0, "both close");

    CHECK(mnt_op(2, "/mnt", 0) == 0, "umount /mnt");
    CHECK(mnt_list() == 0 && !mainm[BUF + 1], "the /mnt slot is clear");
    CHECK(op("/mnt/b.txt") == -0x46, "/mnt is the root's again");

    CHECK(mnt_op(2, "/", 0) == 0x50, "root-umount guard (EBUSY)");
    CHECK(mnt_op(2, "/nope", 0) == 0x46, "umount of a non-point (ENOENT)");
    CHECK(mnt_op(2, "/mnt", 0) == 0x46, "umount of an unmounted point (ENOENT)");
    CHECK(mnt_op(1, "/mnt", 0) == 0x53, "unit 0 refused (EINVAL)");
    CHECK(mnt_op(1, "/mnt", 9) == 0x53, "unit 9 refused (EINVAL)");
    CHECK(mnt_op(1, "/var", 2) == 0x53, "a non-point is refused (EINVAL)");
    CHECK(mnt_op(1, "/mnt/x", 2) == 0x53, "a nested path is refused (EINVAL)");

    CHECK(mnt_op(1, "/mnt", 2) == 0, "mount unit 2 again");
    CHECK(mnt_op(1, "/mnt", 3) == 0x50, "the point twice (EBUSY)");
    CHECK(mnt_op(1, "/home", 2) == 0x50, "the unit twice (EBUSY)");
    ref = op("/mnt/b.txt");
    CHECK(mnt_op(2, "/mnt", 0) == 0x50, "umount with a file open (EBUSY)");
    byref(0xCC, 1, ref);
    CHECK(mnt_op(2, "/mnt", 0) == 0, "umount after the close");

    CHECK(mnt_op(1, "/home", 5) == 0x27, "unit 5 has no volume (E_IO)");
    CHECK(mnt_list() == 0 && !mainm[BUF + 2], "no /home entry after the failure");
    ref = op("/etc/motd");
    CHECK(ref >= 1, "the root still works after the failed mount");
    byref(0xCC, 1, ref);

    CHECK(mnt_op(1, "/mnt", 2) == 0, "mount 2 /mnt");
    CHECK(mnt_op(1, "/home", 3) == 0, "mount 3 /home");
    CHECK(mnt_list() == 0 && mainm[BUF + 1] == 2 && mainm[BUF + 2] == 3,
          "both additional mounts listed");
    CHECK(mnt_op(1, "/mnt", 4) == 0x50, "the table is full (EBUSY)");
    CHECK(mnt_op(2, "/mnt", 0) == 0 && mnt_op(2, "/home", 0) == 0,
          "both unmounted");
    CHECK(mnt_list() == 0 && !mainm[BUF + 1] && !mainm[BUF + 2],
          "only the root remains");
    /* A2-1412: the create/delete under /home left dirty zones; sync so the
     * saved image is clean (the shell fsck after this test wants s_state=1) */
    CHECK(byref(0xCC, 1, 0) == 0 && sb_state() == 1, "final sync is clean");
}

/* A2-1925, ported by A2-1937: readdir() amplification. The directory is
 * created through the MLI path (spread over NLOCAL entries with FILL fillers
 * between them, so a scattered inode table can be modelled), then listed
 * through the same 512-byte block reads maux's libc uses (listdir), with a
 * cold zone cache.  Prints the VFS 512-byte block-read count: the physical
 * cost driver.
 *
 * On this base (A2-1920) synthesized entries are always the wide 56-byte
 * shape (9 per block) and make_dirblk rescans the directory per block, so
 * the floors are 254 (packed) and 450 (scattered) block reads. */
static void check_dirperf(int fill, int name_frag)
{
    static char names[4096];
    char path[64], jpath[64];
    int i, j, n, blocks;

    CHECK(create("/tmp/perf", 0x0F, 0, 0x0D) == 0, "mkdir /tmp/perf");
    if (fill > 0)
        CHECK(create("/tmp/fill", 0x0F, 0, 0x0D) == 0, "mkdir /tmp/fill");
    for (i = 1; i <= 212; i++) {
        snprintf(path, sizeof path, "/tmp/perf/%s%03d", name_frag ? "long-name-" : "f", i);
        CHECK(create(path, 0x04, 0, 1) == 0, "create %s", path);
        for (j = 0; j < fill; j++) {
            snprintf(jpath, sizeof jpath, "/tmp/fill/x%03d_%03d", i, j);
            CHECK(create(jpath, 0x04, 0, 1) == 0, "create %s", jpath);
        }
    }
    evict_zones();
    block_reads = 0;
    n = listdir("/tmp/perf", names, &blocks);
    CHECK(n == 212, "dirperf entries: %d", n);
    printf("DIRPERF fill=%d frag=%d entries=%d blocks=%d block_reads=%u\n",
           fill, name_frag, n, blocks, (unsigned)block_reads);
    /* A2-1937 ceilings from the measured values on fac443d3: packed 254,
     * scattered 450.  A2-1977 restored the dircur resume: packed 62,
     * scattered 272, so the packed bound now also catches a return to the
     * per-block rescan (254) as well as a per-entry cache walk. */
    CHECK(block_reads <= (fill ? 290u : 80u),
          "dirperf block reads %u over budget", (unsigned)block_reads);
}

/* A2-2134/A2-3816: the loader's 1 KB zone reads and an ordinary fd's full
 * 512-byte block reads of uncached zones go straight into the destination;
 * cached (here dirty) zones, short/EOF/unaligned requests, unaligned or
 * out-of-range buffers and 1 KB ordinary requests keep the cache path; the
 * bytes are the file's either way. */
static void check_xfer_direct(void)
{
    static uint8_t pat[5000];
    uint16_t done, left = sizeof pat, n;
    unsigned i, at = 0, cache0;
    int ref;

    for (i = 0; i < sizeof pat; i++)
        pat[i] = (uint8_t)(i * 7 + (i >> 8));
    CHECK(create("/etc/xprog", 0x06, 0x0800, 1) == 0, "xd: create");
    ref = opn("/etc/xprog", 0);
    memcpy(mainm + BUF, pat, sizeof pat);
    CHECK(ref >= 1 && io(0xCB, ref, BUF, sizeof pat, &done) == 0 && done == sizeof pat,
          "xd: write %u", done);
    CHECK(byref(0xCC, 1, ref) == 0, "xd: close");
    evict_zones();

    /* cold 512-byte loader reads (the A2-2134 pattern) */
    ref = run("/etc/xprog");
    CHECK(ref >= 1, "xd: loader open %d", ref);
    xfer_blocks = 0;
    cache0 = (unsigned)pd.fs.cache_misses;
    while (left) {
        n = left < 512 ? left : 512;
        memset(mainm + KB_XFER, 0xEE, 512);
        CHECK(io(0xCA, ref, KB_XFER, n, &done) == 0 && done == n &&
              !memcmp(mainm + KB_XFER, pat + at, n), "xd: chunk at %u", at);
        if (done != n)
            break;
        at += n;
        left -= n;
    }
    /* A2-3816: full 512 B blocks go straight in (9 blocks of the 5000 B
     * file); only the 392 B EOF tail keeps the cache path (one zone fill) */
    CHECK(xfer_blocks == 9 && pd.fs.cache_misses == cache0 + 1,
          "xd: 512-byte reads: full blocks direct, tail cached (%u, %u)", xfer_blocks,
          (unsigned)(pd.fs.cache_misses - cache0));
    CHECK(io(0xCA, ref, KB_XFER, 512, &done) == 0x4C, "xd: EOF");

    /* A2-2932: the kernel loader asks for 1 KB every time, into its
     * page-aligned 1 KB io_buffer: both blocks of each zone straight in, the
     * last (short) zone too, and nothing written past the buffer */
    {
        uint32_t v = 0;
        const uint16_t iob = KB_XFER - 0x400;

        evict_zones();
        CHECK(mark(0xCE, ref, &v) == 0, "xd1k: rewind");
        xfer_blocks = 0;
        cache0 = (unsigned)pd.fs.cache_misses;
        at = 0;
        left = sizeof pat;
        while (left) {
            n = left < 1024 ? left : 1024;
            memset(mainm + iob, 0xEE, 1024 + 16);
            CHECK(io(0xCA, ref, iob, 1024, &done) == 0 && done == n &&
                  !memcmp(mainm + iob, pat + at, n) && mainm[iob + 1024] == 0xEE &&
                  mainm[iob + 1024 + 15] == 0xEE, "xd1k: chunk at %u", at);
            if (done != n)
                break;
            at += n;
            left -= n;
        }
        /* 5 zones x 2 blocks straight in (the last holds 904 B), no fill */
        CHECK(xfer_blocks == 10 && pd.fs.cache_misses == cache0,
              "xd1k: 10 blocks straight in, no cache fill (%u, %u)", xfer_blocks,
              (unsigned)(pd.fs.cache_misses - cache0));
        CHECK(io(0xCA, ref, iob, 1024, &done) == 0x4C, "xd1k: EOF");
    }

    /* a short aligned request goes through the cache and writes only what it
     * transfers: XFER_BUF past it keeps the kernel's bytes */
    {
        uint32_t v = 0;
        evict_zones();
        xfer_blocks = 0;
        memset(mainm + KB_XFER, 0xEE, 512);
        CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, KB_XFER, 100, &done) == 0 &&
              done == 100 && !memcmp(mainm + KB_XFER, pat, 100) && !xfer_blocks &&
              mainm[KB_XFER + 100] == 0xEE && mainm[KB_XFER + 511] == 0xEE,
              "xd: short request: cache path, XFER_BUF tail untouched");
    }
    /* not block-aligned: the cache path, same bytes */
    {
        uint32_t v = 100;
        xfer_blocks = 0;
        CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, KB_XFER, 512, &done) == 0 &&
              done == 512 && !memcmp(mainm + KB_XFER, pat + 100, 512) && !xfer_blocks,
              "xd: unaligned read via the cache");
    }
    /* a cached zone -- dirty, newer than the volume -- comes from the cache */
    {
        uint32_t v = 1024;
        int hit = -1;

        evict_zones();
        CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, BUF, 16, &done) == 0,
              "xd: a plain read caches zone 1");
        for (i = 0; i < MX_CACHE_SLOTS; i++)
            if (pd.fs.cache[i].valid && !memcmp(pd.fs.cache[i].data, pat + 1024, 1024))
                hit = (int)i;
        CHECK(hit >= 0, "xd: zone 1 slot");
        if (hit >= 0) {
            pd.fs.cache[hit].data[476] ^= 0xFF;
            pd.fs.cache[hit].dirty = 1;
        }
        v = 1024;
        xfer_blocks = 0;
        CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, KB_XFER, 512, &done) == 0 &&
              done == 512 && mainm[KB_XFER + 476] == (pat[1500] ^ 0xFF) && !xfer_blocks,
              "xd: dirty cached zone via the cache");
        if (hit >= 0) {
            pd.fs.cache[hit].data[476] ^= 0xFF;     /* as it was: nothing to write */
            pd.fs.cache[hit].dirty = 0;
        }
        /* A2-2932: a request short of the zone, or into a buffer that is
         * not page-aligned, takes the cache path and writes only its bytes */
        v = 2048;
        evict_zones();
        xfer_blocks = 0;
        memset(mainm + KB_XFER, 0xEE, 520);
        CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, KB_XFER, 513, &done) == 0 &&
              done == 513 && !memcmp(mainm + KB_XFER, pat + 2048, 513) && !xfer_blocks &&
              mainm[KB_XFER + 513] == 0xEE,
              "xd: 513-byte request via the cache, the buffer past it untouched");
        v = 3072;
        xfer_blocks = 0;
        CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, BUF + 1, 512, &done) == 0 &&
              done == 512 && !memcmp(mainm + BUF + 1, pat + 3072, 512) && !xfer_blocks,
              "xd: unaligned buffer via the cache");
    }
    /* a driver error is an I/O error */
    {
        uint32_t v = 3072;              /* A2-2932: a 1 KB read, block 2 fails */
        evict_zones();
        CHECK(mark(0xCE, ref, &v) == 0, "xd: seek 3072");
        {
            uint32_t z;
            mx_inode_t in;
            uint16_t ino2;

            mx_uid = 0;
            CHECK(mx_lookup(&pd.fs, "/etc/xprog", &ino2, &in) == MX_OK &&
                  mx_zone_at(&pd.fs, &in, 3, &z) == MX_OK, "xd: zone 3");
            fail_read_block = z * 2 + 1;
        }
        xfer_blocks = 0;
        CHECK(io(0xCA, ref, KB_XFER - 0x400, 1024, &done) == 0x27 && !xfer_blocks,
              "xd: driver error on the zone's 2nd block -> $27");
        fail_read_block = UINT32_MAX;
    }
    CHECK(byref(0xCC, 1, ref) == 0, "xd: close loader fd");

    /* A2-3816: an ordinary fd's 1 KB request is not one full 512-byte block,
     * so it keeps the cache path; its full 512-byte blocks go straight in */
    ref = opn("/etc/xprog", 1);
    evict_zones();
    xfer_blocks = 0;
    CHECK(ref >= 1 && io(0xCA, ref, KB_XFER - 0x400, 1024, &done) == 0 && done == 1024 &&
          !memcmp(mainm + KB_XFER - 0x400, pat, 1024) && !xfer_blocks,
          "xd: ordinary 1 KB request via the cache");
    {
        uint32_t v = 0;

        evict_zones();
        CHECK(mark(0xCE, ref, &v) == 0, "xd2: rewind");
        xfer_blocks = 0;
        cache0 = (unsigned)pd.fs.cache_misses;
        CHECK(io(0xCA, ref, KB_XFER, 512, &done) == 0 && done == 512 &&
              !memcmp(mainm + KB_XFER, pat, 512) && xfer_blocks == 1 &&
              pd.fs.cache_misses == cache0,
              "xd2: ordinary block 0 straight in (%u, %u)", xfer_blocks,
              (unsigned)(pd.fs.cache_misses - cache0));
        xfer_blocks = 0;
        cache0 = (unsigned)pd.fs.cache_misses;
        CHECK(io(0xCA, ref, KB_XFER, 512, &done) == 0 && done == 512 &&
              !memcmp(mainm + KB_XFER, pat + 512, 512) && xfer_blocks == 1 &&
              pd.fs.cache_misses == cache0,
              "xd2: ordinary block 1 straight in (%u, %u)", xfer_blocks,
              (unsigned)(pd.fs.cache_misses - cache0));
        /* A2-3816 destination bounds: the last 512 B fit at $BE00; $C000 is
         * not Main RAM and must stay on the cache path (then E_PARAM), and a
         * loader 1 KB zone needs room for two blocks ($BC00, not $BD00) */
        evict_zones();
        xfer_blocks = 0;
        CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, 0xBE00, 512, &done) == 0 &&
              done == 512 && !memcmp(mainm + 0xBE00, pat, 512) && xfer_blocks == 1,
              "xd2: ordinary read at $BE00 goes straight in");
        evict_zones();
        xfer_blocks = 0;
        CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, 0xC000, 512, &done) == 0x53 &&
              !xfer_blocks, "xd2: ordinary read at $C000 stays on the cache path");
        {
            int lref = run("/etc/xprog");

            evict_zones();
            xfer_blocks = 0;
            CHECK(lref >= 1 && io(0xCA, lref, 0xBC00, 1024, &done) == 0 &&
                  done == 1024 && !memcmp(mainm + 0xBC00, pat, 1024) && xfer_blocks == 2,
                  "xd2: loader 1 KB read at $BC00 goes straight in");
            evict_zones();
            xfer_blocks = 0;
            CHECK(io(0xCA, lref, 0xBD00, 1024, &done) == 0x53 && !xfer_blocks,
                  "xd2: loader 1 KB read at $BD00 stays on the cache path");
            CHECK(byref(0xCC, 1, lref) == 0, "xd2: close loader probe fd");
        }
        evict_zones();
        CHECK(mark(0xCE, ref, &v) == 0, "xd2: rewind for tail");
        /* A short EOF tail (n < 512) keeps the cache path and XFER_BUF tail */
        v = 4608;
        xfer_blocks = 0;
        memset(mainm + KB_XFER, 0xEE, 512);
        CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, KB_XFER, 512, &done) == 0 &&
              done == (uint16_t)(sizeof pat - 4608) &&
              !memcmp(mainm + KB_XFER, pat + 4608, done) && !xfer_blocks &&
              mainm[KB_XFER + done] == 0xEE,
              "xd2: ordinary EOF tail via the cache, tail untouched");
        /* A cached zone (here dirty, newer than the volume) still comes from
         * the cache on an ordinary 512-byte block read */
        {
            int hit = -1;

            evict_zones();
            v = 1024;
            CHECK(mark(0xCE, ref, &v) == 0 && io(0xCA, ref, BUF, 16, &done) == 0,
                  "xd2: plain read caches zone 1");
            for (i = 0; i < MX_CACHE_SLOTS; i++)
                if (pd.fs.cache[i].valid && !memcmp(pd.fs.cache[i].data, pat + 1024, 1024))
                    hit = (int)i;
            if (hit >= 0) {
                pd.fs.cache[hit].data[476] ^= 0xFF;
                pd.fs.cache[hit].dirty = 1;
            }
            v = 1024;
            xfer_blocks = 0;
            CHECK(hit >= 0 && mark(0xCE, ref, &v) == 0 &&
                  io(0xCA, ref, KB_XFER, 512, &done) == 0 && done == 512 &&
                  mainm[KB_XFER + 476] == (pat[1500] ^ 0xFF) && !xfer_blocks,
                  "xd2: dirty cached zone via the cache");
            if (hit >= 0) {
                pd.fs.cache[hit].data[476] ^= 0xFF;
                pd.fs.cache[hit].dirty = 0;
            }
        }
    }
    CHECK(byref(0xCC, 1, ref) == 0, "xd: close");
    CHECK(mli_path(0xC1, 1, "/etc/xprog") == 0, "xd: destroy");
}

/* gh#33 PD_GETDENTS: dirent/plus/NO_TYPE records, cursor restore on a
 * short buffer (E_PARAM, unmoved), EOF-as-0, SET_MARK rewind, NOTDIR. */
static uint8_t gd(int ref, uint16_t len, uint8_t flags, uint16_t *done)
{
    uint8_t e;

    memset(mainm + PARMS, 0, 16);
    mainm[PARMS] = 6;
    mainm[PARMS + 1] = (uint8_t)ref;
    p16(PARMS + 2, BUF);
    p16(PARMS + 4, len);
    mainm[PARMS + 6] = flags;
    p16(PARMS + 7, 0xAAAA);
    e = pd_call(PD_GETDENTS, PARMS);
    if (done)
        *done = g16(PARMS + 7);
    return e;
}

static void check_getdents(void)
{
    uint16_t done;
    uint32_t v;
    char got[8][31];
    int ngot = 0, ref, ref2;

    ref = op("/wide");
    CHECK(ref >= 1, "gd: open /wide: %d", ref);
    CHECK(gd(ref, 4, 0, &done) == 0x53, "gd: 4-byte buffer E_PARAM");
    /* drain in dirent mode with a small (64 B) buffer */
    for (;;) {
        uint16_t off = 0;
        uint8_t e = gd(ref, 64, 0, &done);
        CHECK(e == 0 && done <= 64, "gd: small call e=%02x done=%u", e, done);
        if (!done)
            break;
        while (off < done) {
            uint8_t nl = mainm[BUF + off + 3];
            CHECK(mainm[BUF + off + 2] == 8, "gd: file d_type=%u",
                  mainm[BUF + off + 2]);
            CHECK(g16(BUF + off) > 1, "gd: real ino");
            CHECK(ngot < 8, "gd: at most 8");
            if (ngot < 8) {
                memcpy(got[ngot], mainm + BUF + off + 4, nl);
                got[ngot][nl] = 0;
                ngot++;
            }
            off = (uint16_t)(off + 4 + nl);
        }
    }
    CHECK(ngot == 7, "gd: 7 wide entries, got %d", ngot);
    CHECK(gd(ref, 64, 0, &done) == 0 && done == 0, "gd: EOF stays 0");
    v = 0;
    CHECK(mark(0xCE, ref, &v) == 0, "gd: SET_MARK 0 (rewinddir)");
    /* NO_TYPE: d_type 0, same first name length */
    CHECK(gd(ref, 64, PD_GD_NO_TYPE, &done) == 0 && done >= 5 &&
          mainm[BUF + 2] == 0, "gd: NO_TYPE d_type 0 done=%u", done);
    /* interleaved second fd has its own cursor */
    ref2 = op("/wide");
    CHECK(ref2 >= 1 && ref2 != ref, "gd: second fd %d", ref2);
    CHECK(gd(ref2, 6, 0, &done) == 0 && done == 5, "gd: fd2 first rec %u", done);
    CHECK(byref(0xCC, 1, ref2) == 0, "gd: close fd2");
    CHECK(byref(0xCC, 1, ref) == 0, "gd: close");

    /* plus mode on /etc: motd size 12, one block, regular mode */
    ref = op("/etc");
    CHECK(ref >= 1, "gd+: open /etc: %d", ref);
    {
        int saw = 0;
        for (;;) {
            uint16_t off = 0;
            CHECK(gd(ref, 512, PD_GD_WITH_STAT, &done) == 0, "gd+: call");
            if (!done)
                break;
            while (off < done) {
                uint8_t nl = mainm[BUF + off + 20];
                if (nl == 4 && !memcmp(mainm + BUF + off + 21, "motd", 4)) {
                    uint16_t mode = g16(BUF + off + 2);
                    uint32_t size = g16(BUF + off + 10) |
                                    (uint32_t)g16(BUF + off + 12) << 16;
                    saw = 1;
                    CHECK((mode & 0170000) == 0100000, "gd+: motd mode %o", mode);
                    CHECK(size == 12, "gd+: motd size %u", (unsigned)size);
                    CHECK(g16(BUF + off + 14) == 1, "gd+: motd blocks");
                }
                off = (uint16_t)(off + 21 + nl);
            }
        }
        CHECK(saw, "gd+: saw motd");
    }
    CHECK(byref(0xCC, 1, ref) == 0, "gd+: close");
    ref = op("/etc/motd");
    CHECK(ref >= 1, "gd: open file");
    CHECK(gd(ref, 64, 0, &done) == 0xEC, "gd: file is NOTDIR");
    CHECK(byref(0xCC, 1, ref) == 0, "gd: close file");
}

/* A2-3756: one dirent-mode or plus-mode call into `buf`, appending each name
 * and a space to out. Returns the MLI error; *n gets the byte count. */
static uint8_t gd_names(int ref, uint16_t buf, uint16_t len, uint8_t flags,
                        char *out, uint16_t *n)
{
    unsigned hdr = flags & PD_GD_WITH_STAT ? 21 : 4;
    uint16_t off;
    uint8_t e;

    memset(mainm + PARMS, 0, 16);
    mainm[PARMS] = 6;
    mainm[PARMS + 1] = (uint8_t)ref;
    p16(PARMS + 2, buf);
    p16(PARMS + 4, len);
    mainm[PARMS + 6] = flags;
    e = pd_call(PD_GETDENTS, PARMS);
    *n = e ? 0 : g16(PARMS + 7);
    for (off = 0; off < *n;) {
        uint8_t nl = mainm[buf + off + hdr - 1];
        strncat(out, (char *)mainm + buf + off + hdr, nl);
        strcat(out, " ");
        off = (uint16_t)(off + hdr + nl);
    }
    return e;
}

static uint32_t cursor_of(int ref)
{
    uint32_t v = 0;

    CHECK(mark(0xCF, ref, &v) == 0, "gd: GET_MARK");
    return v;
}

/* A2-3756 (KERN-01): a failing read is E_IO, never EOF, and a failed call
 * leaves the cursor where it was. */
static void check_getdents_errors(void)
{
    char want[256] = "", got[256], path[32];
    mx_inode_t in;
    uint16_t ino, first_ino = 0, n;
    uint32_t zone, at;
    unsigned i;
    int ref;

    CHECK(create("/gdbig", 0x0F, 0, 0x0D) == 0, "gderr: mkdir");
    for (i = 0; i < 40; i++) {
        snprintf(path, sizeof path, "/gdbig/f%02u", i);
        CHECK(create(path, 0x04, 0, 1) == 0, "gderr: create %s", path);
        snprintf(want + strlen(want), sizeof want - strlen(want), "f%02u ", i);
    }
    CHECK(mx_lookup(&pd.fs, "/gdbig/f00", &first_ino, &in) == MX_OK, "gderr: f00");
    CHECK(mx_lookup(&pd.fs, "/gdbig", &ino, &in) == MX_OK &&
          mx_zone_at(&pd.fs, &in, 1, &zone) == MX_OK && zone,
          "gderr: second directory zone");
    ref = op("/gdbig");
    CHECK(ref >= 1, "gderr: open %d", ref);

    /* fault after records are packed: E_IO, nothing consumed */
    evict_zones();
    fail_read_block = zone * 2;
    got[0] = 0;
    CHECK(gd_names(ref, BUF, 512, 0, got, &n) == 0x27, "gderr: partial -> E_IO");
    CHECK(cursor_of(ref) == 0, "gderr: partial restores cursor");

    /* fault on the first record of a call: E_IO, not a 0-byte EOF */
    fail_read_block = UINT32_MAX;
    got[0] = 0;
    CHECK(gd_names(ref, BUF, 30 * 7, 0, got, &n) == 0 && n == 30 * 7,
          "gderr: the first zone's 30 names, n=%u", n);
    at = cursor_of(ref);
    evict_zones();
    fail_read_block = zone * 2;
    memset(mainm + PARMS + 7, 0xAA, 2);
    CHECK(gd_names(ref, BUF, 512, 0, got, &n) == 0x27, "gderr: not EOF");
    CHECK(cursor_of(ref) == at, "gderr: cursor unmoved");
    fail_read_block = UINT32_MAX;
    CHECK(gd_names(ref, BUF, 512, 0, got, &n) == 0 && !strcmp(got, want),
          "gderr: retry completes the listing exactly: %s", got);

    /* an inode-table read error in plus mode */
    at = 0;
    CHECK(mark(0xCE, ref, &at) == 0, "gderr: rewind");
    evict_zones();
    fail_read_block = (pd.fs.inode_tab_zone +
                       (uint32_t)((first_ino - 1) / MX_INODES_PER_ZONE + 1)) * 2;
    got[0] = 0;
    CHECK(gd_names(ref, BUF, 512, PD_GD_WITH_STAT, got, &n) == 0x27,
          "gderr: dir_inode error -> E_IO");
    CHECK(cursor_of(ref) == 0, "gderr: dir_inode error restores cursor");
    fail_read_block = UINT32_MAX;

    /* copy-out to a bad user buffer: E_PARAM, then the retry skips nothing */
    CHECK(gd_names(ref, 0xBFF0, 512, 0, got, &n) == 0x53, "gderr: bad buffer");
    CHECK(cursor_of(ref) == 0, "gderr: bad buffer restores cursor");
    got[0] = 0;
    CHECK(gd_names(ref, BUF, 512, 0, got, &n) == 0 && !strcmp(got, want),
          "gderr: after bad buffer: %s", got);
    CHECK(byref(0xCC, 1, ref) == 0, "gderr: close");

    for (i = 0; i < 40; i++) {
        snprintf(path, sizeof path, "/gdbig/f%02u", i);
        CHECK(mli_path(0xC1, 1, path) == 0, "gderr: rm %s", path);
    }
    CHECK(mli_path(0xC1, 1, "/gdbig") == 0, "gderr: rmdir");
}

/* gh#35 A2-3860: native PD_STAT ($DE): path/fd/access replies. */
static uint8_t stat_req(uint8_t kind, uint16_t a, uint16_t b)
{
    memset(mainm + PARMS, 0, 8);
    mainm[PARMS] = kind;
    p16(PARMS + 1, a);
    p16(PARMS + 3, b);
    return pd_call(PD_STAT, PARMS);
}

static uint8_t stat_path(const char *path, uint16_t out)
{
    pstr(PATH1, path);
    return stat_req(PD_STAT_PATH, PATH1, out);
}

static uint8_t stat_ref(int ref, uint16_t out)
{
    return stat_req(PD_STAT_REF, (uint16_t)ref, out);
}

static uint8_t stat_access(const char *path, uint8_t mask)
{
    pstr(PATH1, path);
    return stat_req(PD_STAT_ACCESS, PATH1, mask);
}

static uint32_t g32(uint16_t at)
{
    return (uint32_t)g16(at) | (uint32_t)g16(at + 2) << 16;
}

static void check_stat(void)
{
    mx_inode_t in;
    uint16_t ino;
    int ref;

    CHECK(create("/etc/stfile", 0x04, 0, 1) == 0, "stat: create");
    CHECK(mx_setattr(&pd.fs, "/etc/stfile", MX_SA_MODE | MX_SA_UID | MX_SA_GID,
                     0640, 1000, 100, 0) == MX_OK, "stat: chmod");
    CHECK(mx_lookup(&pd.fs, "/etc/stfile", &ino, &in) == MX_OK, "stat: lookup");
    /* caches refreshed by mx_setattr below through lookup */
    memset(mainm + BUF, 0xAA, 32);
    CHECK(stat_path("/etc/stfile", BUF) == 0, "stat: path");
    CHECK(g16(BUF) == ino, "stat: ino %u", g16(BUF));
    CHECK(g16(BUF + 2) == in.mode, "stat: mode %o", g16(BUF + 2));
    CHECK(g16(BUF + 4) == 1000 && g16(BUF + 6) == 100, "stat: uid/gid");
    CHECK(g16(BUF + 8) == 1, "stat: nlink");
    CHECK(g32(BUF + 10) == 0 && g16(BUF + 14) == 1, "stat: size/blocks");
    CHECK(g16(BUF + 20) == 0, "stat: dev");

    CHECK(stat_path("/etc/dated", BUF) == 0, "stat: dated");
    CHECK(g32(BUF + 16) == 1796999400ul && g32(BUF + 10) == 0 &&
          g16(BUF + 14) == 1, "stat: exact u32 mtime and size 0 blocks 1");
    CHECK(mainm[BUF + 2] == 0xA4 && mainm[BUF + 3] == 0x81,
          "stat: mode bytes LE %02x %02x", mainm[BUF + 2], mainm[BUF + 3]);

    CHECK(stat_path("/nope/stat", BUF) == 2, "stat: ENOENT");
    CHECK(stat_path("/etc/motd/x", BUF) == 20, "stat: ENOTDIR");
    CHECK(stat_path("/etc/motd", 0xBFF0) == 22, "stat: EINVAL out range");
    memset(mainm + PARMS, 0, 8);
    mainm[PARMS] = 9;
    CHECK(pd_call(PD_STAT, PARMS) == 22, "stat: EINVAL kind");
    mainm[PARMS] = PD_STAT_PATH;
    CHECK(pd_call(PD_STAT, PARMS) == 2, "stat: bad path ptr -> ENOENT/EINVAL");

    ref = op("/etc/stfile");
    CHECK(ref >= 1, "stat: open fd %d", ref);
    memset(mainm + BUF, 0xAA, 32);
    CHECK(stat_ref(ref, BUF) == 0 && g16(BUF) == ino &&
          g16(BUF + 2) == in.mode && g16(BUF + 4) == 1000 &&
          g16(BUF + 6) == 100 && g16(BUF + 8) == 1,
          "stat: fd reply matches path");
    CHECK(byref(0xCC, 1, ref) == 0, "stat: close");
    CHECK(stat_ref(ref, BUF) == 9, "stat: closed fd EBADF");
    CHECK(stat_ref(0, BUF) == 9 && stat_ref(9, BUF) == 9, "stat: bad fd EBADF");

    pd_who(1, 1000, 100);
    CHECK(stat_access("/etc/stfile", 0) == 0, "access: F_OK");
    CHECK(stat_access("/etc/stfile", 4) == 0, "access: owner R_OK");
    CHECK(stat_access("/etc/stfile", 2) == 0, "access: owner W_OK");
    CHECK(stat_access("/etc/stfile", 1) == 13, "access: no X bits EACCES");
    CHECK(stat_access("/etc/stfile", 8) == 22, "access: bad mask EINVAL");
    pstr(PATH1, "/etc/stfile");
    CHECK(stat_req(PD_STAT_ACCESS, PATH1, 0x0100) == 22, "access: high mask byte EINVAL");
    pd_who(2, 1001, 100);
    CHECK(stat_access("/etc/stfile", 2) == 13, "access: group W denied");
    CHECK(stat_access("/etc/stfile", 4) == 0, "access: group R allowed");
    pd_who(3, 1002, 200);
    CHECK(stat_access("/etc/stfile", 4) == 13, "access: other denied");
    CHECK(stat_access("/nope/stat", 4) == 2, "access: ENOENT");
    pd_who(1, 0, 0);
    CHECK(stat_access("/etc", 1) == 0, "access: dir X");
    CHECK(stat_access("/etc/stfile", 1) == 13, "access: root X without bits");
    CHECK(mli_path(0xC1, 1, "/etc/stfile") == 0, "stat: unlink");
    CHECK(stat_path("/etc/stfile", BUF) == 2, "stat: unlinked ENOENT");
    CHECK(stat_access("/etc/stfile", 0) == 2, "access: unlinked ENOENT");
}

int main(int argc, char **argv)
{
    char names[4096];
    uint16_t done;
    uint32_t v;
    int ref, ref2, n, blocks, i;
    FILE *f;
    int do_mounts = 0;

    if (argc < 2 || argc > 4 || !(f = fopen(argv[1], "rb"))) {
        fprintf(stderr, "usage: pdos_test IMAGE [count | dirperf | dirfrag | mount IMAGE2]\n");
        return 2;
    }
    fseek(f, 0, SEEK_END);
    img_len = ftell(f);
    rewind(f);
    img = malloc((size_t)img_len);
    if (fread(img, 1, (size_t)img_len, f) != (size_t)img_len)
        return 2;
    fclose(f);
    memset(img, 0xA5, 1024);        /* a boot block: stage 1 lives there */
    if (argc == 4) {
        if (strcmp(argv[2], "mount") || !(f = fopen(argv[3], "rb")))
            return 2;
        fseek(f, 0, SEEK_END);
        img2_len = ftell(f);
        rewind(f);
        img2 = malloc((size_t)img2_len);
        if (fread(img2, 1, (size_t)img2_len, f) != (size_t)img2_len)
            return 2;
        fclose(f);
        memset(img2, 0xA5, 1024);
        do_mounts = 1;
    }

    pd_init(rd, wr);
    pd.slot = 7;
    mainm[TEST_SP_UNIT] = 1;        /* the glue stages the boot unit */
    CHECK(gfi("/") == 0x27, "a call before the mount");
    memset(mainm + PARMS, 0, 4);
    mainm[PARMS + 4] = 7;                        /* A2-1385: the placement */
    mainm[PARMS + 5] = 5;
    CHECK(pd_call(PD_MOUNT, PARMS) == 0, "mount");
    CHECK(g16(PARMS + 6) == pd.fs.s_ninodes && mainm[PARMS + 8] == 7 &&
          mainm[PARMS + 9] == 5 && mainm[PARMS + 10] == 1,
          "mount publishes inodes/vfs/tmpfs/clean: ino=%u vfs=%u tmpfs=%u clean=%u",
          g16(PARMS + 6), mainm[PARMS + 8], mainm[PARMS + 9], mainm[PARMS + 10]);

    if (argc == 3 && !strcmp(argv[2], "dirperf")) {
        check_dirperf(0, 0);
        return failed ? 1 : 0;
    }
    if (argc == 3 && !strcmp(argv[2], "dirfrag")) {
        check_dirperf(8, 0);
        return failed ? 1 : 0;
    }
    check_counts();
    if (argc == 3)                  /* only that, on another geometry */
        return failed ? 1 : 0;

    check_failed_zone_fill();
    check_lookup_cache();
    check_dircache();
    check_xfer_direct();
    check_getdents();
    check_getdents_errors();

    CHECK(create("/etc/dated", 0x04, 0, 1) == 0, "create /etc/dated");
    CHECK(mx_setattr(&pd.fs, "/etc/dated", MX_SA_MTIME, 0, 0, 0,
                     1796999400ul) == MX_OK, "date it");   /* 2026-12-11 14:30 */
    check_stat();

    /* open, read, marks */
    ref = op("/etc/motd");
    CHECK(ref >= 1, "open /etc/motd: %d", ref);
    CHECK(io(0xCA, ref, BUF, 5, &done) == 0 && done == 5 &&
          !memcmp(mainm + BUF, "hello", 5), "read 5");
    v = 0;
    CHECK(mark(0xCF, ref, &v) == 0 && v == 5, "GET_MARK %u", (unsigned)v);
    v = 0;
    CHECK(mark(0xD1, ref, &v) == 0 && v == 12, "GET_EOF %u", (unsigned)v);
    v = 6;
    CHECK(mark(0xCE, ref, &v) == 0, "SET_MARK");
    CHECK(io(0xCA, ref, BUF, 100, &done) == 0 && done == 6 &&
          !memcmp(mainm + BUF, "world\n", 6), "read after seek: %u", done);
    CHECK(io(0xCA, ref, BUF, 100, &done) == 0x4C && done == 0, "EOF");
    CHECK(io(0xCA, ref, 0xBFFF, 100, &done) == 0x4C, "EOF touches no buffer");
    v = 0;
    mark(0xCE, ref, &v);
    CHECK(io(0xCA, ref, 0xBFFF, 100, &done) == 0x53, "buffer into I/O");
    CHECK(byref(0xCC, 1, ref) == 0, "close");
    CHECK(io(0xCA, ref, BUF, 1, &done) == 0x43, "read after close");
    CHECK(op("/nope") == -0x46, "open missing: %d", op("/nope"));
    CHECK(op("/etc/motd/x") == -0xEC, "a file as a directory");

    /* paths: high bits, doubled and trailing slashes, the prefix */
    memset(mainm + PARMS, 0, 8);
    mainm[PARMS] = 1;
    p16(PARMS + 1, BUF);
    CHECK(pd_call(0xC7, PARMS) == 0 && mainm[BUF] == 1 &&
          mainm[BUF + 1] == '/', "prefix is / after mount");
    CHECK(mli_path(0xC6, 1, "/etc/") == 0, "SET_PREFIX /etc/");
    mainm[PARMS] = 1;
    p16(PARMS + 1, BUF);
    CHECK(pd_call(0xC7, PARMS) == 0 && mainm[BUF] == 5 &&
          !memcmp(mainm + BUF + 1, "/etc/", 5), "GET_PREFIX /etc/");
    CHECK((ref = op("motd")) >= 1, "relative open");
    byref(0xCC, 1, ref);
    CHECK((ref = op("\xAF" "etc\xAF\xAF" "motd")) >= 1, "high-bit path");
    byref(0xCC, 1, ref);
    CHECK(mli_path(0xC6, 1, "motd") == 0xEC, "SET_PREFIX to a file");
    CHECK(mli_path(0xC6, 1, "..") == 0, "SET_PREFIX ..");
    CHECK(mli_path(0xC6, 1, "/") == 0, "SET_PREFIX /");
    CHECK(op("") == -0x40, "empty path");

    /* A2-888: the remembered path must not outlive a change to what it names */
    {
        uint8_t e1, e2;
        int r;

        CHECK(create("/tmp/pc", 0x04, 0, 1) == 0, "path cache: create /tmp/pc");
        CHECK((r = op("/tmp/pc")) >= 1, "path cache: open it");
        byref(0xCC, 1, r);
        CHECK((r = op("/tmp/pc")) >= 1, "path cache: open it again (remembered)");
        byref(0xCC, 1, r);
        CHECK(mli_path(0xC1, 1, "/tmp/pc") == 0, "path cache: destroy it");
        e1 = (uint8_t)-op("/tmp/pc");
        CHECK(e1 == 0x46, "path cache: gone after the destroy, not found (%02X)", e1);
        CHECK(create("/tmp/pc", 0x04, 0, 1) == 0, "path cache: create it again");
        CHECK(rename2("/tmp/pc", "/tmp/pc2") == 0, "path cache: rename it");
        e1 = (uint8_t)-op("/tmp/pc");
        e2 = (r = op("/tmp/pc2")) >= 1 ? 0 : (uint8_t)-r;
        CHECK(e1 == 0x46 && !e2, "path cache: the old name is gone, the new one opens (%02X %02X)", e1, e2);
        if (r >= 1)
            byref(0xCC, 1, r);
        CHECK(mli_path(0xC1, 1, "/tmp/pc2") == 0, "path cache: remove it");
    }

    /* create, write, append, read back */
    CHECK(create("/tmp/new", 0x04, 0, 1) == 0, "create");
    CHECK(create("/tmp/new", 0x04, 0, 1) == 0x47, "create again");
    CHECK(create("/nodir/x", 0x04, 0, 1) == 0x46, "create in a missing dir");
    ref = op("/tmp/new");
    for (i = 0; i < 3000; i++)
        mainm[BUF + i] = (uint8_t)(i * 7);
    CHECK(io(0xCB, ref, BUF, 3000, &done) == 0 && done == 3000, "write 3000");
    v = 9000;
    CHECK(mark(0xCE, ref, &v) == 0, "seek past EOF");
    CHECK(io(0xCB, ref, BUF, 10, &done) == 0 && done == 10, "write after hole");
    v = 0;
    CHECK(mark(0xD1, ref, &v) == 0 && v == 9010, "EOF %u", (unsigned)v);
    v = 2999;
    mark(0xCE, ref, &v);
    CHECK(io(0xCA, ref, BUF + 4000, 3, &done) == 0 && done == 3 &&
          mainm[BUF + 4000] == (uint8_t)(2999 * 7) && !mainm[BUF + 4001],
          "read into the hole");
    {   /* whole zones of hole, from the middle of one (A2-888: a read goes
         * from the cache slot to the caller, a hole from a cleared stage) */
        int bad = 0;

        memset(mainm + BUF + 6000, 0xA5, 2000);
        v = 4100;
        mark(0xCE, ref, &v);
        CHECK(io(0xCA, ref, BUF + 6000, 1900, &done) == 0 && done == 1900,
              "read 1900 across hole zones");
        for (i = 0; i < 1900; i++)
            bad += mainm[BUF + 6000 + i] != 0;
        CHECK(!bad && mainm[BUF + 6000 + 1900] == 0xA5, "the hole reads zero, no further");
        v = 8999;                               /* the last hole byte, then the data */
        mark(0xCE, ref, &v);
        CHECK(io(0xCA, ref, BUF + 6000, 11, &done) == 0 && done == 11 &&
              !mainm[BUF + 6000] && mainm[BUF + 6001] == (uint8_t)(0 * 7),
              "from the hole into the data after it");
    }
    v = 100;
    CHECK(mark(0xD0, ref, &v) == 0, "SET_EOF 100");
    v = 0;
    mark(0xD1, ref, &v);
    CHECK(v == 100, "truncated to %u", (unsigned)v);
    CHECK(byref(0xCD, 1, ref) == 0 && byref(0xCC, 1, ref) == 0,
          "flush, close");
    CHECK(gfi("/tmp/new") == 0 && mainm[PARMS + 3] == 0xE3 &&
          mainm[PARMS + 4] == 0x04 && mainm[PARMS + 7] == 1 &&
          g16(PARMS + 8) == 1, "GFI of the new file");
    /* A2-2465: 11 parameters get the EOF in place of the create date and
     * time (+14..+16, $FF at +17); ProDOS's 10 are answered as before
     * (create = mod date); nothing past +17 is written; other counts
     * are refused */
    {
        uint8_t ten[15];

        CHECK(gfi_n(10, "/tmp/new") == 0 && g16(PARMS + 8) == 1 &&
              !memcmp(mainm + PARMS + 10, mainm + PARMS + 14, 4) &&
              mainm[PARMS + 17] != 0xFF && mainm[PARMS + 18] == 0xA5 &&
              mainm[PARMS + 19] == 0xA5 && mainm[PARMS + 20] == 0xA5,
              "GFI of 10: create == mod date, +18..+20 untouched");
        memcpy(ten, mainm + PARMS + 3, 15);
        CHECK(gfi_n(11, "/tmp/new") == 0 && !memcmp(ten, mainm + PARMS + 3, 11) &&
              mainm[PARMS + 14] == 100 && !mainm[PARMS + 15] && !mainm[PARMS + 16] &&
              mainm[PARMS + 17] == 0xFF && mainm[PARMS + 18] == 0xA5,
              "GFI of 11: the same first 11 bytes, EOF 100 at +14, $FF at +17");
    }
    /* A2-2800: 12 parameters add the real Minix mode at +18..+19 after the
     * same EOF; nothing past +19 is written; 9 and 13 are refused. */
    CHECK(gfi_n(12, "/tmp/new") == 0 && g16(PARMS + 8) == 1 &&
          mainm[PARMS + 14] == 100 && !mainm[PARMS + 15] && !mainm[PARMS + 16] &&
          mainm[PARMS + 17] == 0xFF && g16(PARMS + 18) == 0100644 &&
          mainm[PARMS + 20] == 0xA5,
          "GFI of 12: EOF 100, $FF, S_IFREG|0644 at +18, +20 untouched");
    CHECK(gfi_n(9, "/tmp/new") == 0x04 && gfi_n(13, "/tmp/new") == 0x04,
          "GFI of 9 or 13: bad count");
    CHECK(gfi_n(11, "/tmp/nope") == 0x46 && mainm[PARMS + 17] == 0,
          "GFI of 11, no file: nothing written");

    /* attributes: aux is gid, type BIN sets x, no write access = read only */
    CHECK(create("/tmp/prog", 0x06, 0x0800, 1) == 0, "create BIN");
    CHECK(gfi("/tmp/prog") == 0 && mainm[PARMS + 4] == 0x06 &&
          g16(PARMS + 5) == 0x0800, "BIN with aux $0800");
    CHECK(gfi("/bin/sh") == 0 && g16(PARMS + 5) == 0x0800 &&
          mainm[PARMS + 4] == 0x06, "/bin/sh loads at $0800");
    memset(mainm + PARMS, 0, 16);
    mainm[PARMS] = 7;
    p16(PARMS + 1, PATH1);
    pstr(PATH1, "/tmp/prog");
    mainm[PARMS + 3] = 0x01;                    /* read only */
    mainm[PARMS + 4] = 0x04;
    p16(PARMS + 5, 0x1234);
    p16(PARMS + 10, (26 << 9) | (12 << 5) | 11);
    mainm[PARMS + 12] = 30;
    mainm[PARMS + 13] = 14;
    CHECK(pd_call(0xC3, PARMS) == 0, "SET_FILE_INFO");
    CHECK(gfi("/tmp/prog") == 0 && mainm[PARMS + 3] == 0x21 &&
          mainm[PARMS + 4] == 0x04 && g16(PARMS + 5) == 0x1234,
          "attributes read back");
    CHECK(!g16(PARMS + 10) && !g16(PARMS + 12), "no clock: dates not written");
    /* a2minix put with no time: zero; a dated inode converts */
    CHECK(gfi("/etc/dated") == 0 &&
          g16(PARMS + 10) == ((26 << 9) | (12 << 5) | 11) &&
          mainm[PARMS + 12] == 30 && mainm[PARMS + 13] == 14,
          "date conversion: %04x %02u:%02u", g16(PARMS + 10),
          mainm[PARMS + 13], mainm[PARMS + 12]);
    mainm[KB_ROI] = 0;
    ref = op("/tmp/prog");
    CHECK(io(0xCB, ref, BUF, 1, &done) == 0x4E, "write to read only");
    CHECK(mli_path(0xC1, 1, "/tmp/prog") == 0x4E, "destroy read only");
    byref(0xCC, 1, ref);

    /* SETATTR: mode, owner, group and time at once, by path */
    memset(mainm + PARMS, 0, 14);
    mainm[PARMS] = 6;
    p16(PARMS + 1, PATH1);
    pstr(PATH1, "/etc/rc");
    mainm[PARMS + 3] = 7;
    p16(PARMS + 4, 0600);
    p16(PARMS + 6, 12);
    p16(PARMS + 8, 34);
    CHECK(pd_call(PD_SETATTR, PARMS) == 0, "SETATTR");
    {
        uint16_t i2 = 0;
        mx_inode_t st;

        CHECK(mx_lookup(&pd.fs, "/etc/rc", &i2, &st) == MX_OK &&
              (st.mode & 07777) == 0600 && st.uid == 12 && st.gid == 34,
              "mode %o uid %u gid %u", st.mode & 07777, st.uid, st.gid);
    }
    pstr(PATH1, "/nope");
    CHECK(pd_call(PD_SETATTR, PARMS) == 0x46, "SETATTR on a missing file");
    mainm[PARMS] = 5;
    CHECK(pd_call(PD_SETATTR, PARMS) == 0x04, "SETATTR parameter count");

    /* hard link and statfs by path */
    memset(mainm + PARMS, 0, 8);
    mainm[PARMS] = 2;
    p16(PARMS + 1, PATH1);
    p16(PARMS + 3, PATH2);
    pstr(PATH1, "/etc/motd");
    pstr(PATH2, "/tmp/motd2");
    CHECK(pd_call(PD_LINK, PARMS) == 0, "LINK");
    CHECK(pd_call(PD_LINK, PARMS) == 0x47, "LINK over an existing name");
    {
        uint16_t i1 = 0, i2 = 0;
        mx_inode_t st;

        CHECK(mx_lookup(&pd.fs, "/etc/motd", &i1, &st) == MX_OK &&
              mx_lookup(&pd.fs, "/tmp/motd2", &i2, &st) == MX_OK &&
              i1 == i2 && st.nlinks == 2, "one inode, two names");
    }
    CHECK(mli_path(0xC1, 1, "/tmp/motd2") == 0, "drop the second name");
    memset(mainm + PARMS, 0, 8);
    mainm[PARMS] = 2;
    p16(PARMS + 1, PATH1);
    p16(PARMS + 3, BUF);
    pstr(PATH1, "/tmp");
    memset(mainm + BUF, 0xEE, 32);
    CHECK(pd_call(PD_STATFS, PARMS) == 0, "STATFS");
    /* A2-1391: the wire grew to the full 28-byte mx_statfs_t, so the
     * reserved word now carries the mounted-root identity (A2-1355). */
    CHECK((g16(BUF) | (uint32_t)g16(BUF + 2) << 16) == 4096 &&
          (g16(BUF + 4) | (uint32_t)g16(BUF + 6) << 16) < 4096 &&
          g16(BUF + 8) == 256 && g16(BUF + 16) == 1024 &&
          mainm[BUF + 24] == 7 && mainm[BUF + 25] == 1 &&
          mainm[BUF + 26] == 'S' && mainm[BUF + 27] == 'P',
          "statfs block: %u blocks, %u free, %u B, root %u/%u",
          g16(BUF), g16(BUF + 4), g16(BUF + 16),
          mainm[BUF + 24], mainm[BUF + 25]);
    pstr(PATH1, "/nope");
    CHECK(pd_call(PD_STATFS, PARMS) == 0x46, "STATFS of a missing path");

    /* directories */
    n = listdir("/etc", names, &blocks);
    CHECK(n == 3 && strstr(names, "motd ") && strstr(names, "rc "),
          "ls /etc: %d '%s'", n, names);
    /* A2-1920: Minix v2 boundary-length names (1, 14, 15, 16, 17, 29, 30),
     * synthesized into wide entries and returned whole */
    n = listdir("/wide", names, &blocks);
    CHECK(n == 7 && blocks == 1 &&
          strstr(names, "a ") &&
          strstr(names, "abcdefghijklmn ") &&
          strstr(names, "abcdefghijklmno ") &&
          strstr(names, "abcdefghijklmnop ") &&
          strstr(names, "cogs-ab-bench.msh ") &&
          strstr(names, "abcdefghijklmnopqrstuvwxyz123 ") &&
          strstr(names, "abcdefghijklmnopqrstuvwxyz1234 "),
          "boundary names: %d in %d blocks '%s'", n, blocks, names);
    CHECK(create("/tmp/w", 0x0F, 0, 0x0D) == 0, "mkdir wide");
    for (i = 0; i < 12; i++) {
        char p[40];

        sprintf(p, "/tmp/w/longname-%02d-tail.dat", i);
        CHECK(create(p, 0x04, 0, 1) == 0, "create %s", p);
    }
    n = listdir("/tmp/w", names, &blocks);
    CHECK(n == 12 && blocks == 2 && strstr(names, "longname-00-tail.dat ") &&
          strstr(names, "longname-11-tail.dat "),
          "wide multi-block: %d in %d blocks", n, blocks);
    CHECK(create("/tmp/d", 0x0F, 0, 0x0D) == 0, "mkdir");
    n = listdir("/tmp/d", names, &blocks);
    CHECK(n == 0 && blocks == 1, "empty directory: %d", n);
    for (i = 0; i < 40; i++) {
        char p[32];

        sprintf(p, "/tmp/d/file%02d", i);
        CHECK(create(p, 0x04, 0, 1) == 0, "create %s", p);
    }
    n = listdir("/tmp/d", names, &blocks);
    CHECK(n == 40 && blocks == 5 && !strncmp(names, "file00 file01 ", 14) &&
          strstr(names, "file39 "), "40 files: %d in %d blocks", n, blocks);
    {
        uint8_t blk2[512];
        uint32_t at = 1024;

        ref = op("/tmp/d");
        mark(0xCE, ref, &at);                   /* block 2, cold */
        io(0xCA, ref, BUF, 512, &done);
        memcpy(blk2, mainm + BUF, 512);
        at = 0;
        mark(0xCE, ref, &at);
        for (i = 0; i < 3; i++)                 /* 0, 1, 2 in order */
            io(0xCA, ref, BUF, 512, &done);
        CHECK(!memcmp(blk2, mainm + BUF, 512), "block 2 either way");
        at = 512;
        mark(0xCE, ref, &at);                   /* back to 1 */
        io(0xCA, ref, BUF, 512, &done);
        io(0xCA, ref, BUF, 512, &done);
        CHECK(!memcmp(blk2, mainm + BUF, 512), "block 2 after a re-read");
        byref(0xCC, 1, ref);
    }
    CHECK(mli_path(0xC6, 1, "/tmp/d") == 0 &&
          listdir(".", names, &blocks) == 40, "ls . in a subdirectory");
    mli_path(0xC6, 1, "/");
    ref = op("/tmp/d");
    v = 0;
    CHECK(mark(0xD1, ref, &v) == 0 && v == 2560, "directory EOF %u",
          (unsigned)v);
    CHECK(io(0xCB, ref, BUF, 1, &done) == 0x4E, "write to a directory");
    byref(0xCC, 1, ref);
    CHECK(mli_path(0xC1, 1, "/tmp/d") == 0xEE, "destroy a full directory");

    /* rename, destroy, open limit */
    CHECK(rename2("/tmp/new", "/tmp/renamed") == 0, "rename");
    CHECK(op("/tmp/new") == -0x46 && (ref = op("/tmp/renamed")) >= 1,
          "old gone, new there");
    CHECK(mli_path(0xC1, 1, "/tmp/renamed") == 0x4E, "destroy an open file");
    byref(0xCC, 1, ref);
    CHECK(mli_path(0xC1, 1, "/tmp/renamed") == 0, "destroy");
    CHECK(gfi("/tmp/renamed") == 0x46, "destroyed");
    CHECK(mli_path(0xC1, 1, "/") == 0x4E, "destroy the root");
    for (i = 0; i < 8; i++)
        CHECK((ref2 = op("/etc/motd")) == i + 1, "ref %d", ref2);
    CHECK(op("/etc/motd") == -0x42, "ninth open");
    CHECK(byref(0xCC, 1, 0) == 0 && op("/etc/motd") == 1, "close all");
    byref(0xCC, 1, 0);

    /* the volume, ON_LINE, bad calls */
    CHECK(gfi("/") == 0 && mainm[PARMS + 4] == 0x0F &&
          mainm[PARMS + 7] == 0x0F && g16(PARMS + 5) &&
          g16(PARMS + 8) < g16(PARMS + 5), "volume GFI: %u of %u",
          g16(PARMS + 8), g16(PARMS + 5));
    mainm[PARMS] = 2;
    mainm[PARMS + 1] = 0;
    p16(PARMS + 2, BUF);
    CHECK(pd_call(0xC5, PARMS) == 0 && mainm[BUF] == 0x74 &&
          !memcmp(mainm + BUF + 1, "ROOT", 4) && !mainm[BUF + 16], "ON_LINE");
    CHECK(mli_path(0xC4, 3, "/etc") == 0x04, "wrong parameter count");
    CHECK(pd_call(0x65, PARMS) == 0x01, "QUIT is not ours");
    CHECK(pd_call(0x80, PARMS) == 0x28, "READ_BLOCK");

    who(0);
    check_perms();
    who(0);
    check_clock();
    check_rename_link_aliases();
    check_state();
    if (do_mounts)
        check_mounts();
    CHECK(!boot_writes, "the boot block was written %d times", boot_writes);

    f = fopen(argv[1], "wb");
    fwrite(img, 1, (size_t)img_len, f);
    fclose(f);
    printf("pdos: %s (%d checks, %d failed)\n", failed ? "FAIL" : "PASS",
           checks, failed);
    return failed != 0;
}
