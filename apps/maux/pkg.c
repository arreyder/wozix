/* pkg: native maux package client (N16).
 *
 * Reads a flat index.txt from a package repository directory (default
 * /usr/pkg: the maux kernel virtual root maps /usr onto the boot volume,
 * while a bare top-level /pkg is not in VR_TAB) and implements:
 *
 *   pkg [-d DIR] list            installed-package-style listing
 *   pkg [-d DIR] info <name>    full package metadata incl. SHA-256
 *   pkg [-d DIR] install <name>  fetch + SHA-256 verify + atomic install to /bin
 *   pkg [-d DIR] remove <name>   uninstall from /bin
 *
 * Remote/static repos (A2-1076): with no -d, the commands above operate on
 * the merged cache that `pkg update` refreshes from every repo listed in
 * /etc/pkg.repos (http:// URL or local directory, one per line) into
 * /var/cache/pkg/repo<N>.txt. `pkg repo {list,add,remove}` edits that file,
 * `pkg upgrade` reinstalls tracked packages (/var/db/pkg/installed.txt)
 * whose index entry changed, and installs land lowercase + chmod 0755.
 * Fetching streams over a chip socket (dotted IPv4; the FujiNet gateway
 * fallback did not fit the $BE00 image — see docs/packages.md); sizes and
 * SHA-256 are verified fail-closed before the target is replaced.
 *
 * Pure ISO C: no maux-specific headers, so the same file compiles for the
 * 6502 target and for the host unit test (which #includes it with main
 * renamed). main() only returns (never exit()s) so the host test can drive
 * it repeatedly in-process.
 *
 * Exit codes: 0 ok, 1 operational error (missing package, I/O, checksum
 * mismatch, corrupt index), 2 usage error.
 */

/* A2-1569: the POSIX feature macros must precede every system header (the
 * help header includes <string.h>). */
#ifndef __mos__
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#endif
#include "cli_help.h"
#include <errno.h>
#include <stdint.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__mos__) || defined(__CC65__)
#if defined(PKG_COGS_OFFLOAD)
#include <cogs.h>
#include <cogs_port.h>
#endif
#include <fcntl.h>
#include <ksock.h>
#include <kstat.h>
#include <maux.h> /* maux_syscall prototype (correct __fastcall__) */
#include <net.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../os/maux/netd/netd_ipc.h"
#include "ksockcli.h"
#include "lanfmt.h"
/* ProDOS MLI call numbers (cf. sdk/maux/common/internal.h) and the libc
 * length-prefixed path converter (sdk/maux/common/fileio.c); declared
 * locally so pkg.c stays a single file. Host builds never see this. */
#define PKG_MLI_SETINFO 0xC3
#define PKG_MLI_GETINFO 0xC4
extern unsigned char maux_path[65];
extern unsigned char maux_mkpath(unsigned char *dst, const char *name);

/* Stamp tmp as ProDOS BIN ($06), aux_type $0800, access $C3 — the same
 * GETINFO/SETINFO shape as chmod() in sdk/maux/common/fs.c.
 * Returns 0 on success, nonzero MLI error otherwise. */
static int stamp_bin(const char *tmp)
{
    unsigned char g[18], e;
    if ((e = maux_mkpath(maux_path, tmp)) != 0)
        return e;
    g[0] = 10;
    g[1] = (unsigned char)(unsigned)maux_path;
    g[2] = (unsigned)maux_path >> 8;
    if ((e = maux_syscall(PKG_MLI_GETINFO, g)) != 0)
        return e;
    g[0] = 7;                   /* SET_FILE_INFO keeps GET_FILE_INFO's layout */
    g[3] = 0xC3;                /* access: destroy+rename+write+read */
    g[4] = 0x06;                /* BIN */
    g[5] = 0x00;                /* aux_type $0800, little-endian */
    g[6] = 0x08;
    if ((e = maux_syscall(PKG_MLI_SETINFO, g)) != 0)
        return e;
    return 0;
}

/* chmod 0755 via SYS_VSETATTR directly: pulling the SDK chmod() (vfs_sys.o)
 * into this link trips the LLVM-MOS register allocator ("ran out of
 * registers in function 'chmod'"). ProDOS has no mode bits; there the
 * $C3 access byte from stamp_bin is the executable marker. */
static void pkg_chmod0755(const char *path)
{
    struct maux_vsetattr a;
    a.path = path;
    a.mask = VSA_M_MODE;
    a.mode = 0755;
    a.uid = 0;
    a.gid = 0;
    a.mtime = 0;
    (void)maux_vsetattr(&a);
}
#else
#include <netdb.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include "lanfmt.h"
#endif

/* A2-3774: Slot-1 WPU streaming SHA-256 on guest builds and on the host
 * WPU unit test (which links the real SDK stream context + fake card). */
#if defined(__mos__) || defined(__CC65__) || defined(PKG_WPU_HOST_TEST)
#include <wpu_slot1_stream.h>
#define PKG_HAVE_SLOT1 1
#endif

#define REPO_DIR_DEFAULT "/usr/pkg"
#define REPOS_FILE_DEFAULT "/etc/pkg.repos"
#define CACHE_DIR_DEFAULT "/var/cache/pkg"
#define DB_FILE_DEFAULT "/var/db/pkg/installed.txt"
/* Test-overridable paths (the host test points these at temp dirs). */
static const char *pkg_repos_file = REPOS_FILE_DEFAULT;
static const char *pkg_cache_dir = CACHE_DIR_DEFAULT;
static const char *pkg_db_file = DB_FILE_DEFAULT;
#define BIN_DIR "/bin"
#define TEMP_NAME "pkg.tmp"
#define MAX_LINE 1024
#define COPY_CHUNK 4096
#define PATH_MAX_LOCAL 512
/* Cold-path functions live in the Language Card overlay (.lc.text, 12 KiB
 * at $D000) when built with -DPKG_USE_LC (see the pkg.bin Makefile rule);
 * the $BE00 main-RAM budget cannot hold text + SHA-256 + HTTP fetch +
 * repo/tracking logic at -Os/-Oz alone. Empty on host builds. */
#if defined(PKG_USE_LC) && (defined(__mos__) || defined(__CC65__))
#define PKG_LC __attribute__((noinline, section(".lc.text")))
#else
#define PKG_LC
#endif
#define PKG_NOINLINE __attribute__((noinline))
/* Shared scratch (the image budget is tight: $BE00 ceiling). Each buffer
 * has exactly one live user at a time; see the call sites. */
static char pkg_line[MAX_LINE];       /* one text line (index/repos/db) */
static char pkg_scratch[PATH_MAX_LOCAL]; /* ensure_dir working copy */
static char pkg_tmpp[PATH_MAX_LOCAL];    /* "<path>.tmp" for atomic rewrites */
/* A2-3869 (Slice 5, gh#12): 2048 B stream chunk, matching cat/sha256sum/
 * crc32 (A2-3859), so one read() syscall amortizes over four 512 B kernel
 * blocks and the Slot-1 hash route issues one UPDATE per 2048 B instead
 * of per 512 B. Only stream_copy (file) and fetch (socket) use it, one
 * at a time; short socket reads still emit short writes. */
static unsigned char pkg_chunk[2048];    /* stream copy / HTTP read chunk */

/* A2-1406: the card HASH is one-shot and rides the owned async service,
 * whose frame (COGS_AQ_FRAME_MAX) is shorter than the card's 2,045-byte
 * FIFO; COGS_HASH_AQ_MAX is the binding cap for a cogs_aq caller. The
 * literal keeps the parser testable on the host, and the target build
 * proves it still equals the SDK constant. */
#define PKG_COGS_HASH_MAX 1037L
#if defined(PKG_COGS_OFFLOAD) && defined(__mos__) && defined(PKG_USE_LC)
typedef char pkg_cogs_cap_matches_sdk[(COGS_HASH_AQ_MAX == 1037) ? 1 : -1];
#endif
/* 1 when the whole input fits one card HASH frame (the offload offer);
 * 0 sends it to the software engine (no card/busy/ERROR/over-cap). */
static int pkg_cogs_fits(long total)
{
    return total > 0 && total <= PKG_COGS_HASH_MAX;
}

#define PKG_OK 0
#define PKG_ERR 1
#define PKG_USAGE 2

/* ---- SHA-256 (FIPS 180-4, self-contained, public-domain style) ---- */

typedef struct {
    uint32_t h[8];
    uint64_t len;
    unsigned char buf[64];
    size_t buflen;
} PkgSha256;

static const uint32_t kK[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void sha_block(PkgSha256 *s, const unsigned char *p)
{
    uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) |
               ((uint32_t)p[4 * i + 2] << 8) | (uint32_t)p[4 * i + 3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3];
    e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        t1 = h + S1 + ch + kK[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha_init(PkgSha256 *c)
{
    static const uint32_t iv[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    memcpy(c->h, iv, sizeof(iv));
    c->len = 0;
    c->buflen = 0;
}

static void sha_update(PkgSha256 *c, const unsigned char *data, size_t n)
{
    c->len += (uint64_t)n * 8;
    while (n > 0) {
        size_t take = 64 - c->buflen;
        if (take > n)
            take = n;
        memcpy(c->buf + c->buflen, data, take);
        c->buflen += take;
        data += take;
        n -= take;
        if (c->buflen == 64) {
            sha_block(c, c->buf);
            c->buflen = 0;
        }
    }
}

static void sha_final(PkgSha256 *c, unsigned char out[32])
{
    /* Feed padding without touching c->len: 0x80, zeros, 64-bit length. */
    unsigned char msg[128];
    unsigned char lenb[8];
    size_t i, mlen = 0;
    uint64_t bits = c->len;
    for (i = 0; i < 8; i++)
        lenb[7 - i] = (unsigned char)(bits >> (8 * i));
    memcpy(msg, c->buf, c->buflen);
    mlen = c->buflen;
    msg[mlen++] = 0x80;
    while ((mlen % 64) != 56)
        msg[mlen++] = 0;
    memcpy(msg + mlen, lenb, 8);
    mlen += 8;
    for (i = 0; i < mlen; i += 64)
        sha_block(c, msg + i);
    for (i = 0; i < 8; i++) {
        out[4 * i] = (unsigned char)(c->h[i] >> 24);
        out[4 * i + 1] = (unsigned char)(c->h[i] >> 16);
        out[4 * i + 2] = (unsigned char)(c->h[i] >> 8);
        out[4 * i + 3] = (unsigned char)c->h[i];
    }
}

/* A2-3774: hash during the existing read pass. When the Slot-1 WPU SDK
 * probe proves the card and acquires the stream lease, each payload chunk
 * goes to the hardware streaming SHA-256; otherwise the self-contained SW
 * core runs over the same bytes. A hardware update failure clears s1_on
 * (the SDK already RESET+released the lease) and returns -1 so the caller
 * restarts the copy from the source in SW; finish failure returns -1 the
 * same way. WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 are enforced inside the
 * SDK probe, so the SW route takes no lease and touches no registers. */
typedef struct {
    PkgSha256 sw;
#if defined(PKG_HAVE_SLOT1)
    wpu_s1_sha256_ctx s1;
#endif
    int s1_on;
} PkgHash;

static void pkg_hash_begin(PkgHash *h, int allow_slot1)
{
    sha_init(&h->sw);
    h->s1_on = 0;
#if defined(PKG_HAVE_SLOT1)
    if (allow_slot1 &&
        wpu_s1_sha256_init(&h->s1) == WPU_OFFLOAD_OK &&
        h->s1.on_device)
        h->s1_on = 1;
#else
    (void)allow_slot1;
#endif
}

static PKG_NOINLINE int pkg_hash_update(PkgHash *h, const unsigned char *buf,
                                        unsigned n)
{
#if defined(PKG_HAVE_SLOT1)
    if (h->s1_on) {
        if (wpu_s1_sha256_update(&h->s1, buf, (size_t)n) == 0)
            return 0;
        h->s1_on = 0;
        return -1;
    }
#endif
    sha_update(&h->sw, buf, (size_t)n);
    return 0;
}

static void pkg_hash_abort(PkgHash *h)
{
#if defined(PKG_HAVE_SLOT1)
    if (h->s1_on) {
        wpu_s1_sha256_abort(&h->s1);
        h->s1_on = 0;
    }
#else
    (void)h;
#endif
}

static int pkg_hash_final(PkgHash *h, unsigned char md[32])
{
#if defined(PKG_HAVE_SLOT1)
    if (h->s1_on) {
        int r = wpu_s1_sha256_finish(&h->s1, md);
        h->s1_on = 0;
        return r;
    }
#endif
    sha_final(&h->sw, md);
    return 0;
}

static void pkg_hash_trace(const char *name, int slot1)
{
#if defined(PKG_HAVE_SLOT1)
    if (wpu_s1_stream_trace())
        fprintf(stderr, "pkg: %s: backend=%s\n", name,
                slot1 ? "slot1-wpu-stream" : "sw");
#else
    (void)name;
    (void)slot1;
#endif
}

/* ---- index handling ---- */

struct pkg_entry {
    char *name;
    char *version;
    long size;
    char sha[65];
    char *relpath;
    char *summary;
    char *origin; /* repo base from the cache sidecar, or NULL */
};

static PKG_NOINLINE int is_safe_name(const char *n)
{
    size_t i, len = strlen(n);
    if (len == 0 || len > 64)
        return 0;
    for (i = 0; i < len; i++) {
        char c = n[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

static int is_safe_relpath(const char *p)
{
    size_t i, len = strlen(p);
    if (len == 0 || len > 256 || p[0] == '/')
        return 0;
    for (i = 0; i < len; i++) {
        char c = p[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '/'))
            return 0;
    }
    if (strstr(p, "..") != NULL)
        return 0;
    return 1;
}

/* ProDOS filename rule for install targets in /bin: 1..15 chars,
 * leading letter, body letters/digits/dots only (no '-', '_', digits
 * first, or >15 chars). The index parser (is_safe_name) is looser, so
 * this gate runs at install time before anything lands in /bin. */
static int is_prodos_name(const char *n)
{
    size_t i, len = strlen(n);
    if (len == 0 || len > 15)
        return 0;
    if (!((n[0] >= 'a' && n[0] <= 'z') || (n[0] >= 'A' && n[0] <= 'Z')))
        return 0;
    for (i = 1; i < len; i++) {
        char c = n[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.'))
            return 0;
    }
    return 1;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

static void free_entries(struct pkg_entry *ents, int n)
{
    int i;
    if (!ents)
        return;
    for (i = 0; i < n; i++) {
        free(ents[i].name);
        free(ents[i].version);
        free(ents[i].relpath);
        free(ents[i].summary);
        free(ents[i].origin);
    }
    free(ents);
}

/* Split one index line into exactly 6 '|' fields (in place). */
/* Current lines are name|version|size|sha256|relpath|summary. A legacy
 * repository may omit sha256 entirely (name|version|size|relpath|summary);
 * f[3] then points at an empty string, which install() treats as
 * "verification not published" instead of a checksum mismatch. */
static int split_fields(char *line, char *f[6])
{
    static char empty[1] = "";
    int i, n = 1;
    char *p;

    for (p = line; *p; p++)
        if (*p == '|')
            n++;
    if (n != 5 && n != 6)
        return -1;
    f[0] = line;
    for (i = 1; i < n; i++) {
        p = strchr(f[i - 1], '|');
        *p = '\0';
        f[i] = p + 1;
    }
    if (n == 5) {                       /* legacy: sha256 omitted */
        f[5] = f[4];
        f[4] = f[3];
        f[3] = empty;
    }
    return 0;
}

static long parse_size(const char *s, int *ok)
{
    long v = 0;
    *ok = 0;
    if (*s == '\0')
        return 0;
    while (*s) {
        if (*s < '0' || *s > '9')
            return 0;
        v = v * 10 + (*s - '0');
        s++;
    }
    *ok = 1;
    return v;
}

static PKG_NOINLINE void set_err(char *errbuf, size_t errlen, const char *msg)
{
    size_t m = strlen(msg);
    if (m >= errlen)
        m = errlen - 1;
    memcpy(errbuf, msg, m);
    errbuf[m] = '\0';
}

/* A2-1744: the guest's libc fopen() needs heap the process may not have
 * (the A2-1643 inetd lesson; A2-1740 found service/jq dead on the card), so
 * every pkg file path uses raw open/read/write.  Text files arrive
 * high-bit set with CR ends: the line reader masks + translates. */
static char pkg_rbuf[256];
static unsigned pkg_rn, pkg_ri;

static int pkg_getc(int fd, int text)
{
    int c;

    if (pkg_ri >= pkg_rn) {
        int r = (int)read(fd, pkg_rbuf, sizeof pkg_rbuf);

        if (r <= 0)
            return -1;
        pkg_rn = (unsigned)r;
        pkg_ri = 0;
    }
    c = (int)(unsigned char)pkg_rbuf[pkg_ri++];
    if (text) {
        c &= 0x7f;
        if (c == '\r')
            c = '\n';
    }
    return c;
}

/* fgets semantics (up to cap-1 chars, the newline included) with maux text
 * normalization; 1 when a line was stored, 0 at EOF. */
static int pkg_fgets(int fd, char *buf, int cap)
{
    int n = 0;

    while (n < cap - 1) {
        int c = pkg_getc(fd, 1);

        if (c < 0)
            break;
        buf[n++] = (char)c;
        if (c == '\n')
            break;
    }
    buf[n] = '\0';
    return n ? 1 : 0;
}

static PKG_NOINLINE int write_all_fd(int fd, const char *buf, unsigned n)
{
    unsigned off = 0;

    while (off < n) {
        int w = (int)write(fd, buf + off, n - off);

        if (w <= 0)
            return -1;
        off += (unsigned)w;
    }
    return 0;
}

/* Read one index file at an explicit path. Comment lines (starting '#') are
 * skipped; a "#pkg-repo <base>" comment (written by `pkg update` into the
 * cache) stamps every entry's origin so installs know where to fetch. */
static struct pkg_entry *read_index_path(const char *path, int *count_out, char *errbuf, size_t errlen)
{
    char *line = pkg_line;
    static char originbuf[256]; /* sidecar base cap; longer fails closed */
    int fd;
    struct pkg_entry *ents = NULL;
    int n = 0, cap = 0;
    originbuf[0] = '\0';
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        /* errbuf is 256 B at every call site while path can be 511 B:
         * cap the path so -Wformat-truncation stays silent. */
        snprintf(errbuf, errlen, "cannot open index %.200s", path);
        return NULL;
    }
    while (pkg_fgets(fd, line, (int)sizeof(pkg_line))) {
        char *f[6], *nl;
        struct pkg_entry *e;
        int ok;
        nl = strchr(line, '\n');
        if (nl)
            *nl = '\0';
        nl = strchr(line, '\r');
        if (nl)
            *nl = '\0';
        if (line[0] == '\0')
            continue;
        if (line[0] == '#') {
            if (strncmp(line, "#pkg-repo ", 10) == 0) {
                const char *o = line + 10;
                size_t m = strlen(o);
                if (m >= sizeof(originbuf))
                    m = sizeof(originbuf) - 1;
                memcpy(originbuf, o, m);
                originbuf[m] = '\0';
            }
            continue;
        }
        if (split_fields(line, f) != 0) {
            set_err(errbuf, errlen, "malformed index line");
            goto fail;
        }
        if (!is_safe_name(f[0]) || !is_safe_relpath(f[4])) {
            set_err(errbuf, errlen, "unsafe name/path in index");
            goto fail;
        }
        {
            long sz = parse_size(f[2], &ok);
            if (!ok || (f[3][0] != '\0' && strlen(f[3]) != 64)) {
                set_err(errbuf, errlen, "bad size/sha256 in index");
                goto fail;
            }
            if (n == cap) {
                int ncap = cap ? cap * 2 : 8;
                struct pkg_entry *nn = (struct pkg_entry *)realloc(ents, (size_t)ncap * sizeof(*nn));
                if (!nn) {
                    set_err(errbuf, errlen, "out of memory");
                    goto fail;
                }
                ents = nn;
                cap = ncap;
            }
            e = &ents[n];
            e->size = sz;
            e->sha[0] = '\0';
            if (f[3][0] != '\0') {
                memcpy(e->sha, f[3], 64);
                e->sha[64] = '\0';
            }
            e->name = xstrdup(f[0]);
            e->version = xstrdup(f[1]);
            e->relpath = xstrdup(f[4]);
            e->summary = xstrdup(f[5]);
            e->origin = originbuf[0] ? xstrdup(originbuf) : NULL;
            n++; /* fail: free_entries() releases this partial entry too */
            if (!e->name || !e->version || !e->relpath || !e->summary ||
                (originbuf[0] && !e->origin)) {
                set_err(errbuf, errlen, "out of memory");
                goto fail;
            }
        }
    }
    close(fd);
    *count_out = n;
    return ents;
fail:
    if (fd >= 0)
        close(fd);
    free_entries(ents, n);
    return NULL;
}

static struct pkg_entry *read_index(const char *repo, int *count_out, char *errbuf, size_t errlen)
{
    char *path = pkg_tmpp;
    if (snprintf(path, PATH_MAX_LOCAL, "%s/index.txt", repo) >= (int)PATH_MAX_LOCAL) {
        set_err(errbuf, errlen, "repo path too long");
        return NULL;
    }
    return read_index_path(path, count_out, errbuf, errlen);
}

static const struct pkg_entry *find_entry(const struct pkg_entry *ents, int n, const char *name)
{
    int i;
    for (i = 0; i < n; i++)
        if (strcmp(ents[i].name, name) == 0)
            return &ents[i];
    return NULL;
}

/* ---- remote fetch, repo config, cache, installed tracking ---- */

static PKG_NOINLINE int is_http_url(const char *s)
{
    return strncmp(s, "http://", 7) == 0;
}

/* Join base + "/" + rel with exactly one slash. Returns 0 on success. */
static PKG_NOINLINE int join_base(const char *base, const char *rel, char *out, size_t cap)
{
    size_t bl = strlen(base), rl = strlen(rel), pos = bl;
    int slash = !(bl > 0 && base[bl - 1] == '/');
    if (pos + (slash ? 1 : 0) + rl + 1 > cap)
        return -1;
    memcpy(out, base, bl);
    if (slash)
        out[pos++] = '/';
    memcpy(out + pos, rel, rl + 1);
    return 0;
}

static PKG_NOINLINE void lower_name(const char *in, char *out, size_t cap)
{
    size_t i;
    for (i = 0; in[i] && i + 1 < cap; i++)
        out[i] = (in[i] >= 'A' && in[i] <= 'Z') ? (char)(in[i] - 'A' + 'a') : in[i];
    out[i] = '\0';
}

/* mkdir -p (best effort; EEXIST is fine). Returns void by design:
 * callers proceed and surface the real error at file-create time. */
static PKG_NOINLINE void ensure_dir(const char *path)
{
    char *buf = pkg_scratch;
    size_t i, len = strlen(path);
    if (len == 0 || len >= PATH_MAX_LOCAL)
        return;
    memcpy(buf, path, len + 1);
    for (i = 1; i < len; i++) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            (void)mkdir(buf, 0755);
            buf[i] = '/';
        }
    }
    (void)mkdir(buf, 0755);
}

static PKG_NOINLINE void ensure_parent_dir(const char *filepath)
{
    char *buf = pkg_scratch;
    char *slash;
    size_t len = strlen(filepath);
    if (len == 0 || len >= PATH_MAX_LOCAL)
        return;
    memcpy(buf, filepath, len + 1);
    slash = strrchr(buf, '/');
    if (!slash || slash == buf)
        return;
    *slash = '\0';
    ensure_dir(buf);
}

/* Stream-copy src to dst, hashing and counting along the way. 0 ok, -1 on
 * any I/O error, -2 on a Slot-1 hardware failure (caller restarts in SW);
 * partial dst removed. hash is caller-initialised (pkg_hash_begin) and may
 * be NULL (plain index copy). */
static PKG_NOINLINE int stream_copy(const char *src, const char *dst, PkgHash *hash, long *total_out, int append)
{
    unsigned char *chunk = pkg_chunk;
    int in = open(src, O_RDONLY);
    int out;
    long total = 0;
    int rc = 0;

    if (in < 0)
        return -1;
    out = open(dst, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0644);
    if (out < 0) {
        close(in);
        return -1;
    }
    for (;;) {
        int got = (int)read(in, chunk, sizeof(pkg_chunk));

        if (got < 0) {
            rc = -1;
            break;
        }
        if (got > 0) {
            if (hash && pkg_hash_update(hash, chunk, (unsigned)got) != 0) {
                rc = -2;
                break;
            }
            total += (long)got;
            if (write_all_fd(out, (const char *)chunk, (unsigned)got) != 0) {
                rc = -1;
                break;
            }
        }
        if (got < (int)sizeof(pkg_chunk))
            break;
    }
    close(in);
    if (close(out) != 0)
        rc = -1;
    if (rc != 0) {
        remove(dst);
        return rc;
    }
    if (total_out)
        *total_out = total;
    return 0;
}

static PKG_NOINLINE int fetch_emit(int out, PkgHash *hash, long *total, const unsigned char *buf, unsigned n)
{
    if (n == 0)
        return 0;
    if (write_all_fd(out, (const char *)buf, n) != 0)
        return -1;
    if (hash && pkg_hash_update(hash, buf, n) != 0)
        return -2;
    *total += (long)n;
    return 0;
}


#if defined(__mos__) || defined(__CC65__)
static int pkg_ipv4(const char *s, unsigned char ip[4])
{
    int part;
    for (part = 0; part < 4; part++) {
        unsigned v = 0;
        int ndig = 0;
        if (*s < '0' || *s > '9')
            return 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (unsigned)(*s - '0');
            s++;
            if (++ndig > 3 || v > 255)
                return 0;
        }
        ip[part] = (unsigned char)v;
        if (part < 3) {
            if (*s != '.')
                return 0;
            s++;
        }
    }
    return *s == '\0';
}
#endif

/* One HTTP/1.0 GET of url into dst (streamed; hand-rolled header scan).
 * On success returns 0 and (optionally) the body's hash context (already
 * updated; caller pkg_hash_final()s it) and byte count. A non-2xx status,
 * EOF before the header terminator, or a transport error removes the partial
 * dst and returns -1; a Slot-1 hardware failure returns -2 so the caller
 * can restart the fetch in SW. Transport: a chip socket for dotted IPv4
 * hosts on the guest (the gateway fallback did not fit the image budget);
 * on the host, a plain POSIX socket so host tests exercise this same code
 * over loopback. */
static PKG_LC int http_fetch_to_file(const char *url, const char *dst, PkgHash *hash, long *total_out)
{
    static char host[LAN_HOST_MAX];
    static char path[272]; /* URL path: '/' + a <=256-char relpath */
    static char hdr[192]; /* status line lives in the first bytes */
    unsigned char *chunk = pkg_chunk;
    static union { char req[384]; char spec[384]; } reqspec;
    unsigned port;
    int out = -1;
    unsigned hlen = 0, used = 0;
    unsigned char hm = 0, prevlf = 0;
    int hdone = 0;
    int status = -1, err = 1, fd = -1;
    long total = 0;

    if (lan_parse_url(url, host, sizeof(host), &port, path, sizeof(path)) != 0)
        return -1;
#if defined(__mos__) || defined(__CC65__)
    {
        unsigned char ipb[4];
        int st, tries;
        if (!pkg_ipv4(host, ipb))
            return -1; /* guest fetch needs a dotted IPv4 literal */
        fd = ksock_open(KSOCK_TCP, ipb, (unsigned short)port, 0);
        if (fd < 0)
            return -1;
        for (tries = 0; tries < 1800; tries++) {
            st = ksock_status(fd);
            if (st >= 0 && !(st & KSOCK_ERR) && (st & (KSOCK_CONN | KSOCK_HUP)))
                break;
            if (st < 0 || (st & KSOCK_ERR)) {
                close(fd);
                return -1;
            }
            (void)maux_poll(0, kc_now() + 2);
        }
        if (tries == 1800) {
            close(fd);
            return -1;
        }
    }
    {
        int n = snprintf(reqspec.req, sizeof(reqspec.req), "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n", path, host);
        if (n <= 0 || n >= (int)sizeof(reqspec.req) || write_all_fd(fd, reqspec.req, (unsigned)n) != 0)
            goto done;
    }
#else
    {
        struct addrinfo hints, *res = NULL, *ai;
        char portstr[8];
        int n;
        memset(&hints, 0, sizeof(hints));
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_family = AF_UNSPEC;
        snprintf(portstr, sizeof(portstr), "%u", port);
        if (getaddrinfo(host, portstr, &hints, &res) != 0)
            return -1;
        for (ai = res; ai; ai = ai->ai_next) {
            fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (fd >= 0 && connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
                break;
            if (fd >= 0)
                close(fd);
            fd = -1;
        }
        freeaddrinfo(res);
        if (fd < 0)
            return -1;
        n = snprintf(reqspec.req, sizeof(reqspec.req), "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n", path, host);
        if (n <= 0 || n >= (int)sizeof(reqspec.req) || write_all_fd(fd, reqspec.req, (unsigned)n) != 0)
            goto done;
    }
#endif
    out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0)
        goto done;
    err = 0;
    for (;;) {
        int r = (int)read(fd, chunk, sizeof(pkg_chunk));
        if (r < 0) {
            err = 1;
            break;
        }
        if (r == 0)
            break;
        if (!hdone) {
            unsigned i;
            for (i = 0; i < (unsigned)r; i++) {
                unsigned char ch = chunk[i];
                if (hlen < sizeof(hdr) - 1)
                    hdr[hlen++] = (char)ch;
                if ((ch == '\n' && prevlf) || (hm == 3 && ch == '\n')) {
                    hdone = 1;
                    used = i + 1;
                    break;
                }
                prevlf = (unsigned char)(ch == '\n');
                switch (hm) {
                case 0: hm = (unsigned char)(ch == '\r' ? 1 : 0); break;
                case 1: hm = (unsigned char)(ch == '\n' ? 2 : (ch == '\r' ? 1 : 0)); break;
                case 2: hm = (unsigned char)(ch == '\r' ? 3 : 0); break;
                default: hm = (unsigned char)(ch == '\r' ? 1 : 0); break;
                }
            }
            if (hdone) {
                hdr[hlen] = '\0';
                status = lan_http_status(hdr);
                if (status < 200 || status > 299) {
                    err = 1;
                    break;
                }
                if (used < (unsigned)r) {
                    int fe = fetch_emit(out, hash, &total, chunk + used,
                                        (unsigned)r - used);
                    if (fe != 0) {
                        err = fe == -2 ? -2 : 1;
                        break;
                    }
                }
            }
        } else {
            int fe = fetch_emit(out, hash, &total, chunk, (unsigned)r);
            if (fe != 0) {
                err = fe == -2 ? -2 : 1;
                break;
            }
        }
    }
    if (!hdone)
        err = 1;
    if (out >= 0) {
        if (close(out) != 0)
            err = 1;
        out = -1;
        if (err)
            remove(dst);
    }
done:
    if (out >= 0) {
        close(out);
        remove(dst);
    }
#if defined(__mos__) || defined(__CC65__)
    if (fd >= 0)
        close(fd);
#else
    if (fd >= 0)
        close(fd);
#endif
    if (err)
        return err == -2 ? -2 : -1;
    if (total_out)
        *total_out = total;
    return 0;
}

/* ---- /etc/pkg.repos ---- */

static PKG_NOINLINE void free_strs(char **arr, int n)
{
    int i;
    if (!arr)
        return;
    for (i = 0; i < n; i++)
        free(arr[i]);
    free(arr);
}

/* Load configured repos (one per line; '#' comments and blanks ignored).
 * A missing file is not an error: it yields zero repos. */
/* Raw line reader shared by the repos file and installed.txt: lines with
 * CR/LF stripped, blank lines skipped. A missing file yields zero lines. */
static PKG_LC char **read_lines(const char *path, int *n_out)
{
    char *line = pkg_line;
    int fd = open(path, O_RDONLY);
    char **arr = NULL;
    int n = 0, cap = 0;
    *n_out = 0;
    if (fd < 0)
        return NULL;
    while (pkg_fgets(fd, line, (int)sizeof(pkg_line))) {
        char *nl = strchr(line, '\n');
        char *cr;
        if (nl)
            *nl = '\0';
        cr = strchr(line, '\r');
        if (cr)
            *cr = '\0';
        if (line[0] == '\0')
            continue;
        if (n == cap) {
            int ncap = cap ? cap * 2 : 4;
            char **na = (char **)realloc(arr, (size_t)ncap * sizeof(char *));
            if (!na)
                break;
            arr = na;
            cap = ncap;
        }
        arr[n] = xstrdup(line);
        if (!arr[n])
            break;
        n++;
    }
    close(fd);
    *n_out = n;
    return arr;
}

static PKG_LC char **load_repos(int *n_out)
{
    char **arr = read_lines(pkg_repos_file, n_out);
    int i, n = *n_out;
    for (i = 0; i < n; i++) {
        if (arr[i][0] == '#') {
            free(arr[i]);
            memmove(&arr[i], &arr[i + 1], (size_t)(n - i - 1) * sizeof(char *));
            n--;
            i--;
        }
    }
    *n_out = n;
    return arr;
}

static PKG_LC int write_lines(const char *path, char **arr, int n)
{
    char *tmpp = pkg_tmpp;
    int f;
    int i, bad = 0;
    if (snprintf(tmpp, PATH_MAX_LOCAL, "%s.tmp", path) >= (int)PATH_MAX_LOCAL)
        return -1;
    ensure_parent_dir(path);
    (void)remove(tmpp); /* ProDOS CREATE fails if the temp already exists */
    f = open(tmpp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (f < 0)
        return -1;
    for (i = 0; i < n; i++)
        if (write_all_fd(f, arr[i], (unsigned)strlen(arr[i])) != 0 ||
            write_all_fd(f, "\n", 1) != 0)
            bad = 1;
    if (close(f) != 0)
        bad = 1;
    if (bad) {
        remove(tmpp);
        return -1;
    }
    (void)remove(path);
    if (rename(tmpp, path) != 0) {
        remove(tmpp);
        return -1;
    }
    return 0;
}

static PKG_LC int save_repos(char **arr, int n)
{
    return write_lines(pkg_repos_file, arr, n);
}

static int cmd_repo_list(void)
{
    char **repos;
    int n, i;
    repos = load_repos(&n);
    for (i = 0; i < n; i++)
        printf("%s\n", repos[i]);
    free_strs(repos, n);
    return PKG_OK;
}

static PKG_LC int cmd_repo_add(const char *url)
{
    char **repos;
    int n, i;
    size_t len = strlen(url);
    if (len == 0 || len >= PATH_MAX_LOCAL || url[0] == '#')
        return PKG_USAGE;
    repos = load_repos(&n);
    for (i = 0; i < n; i++) {
        if (strcmp(repos[i], url) == 0) {
            printf("pkg: repo already present: %s\n", url);
            free_strs(repos, n);
            return PKG_OK;
        }
    }
    {
        char **na = (char **)realloc(repos, (size_t)(n + 1) * sizeof(char *));
        if (!na) {
            free_strs(repos, n);
            return PKG_ERR;
        }
        repos = na;
    }
    repos[n] = xstrdup(url);
    if (!repos[n] || save_repos(repos, n + 1) != 0) {
        fprintf(stderr, "pkg: cannot write %s\n", pkg_repos_file);
        free(repos[n]);
        free_strs(repos, n);
        return PKG_ERR;
    }
    free_strs(repos, n + 1);
    printf("Added repo %s\n", url);
    return PKG_OK;
}

static PKG_LC int cmd_repo_remove(const char *url)
{
    char **repos;
    int n, i, found = 0;
    repos = load_repos(&n);
    for (i = 0; i < n; i++) {
        if (strcmp(repos[i], url) == 0) {
            free(repos[i]);
            memmove(&repos[i], &repos[i + 1], (size_t)(n - i - 1) * sizeof(char *));
            n--;
            found = 1;
            break;
        }
    }
    if (!found) {
        fprintf(stderr, "pkg: no such repo: %s\n", url);
        free_strs(repos, n);
        return PKG_ERR;
    }
    if (save_repos(repos, n) != 0) {
        fprintf(stderr, "pkg: cannot write %s\n", pkg_repos_file);
        free_strs(repos, n);
        return PKG_ERR;
    }
    free_strs(repos, n);
    printf("Removed repo %s\n", url);
    return PKG_OK;
}

/* ---- /var/cache/pkg index cache ---- */

static PKG_LC int fetch_repo_index(const char *base, const char *cachepath)
{
    char *tmp = pkg_tmpp, *src = pkg_scratch;
    int bad = 0;
    int out;
    ensure_dir(pkg_cache_dir);
    if (snprintf(tmp, PATH_MAX_LOCAL, "%s.tmp", cachepath) >= (int)PATH_MAX_LOCAL)
        return -1;
    if (join_base(base, "index.txt", src, PATH_MAX_LOCAL) != 0)
        return -1;
    if (is_http_url(base)) {
        if (http_fetch_to_file(src, tmp, NULL, NULL) != 0)
            return -1;
    } else {
        if (stream_copy(src, tmp, NULL, NULL, 0) != 0)
            return -1;
    }
    out = open(cachepath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        remove(tmp);
        return -1;
    }
    {
        char hdr[300];
        int hl = snprintf(hdr, sizeof hdr, "#pkg-repo %s\n", base);

        if (hl <= 0 || hl >= (int)sizeof hdr ||
            write_all_fd(out, hdr, (unsigned)hl) != 0)
            bad = 1;
    }
    if (close(out) != 0)
        bad = 1;
    if (!bad && stream_copy(tmp, cachepath, NULL, NULL, 1) != 0)
        bad = 1;
    remove(tmp);
    if (bad) {
        remove(cachepath);
        return -1;
    }
    /* Fail closed: never keep an index pkg itself cannot parse. */
    {
        int n = 0;
        char err[256] = {0};
        struct pkg_entry *ents = read_index_path(cachepath, &n, err, sizeof(err));
        if (!ents && err[0]) {
            fprintf(stderr, "pkg: %s\n", err);
            remove(cachepath);
            return -1;
        }
        free_entries(ents, n);
    }
    return 0;
}

static PKG_LC int cmd_update(void)
{
    char **repos;
    int n, i, fails = 0;
    static char cachepath[288];
    repos = load_repos(&n);
    if (n == 0) {
        fprintf(stderr, "pkg: no repos in %s\n",
                pkg_repos_file);
        free_strs(repos, n);
        return PKG_ERR;
    }
    for (i = 0; i < n; i++) {
        if (snprintf(cachepath, sizeof(cachepath), "%s/repo%d.txt", pkg_cache_dir, i) >=
            (int)sizeof(cachepath)) {
            fails++;
            continue;
        }
        if (fetch_repo_index(repos[i], cachepath) != 0) {
            fprintf(stderr, "pkg: update failed for %s\n", repos[i]);
            fails++;
        } else {
            printf("Updated %s\n", repos[i]);
        }
    }
    free_strs(repos, n);
    return fails ? PKG_ERR : PKG_OK;
}

/* Merge every cached index (repo0.txt, repo1.txt, ...). *files_out counts
 * cache files seen. Entries carry their origin base. */
static PKG_LC struct pkg_entry *load_cached_all(int *n_out, int *files_out)
{
    char *path = pkg_tmpp;
    struct pkg_entry *ents = NULL;
    int n = 0, cap = 0, files = 0, i;
    for (i = 0;; i++) {
        int f;
        int cn = 0, j;
        char err[256] = {0};
        struct pkg_entry *ce;
        if (snprintf(path, PATH_MAX_LOCAL, "%s/repo%d.txt", pkg_cache_dir, i) >= (int)PATH_MAX_LOCAL)
            break;
        f = open(path, O_RDONLY);
        if (f < 0)
            break;
        close(f);
        files++;
        ce = read_index_path(path, &cn, err, sizeof(err));
        if (!ce && err[0]) {
            fprintf(stderr, "pkg: %s: %s (skipped)\n", path, err);
            continue;
        }
        if (n + cn > cap) {
            int ncap = cap ? cap : 8;
            struct pkg_entry *ne;
            while (ncap < n + cn)
                ncap *= 2;
            ne = (struct pkg_entry *)realloc(ents, (size_t)ncap * sizeof(struct pkg_entry));
            if (!ne) {
                free_entries(ce, cn);
                break;
            }
            ents = ne;
            cap = ncap;
        }
        for (j = 0; j < cn; j++)
            ents[n++] = ce[j];
        free(ce);
    }
    *n_out = n;
    *files_out = files;
    return ents;
}

#if defined(PKG_COGS_OFFLOAD) && defined(__mos__) && defined(PKG_USE_LC)
/* One card round trip through the shared opener and one-shot helper: the
 * A2-1397 cogs_open_default() proves the capability (KSTAT op 3, else the
 * read-only slot scan) and takes the lease, A2-1403 cogs_aq_hash_once()
 * submits, polls to $B0 and closes the session on every path. Returns 0
 * with the card digest, -1 for the software fallback. */
static void pkg_cogs_yield(void)
{
    struct maux_tickinfo tick;

    if (maux_tick(&tick) == 0)
        (void)maux_poll(0, tick.ticks + 6);
}

static PKG_LC int pkg_cogs_sha256(const unsigned char *data, unsigned len,
                                  unsigned char md[32])
{
    static struct cogs_aq aq;
    static struct cogs_port port;

    if (!pkg_cogs_fits((long)len))
        return -1;
    if (cogs_open_default(&aq, &port, 0) != 0)
        return -1;
    return cogs_aq_hash_once(&aq, data, len, md, 10000, pkg_cogs_yield);
}
#endif /* PKG_COGS_OFFLOAD */

/* ---- /var/db/pkg/installed.txt (name|version|sha256 lines) ---- */

static PKG_LC char **track_read(int *n_out)
{
    return read_lines(pkg_db_file, n_out);
}

static PKG_LC int track_write(char **arr, int n)
{
    return write_lines(pkg_db_file, arr, n);
}

/* Best-effort tracking: a db write failure warns but never fails the
 * install/remove that already succeeded on disk. track_apply rewrites
 * installed.txt dropping any line for name, then appending newline when
 * non-NULL (upsert); track_remove passes NULL. */
static PKG_LC void track_apply(const char *name, const char *newline)
{
    char **lines;
    int n, i, j = 0;
    size_t nl = strlen(name);
    lines = track_read(&n);
    for (i = 0; i < n; i++) {
        if (strncmp(lines[i], name, nl) == 0 && lines[i][nl] == '|') {
            free(lines[i]);
            continue;
        }
        lines[j++] = lines[i];
    }
    if (newline) {
        char **na = (char **)realloc(lines, (size_t)(n + 1) * sizeof(char *));
        if (!na) {
            free_strs(lines, j);
            return;
        }
        lines = na;
        lines[j] = xstrdup(newline);
        if (lines[j])
            j++;
    }
    if (track_write(lines, j) != 0)
        fprintf(stderr, "pkg: warning: cannot update %s\n", pkg_db_file);
    free_strs(lines, j);
}

static PKG_LC void track_upsert(const char *name, const char *version, const char *sha)
{
    char *newline = pkg_scratch;
    if (strlen(name) > 200 || strlen(version) > 200 || strlen(sha) > 200) {
        fprintf(stderr, "pkg: warning: %s not recorded (too long)\n", name);
        return;
    }
    snprintf(newline, PATH_MAX_LOCAL, "%s|%s|%s", name, version, sha);
    track_apply(name, newline);
}

static void track_remove(const char *name) /* RAM: balances LC budget */
{
    track_apply(name, NULL);
}

/* Index source shared by the -d (legacy) and cache (default) modes.
 * Returns entries (NULL with *n_out >= 0 means a valid empty index) or
 * NULL with *n_out = -1 after printing the error. */
static int pkg_cached_mode;
static const char *pkg_legacy_repo;

static struct pkg_entry *load_pkg_index(int *n_out)
{
    if (!pkg_cached_mode) {
        char err[256] = {0};
        struct pkg_entry *e = read_index(pkg_legacy_repo, n_out, err, sizeof(err));
        if (!e && (*n_out != 0 || err[0])) {
            fprintf(stderr, "pkg: %s\n", err[0] ? err : "cannot read index");
            *n_out = -1;
        }
        return e;
    }
    {
        int files;
        struct pkg_entry *e = load_cached_all(n_out, &files);
        if (files == 0) {
            fprintf(stderr, "pkg: no cached index; run pkg update\n");
            *n_out = -1;
        }
        return e;
    }
}

/* name == NULL: list; otherwise info for name. */
static int cmd_show_any(const char *name)
{
    struct pkg_entry *ents;
    int n, i;
    const struct pkg_entry *e;
    ents = load_pkg_index(&n);
    if (n < 0)
        return PKG_ERR;
    if (!name) {
        for (i = 0; i < n; i++)
            printf("%-10s %-7s %6ld B  %s\n", ents[i].name, ents[i].version, ents[i].size, ents[i].summary);
        free_entries(ents, n);
        return PKG_OK;
    }
    if (!is_safe_name(name)) {
        fprintf(stderr, "pkg: bad package name\n");
        free_entries(ents, n);
        return PKG_ERR;
    }
    e = find_entry(ents, n, name);
    if (!e) {
        fprintf(stderr, "pkg: no such package: %s\n", name);
        free_entries(ents, n);
        return PKG_ERR;
    }
    printf("name: %s\nversion: %s\nsize: %ld\nsha256: %s\nrelpath: %s\nsummary: %s\n",
        e->name, e->version, e->size, e->sha, e->relpath, e->summary);
    free_entries(ents, n);
    return PKG_OK;
}

static int cmd_list(const char *repo)
{
    pkg_cached_mode = 0;
    pkg_legacy_repo = repo;
    return cmd_show_any(NULL);
}

static int cmd_info(const char *repo, const char *name)
{
    pkg_cached_mode = 0;
    pkg_legacy_repo = repo;
    return cmd_show_any(name);
}

/* Install one already-located entry from src (a local path, or an http://
 * URL when src_is_url). Streams to <bindir>/pkg.tmp hashing as it goes,
 * verifies size + SHA-256 fail-closed, stamps BIN/$0800 on target, then
 * renames over <bindir>/<lowercase name>. A failed verify leaves any
 * previously installed binary untouched.
 *
 * A2-3774: the payload is hashed during that single streaming read pass
 * through the Slot-1 WPU streaming SHA-256 SDK (wpu_s1_sha256_*) when the
 * card/lease is available; when it is absent, WOZIX_NO_OFFLOAD=1/0, or
 * contended, the same pass feeds the self-contained 65C02 SHA-256, and a
 * hardware fault restarts the copy in SW. No second filesystem pass.
 *
 * A2-1406: the card HASH ($30) offer is wired behind PKG_COGS_OFFLOAD
 * (cogs_open_default + cogs_aq_hash_once, both in .lc.text) but the link
 * is over budget: pkg's image already packs flat text/data + the LC copy,
 * so the 5,650-byte engine needs 15,542 of the 12,032-byte LC and pushes
 * the file end from $BAF6 to $D108 ($BE00 ceiling). pkg keeps the
 * streaming 65C02 digest; pkg_cogs_fits() pins the offer's cap for the
 * day the image budget allows the engine (see the A2-1406 report).
 * A manifest without a sha256 field installs after the size check alone
 * (legacy compatibility); a malformed digest is still rejected at parse. */
static int install_entry(const struct pkg_entry *e, const char *src, int src_is_url,
                         const char *bindir)
{
    char tmp[PATH_MAX_LOCAL], dst[PATH_MAX_LOCAL], lname[64];
    PkgHash h;
    unsigned char raw[32];
    char hex[65];
    long total = 0;
    int i, attempt, done = 0, was_slot1 = 0;
    static const char hexd[] = "0123456789abcdef";

    if (!is_prodos_name(e->name)) {
        fprintf(stderr, "pkg: not ProDOS-legal: %s\n", e->name);
        return PKG_ERR;
    }
    lower_name(e->name, lname, sizeof(lname));
    if (snprintf(tmp, PATH_MAX_LOCAL, "%s/%s", bindir, TEMP_NAME) >= (int)PATH_MAX_LOCAL ||
        snprintf(dst, sizeof(dst), "%s/%s", bindir, lname) >= (int)sizeof(dst)) {
        fprintf(stderr, "pkg: path too long\n");
        return PKG_ERR;
    }
    /* A stale temp file (interrupted install) must not block creation:
     * ProDOS MLI CREATE fails if the file already exists. */
    (void)remove(tmp);
    /* A2-3774: one read pass hashes the payload. Attempt 0 tries the
     * Slot-1 WPU streaming engine via the SDK probe/lease; any hardware
     * failure (update or finish) restarts the copy lazily in SW (attempt 1),
     * so the SW fallback never needs a second pass on the happy path. */
    for (attempt = 0; attempt < 2 && !done; attempt++) {
        int rc;

        pkg_hash_begin(&h, attempt == 0);
        if (src_is_url)
            rc = http_fetch_to_file(src, tmp, &h, &total);
        else
            rc = stream_copy(src, tmp, &h, &total, 0);
        if (rc == -2) {
            pkg_hash_abort(&h);
            remove(tmp);
            continue;
        }
        if (rc != 0) {
            pkg_hash_abort(&h);
            if (src_is_url)
                fprintf(stderr, "pkg: cannot fetch %s\n", src);
            else
                fprintf(stderr, "pkg: cannot open %s\n", src);
            return PKG_ERR;
        }
        was_slot1 = h.s1_on;
        if (pkg_hash_final(&h, raw) != 0) {
            pkg_hash_abort(&h);
            remove(tmp);
            continue;
        }
        done = 1;
    }
    if (!done) {
        remove(tmp);
        fprintf(stderr, "pkg: cannot hash %s\n", e->name);
        return PKG_ERR;
    }
    if (total != e->size) {
        fprintf(stderr, "pkg: size mismatch (got %ld, want %ld)\n", total, e->size);
        remove(tmp);
        return PKG_ERR;
    }
    pkg_hash_trace(e->name, was_slot1);
#if defined(PKG_COGS_OFFLOAD) && defined(__mos__) && defined(PKG_USE_LC)
    /* A2-1406 CoGS offer remains compile-time gated; A2-3774 skips its
     * second-pass offer when Slot-1 completed the streaming digest. */
    if (!was_slot1 && pkg_cogs_fits(total)) {
        static unsigned char cbuf[PKG_COGS_HASH_MAX];
        int cf = open(tmp, O_RDONLY);

        if (cf >= 0) {
            int got = (int)read(cf, cbuf, sizeof cbuf);

            close(cf);
            if (got == (int)total)
                (void)pkg_cogs_sha256(cbuf, (unsigned)got, raw);
        }
    }
#endif
    for (i = 0; i < 32; i++) {
        hex[2 * i] = hexd[(raw[i] >> 4) & 0xF];
        hex[2 * i + 1] = hexd[raw[i] & 0xF];
    }
    hex[64] = '\0';
    if (e->sha[0] != '\0' && strcmp(hex, e->sha) != 0) {
        fprintf(stderr, "pkg: checksum mismatch for %s\n", e->name);
        remove(tmp);
        return PKG_ERR;
    }
#if defined(__mos__) || defined(__CC65__)
    /* fopen creates ProDOS TXT ($04); SYS_SPAWN needs BIN ($06/$0800). */
    if (stamp_bin(tmp) != 0) {
        fprintf(stderr, "pkg: cannot stamp %s as BIN\n", tmp);
        remove(tmp);
        return PKG_ERR;
    }
#endif
    /* ProDOS MLI_RENAME fails if dst exists: clear it only after tmp has
     * passed size + SHA-256 verification (and BIN/$0800 stamping above),
     * so a failed install never disturbs the installed binary. */
    (void)remove(dst);
    if (rename(tmp, dst) != 0) {
        fprintf(stderr, "pkg: cannot install to %s\n", dst);
        remove(tmp);
        return PKG_ERR;
    }
#if defined(__mos__) || defined(__CC65__)
    pkg_chmod0755(dst); /* Minix-native lowercase + executable */
#else
    (void)chmod(dst, 0755);
#endif
    printf("Installed %s %s\n", lname, e->version);
    return PKG_OK;
}

/* Install e from base (its origin repo, or the legacy -d repo). */
static int install_found(const struct pkg_entry *e, const char *base, const char *bindir)
{
    char *src = pkg_scratch; /* dead once install_entry returns */
    int r;
    if (!base || join_base(base, e->relpath, src, PATH_MAX_LOCAL) != 0) {
        fprintf(stderr, "pkg: %s: no origin; run pkg update\n", e->name);
        return PKG_ERR;
    }
    r = install_entry(e, src, is_http_url(base), bindir);
    if (r == PKG_OK)
        track_upsert(e->name, e->version, e->sha);
    return r;
}

static int cmd_install_any(const char *bindir, const char *name)
{
    struct pkg_entry *ents;
    int n, r;
    const struct pkg_entry *e;

    if (!is_safe_name(name)) {
        fprintf(stderr, "pkg: bad package name\n");
        return PKG_ERR;
    }
    ents = load_pkg_index(&n);
    if (n < 0)
        return PKG_ERR;
    e = find_entry(ents, n, name);
    if (!e) {
        fprintf(stderr, "pkg: no such package: %s\n", name);
        free_entries(ents, n);
        return PKG_ERR;
    }
    r = install_found(e, e->origin ? e->origin : pkg_legacy_repo, bindir);
    free_entries(ents, n);
    return r;
}

/* Legacy single-repo install (repo is a local directory). */
static int cmd_install(const char *repo, const char *bindir, const char *name)
{
    pkg_cached_mode = 0;
    pkg_legacy_repo = repo;
    return cmd_install_any(bindir, name);
}

/* Install from the merged `pkg update` cache, fetching from the entry's
 * origin repo (http URL or local dir). */
static int cmd_install_cached(const char *bindir, const char *name)
{
    pkg_cached_mode = 1;
    return cmd_install_any(bindir, name);
}

/* Upgrade every tracked package whose cached index entry differs (version
 * or SHA-256) from what /var/db/pkg/installed.txt records. */
static PKG_LC int cmd_upgrade(const char *bindir)
{
    struct pkg_entry *ents;
    char **lines;
    int n, ni, i, r = PKG_OK;
    pkg_cached_mode = 1;
    ents = load_pkg_index(&n);
    if (n < 0)
        return PKG_ERR;
    lines = read_lines(pkg_db_file, &ni);
    if (ni == 0)
        printf("pkg: nothing installed\n");
    for (i = 0; i < ni; i++) {
        char *line = lines[i], *p1, *p2;
        const struct pkg_entry *e;
        p1 = strchr(line, '|');
        if (!p1)
            continue;
        p2 = strchr(p1 + 1, '|');
        if (!p2 || strlen(p2 + 1) != 64)
            continue;
        *p1 = '\0';
        *p2 = '\0';
        e = find_entry(ents, n, line);
        if (!e) {
            printf("pkg: %s: skipped\n", line);
            continue;
        }
        if ((e->sha[0] == '\0' || strcmp(e->sha, p2 + 1) == 0) &&
            strcmp(e->version, p1 + 1) == 0) {
            printf("%s %s already current\n", line, p1 + 1);
            continue;
        }
        if (install_found(e, e->origin, bindir) != PKG_OK)
            r = PKG_ERR;
    }
    free_strs(lines, ni);
    free_entries(ents, n);
    return r;
}

static int cmd_remove(const char *bindir, const char *name)
{
    char dst[PATH_MAX_LOCAL], lname[64];
    if (!is_safe_name(name)) {
        fprintf(stderr, "pkg: bad package name\n");
        return PKG_ERR;
    }
    lower_name(name, lname, sizeof(lname));
    if (snprintf(dst, sizeof(dst), "%s/%s", bindir, lname) >= (int)sizeof(dst)) {
        fprintf(stderr, "pkg: path too long\n");
        return PKG_ERR;
    }
    if (remove(dst) != 0) {
        /* Fall back to the name as typed (pre-lowercase installs). */
        if (snprintf(dst, sizeof(dst), "%s/%s", bindir, name) >= (int)sizeof(dst) ||
            remove(dst) != 0) {
            fprintf(stderr, "pkg: not installed: %s\n", name);
            return PKG_ERR;
        }
    }
    track_remove(name);
    return PKG_OK;
}

static int usage(void)
{
    fprintf(stderr,
        "usage: pkg [-d repo] {list|info|install|remove|upgrade|update|repo}\n");
    return PKG_USAGE;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    const char *repo = REPO_DIR_DEFAULT;
    const char *cmd, *a1 = NULL, *a2 = NULL;
    int have_d = 0, i = 1;
    if (i < argc && strcmp(argv[i], "-d") == 0) {
        if (i + 1 >= argc)
            return usage();
        repo = argv[i + 1];
        have_d = 1;
        i += 2;
    }
    if (i >= argc)
        return usage();
    cmd = argv[i++];
    if (i < argc)
        a1 = argv[i++];
    if (i < argc)
        a2 = argv[i++];
    if (i < argc)
        return usage();
    pkg_cached_mode = !have_d;
    pkg_legacy_repo = repo;
    switch (cmd[0]) {
    case 'l':
        if (a1 || strcmp(cmd, "list") != 0)
            return usage();
        return cmd_show_any(NULL);
    case 'i':
        if (!a1 || a2)
            return usage();
        if (strcmp(cmd, "info") == 0)
            return cmd_show_any(a1);
        if (strcmp(cmd, "install") == 0)
            return cmd_install_any(BIN_DIR, a1);
        return usage();
    case 'r':
        if (strcmp(cmd, "remove") == 0) {
            if (!a1 || a2)
                return usage();
            return cmd_remove(BIN_DIR, a1);
        }
        if (strcmp(cmd, "repo") == 0) {
            if (!a1)
                return usage();
            if (a1[0] == 'l' && strcmp(a1, "list") == 0) {
                if (a2)
                    return usage();
                return cmd_repo_list();
            }
            if (!a2)
                return usage();
            if (a1[0] == 'a' && strcmp(a1, "add") == 0)
                return cmd_repo_add(a2);
            if (a1[0] == 'r' && strcmp(a1, "remove") == 0)
                return cmd_repo_remove(a2);
        }
        return usage();
    case 'u':
        if (a1)
            return usage();
        if (strcmp(cmd, "upgrade") == 0)
            return cmd_upgrade(BIN_DIR);
        if (strcmp(cmd, "update") == 0)
            return cmd_update();
        return usage();
    }
    return usage();
}
