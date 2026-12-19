/* Host test for the Phase 4b SDK wiring (A2-732): vfs_sys.c wrappers +
 * POSIX chmod/rename VFS-first fallback (vfs_sys.c), stub_chown.c and
 * stub_utime.c, plus fs.c (linked because it shares maux_path).
 *
 * Compiles the SHIPPED SDK files with the host compiler against the SDK's
 * own headers, mocking maux_syscall with a scripted recorder: every call's
 * number and parameter-block bytes are captured and asserted byte-exact
 * against lab patch 0024 (inc/sc.proc.equ layouts), including VSA mask
 * bits, (uid_t)-1/(gid_t)-1 no-op handling, NULL-times handling, the
 * SYS_VRENAME dual length-prefixed paths, and the ENOSYS/MLIE_NOVOL
 * fallback sequences for chmod/rename.
 *
 *   cc -std=c99 -Wall -Wextra -O0 -I sdk/maux/include -I sdk/maux/common \
 *     -o /tmp/vfs_sys_host sdk/maux/common/vfs_sys_host_test.c \
 *     sdk/maux/common/vfs_sys.c sdk/maux/common/fs.c \
 *     sdk/maux/common/stub_chown.c sdk/maux/common/stub_utime.c \
 *     sdk/maux/common/osmaperrno.c && /tmp/vfs_sys_host
 *
 * Exit 0 iff every check passes. No MAME, no emulator.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <utime.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "internal.h"

unsigned char __oserror;   /* internal.h's non-CC65 OSERROR */
int _errno;                /* the SDK errno.h maps errno to _errno off-CC65 */

/* ---- mock syscall recorder ------------------------------------------- */

#define MAXCALLS 16
struct call {
    unsigned char nr;
    void *parm;
    unsigned char bytes[16];  /* parm copied at call time (frame still live) */
};

static struct call g_calls[MAXCALLS];
static int g_ncalls;
static unsigned char g_script[MAXCALLS];
static int g_nscript, g_iscript;

static void mock_reset(const unsigned char *script, int n)
{
    int i;
    g_ncalls = 0;
    g_iscript = 0;
    g_nscript = n;
    for (i = 0; i < n; i++)
        g_script[i] = script[i];
    memset(g_calls, 0, sizeof g_calls);
}

unsigned char maux_syscall(unsigned char call, void *parm)
{
    struct call *c;
    int n = 16;

    if (g_ncalls >= MAXCALLS)
        return 0xE2;
    c = &g_calls[g_ncalls++];
    c->nr = call;
    c->parm = parm;
    if (call == SYS_VSETATTR)
        n = VSA_BLOCK_LEN;
    else if (call == SYS_VRENAME)
        n = VRN_BLOCK_LEN;
    else if (call == SYS_VSTATFS)
        n = MSA_BLOCK_LEN;
    else if (call == SYS_VLINK)
        n = MLK_BLOCK_LEN;
    else if (call == MLI_RENAME)
        n = 5;
    else if (call == MLI_GETINFO || call == MLI_SETINFO)
        n = 12;
    else
        n = 0;
    if (parm && n > 0)
        memcpy(c->bytes, parm, (size_t)n);
    if (call == MLI_GETINFO && parm)
        ((unsigned char *)parm)[3] = 0x01;   /* preset access byte: read on */
    if (call == MLI_GETPFX && parm) {
        /* A2-1942: chmod absolutizes relative names via GETPFX. Answer
         * without consuming the script. The shipped code stores only
         * the low 16 bits of its static BSS prefix buffer in the parm
         * block (the 16-bit target shape), so recover the real buffer
         * by scanning BSS for the slot whose low 16 bits match and
         * whose bytes are zero or already hold this prefix. Fill it
         * with the Pascal prefix "/root/os-dogfood" (dogfood cwd). */
        extern char __bss_start, _end;
        unsigned char *pp = (unsigned char *)parm;
        unsigned stored = pp[1] | (pp[2] << 8);
        static const char want[] = "/root/os-dogfood";
        size_t i, last = (size_t)(&_end - &__bss_start);
        for (i = 0; i + 65 <= last; i++) {
            unsigned char *cand = (unsigned char *)&__bss_start + i;
            unsigned j;
            int plausible;
            if (((unsigned)(uintptr_t)cand & 0xFFFFu) != stored)
                continue;
            plausible = 1;
            for (j = 0; j < 65; j++) {
                unsigned char wb = (j == 0) ? (unsigned char)(sizeof want - 1)
                    : (j < sizeof want) ? (unsigned char)want[j - 1] : 0;
                if (cand[j] != 0 && cand[j] != wb) {
                    plausible = 0;
                    break;
                }
            }
            if (!plausible)
                continue;
            cand[0] = (unsigned char)(sizeof want - 1);
            memcpy(cand + 1, want, sizeof want - 1);
            return 0;
        }
        return 0xE2;    /* no plausible buffer: GETPFX fails */
    }
    if (g_iscript < g_nscript)
        return g_script[g_iscript++];
    return 0;
}

/* Faithful subset of fileio.c's maux_mkpath (no dot-component handling):
 * length-prefix the name, collapse "//", strip one trailing "/". */
unsigned char maux_mkpath(unsigned char *dst, const char *name)
{
    unsigned char n = 0;

    while (*name) {
        if (*name == '/' && n > 0 && dst[n] == '/') {
            ++name;
            continue;
        }
        if (n == 64)
            return 0x40;
        dst[++n] = (unsigned char)*name++ & 0x7F;
    }
    if (n > 1 && dst[n] == '/')
        --n;
    dst[0] = n;
    return n ? 0 : 0x40;
}

unsigned char maux_path[65];     /* fs.c's shared path buffer */

/* fs.c references stat() (rmdir/access); not exercised here. */
int stat(const char *path, struct stat *st)
{
    (void)path;
    memset(st, 0, sizeof *st);
    errno = ENOENT;
    return -1;
}

/* stub_utime.c's clock: fixed value, call-counted. */
static int g_time_calls;
#define MOCK_NOW 1700000000L
time_t time(time_t *t)
{
    g_time_calls++;
    if (t)
        *t = MOCK_NOW;
    return MOCK_NOW;
}

/* ---- check plumbing --------------------------------------------------- */

static int g_checks, g_fails;

static void check(int cond, const char *what)
{
    g_checks++;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        g_fails++;
        printf("FAIL: %s\n", what);
    }
}

static unsigned rd16(const unsigned char *p)
{
    return p[0] | ((unsigned)p[1] << 8);
}

static unsigned long rd32(const unsigned char *p)
{
    return p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16) |
           ((unsigned long)p[3] << 24);
}

/* The shipped 16-bit code stores only the low 16 bits of each path
 * pointer in the wire block, so the host test cannot dereference it.
 * Instead: find the length-prefixed buffer in this binary's BSS (they
 * are all zero-init statics) and require its address's low 16 bits to
 * be exactly what the block stored. */
extern char __bss_start, _end;

static int path_at(const unsigned char *blk, int off, const char *want)
{
    /* Several buffers can hold the same length-prefixed string over a
     * test's lifetime (vfs_sys's vpath0 from a failed VRENAME attempt,
     * then fs.c's maux_path for the fallback); accept any occurrence
     * whose low 16 bits are exactly what the block stored. */
    size_t n = strlen(want), i, last = (size_t)(&_end - &__bss_start);
    unsigned stored = rd16(blk + off);

    if (n > 64 || last < n + 1)
        return 0;
    for (i = 0; i + n + 1 <= last; i++) {
        const unsigned char *p = (const unsigned char *)&__bss_start + i;
        if (p[0] == n && memcmp(p + 1, want, n) == 0 &&
            ((unsigned)(uintptr_t)p & 0xFFFFu) == stored)
            return 1;
    }
    return 0;
}

/* ---- tests ------------------------------------------------------------ */

static void test_vsetattr_wire(void)
{
    static const unsigned char ok[] = {0};
    struct maux_vsetattr a;
    const unsigned char *b;

    mock_reset(ok, 1);
    a.path = "/bin/x";
    a.mask = VSA_M_MODE | VSA_M_MTIME;
    a.mode = 0755;
    a.uid = 7;
    a.gid = 9;
    a.mtime = 0x12345678UL;
    check(maux_vsetattr(&a) == 0, "vsetattr ok returns 0");
    check(g_ncalls == 1 && g_calls[0].nr == SYS_VSETATTR, "vsetattr calls SYS_VSETATTR (32)");
    b = g_calls[0].bytes;
    check(b[0] == VSA_PCOUNT, "vsetattr pcount == 6");
    check(path_at(b, 1, "/bin/x"), "vsetattr path ptr -> length-prefixed /bin/x");
    check(b[VSA_OFF_MASK] == (VSA_M_MODE | VSA_M_MTIME), "vsetattr mask byte == MODE|MTIME");
    check(rd16(b + VSA_OFF_MODE) == 0755, "vsetattr mode LE == 0755");
    check(rd16(b + VSA_OFF_UID) == 7, "vsetattr uid LE == 7");
    check(rd16(b + VSA_OFF_GID) == 9, "vsetattr gid LE == 9");
    check(rd32(b + VSA_OFF_MTIME) == 0x12345678UL, "vsetattr mtime LE == 0x12345678");

    mock_reset(ok, 1);
    check(maux_vsetattr(0) == -1 && errno == EINVAL && g_ncalls == 0,
          "vsetattr NULL struct -> EINVAL, no syscall");
    a.path = 0;
    check(maux_vsetattr(&a) == -1 && errno == EINVAL && g_ncalls == 0,
          "vsetattr NULL path -> EINVAL, no syscall");
}

static void test_settime_wire(void)
{
    static const unsigned char ok[] = {0};
    const unsigned char *b;

    mock_reset(ok, 1);
    check(maux_settime(0x6B9A0F2FUL) == 0, "settime ok returns 0");
    check(g_ncalls == 1 && g_calls[0].nr == SYS_VSETATTR, "settime is a SETATTR (32)");
    b = g_calls[0].bytes;
    check(b[0] == VSA_PCOUNT && path_at(b, 1, "/"), "settime: the path is /, its value is not looked at");
    check(b[VSA_OFF_MASK] == VSA_M_CLOCK && VSA_M_CLOCK == 0x80,
          "settime: the clock bit is the whole mask");
    check(rd32(b + VSA_OFF_MTIME) == 0x6B9A0F2FUL, "settime: the time is mtime, LE");
}

static void test_syncfs_wire(void)
{
    static const unsigned char ok[] = {0};
    const unsigned char *b;

    mock_reset(ok, 1);
    check(maux_syncfs() == 0 && g_ncalls == 1 && g_calls[0].nr == SYS_VSETATTR,
          "syncfs is a SETATTR with the sync bit as the whole mask");
    b = g_calls[0].bytes;
    check(b[VSA_OFF_MASK] == VSA_M_SYNC && VSA_M_SYNC == 0x40 && path_at(b, 1, "/"),
          "syncfs: mask 0x40, path /");
    mock_reset(ok, 1);
    sync();
    check(g_ncalls == 1 && g_calls[0].bytes[VSA_OFF_MASK] == VSA_M_SYNC, "sync() is that");
}

static void test_vsetattr_enosys(void)
{
    static const unsigned char e[] = {MAUX_ERR_NOSYS};
    struct maux_vsetattr a;

    mock_reset(e, 1);
    a.path = "/bin/x";
    a.mask = VSA_M_MODE;
    a.mode = 0644;
    a.uid = a.gid = 0;
    a.mtime = 0;
    check(maux_vsetattr(&a) == -1, "vsetattr ENOSYS returns -1");
    check(errno == ENOSYS, "vsetattr ENOSYS maps errno ENOSYS");
    check(OSERROR == MAUX_ERR_NOSYS, "vsetattr OSERROR keeps raw $E2");
}

static void test_vrename_wire(void)
{
    static const unsigned char ok[] = {0};
    const unsigned char *b;

    mock_reset(ok, 1);
    check(maux_vrename("/a/b", "/c/d") == 0, "vrename ok returns 0");
    check(g_ncalls == 1 && g_calls[0].nr == SYS_VRENAME, "vrename calls SYS_VRENAME (33)");
    b = g_calls[0].bytes;
    check(b[0] == VRN_PCOUNT, "vrename pcount == 2");
    check(path_at(b, 1, "/a/b"), "vrename old ptr -> length-prefixed /a/b");
    check(path_at(b, 3, "/c/d"), "vrename new ptr -> length-prefixed /c/d");
    check(b[5] == 0, "vrename pad byte == 0");

    mock_reset(ok, 1);
    check(maux_vrename(0, "/c") == -1 && errno == EINVAL && g_ncalls == 0,
          "vrename NULL from -> EINVAL, no syscall");
}

static void test_vstatfs_wire(void)
{
    static const unsigned char ok[] = {0};
    struct maux_vstatfs out;
    const unsigned char *b;

    mock_reset(ok, 1);
    check(maux_vstatfs("/mnt/MINIX", &out) == 0, "vstatfs ok returns 0");
    check(g_ncalls == 1 && g_calls[0].nr == SYS_VSTATFS,
          "vstatfs calls SYS_VSTATFS (34)");
    b = g_calls[0].bytes;
    check(b[0] == MSA_PCOUNT, "vstatfs pcount == 2");
    check(path_at(b, MSA_OFF_PATH, "/mnt/MINIX"),
          "vstatfs path ptr -> length-prefixed /mnt/MINIX");
    check((b[MSA_OFF_OUT] | b[MSA_OFF_OUT + 1]) != 0,
          "vstatfs outbuf ptr nonzero");

    mock_reset(ok, 1);
    check(maux_vstatfs(0, &out) == -1 && errno == EINVAL && g_ncalls == 0,
          "vstatfs NULL path -> EINVAL, no syscall");
    check(maux_vstatfs("/x", 0) == -1 && errno == EINVAL && g_ncalls == 0,
          "vstatfs NULL out -> EINVAL, no syscall");
}

static void test_vstatfs_fill(void)
{
    /* Canned engine block: total 16384, free 9000, inodes 4096/3000,
     * block_size 1024, s_state 1, first_data_zone 7, reserved 0. */
    static const unsigned char canned[28] = {
        0x00, 0x40, 0x00, 0x00,
        0x28, 0x23, 0x00, 0x00,
        0x00, 0x10, 0x00, 0x00,
        0xB8, 0x0B, 0x00, 0x00,
        0x00, 0x04,
        0x01, 0x00,
        0x07, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
    };
    struct maux_vstatfs out;

    maux_vstatfs_fill(&out, canned);
    check(out.total_blocks == 16384UL && out.free_blocks == 9000UL,
          "vstatfs fill: total/free blocks LE");
    check(out.total_inodes == 4096UL && out.free_inodes == 3000UL,
          "vstatfs fill: total/free inodes LE");
    check(out.block_size == 1024 && out.s_state == 1,
          "vstatfs fill: block_size/s_state LE");
    check(out.first_data_zone == 7UL && out.reserved == 0UL,
          "vstatfs fill: first_data_zone/reserved LE");
}

static void test_vlink_wire(void)
{
    static const unsigned char ok[] = {0};
    const unsigned char *b;

    mock_reset(ok, 1);
    check(maux_vlink("/a/b", "/c/d") == 0, "vlink ok returns 0");
    check(g_ncalls == 1 && g_calls[0].nr == SYS_VLINK,
          "vlink calls SYS_VLINK (35)");
    b = g_calls[0].bytes;
    check(b[0] == MLK_PCOUNT, "vlink pcount == 2");
    check(path_at(b, MLK_OFF_OLD, "/a/b"),
          "vlink OLD ptr -> length-prefixed /a/b (mended PTR1 order)");
    check(path_at(b, MLK_OFF_NEW, "/c/d"),
          "vlink NEW ptr -> length-prefixed /c/d (mended PTR2 order)");
    check(b[MLK_BLOCK_LEN - 1] == 0, "vlink pad byte == 0");

    mock_reset(ok, 1);
    check(maux_vlink(0, "/c") == -1 && errno == EINVAL && g_ncalls == 0,
          "vlink NULL old -> EINVAL, no syscall");
    check(maux_vlink("/a", 0) == -1 && errno == EINVAL && g_ncalls == 0,
          "vlink NULL new -> EINVAL, no syscall");
}

static void test_vlink_enosys(void)
{
    static const unsigned char e[] = {MAUX_ERR_NOSYS};

    mock_reset(e, 1);
    check(maux_vlink("/a", "/b") == -1, "vlink ENOSYS returns -1");
    check(errno == ENOSYS, "vlink ENOSYS maps errno ENOSYS");
    check(OSERROR == MAUX_ERR_NOSYS, "vlink OSERROR keeps raw $E2");
}

static void test_link_passthrough(void)
{
    static const unsigned char ok[] = {0};
    static const unsigned char e[] = {MAUX_ERR_NOSYS};

    mock_reset(ok, 1);
    check(link("/a", "/b") == 0, "link ok returns 0");
    check(g_ncalls == 1 && g_calls[0].nr == SYS_VLINK,
          "link reaches SYS_VLINK (no MLI fallback: ProDOS has none)");

    mock_reset(e, 1);
    check(link("/a", "/b") == -1 && errno == ENOSYS,
          "link on stock kernel: -1/ENOSYS, clean");
}

static void test_cutover(void)
{
    static const unsigned char ok[] = {0};
    static const unsigned char e[] = {MAUX_ERR_NOSYS};

    mock_reset(ok, 1);
    check(maux_cutover() == 0, "cutover ok returns 0");
    check(g_ncalls == 1 && g_calls[0].nr == SYS_CUTOVER && g_calls[0].parm == 0,
          "cutover calls SYS_CUTOVER (31) with NULL parm");
    mock_reset(e, 1);
    check(maux_cutover() == -1 && errno == ENOSYS, "cutover ENOSYS -> -1/ENOSYS");
}

static void test_chown_masks(void)
{
    static const unsigned char ok[] = {0};
    const unsigned char *b;

    mock_reset(ok, 1);
    check(chown("/etc/f", (uid_t)-1, 5) == 0, "chown uid=-1,gid=5 ok");
    b = g_calls[0].bytes;
    check(b[VSA_OFF_MASK] == VSA_M_GID, "chown uid=-1: mask == GID only");
    check(rd16(b + VSA_OFF_GID) == 5, "chown gid bytes == 5");

    mock_reset(ok, 1);
    check(chown("/etc/f", 3, (gid_t)-1) == 0, "chown uid=3,gid=-1 ok");
    b = g_calls[0].bytes;
    check(b[VSA_OFF_MASK] == VSA_M_UID, "chown gid=-1: mask == UID only");
    check(rd16(b + VSA_OFF_UID) == 3, "chown uid bytes == 3");

    mock_reset(ok, 1);
    check(chown("/etc/f", 3, 5) == 0, "chown both ok");
    check(g_calls[0].bytes[VSA_OFF_MASK] == (VSA_M_UID | VSA_M_GID),
          "chown both: mask == UID|GID");

    mock_reset(ok, 1);
    check(lchown("/etc/f", 4, (gid_t)-1) == 0 &&
          g_calls[0].bytes[VSA_OFF_MASK] == VSA_M_UID,
          "lchown uid=4,gid=-1: mask == UID only");
}

static void test_utime(void)
{
    static const unsigned char ok[] = {0};
    struct utimbuf tb;
    struct timeval tv[2];
    const unsigned char *b;

    g_time_calls = 0;
    mock_reset(ok, 1);
    check(utime("/tmp/f", 0) == 0, "utime NULL ok");
    b = g_calls[0].bytes;
    check(b[VSA_OFF_MASK] == VSA_M_MTIME, "utime NULL: mask == MTIME");
    check(rd32(b + VSA_OFF_MTIME) == (unsigned long)MOCK_NOW &&
          g_time_calls == 1, "utime NULL: mtime == time(NULL), clock called once");

    tb.actime = 111;
    tb.modtime = 222;
    g_time_calls = 0;
    mock_reset(ok, 1);
    check(utime("/tmp/f", &tb) == 0, "utime with times ok");
    check(rd32(g_calls[0].bytes + VSA_OFF_MTIME) == 222 && g_time_calls == 0,
          "utime with times: mtime == modtime, clock untouched");

    tv[0].tv_sec = 333;
    tv[0].tv_usec = 0;
    tv[1].tv_sec = 444;
    tv[1].tv_usec = 0;
    mock_reset(ok, 1);
    check(utimes("/tmp/f", tv) == 0 &&
          rd32(g_calls[0].bytes + VSA_OFF_MTIME) == 444,
          "utimes: mtime == tv[1].tv_sec");

    g_time_calls = 0;
    mock_reset(ok, 1);
    check(utimes("/tmp/f", 0) == 0 && g_time_calls == 1 &&
          rd32(g_calls[0].bytes + VSA_OFF_MTIME) == (unsigned long)MOCK_NOW,
          "utimes NULL: mtime == time(NULL)");
}

static void test_chmod_paths(void)
{
    static const unsigned char ok[] = {0};
    static const unsigned char enosys_fb[] = {MAUX_ERR_NOSYS, 0, 0};
    static const unsigned char novol_fb[] = {MLI_ERR_NOVOL, 0, 0};
    static const unsigned char hard[] = {0x2B};

    mock_reset(ok, 1);
    check(chmod("/bin/x", 0755) == 0, "chmod VFS ok returns 0");
    check(g_ncalls == 1 && g_calls[0].nr == SYS_VSETATTR,
          "chmod VFS ok: only SYS_VSETATTR");
    check(g_calls[0].bytes[VSA_OFF_MASK] == VSA_M_MODE &&
          rd16(g_calls[0].bytes + VSA_OFF_MODE) == 0755,
          "chmod VFS block: mask MODE, mode 0755");

    mock_reset(enosys_fb, 3);
    /* A2-1942: 0644 is unrepresentable via the ProDOS access-byte
     * fallback, so ENOSYS must fail honestly (supersedes the pre-F8
     * expectation of a silent fallback returning 0). */
    check(chmod("/x", 0644) == -1 && errno == ENOSYS, "chmod ENOSYS + 0644 unrepresentable: honest ENOSYS");
    check(g_ncalls == 1, "chmod ENOSYS + 0644: no GETINFO/SETINFO fallback issued");
    mock_reset(enosys_fb, 3);
    check(chmod("/x", 0777) == 0, "chmod ENOSYS + 0777 representable falls back, 0");
    check(g_calls[2].bytes[0] == 7, "chmod fallback SETINFO pcount == 7");
    check(g_calls[2].bytes[3] == 0xC3,
          "chmod fallback access byte: read|write|rename|destroy (0777) == $C3");

    mock_reset(novol_fb, 3);
    check(chmod("/x", 0777) == 0 && g_ncalls == 3,
          "chmod MLIE_NOVOL falls back to ProDOS (0777)");
    mock_reset(novol_fb, 1);
    check(chmod("/x", 0755) == -1 && errno == ENOSYS && g_ncalls == 1,
          "chmod MLIE_NOVOL + 0755 unrepresentable: -1/ENOSYS, no fallback");
    /* A2-1942 F8 core: relative name absolutized via GETPFX so the
     * kernel VFS probe sees an absolute path and 0755 reaches
     * mx_setattr instead of the lossy ProDOS fallback. */
    mock_reset(ok, 1);
    check(chmod("a", 0755) == 0, "chmod relative a 0755 returns 0");
    check(g_ncalls == 2 && g_calls[0].nr == MLI_GETPFX && g_calls[1].nr == SYS_VSETATTR,
          "chmod relative: GETPFX then SYS_VSETATTR only");
    check(path_at(g_calls[1].bytes, 1, "/root/os-dogfood/a") &&
          rd16(g_calls[1].bytes + VSA_OFF_MODE) == 0755,
          "chmod relative: VSETATTR path absolute, mode 0755");

    mock_reset(hard, 1);
    check(chmod("/bin/x", 0644) == -1 && errno == EACCES && g_ncalls == 1,
          "chmod hard error ($2B): -1/EACCES, no fallback");
}

static void test_rename_paths(void)
{
    static const unsigned char ok[] = {0};
    static const unsigned char enosys_fb[] = {MAUX_ERR_NOSYS, 0};
    static const unsigned char novol_fb[] = {MLI_ERR_NOVOL, 0};
    static const unsigned char hard[] = {0x47};

    mock_reset(ok, 1);
    check(rename("/a", "/b") == 0, "rename VFS ok returns 0");
    check(g_ncalls == 1 && g_calls[0].nr == SYS_VRENAME,
          "rename VFS ok: only SYS_VRENAME");

    mock_reset(enosys_fb, 2);
    check(rename("/a/b", "/c/d") == 0, "rename ENOSYS falls back, returns 0");
    check(g_ncalls == 2 && g_calls[1].nr == MLI_RENAME,
          "rename ENOSYS fallback sequence: VRENAME, MLI_RENAME");
    check(g_calls[1].bytes[0] == 2 &&
          path_at(g_calls[1].bytes, 1, "/a/b") &&
          path_at(g_calls[1].bytes, 3, "/c/d"),
          "rename fallback block: pcount 2 + both length-prefixed paths");

    mock_reset(novol_fb, 2);
    check(rename("/a", "/b") == 0 && g_ncalls == 2,
          "rename MLIE_NOVOL falls back to ProDOS");

    mock_reset(hard, 1);
    check(rename("/a", "/b") == -1 && errno == EEXIST && g_ncalls == 1,
          "rename hard error ($47): -1/EEXIST, no fallback");
}

int main(void)
{
    test_vsetattr_wire();
    test_vsetattr_enosys();
    test_settime_wire();
    test_syncfs_wire();
    test_vrename_wire();
    test_vstatfs_wire();
    test_vstatfs_fill();
    test_vlink_wire();
    test_vlink_enosys();
    test_link_passthrough();
    test_cutover();
    test_chown_masks();
    test_utime();
    test_chmod_paths();
    test_rename_paths();
    printf("vfs_sys_host_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
