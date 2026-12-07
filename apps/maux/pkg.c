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
 * Pure ISO C: no maux-specific headers, so the same file compiles for the
 * 6502 target and for the host unit test (which #includes it with main
 * renamed). main() only returns (never exit()s) so the host test can drive
 * it repeatedly in-process.
 *
 * Exit codes: 0 ok, 1 operational error (missing package, I/O, checksum
 * mismatch, corrupt index), 2 usage error.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__mos__) || defined(__CC65__)
#include <maux.h> /* maux_syscall prototype (correct __fastcall__) */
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
#endif

#define REPO_DIR_DEFAULT "/usr/pkg"
#define BIN_DIR "/bin"
#define TEMP_NAME "pkg.tmp"
#define MAX_LINE 2048
#define COPY_CHUNK 4096
#define PATH_MAX_LOCAL 512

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

/* ---- index handling ---- */

struct pkg_entry {
    char *name;
    char *version;
    long size;
    char sha[65];
    char *relpath;
    char *summary;
};

static int is_safe_name(const char *n)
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
    }
    free(ents);
}

/* Split one index line into exactly 6 '|' fields (in place). */
static int split_fields(char *line, char *f[6])
{
    int i;
    for (i = 0; i < 6; i++) {
        f[i] = line;
        if (i == 5)
            break;
        line = strchr(line, '|');
        if (!line)
            return -1;
        *line++ = '\0';
    }
    if (strchr(f[5], '|') != NULL)
        return -1;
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

static struct pkg_entry *read_index(const char *repo, int *count_out, char *errbuf, size_t errlen)
{
    static char line[MAX_LINE];
    char path[PATH_MAX_LOCAL];
    FILE *fp;
    struct pkg_entry *ents = NULL;
    int n = 0, cap = 0;
    if (snprintf(path, sizeof(path), "%s/index.txt", repo) >= (int)sizeof(path)) {
        snprintf(errbuf, errlen, "repo path too long");
        return NULL;
    }
    fp = fopen(path, "r");
    if (!fp) {
        /* errbuf is 256 B at every call site while path can be 511 B:
         * cap the path so -Wformat-truncation stays silent. */
        snprintf(errbuf, errlen, "cannot open index %.200s", path);
        return NULL;
    }
    while (fgets(line, sizeof(line), fp)) {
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
        if (split_fields(line, f) != 0) {
            snprintf(errbuf, errlen, "malformed index line (want 6 fields)");
            goto fail;
        }
        if (!is_safe_name(f[0]) || !is_safe_relpath(f[4])) {
            snprintf(errbuf, errlen, "unsafe name or path in index");
            goto fail;
        }
        if (n == cap) {
            int ncap = cap ? cap * 2 : 8;
            struct pkg_entry *nn = (struct pkg_entry *)realloc(ents, (size_t)ncap * sizeof(*nn));
            if (!nn) {
                snprintf(errbuf, errlen, "out of memory");
                goto fail;
            }
            ents = nn;
            cap = ncap;
        }
        e = &ents[n];
        e->name = xstrdup(f[0]);
        e->version = xstrdup(f[1]);
        e->size = parse_size(f[2], &ok);
        if (!ok || strlen(f[3]) != 64) {
            free(e->name);
            free(e->version);
            snprintf(errbuf, errlen, "bad size or sha256 in index");
            goto fail;
        }
        memcpy(e->sha, f[3], 64);
        e->sha[64] = '\0';
        e->relpath = xstrdup(f[4]);
        e->summary = xstrdup(f[5]);
        if (!e->name || !e->version || !e->relpath || !e->summary) {
            free(e->name);
            free(e->version);
            free(e->relpath);
            free(e->summary);
            snprintf(errbuf, errlen, "out of memory");
            goto fail;
        }
        n++;
    }
    fclose(fp);
    *count_out = n;
    return ents;
fail:
    if (fp)
        fclose(fp);
    free_entries(ents, n);
    return NULL;
}

static const struct pkg_entry *find_entry(const struct pkg_entry *ents, int n, const char *name)
{
    int i;
    for (i = 0; i < n; i++)
        if (strcmp(ents[i].name, name) == 0)
            return &ents[i];
    return NULL;
}

static int cmd_list(const char *repo)
{
    struct pkg_entry *ents;
    int n, i;
    char err[256] = {0};
    ents = read_index(repo, &n, err, sizeof(err));
    if (!ents && n == 0 && err[0] == '\0') {
        /* Empty index: valid, nothing to list. read_index returns NULL
         * with no error when the file has no entries. */
    }
    if (!ents && (n != 0 || err[0] != '\0')) {
        fprintf(stderr, "pkg: %s\n", err[0] ? err : "cannot read index");
        return PKG_ERR;
    }
    for (i = 0; i < n; i++)
        printf("%-10s %-7s %6ld B  %s\n", ents[i].name, ents[i].version, ents[i].size, ents[i].summary);
    free_entries(ents, n);
    return PKG_OK;
}

static int cmd_info(const char *repo, const char *name)
{
    struct pkg_entry *ents;
    int n;
    const struct pkg_entry *e;
    char err[256] = {0};
    (void)err;
    if (!is_safe_name(name)) {
        fprintf(stderr, "pkg: bad package name\n");
        return PKG_ERR;
    }
    ents = read_index(repo, &n, err, sizeof(err));
    if (!ents && (n != 0 || err[0] != '\0')) {
        fprintf(stderr, "pkg: %s\n", err[0] ? err : "cannot read index");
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

static int cmd_install(const char *repo, const char *bindir, const char *name)
{
    static unsigned char chunk[COPY_CHUNK];
    char src[PATH_MAX_LOCAL], tmp[PATH_MAX_LOCAL], dst[PATH_MAX_LOCAL];
    struct pkg_entry *ents;
    int n, r = PKG_ERR;
    const struct pkg_entry *e;
    FILE *in = NULL, *out = NULL;
    PkgSha256 sh;
    char hex[65];
    long total = 0;
    static const char hexd[] = "0123456789abcdef";
    char err[256] = {0};
    int i;

    if (!is_safe_name(name)) {
        fprintf(stderr, "pkg: bad package name\n");
        return PKG_ERR;
    }
    ents = read_index(repo, &n, err, sizeof(err));
    if (!ents && (n != 0 || err[0] != '\0')) {
        fprintf(stderr, "pkg: %s\n", err[0] ? err : "cannot read index");
        return PKG_ERR;
    }
    e = find_entry(ents, n, name);
    if (!e) {
        fprintf(stderr, "pkg: no such package: %s\n", name);
        free_entries(ents, n);
        return PKG_ERR;
    }
    if (!is_prodos_name(e->name)) {
        fprintf(stderr, "pkg: package name not ProDOS-legal: %s\n", e->name);
        free_entries(ents, n);
        return PKG_ERR;
    }
    if (snprintf(src, sizeof(src), "%s/%s", repo, e->relpath) >= (int)sizeof(src) ||
        snprintf(tmp, sizeof(tmp), "%s/%s", bindir, TEMP_NAME) >= (int)sizeof(tmp) ||
        snprintf(dst, sizeof(dst), "%s/%s", bindir, e->name) >= (int)sizeof(dst)) {
        fprintf(stderr, "pkg: path too long\n");
        free_entries(ents, n);
        return PKG_ERR;
    }
    /* A stale temp file (interrupted install) must not block creation:
     * ProDOS MLI CREATE fails if the file already exists. */
    (void)remove(tmp);
    in = fopen(src, "rb");
    if (!in) {
        fprintf(stderr, "pkg: cannot open %s\n", src);
        goto done;
    }
    out = fopen(tmp, "wb");
    if (!out) {
        fprintf(stderr, "pkg: cannot write %s\n", tmp);
        goto done;
    }
    sha_init(&sh);
    for (;;) {
        size_t got = fread(chunk, 1, sizeof(chunk), in);
        if (got > 0) {
            sha_update(&sh, chunk, got);
            if (fwrite(chunk, 1, got, out) != got) {
                fprintf(stderr, "pkg: write failed\n");
                goto done;
            }
            total += (long)got;
        }
        if (got < sizeof(chunk)) {
            if (ferror(in)) {
                fprintf(stderr, "pkg: read failed\n");
                goto done;
            }
            break;
        }
    }
    if (total != e->size) {
        fprintf(stderr, "pkg: size mismatch (got %ld, want %ld)\n", total, e->size);
        goto done;
    }
    {
        unsigned char raw[32];
        sha_final(&sh, raw);
        for (i = 0; i < 32; i++) {
            hex[2 * i] = hexd[(raw[i] >> 4) & 0xF];
            hex[2 * i + 1] = hexd[raw[i] & 0xF];
        }
        hex[64] = '\0';
    }
    if (strcmp(hex, e->sha) != 0) {
        fprintf(stderr, "pkg: checksum mismatch for %s\n", name);
        goto done;
    }
    fclose(in);
    in = NULL;
    fclose(out);
    out = NULL;
#if defined(__mos__) || defined(__CC65__)
    /* fopen creates ProDOS TXT ($04); SYS_SPAWN needs BIN ($06/$0800). */
    if (stamp_bin(tmp) != 0) {
        fprintf(stderr, "pkg: cannot stamp %s as BIN\n", tmp);
        remove(tmp);
        goto done;
    }
#endif
    /* ProDOS MLI_RENAME fails if dst exists: clear it only after tmp has
     * passed size + SHA-256 verification (and BIN/$0800 stamping above),
     * so a failed install never disturbs the installed binary. */
    (void)remove(dst);
    if (rename(tmp, dst) != 0) {
        fprintf(stderr, "pkg: cannot install to %s\n", dst);
        goto done;
    }
    printf("Installed %s %s\n", e->name, e->version);
    r = PKG_OK;
done:
    if (in)
        fclose(in);
    if (out) {
        fclose(out);
        remove(tmp);
    }
    free_entries(ents, n);
    return r;
}

static int cmd_remove(const char *bindir, const char *name)
{
    char dst[PATH_MAX_LOCAL];
    if (!is_safe_name(name)) {
        fprintf(stderr, "pkg: bad package name\n");
        return PKG_ERR;
    }
    if (snprintf(dst, sizeof(dst), "%s/%s", bindir, name) >= (int)sizeof(dst)) {
        fprintf(stderr, "pkg: path too long\n");
        return PKG_ERR;
    }
    if (remove(dst) != 0) {
        fprintf(stderr, "pkg: not installed: %s\n", name);
        return PKG_ERR;
    }
    return PKG_OK;
}

static int usage(void)
{
    fprintf(stderr, "usage: pkg [-d repo] {list|info|install|remove} [name]\n");
    return PKG_USAGE;
}

int main(int argc, char **argv)
{
    const char *repo = REPO_DIR_DEFAULT;
    const char *cmd, *arg = NULL;
    int i = 1;
    if (i < argc && strcmp(argv[i], "-d") == 0) {
        if (i + 1 >= argc)
            return usage();
        repo = argv[i + 1];
        i += 2;
    }
    if (i >= argc)
        return usage();
    cmd = argv[i++];
    if (i < argc)
        arg = argv[i++];
    if (i < argc)
        return usage();
    if (strcmp(cmd, "list") == 0) {
        if (arg)
            return usage();
        return cmd_list(repo);
    } else if (strcmp(cmd, "info") == 0) {
        if (!arg)
            return usage();
        return cmd_info(repo, arg);
    } else if (strcmp(cmd, "install") == 0) {
        if (!arg)
            return usage();
        return cmd_install(repo, BIN_DIR, arg);
    } else if (strcmp(cmd, "remove") == 0) {
        if (!arg)
            return usage();
        return cmd_remove(BIN_DIR, arg);
    }
    return usage();
}
