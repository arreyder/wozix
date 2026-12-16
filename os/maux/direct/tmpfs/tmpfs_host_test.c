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

enum { ROOT_FS = 0x01, MISSING = 0x46, DUP = 0x47, ACCESS = 0x4e, PARAM = 0x53 };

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
    printf("== tmpfs Bank-58 backend on the host (A2-1251) ==\n");

    CHECK(((uintptr_t)__file_pages & 0xffff) == 0,
          "the page pool is 64 KiB-aligned (page 0): %p", (void *)__file_pages);

    boot();

    /* 1. the mkdir case: CREATE with FTYPE_DIR ($0F) is refused */
    mli_create("/tmp/a2t", 0xe3, 0x0f, 0, 0x0d);
    CHECK(backend_call(0xc0) == ACCESS, "mkdir /tmp/a2t -> ACCESS ($4E)");

    /* 2. either directory byte alone is enough (pdos.c tests both) */
    boot();
    mli_create("/tmp/a2t", 0xe3, 0x00, 0, 0x0d);
    CHECK(backend_call(0xc0) == ACCESS, "storage_type $0D alone -> ACCESS");
    boot();
    mli_create("/tmp/a2t", 0xe3, 0x0f, 0, 0x01);
    CHECK(backend_call(0xc0) == ACCESS, "file_type $0F alone -> ACCESS");

    /* 3. /var/run is the second flat root, same rule */
    boot();
    mli_create("/var/run/lock", 0xe3, 0x0f, 0, 0x0d);
    CHECK(backend_call(0xc0) == ACCESS, "mkdir /var/run/lock -> ACCESS");

    /* 4. a plain file under /tmp is created (the backend works) */
    boot();
    mli_create("/tmp/plain", 0xe3, 0x04, 0, 0x01);
    CHECK(backend_call(0xc0) == 0, "create /tmp/plain -> 0");
    mli_create("/tmp/plain", 0xe3, 0x04, 0, 0x01);
    CHECK(backend_call(0xc0) == DUP, "create /tmp/plain again -> DUP ($47)");

    /* 5. a nested name never resolves: the table is flat, so any '/'
     *    after the mount is ENOENT, not a directory walk */
    boot();
    mli_create("/tmp/a2t/sub", 0xe3, 0x0f, 0, 0x0d);
    CHECK(backend_call(0xc0) == MISSING, "mkdir /tmp/a2t/sub -> MISSING ($46)");

    /* 6. a path outside /tmp and /var/run is not the tmpfs's call:
     *    ROOT_FS ($01) is E_CALL, and pdos.c then routes it to Minix */
    boot();
    mli_create("/a2t_m", 0xe3, 0x0f, 0, 0x0d);
    CHECK(backend_call(0xc0) == ROOT_FS, "mkdir /a2t_m -> ROOT_FS/E_CALL ($01)");

    printf("tmpfs-host-test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
