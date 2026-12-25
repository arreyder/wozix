/* A2-3523 regression harness (HOST): the real SDK fs.c +
 * osmaperrno.c, linked against a fake kernel VFS behind
 * maux_syscall/maux_mkpath/stat. Verifies unlink/rmdir issue
 * SYS_XUNLINK with the right mode, that type refusals map to
 * EISDIR/ENOTDIR and leave the operand alive, that a non-empty
 * directory maps to ENOTEMPTY, and that a stock kernel without
 * SYS_XUNLINK (errno $E2) falls back to stat+DESTROY answers.
 * fs.c always passes the global maux_path; on a 64-bit host its
 * 2-byte parm pointer is truncated, so the fake reads maux_path
 * itself -- the same length-prefixed bytes the kernel receives. */
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

int printf(const char *, ...);
void *memcpy(void *, const void *, unsigned long);
void *memset(void *, int, unsigned long);
unsigned long strlen(const char *);
int strcmp(const char *, const char *);

int _errno;
unsigned char __oserror;
unsigned char maux_path[65];

static const char *FN[6] = {"/FILE", "/DIR", "/EMPTYDIR", "/MISSING",
                            "/FILE2", "/EMPTY2"};
static int FT[6] = {1, 2, 2, 0, 1, 2};     /* 1 file, 2 dir, 0 absent */
static int FNE[6] = {0, 1, 0, 0, 0, 0};
static int alive[6] = {1, 1, 1, 0, 1, 1};
static int last_call = -1, last_mode = -1;
static int kernel_has_xunlink = 1;
static int destroy_calls = 0;

static int fidx(void) {
    int i;
    for (i = 0; i < 6; i++) if (!strcmp((char *)maux_path + 1, FN[i])) return i;
    return -1;
}

unsigned char maux_mkpath(unsigned char *dst, const char *name) {
    unsigned long n = strlen(name);
    if (n > 64) return 0x44;
    dst[0] = (unsigned char)n;
    memcpy(dst + 1, name, n);
    dst[n + 1] = 0;
    return 0;
}

int stat(const char *name, struct stat *st) {
    int i;
    (void)name;
    for (i = 0; i < 6; i++) if (!strcmp((char *)maux_path + 1, FN[i]) && alive[i]) {
        memset(st, 0, sizeof *st);
        st->st_mode = (FT[i] == 2) ? (S_IFDIR | 0755) : (S_IFREG | 0644);
        return 0;
    }
    __oserror = 0x46;
    errno = ENOENT;
    return -1;
}

unsigned char maux_syscall(unsigned char call, void *parm) {
    unsigned char *pb = (unsigned char *)parm;
    int i = fidx();
    last_call = call;
    if (call == 37) {                     /* SYS_XUNLINK */
        if (!kernel_has_xunlink) return 0xE2;
        last_mode = pb[0];
        if (i < 0 || !alive[i]) return 0x46;
        if (pb[0] == 1 && FT[i] == 2) return 0xED;   /* ERR_ISDIR */
        if (pb[0] == 2 && FT[i] != 2) return 0xEC;   /* ERR_NOTDIR */
        if (FT[i] == 2 && FNE[i]) return 0x4E;       /* ProDOS non-empty */
        alive[i] = 0;
        return 0;
    }
    if (call == 0xC4) {                   /* MLI GET_FILE_INFO probe */
        if (pb[0] != 10) return 0x04;  /* stock MLI: BAD PARAMETER COUNT */
        if (i < 0 || !alive[i]) return 0x46;
        /* Write the FULL parmlist the real kernels write (18 bytes
         * for count 10, 20 for stat()'s count 12): an undersized
         * caller buffer (the A2-3551 SDK-01 bug, gfi[14]) must
         * overflow here, not pass silently. */
        memset(pb, 0, 20);
        pb[0] = 10;
        pb[1] = (unsigned char)(unsigned)maux_path;
        pb[2] = (unsigned)maux_path >> 8;
        pb[4] = (FT[i] == 2) ? 0x0F : 0x04;   /* file_type */
        pb[7] = (FT[i] == 2) ? 0x0D : 0x01;   /* storage_type */
        pb[17] = 0xFF;                        /* extended-reply marker */
        return 0;
    }
    if (call == 0xC1) {                   /* legacy MLI DESTROY */
        destroy_calls++;
        if (i < 0 || !alive[i]) return 0x46;
        if (FT[i] == 2 && FNE[i]) return 0x4E;
        alive[i] = 0;
        return 0;
    }
    return 0xE2;
}

static int fails;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } \
    else printf("ok: %s\n", msg); } while (0)

int main(void) {
    errno = 0;
    CHECK(rmdir("/FILE") == -1 && errno == ENOTDIR, "rmdir(file) ENOTDIR");
    CHECK(alive[0], "rmdir(file) leaves file alive");
    CHECK(last_call == 37 && last_mode == 2, "rmdir used SYS_XUNLINK/DIR");
    CHECK(unlink("/DIR") == -1 && errno == EISDIR, "unlink(dir) EISDIR");
    CHECK(alive[1], "unlink(dir) leaves dir alive");
    CHECK(last_call == 37 && last_mode == 1, "unlink used SYS_XUNLINK/FILE");
    CHECK(rmdir("/DIR") == -1 && errno == ENOTEMPTY, "rmdir(nonempty) ENOTEMPTY");
    CHECK(alive[1], "rmdir(nonempty) leaves dir alive");
    CHECK(unlink("/FILE") == 0 && !alive[0], "unlink(file) removes");
    CHECK(rmdir("/EMPTYDIR") == 0 && !alive[2], "rmdir(empty dir) removes");
    CHECK(unlink("/MISSING") == -1, "unlink(missing) fails");
    kernel_has_xunlink = 0;
    CHECK(rmdir("/DIR") == -1 && errno == ENOTEMPTY, "stock fallback rmdir(nonempty) ENOTEMPTY");
    CHECK(alive[1], "stock fallback leaves dir alive");
    /* SDK-01 (judge A2-3548): the NOSYS fallback must keep the stat
     * type guard -- rmdir(file) must refuse, never DESTROY. */
    {
        int before = destroy_calls;
        CHECK(rmdir("/FILE2") == -1 && errno == ENOTDIR, "stock fallback rmdir(file) ENOTDIR");
        CHECK(alive[4], "stock fallback rmdir(file) leaves file alive");
        CHECK(destroy_calls == before, "stock fallback rmdir(file) issued no DESTROY");
        CHECK(unlink("/DIR") == -1 && errno == EISDIR, "stock fallback unlink(dir) EISDIR");
        CHECK(alive[1], "stock fallback unlink(dir) leaves dir alive");
        CHECK(destroy_calls == before, "stock fallback unlink(dir) issued no DESTROY");
        CHECK(rmdir("/MISSING") == -1 && errno != 0, "stock fallback rmdir(missing) fails");
        CHECK(destroy_calls == before, "stock fallback rmdir(missing) issued no DESTROY");
    }
    CHECK(rmdir("/EMPTY2") == 0 && !alive[5], "stock fallback rmdir(empty dir) removes");
    CHECK(unlink("/FILE2") == 0 && !alive[4], "stock fallback unlink(file) removes");
    printf(fails ? "RESULT FAIL %d\n" : "RESULT PASS\n", fails);
    return fails != 0;
}
