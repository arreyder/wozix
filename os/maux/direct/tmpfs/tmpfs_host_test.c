/* tmpfs_host_test.c -- HOST test of the Bank-58 tmpfs backend (A2-1251).
 *
 * WHY: on real silicon `mkdir /tmp/a2t` fails ("mkdir: cannot create
 * /tmp/a2t") while `mkdir /a2t_m` on the Minix volume succeeds.  The
 * tmpfs that backs /tmp and /var/run is a FLAT 32-entry name table with
 * no subdirectories, and its $C0 CREATE handler rejects a directory
 * create outright (`args[4] == 0x0f || args[7] == 0x0d` -> ACCESS).
 * /bin/mkdir issues exactly that CREATE (FTYPE_DIR/STYP_DIR).  This
 * test runs the REAL dispatch.c on the host and pins the contract
 * (dir create refused, file create accepted, nested names ENOENT, a
 * non-tmpfs path falls through to Minix), so the documented behaviour
 * cannot regress silently.
 *
 * HOW THE REAL SOURCE RUNS ON THE HOST: dispatch.c's only absolute
 * memory access is the page-one gateway's copy-cell pointer at $F7.
 * scripts/test-tmpfs-flat.sh generates build/tmpfs_host_dispatch.c with
 * ONE sed substitution -- `(volatile const uint8_t *)0xf7` becomes
 * `(volatile const uint8_t *)(host_main + 0xf7)` -- and asserts the
 * generated file differs from the source by exactly that line, so the
 * test cannot drift from what the card builds.  host_main is the Main
 * RAM model this file defines; b59_copy_in/out move bytes in and out of
 * it, exactly as the bank copy does.
 *
 * The page pool is addressed as `(void *)(page << 8)` (bank-local 6502
 * addresses).  `__file_pages` is 64 KiB-aligned so init_pages() computes
 * page 0 and only touches link[]; the calls below never reach
 * resize()/transfer(), so no bank-local data pointer is dereferenced.
 *
 * Build (Linux host, driven by scripts/test-tmpfs-flat.sh):
 *   sed 's/(volatile const uint8_t \*)0xf7/(volatile const uint8_t *)(host_main + 0xf7)/' \
 *       os/maux/direct/tmpfs/dispatch.c > build/tmpfs_host_dispatch.c
 *   gcc -std=c99 -O1 -g -Wall -Wextra -Werror \
 *       -Wno-int-to-pointer-cast -Wno-sign-compare \
 *       -I os/maux/direct/tmpfs -I os/maux/direct/test \
 *       -o build/tmpfs_host_test build/tmpfs_host_dispatch.c \
 *       os/maux/direct/tmpfs/tmpfs_host_test.c
 * HOST only: no MAME, no Docker, no hardware.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* the bank entry point (dispatch.c) */
uint8_t backend_call(uint8_t cmd);

/* -- Main RAM model and the bank-copy shims ------------------------------ */

uint8_t host_main[0x10000];

int b59_copy_in(void *ctx, void *dst, uint16_t src, uint16_t len)
{
    (void)ctx;
    if ((uint32_t)src + len > sizeof host_main)
        return -1;
    memcpy(dst, host_main + src, len);
    return 0;
}

int b59_copy_out(void *ctx, uint16_t dst, const void *src, uint16_t len)
{
    (void)ctx;
    if ((uint32_t)dst + len > sizeof host_main)
        return -1;
    memcpy(host_main + dst, src, len);
    return 0;
}

void mx_irq_gap(void)
{
}

/* The bank's page pool: a real bank is a 64 KiB window, so its pages are
 * addressed by their high byte.  64 KiB alignment makes that high byte 0. */
uint8_t __file_pages[0x10000] __attribute__((aligned(0x10000)));

/* -- the MLI create parameter block -------------------------------------- */

enum { ROOT_FS = 0x01, BAD_REF = 0x43, MISSING = 0x46, DUP = 0x47, ACCESS = 0x4e, PARAM = 0x53,
       NOTDIR = 0xec, NOTEMPTY = 0xee };

#define PARMS   0x2000u         /* where the parameter list lives in Main */
#define PATHBUF 0x3000u         /* where the pathname lives in Main */

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

/* put_path: MLI pathname (count + bytes) at PATHBUF; returns its address. */
static uint16_t put_path(const char *path)
{
    size_t n = strlen(path);
    host_main[PATHBUF] = (uint8_t)n;
    memcpy(host_main + PATHBUF + 1, path, n);
    return PATHBUF;
}

/* mli_create: fill the 12-byte CREATE list and point $F7/$F8 at it. */
static void mli_create(const char *path, uint8_t access, uint8_t file_type,
                       uint16_t aux, uint8_t storage_type)
{
    uint16_t pp = put_path(path);
    uint8_t *p = host_main + PARMS;

    memset(p, 0, 12);
    p[0] = 7;                       /* PCOUNT_CREATE */
    p[1] = (uint8_t)pp; p[2] = (uint8_t)(pp >> 8);
    p[3] = access;
    p[4] = file_type;
    p[5] = (uint8_t)aux; p[6] = (uint8_t)(aux >> 8);
    p[7] = storage_type;
    host_main[0xf7] = (uint8_t)PARMS; host_main[0xf8] = (uint8_t)(PARMS >> 8);
}

/* A2-1820: path-only lists ($C1 DESTROY, $C4 GET_FILE_INFO, $C8 OPEN, $C2 RENAME). */
static void mli_path(uint8_t pcount, const char *path)
{
    uint16_t pp = put_path(path);
    uint8_t *p = host_main + PARMS;

    memset(p, 0, 18);
    p[0] = pcount;
    p[1] = (uint8_t)pp; p[2] = (uint8_t)(pp >> 8);
    p[3] = 0x00; p[4] = 0x50;      /* OPEN's io_buffer ($5000): unused here */
    host_main[0xf7] = (uint8_t)PARMS; host_main[0xf8] = (uint8_t)(PARMS >> 8);
}

static void mli_rename(const char *from, const char *to)
{
    size_t n = strlen(to);
    mli_path(2, from);
    host_main[0x3100] = (uint8_t)n;
    memcpy(host_main + 0x3101, to, n);
    host_main[PARMS + 3] = 0x00; host_main[PARMS + 4] = 0x31;
}

/* ls: OPEN path, READ the first 512-byte directory block to $4000, CLOSE.
 * Returns 1 if `name` is an entry in that block (storage nibble != 0). */
static int ls_has(const char *dir, const char *name, int *ok)
{
    uint8_t ref, *b = host_main + 0x4000;

    *ok = 0;
    mli_path(3, dir);
    if (backend_call(0xc8))
        return 0;
    ref = host_main[PARMS + 5];
    memset(host_main + PARMS, 0, 8);
    host_main[PARMS] = 4; host_main[PARMS + 1] = ref;
    host_main[PARMS + 2] = 0x00; host_main[PARMS + 3] = 0x40;   /* buffer $4000 */
    host_main[PARMS + 4] = 0x00; host_main[PARMS + 5] = 0x02;   /* 512 bytes */
    uint8_t e = backend_call(0xca);
    host_main[PARMS] = 1; host_main[PARMS + 1] = ref;
    backend_call(0xcc);
    if (e)
        return 0;
    *ok = 1;
    for (unsigned k = 1; k < 13; ++k) {        /* entry 0 is the header */
        const uint8_t *it = b + 4 + 39 * k;
        unsigned len = it[0] & 0x0f;
        if ((it[0] >> 4) && len == strlen(name) && !memcmp(it + 1, name, len))
            return 1;
    }
    return 0;
}

/* A2-3756: PD_GETDENTS into $4000; returns the byte count, or -1. */
static int gd_tmp(uint8_t ref, uint16_t len, uint8_t flags)
{
    uint8_t *p = host_main + PARMS;

    memset(p, 0, 9);
    p[0] = 6; p[1] = ref; p[3] = 0x40;
    p[4] = (uint8_t)len; p[5] = (uint8_t)(len >> 8);
    p[6] = flags;
    host_main[0xf7] = (uint8_t)PARMS; host_main[0xf8] = (uint8_t)(PARMS >> 8);
    if (backend_call(0xdc))
        return -1;
    return p[7] | p[8] << 8;
}

/* A2-3860: PD_STAT (0xDE) path/access/handle into $4000. */
static uint8_t st_path(uint8_t kind, const char *path, uint16_t out)
{
    uint16_t pp = put_path(path);
    uint8_t *p = host_main + PARMS;

    memset(p, 0, 6);
    p[0] = kind;
    p[1] = (uint8_t)pp; p[2] = (uint8_t)(pp >> 8);
    p[3] = (uint8_t)out; p[4] = (uint8_t)(out >> 8);
    host_main[0xf7] = (uint8_t)PARMS; host_main[0xf8] = (uint8_t)(PARMS >> 8);
    return backend_call(0xde);
}

static uint8_t st_ref(uint8_t ref, uint16_t out)
{
    uint8_t *p = host_main + PARMS;

    memset(p, 0, 6);
    p[0] = 3; p[1] = ref; p[3] = (uint8_t)out; p[4] = (uint8_t)(out >> 8);
    host_main[0xf7] = (uint8_t)PARMS; host_main[0xf8] = (uint8_t)(PARMS >> 8);
    return backend_call(0xde);
}

static uint16_t le16_t(unsigned at) { return host_main[0x4000 + at] |
                                     host_main[0x4000 + at + 1] << 8; }
static uint32_t le32_t(unsigned at) { return le16_t(at) |
                                      (uint32_t)le16_t(at + 2) << 16; }

static void put_cred(uint16_t u, uint8_t g)
{
    host_main[0xbf15] = (uint8_t)u; host_main[0xbf16] = (uint8_t)(u >> 8);
    host_main[0xbf17] = g;
}

static void boot(void)
{
    /* the kernel's $BF10 cells: uid at +5, gid at +7 (backend_call) */
    memset(host_main, 0, sizeof host_main);
    host_main[0xbf15] = 0; host_main[0xbf16] = 0;   /* root */
    host_main[0xbf17] = 0;
    strcpy((char *)host_main + 0x0820, "/");        /* the VFS prefix */
}

int main(void)
{
    printf("== tmpfs Bank-58 backend on the host (A2-1251, A2-1820 directories) ==\n");

    CHECK(((uintptr_t)__file_pages & 0xffff) == 0,
          "the page pool is 64 KiB-aligned (page 0): %p", (void *)__file_pages);

    boot();

    /* A2-1820: one level of directories.  mkdir /tmp/a2t is created and
     * reports as a directory ($0D storage, $0F type). */
    mli_create("/tmp/a2t", 0xe3, 0x0f, 0, 0x0d);
    CHECK(backend_call(0xc0) == 0, "mkdir /tmp/a2t -> 0 (was ACCESS before A2-1820)");
    mli_create("/tmp/a2t", 0xe3, 0x0f, 0, 0x0d);
    CHECK(backend_call(0xc0) == DUP, "mkdir /tmp/a2t again -> DUP ($47)");
    mli_path(10, "/tmp/a2t");
    CHECK(backend_call(0xc4) == 0 && host_main[PARMS + 4] == 0x0f &&
          host_main[PARMS + 7] == 0x0d,
          "GET_FILE_INFO /tmp/a2t -> type $0F storage $0D (got %02X/%02X)",
          host_main[PARMS + 4], host_main[PARMS + 7]);
    int ok;
    CHECK(ls_has("/tmp", "A2T", &ok) || ls_has("/tmp", "a2t", &ok),
          "/tmp lists a2t (ok=%d)", ok);

    /* a file inside it lands in the directory, not at the top */
    mli_create("/tmp/a2t/f1", 0xe3, 0x04, 0, 0x01);
    CHECK(backend_call(0xc0) == 0, "create /tmp/a2t/f1 -> 0");
    CHECK(ls_has("/tmp/a2t", "f1", &ok) && ok, "/tmp/a2t lists f1");
    CHECK(!ls_has("/tmp", "f1", &ok) && ok, "/tmp does NOT list f1 (scoped)");
    CHECK(!ls_has("/tmp", "a2t/f1", &ok), "the flat name never leaks into /tmp");

    /* deeper trees stay refused; a missing parent is MISSING */
    mli_create("/tmp/a2t/sub", 0xe3, 0x0f, 0, 0x0d);
    CHECK(backend_call(0xc0) == ACCESS, "mkdir /tmp/a2t/sub -> ACCESS (one level)");
    mli_create("/tmp/nope/f", 0xe3, 0x04, 0, 0x01);
    CHECK(backend_call(0xc0) == MISSING, "create /tmp/nope/f -> MISSING ($46)");
    mli_create("/tmp/a2t/x/y", 0xe3, 0x04, 0, 0x01);
    CHECK(backend_call(0xc0) == MISSING, "create /tmp/a2t/x/y -> MISSING");

    /* rename stays inside the directory */
    mli_rename("/tmp/a2t/f1", "/tmp/a2t/f2");
    CHECK(backend_call(0xc2) == 0, "rename /tmp/a2t/f1 -> /tmp/a2t/f2 -> 0");
    mli_rename("/tmp/a2t/f2", "/tmp/f2");
    CHECK(backend_call(0xc2) == PARAM, "rename out of the directory -> PARAM");
    mli_rename("/tmp/a2t", "/tmp/a2u");
    CHECK(backend_call(0xc2) == ACCESS, "rename of a directory -> ACCESS");

    /* rmdir: refused while not empty, then succeeds */
    mli_path(1, "/tmp/a2t");
    CHECK(backend_call(0xc1) == NOTEMPTY, "rmdir /tmp/a2t (not empty) -> NOTEMPTY ($EE)");
    /* SET_PREFIX probe ($C6, cd): a directory is 0, a file NOTDIR */
    mli_path(1, "/tmp/a2t/../a2t");
    CHECK(backend_call(0xc6) == 0, "cd /tmp/a2t/../a2t -> 0");
    CHECK(!strcmp((char *)host_main + 0x0820, "/tmp/a2t/"),
          "SET_PREFIX leaves the normalised prefix at $0820 (got \"%s\")",
          (char *)host_main + 0x0820);
    strcpy((char *)host_main + 0x0820, "/");
    mli_path(1, "/tmp/a2t/f2");
    CHECK(backend_call(0xc6) == NOTDIR, "cd /tmp/a2t/f2 (a file) -> NOTDIR ($EC)");
    mli_path(1, "/tmp/zz");
    CHECK(backend_call(0xc6) == MISSING, "cd /tmp/zz -> MISSING");
    mli_path(1, "/usr");
    CHECK(backend_call(0xc6) == ROOT_FS, "cd /usr is not the tmpfs's -> E_CALL");
    mli_path(1, "/tmp/a2t/f2");
    CHECK(backend_call(0xc1) == 0, "rm /tmp/a2t/f2 -> 0");
    /* A2-3692: SYS_XUNLINK tags the DESTROY count ($81 file, $82 dir). */
    mli_path(0x81, "/tmp/a2t");
    CHECK(backend_call(0xc1) == 0xed, "typed FILE destroy of a directory -> ISDIR");
    mli_create("/tmp/a2t/t", 0xc3, 0x04, 0, 1);
    CHECK(backend_call(0xc0) == 0, "create /tmp/a2t/t");
    mli_path(0x82, "/tmp/a2t/t");
    CHECK(backend_call(0xc1) == 0xec, "typed DIR destroy of a file -> NOTDIR");
    mli_path(0x83, "/tmp/a2t/t");
    CHECK(backend_call(0xc1) == PARAM, "unknown typed mode -> PARAM");
    mli_path(0x81, "/tmp/a2t/t");
    CHECK(backend_call(0xc1) == 0, "typed FILE destroy of the surviving file -> 0");
    mli_create("/tmp/a2t/td", 0xc3, 0x04, 0, 1);
    CHECK(backend_call(0xc0) == 0, "create /tmp/a2t/td");
    mli_path(0x81, "/tmp/a2t/td");
    CHECK(backend_call(0xc1) == 0, "typed destroy of td -> 0");
    mli_path(0x82, "/tmp/a2t");
    CHECK(backend_call(0xc1) == 0, "rmdir /tmp/a2t (empty) -> 0");
    mli_path(10, "/tmp/a2t");
    CHECK(backend_call(0xc4) == MISSING, "/tmp/a2t is gone -> MISSING");
    mli_path(1, "/tmp");
    CHECK(backend_call(0xc1) == ACCESS, "the /tmp mount root is never removed");

    /* /var/run is the second root, same rules */
    mli_create("/var/run/lock", 0xe3, 0x0f, 0, 0x0d);
    CHECK(backend_call(0xc0) == 0, "mkdir /var/run/lock -> 0");
    mli_path(1, "/var/run/lock");
    CHECK(backend_call(0xc1) == 0, "rmdir /var/run/lock -> 0");

    /* 4. a plain file under /tmp is created (the backend works) */
    boot();
    mli_create("/tmp/plain", 0xe3, 0x04, 0, 0x01);
    CHECK(backend_call(0xc0) == 0, "create /tmp/plain -> 0");
    mli_create("/tmp/plain", 0xe3, 0x04, 0, 0x01);
    CHECK(backend_call(0xc0) == DUP, "create /tmp/plain again -> DUP ($47)");

    /* 6. a path outside /tmp and /var/run is not the tmpfs's call:
     *    ROOT_FS ($01) is E_CALL, and pdos.c then routes it to Minix */
    boot();
    mli_create("/a2t_m", 0xe3, 0x0f, 0, 0x0d);
    CHECK(backend_call(0xc0) == ROOT_FS, "mkdir /a2t_m -> ROOT_FS/E_CALL ($01)");

    /* gh#33: PD_GETDENTS on a tmpfs directory (plain is in /tmp). */
    {
        boot();
        mli_path(3, "/tmp");
        CHECK(backend_call(0xc8) == 0, "gd: open /tmp -> 0");
        uint8_t ref = host_main[PARMS + 5];
        uint16_t done;
        /* tiny buffer: first record ("plain", 9 B) cannot fit in 4 */
        memset(host_main + PARMS, 0, 9);
        host_main[PARMS] = 6; host_main[PARMS + 1] = ref;
        host_main[PARMS + 2] = 0x00; host_main[PARMS + 3] = 0x40;
        host_main[PARMS + 4] = 4; host_main[PARMS + 5] = 0;
        CHECK(backend_call(0xdc) == PARAM, "gd: 4-byte buffer -> PARAM");
        /* drain dirent mode */
        int saw_plain = 0;
        for (;;) {
            memset(host_main + PARMS, 0, 9);
            host_main[PARMS] = 6; host_main[PARMS + 1] = ref;
            host_main[PARMS + 2] = 0x00; host_main[PARMS + 3] = 0x40;
            host_main[PARMS + 4] = 0x00; host_main[PARMS + 5] = 0x02;
            uint8_t e = backend_call(0xdc);
            done = host_main[PARMS + 7] | host_main[PARMS + 8] << 8;
            CHECK(e == 0, "gd: call -> 0 (got %02X)", e);
            if (!done)
                break;
            for (unsigned off = 0; off < done;) {
                unsigned nl = host_main[0x4000 + off + 3];
                if (nl == 5 && !memcmp(host_main + 0x4000 + off + 4, "plain", 5))
                    saw_plain = 1;
                off += 4 + nl;
            }
        }
        CHECK(saw_plain, "gd: saw plain");
        CHECK(backend_call(0xdc) == 0, "gd: EOF call -> 0");
        done = host_main[PARMS + 7] | host_main[PARMS + 8] << 8;
        CHECK(done == 0, "gd: EOF transferred 0");
        memset(host_main + PARMS, 0, 2);
        host_main[PARMS] = 1; host_main[PARMS + 1] = ref;
        CHECK(backend_call(0xcc) == 0, "gd: close -> 0");
    }

    /* A2-3756: the cursor is a slot, so unlinking an entry already returned
     * must not skip the next one. Also WITH_STAT and NO_TYPE metadata. */
    {
        boot();
        mli_create("/tmp/gd", 0xe3, 0x0f, 0, 0x0d);
        CHECK(backend_call(0xc0) == 0, "gdc: mkdir");
        const char *made[4] = {"/tmp/gd/a", "/tmp/gd/b", "/tmp/gd/c", "/tmp/gd/d"};
        for (int i = 0; i < 4; i++) {
            mli_create(made[i], 0xe3, 0x04, 0, 0x01);
            CHECK(backend_call(0xc0) == 0, "gdc: create %s", made[i]);
        }
        mli_path(3, "/tmp/gd");
        CHECK(backend_call(0xc8) == 0, "gdc: open");
        uint8_t ref = host_main[PARMS + 5];
        CHECK(gd_tmp(ref, 5, 0) == 5 && host_main[0x4004] == 'a', "gdc: first is a");
        mli_path(1, "/tmp/gd/a");
        CHECK(backend_call(0xc1) == 0, "gdc: rm a between calls");
        CHECK(gd_tmp(ref, 512, 0) == 15 && host_main[0x4004] == 'b' &&
              host_main[0x4009] == 'c' && host_main[0x400e] == 'd',
              "gdc: exactly b c d remain");
        CHECK(gd_tmp(ref, 512, 0) == 0, "gdc: EOF");
        static const uint8_t plus_b[22] = {0, 0, 0xa4, 0x81, 0, 0, 0, 0, 1, 0,
                                           0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 'b'};
        for (int no_type = 0; no_type < 2; no_type++) {
            memset(host_main + PARMS, 0, 9);
            host_main[PARMS] = 2; host_main[PARMS + 1] = ref;
            CHECK(backend_call(0xce) == 0, "gdc: rewind");
            CHECK(gd_tmp(ref, 22, 2 | no_type) == 22, "gdc: one plus record");
            if (no_type) {
                int zero = 1;
                for (int i = 2; i < 20; i++)
                    zero &= !host_main[0x4000 + i];
                CHECK(zero && host_main[0x4014] == 1 && host_main[0x4015] == 'b',
                      "gdc: NO_TYPE plus record is name only");
            } else {
                CHECK(!memcmp(host_main + 0x4002, plus_b + 2, 20),
                      "gdc: WITH_STAT metadata of b");
            }
        }
    }

    /* A2-3860: PD_STAT (0xDE) on tmpfs: path, access, handle, bounds. */
    {
        boot();
        mli_create("/tmp/sd", 0xe3, 0x0f, 0, 0x0d);
        CHECK(backend_call(0xc0) == 0, "stat: mkdir /tmp/sd");
        mli_create("/tmp/sd/f", 0xe3, 0x04, 0, 0x01);
        CHECK(backend_call(0xc0) == 0, "stat: create /tmp/sd/f");
        mli_path(6, "/tmp/sd/f");
        host_main[PARMS + 3] = 7;
        host_main[PARMS + 4] = 0640 & 0xff;
        host_main[PARMS + 5] = 0640 >> 8;
        host_main[PARMS + 6] = 1000 & 0xff;
        host_main[PARMS + 7] = 1000 >> 8;
        host_main[PARMS + 8] = 100;
        CHECK(backend_call(0xd8) == 0, "stat: chmod/chown /tmp/sd/f");
        memset(host_main + 0x4000, 0xaa, 32);
        CHECK(st_path(2, "/tmp/sd/f", 0x4000) == 0, "stat: path file -> 0");
        CHECK(le16_t(0) > 0, "stat: ino nonzero");
        CHECK(le16_t(2) == 0100640 && le16_t(4) == 1000 && le16_t(6) == 100 &&
              le16_t(8) == 1 && le32_t(10) == 0 && le16_t(14) == 1 &&
              le16_t(20) == 0x80, "stat: file layout mode %o uid %u gid %u",
              le16_t(2), le16_t(4), le16_t(6));
        uint16_t file_ino = le16_t(0);
        memset(host_main + 0x4000, 0xaa, 32);
        CHECK(st_path(2, "/tmp/sd", 0x4000) == 0, "stat: path dir -> 0");
        CHECK(le16_t(2) == (0040000 | 0755) && le16_t(8) == 2 &&
              le32_t(10) == 0 && le16_t(14) == 1 && le16_t(20) == 0x80,
              "stat: dir mode %o nlink %u", le16_t(2), le16_t(8));
        CHECK(st_path(2, "/tmp", 0x4000) == 0 &&
              le16_t(2) == (0040000 | 01777) && le16_t(8) == 2,
              "stat: /tmp root mode %o", le16_t(2));
        CHECK(st_path(2, "/tmp/nope", 0x4000) == MISSING, "stat: missing -> MISSING");
        CHECK(st_path(2, "/usr/x", 0x4000) == ROOT_FS, "stat: outside -> ROOT_FS");
        CHECK(st_path(2, "/tmp/sd/f", 0x1ff) == PARAM &&
              st_path(2, "/tmp/sd/f", 0xbff0) == PARAM, "stat: out bounds -> PARAM");

        /* access: owner 1000, group 100, then other 1002/200, then root */
        put_cred(1000, 100);
        CHECK(st_path(4, "/tmp/sd/f", 0) == 0, "access: owner F_OK");
        CHECK(st_path(4, "/tmp/sd/f", 4) == 0, "access: owner R_OK");
        CHECK(st_path(4, "/tmp/sd/f", 2) == 0, "access: owner W_OK");
        CHECK(st_path(4, "/tmp/sd/f", 1) == ACCESS, "access: X no bits -> ACCESS");
        CHECK(st_path(4, "/tmp/sd/f", 8) == PARAM, "access: mask 8 -> PARAM");
        CHECK(st_path(4, "/tmp/sd/f", 0x100) == PARAM, "access: mask high byte -> PARAM");
        put_cred(1001, 100);
        CHECK(st_path(4, "/tmp/sd/f", 4) == 0, "access: group R_OK");
        CHECK(st_path(4, "/tmp/sd/f", 2) == ACCESS, "access: group W -> ACCESS");
        put_cred(1002, 200);
        CHECK(st_path(4, "/tmp/sd/f", 4) == ACCESS, "access: other R -> ACCESS");
        CHECK(st_path(4, "/tmp/sd/f", 0) == 0, "access: other F_OK still 0");
        CHECK(st_path(4, "/tmp/nope", 4) == MISSING, "access: missing -> MISSING");
        put_cred(0, 0);
        CHECK(st_path(4, "/tmp/sd/f", 1) == ACCESS,
              "access: root X on plain file -> ACCESS");
        CHECK(st_path(4, "/tmp/sd/f", 2) == 0, "access: root W_OK");

        /* handle stat matches the path reply */
        put_cred(1000, 100);
        mli_path(3, "/tmp/sd/f");
        CHECK(backend_call(0xc8) == 0, "stat: open handle");
        uint8_t ref = host_main[PARMS + 5];
        memset(host_main + 0x4000, 0, 22);
        CHECK(ref >= 0x10 && st_ref(ref, 0x4000) == 0, "stat: handle -> 0");
        CHECK(le16_t(0) == file_ino && le16_t(2) == 0100640 &&
              le16_t(4) == 1000 && le16_t(6) == 100 && le16_t(8) == 1,
              "stat: handle reply matches path");
        CHECK(st_ref(0x10 + 7, 0x4000) == BAD_REF, "stat: bad handle -> BAD_REF");
        CHECK(st_ref(ref, 0x100) == PARAM, "stat: handle out bounds -> PARAM");
        memset(host_main + PARMS, 0, 2);
        host_main[PARMS] = 1; host_main[PARMS + 1] = ref;
        CHECK(backend_call(0xcc) == 0, "stat: close");
        CHECK(st_ref(ref, 0x4000) == BAD_REF, "stat: closed handle -> BAD_REF");
        put_cred(0, 0);
    }

    printf("tmpfs-host-test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
