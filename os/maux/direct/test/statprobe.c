/* statprobe -- A2-3860 guest probe for native PD_STAT (0xDE) through the
 * direct kernel's bank-1 broker, Bank-59 Minix VFS and Bank-58 tmpfs.
 *
 *   statprobe [BASE]              as root: make files, run raw + SDK checks,
 *                                 spawn the three credential children, summary
 *   statprobe as UID GID [BASE]   drop credentials and check access()
 *
 * BASE defaults to /tmp.  Lines are "ok NAME"/"FAIL NAME (errno)" and the
 * last line is "statprobe: N checks, 0 failed".  Raw stat replies are also
 * printed as "S TAG ino mode uid gid nlink size blocks mtime dev". */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <maux.h>
#include <tinyfmt.h>

#define PD_STAT        0xDE
#define PD_STAT_PATH   2
#define PD_STAT_REF    3
#define PD_STAT_ACCESS 4
#define DATA "spdata\n"
#define DATALEN 7

static int checks, failed, outfd = 1;
static unsigned char out[32];
static unsigned char pathbuf[66];
static unsigned char parm[6];
static char base[48];
static char p_spf[64], p_spx[64], p_spo[64], p_spu[64], p_missing[64], p_sub[64];

struct rec {
    unsigned ino, mode, uid, gid, nlink, blocks, dev;
    unsigned long size, mtime;
};

static void str(const char *s)
{
    tf_puts(outfd, s);
}

static void num(unsigned long v)
{
    tf_u32(outfd, v);
}

static void report(int good, const char *name)
{
    int e = errno;

    checks++;
    if (good) {
        str("ok ");
        str(name);
    } else {
        failed++;
        str("FAIL ");
        str(name);
        str(" (errno ");
        num((unsigned long)e);
        tf_putc(outfd, ')');
    }
    tf_nl(outfd);
}

static void numstr(char *dst, unsigned v)
{
    char t[6];
    int n = 0, k = 0;

    do
        t[n++] = (char)('0' + v % 10);
    while ((v /= 10) != 0);
    while (n)
        dst[k++] = t[--n];
    dst[k] = 0;
}

static void put16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static unsigned get16(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static unsigned long get32(const unsigned char *p)
{
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) |
           ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

static unsigned mkp(const char *s)
{
    unsigned n = (unsigned)strlen(s);
    if (n > 64)
        n = 64;
    pathbuf[0] = (unsigned char)n;
    memcpy(pathbuf + 1, s, n);
    return (unsigned)pathbuf;
}

static void join(char *dst, const char *a, const char *b)
{
    size_t n = strlen(a);
    memcpy(dst, a, n);
    dst[n++] = '/';
    strcpy(dst + n, b);
}

static unsigned raw_req(unsigned kind, unsigned a, unsigned b)
{
    parm[0] = (unsigned char)kind;
    put16(parm + 1, a);
    put16(parm + 3, b);
    parm[5] = 0;
    return maux_syscall(PD_STAT, parm);
}

static unsigned raw_path(const char *path, unsigned dst)
{
    return raw_req(PD_STAT_PATH, mkp(path), dst);
}

static unsigned raw_fd(unsigned fd, unsigned dst)
{
    return raw_req(PD_STAT_REF, fd, dst);
}

static unsigned raw_access(const char *path, unsigned mask)
{
    return raw_req(PD_STAT_ACCESS, mkp(path), mask);
}

static void decode(const unsigned char *b, struct rec *r)
{
    r->ino = get16(b);
    r->mode = get16(b + 2);
    r->uid = get16(b + 4);
    r->gid = get16(b + 6);
    r->nlink = get16(b + 8);
    r->size = get32(b + 10);
    r->blocks = get16(b + 14);
    r->mtime = get32(b + 16);
    r->dev = get16(b + 20);
}

static void show(const char *tag, const struct rec *r)
{
    str("S ");
    str(tag);
    tf_putc(outfd, ' ');
    num(r->ino);
    tf_putc(outfd, ' ');
    num(r->mode);
    tf_putc(outfd, ' ');
    num(r->uid);
    tf_putc(outfd, ' ');
    num(r->gid);
    tf_putc(outfd, ' ');
    num(r->nlink);
    tf_putc(outfd, ' ');
    num(r->size);
    tf_putc(outfd, ' ');
    num(r->blocks);
    tf_putc(outfd, ' ');
    num(r->mtime);
    tf_putc(outfd, ' ');
    num(r->dev);
    tf_nl(outfd);
}

static int same(const struct rec *a, const struct rec *b)
{
    return a->ino == b->ino && a->mode == b->mode && a->uid == b->uid &&
           a->gid == b->gid && a->nlink == b->nlink && a->size == b->size &&
           a->blocks == b->blocks && a->mtime == b->mtime && a->dev == b->dev;
}

static int make_file(const char *path, unsigned mode, unsigned uid, unsigned gid)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

    if (fd < 0)
        return -1;
    if (write(fd, DATA, DATALEN) != DATALEN) {
        close(fd);
        return -1;
    }
    close(fd);
    if (chmod(path, (mode_t)mode) != 0)
        return -1;
    if (chown(path, (uid_t)uid, (gid_t)gid) != 0)
        return -1;
    return 0;
}

static void child_checks(unsigned uid, unsigned gid)
{
    char logp[32], d[6];
    int e, fd;

    strcpy(logp, "/root/sp");
    numstr(d, uid);
    strcat(logp, d);
    strcat(logp, ".out");
    fd = open(logp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        chmod(logp, 0666);
        outfd = fd;
    }
    if (setgid((gid_t)gid) != 0 || setuid((uid_t)uid) != 0) {
        report(0, "setgid/setuid");
        return;
    }
    if (uid == 1000) {              /* owner of spf/spx/spo */
        report(raw_access(p_spf, 0) == 0, "owner: spf F_OK");
        report(raw_access(p_spf, 4) == 0, "owner: spf R_OK");
        report(raw_access(p_spf, 2) == 0, "owner: spf W_OK");
        report(raw_access(p_spf, 6) == 0, "owner: spf RW_OK");
        report(raw_access(p_spf, 1) == 13, "owner: spf X EACCES");
        report(raw_access(p_spx, 1) == 0, "owner: spx X_OK");
        report(raw_access(p_spx, 4) == 13, "owner: spx R EACCES");
        report(raw_access(p_spo, 4) == 0, "owner: spo R_OK");
        report(raw_access(p_missing, 0) == 2, "owner: missing ENOENT");
        report(raw_access(p_spf, 8) == 22, "owner: bad mask EINVAL");
        e = access(p_spf, R_OK | W_OK);
        report(e == 0, "owner: sdk access RW");
        errno = 0;
        e = access(p_spf, X_OK);
        report(e == -1 && errno == EACCES, "owner: sdk access X EACCES");
    } else if (uid == 1001) {       /* group 100 of spf/spx/spo */
        report(raw_access(p_spf, 4) == 0, "group: spf R_OK");
        report(raw_access(p_spf, 2) == 13, "group: spf W EACCES");
        report(raw_access(p_spf, 1) == 13, "group: spf X EACCES");
        report(raw_access(p_spx, 1) == 0, "group: spx X_OK");
        report(raw_access(p_spx, 4) == 13, "group: spx R EACCES");
        report(raw_access(p_spo, 4) == 13, "group: spo R EACCES");
        report(raw_access(p_missing, 0) == 2, "group: missing ENOENT");
        e = access(p_spf, R_OK);
        report(e == 0, "group: sdk access R");
        errno = 0;
        e = access(p_spf, W_OK);
        report(e == -1 && errno == EACCES, "group: sdk access W EACCES");
    } else {                        /* other 200: spx exec, spo read */
        report(raw_access(p_spf, 4) == 13, "other: spf R EACCES");
        report(raw_access(p_spf, 2) == 13, "other: spf W EACCES");
        report(raw_access(p_spo, 4) == 0, "other: spo R_OK");
        report(raw_access(p_spo, 2) == 13, "other: spo W EACCES");
        report(raw_access(p_spx, 1) == 0, "other: spx X_OK");
        report(raw_access(p_spx, 4) == 13, "other: spx R EACCES");
        report(raw_access(p_missing, 0) == 2, "other: missing ENOENT");
        errno = 0;
        e = access(p_spf, R_OK);
        report(e == -1 && errno == EACCES, "other: sdk access R EACCES");
        e = access(p_spo, R_OK);
        report(e == 0, "other: sdk access spo R");
    }
    str("statprobe as ");
    num(uid);
    str(": ");
    num((unsigned long)checks);
    str(" checks, ");
    num((unsigned long)failed);
    str(" failed");
    tf_nl(outfd);
}

static void root_checks(const char *b)
{
    struct rec r_path, r_fd, r;
    unsigned e, fd, fd2, spf_ino, spf_dev;
    unsigned long spf_mtime;

    if (make_file(p_spf, 0640, 1000, 100) ||
        make_file(p_spx, 0111, 1000, 100) ||
        make_file(p_spo, 0604, 1000, 100) ||
        make_file(p_spu, 0644, 0, 0)) {
        report(0, "setup files");
        return;
    }
    report(1, "setup files");

    e = raw_path(p_spf, (unsigned)out);
    decode(out, &r_path);
    show("spf", &r_path);
    report(e == 0 && r_path.mode == 0100640u && r_path.uid == 1000 &&
           r_path.gid == 100 && r_path.nlink == 1 && r_path.size == DATALEN &&
           r_path.blocks == 1 && r_path.ino != 0, "stat spf path");
    spf_ino = r_path.ino;
    spf_dev = r_path.dev;
    spf_mtime = r_path.mtime;
    report(raw_path(b, (unsigned)out) == 0, "stat base path");
    decode(out, &r);
    show("base", &r);
    report((r.mode & 0170000u) == 0040000u && r.nlink >= 2, "stat base dir mode");
    report(raw_path(p_spx, (unsigned)out) == 0, "stat spx path");
    decode(out, &r);
    report(r.mode == 0100111u && r.size == DATALEN && r.blocks == 1,
           "stat spx mode/size");
    report(raw_path(p_spo, (unsigned)out) == 0, "stat spo path");
    decode(out, &r);
    show("spo", &r);
    report(r.mode == 0100604u, "stat spo mode");
    report(raw_path(p_missing, (unsigned)out) == 2, "stat missing ENOENT");
    e = raw_path(p_sub, (unsigned)out);
    report(e == 2 || e == 20, "stat through file ENOENT/ENOTDIR");
    report(raw_path(p_spf, 0xBFF0u) == 22, "stat bad out EINVAL");
    e = raw_req(9, mkp(p_spf), (unsigned)out);
    report(e == 22, "stat bad kind EINVAL");
    e = raw_path("/", (unsigned)out);
    decode(out, &r);
    show("root", &r);
    report(e == 0 && r.mode == 0040777u && r.nlink == 2 && r.blocks == 1,
           "stat synthetic root dir");
    report(raw_path("/", 0xBFF0u) == 22, "stat synthetic bad out EINVAL");
    e = raw_path("/dev/null", (unsigned)out);
    decode(out, &r);
    show("devnull", &r);
    report(e == 0 && (r.mode & 0170000u) == 0020000u, "stat synthetic chr dev");
    report(raw_access("/", 1) == 0, "root: synthetic dir X_OK");
    report(raw_access("/dev/null", 1) == 13, "root: synthetic chr X EACCES");

    report(raw_access(p_spf, 0) == 0, "root: spf F_OK");
    report(raw_access(p_spf, 4) == 0, "root: spf R_OK");
    report(raw_access(p_spf, 2) == 0, "root: spf W_OK");
    report(raw_access(p_spf, 1) == 13, "root: spf X EACCES");
    report(raw_access(p_spf, 7) == 13, "root: spf RWX EACCES");
    report(raw_access(p_spx, 1) == 0, "root: spx X_OK");
    report(raw_access(p_spf, 8) == 22, "root: bad mask EINVAL");
    report(raw_access(p_spf, 0x100) == 22, "root: bad high mask EINVAL");
    report(raw_access(p_missing, 0) == 2, "root: missing ENOENT");
    report(raw_access(b, 1) == 0, "root: base dir X_OK");

    fd = (unsigned)open(p_spf, O_RDONLY);
    report((int)fd >= 0, "open spf fd");
    e = raw_fd(fd, (unsigned)out);
    decode(out, &r_fd);
    show("spf-fd", &r_fd);
    report(e == 0 && same(&r_fd, &r_path), "stat fd spf matches path");
    report(raw_fd(fd, 0xBFF0u) == 22, "stat fd bad out EINVAL");
    close((int)fd);
    report(raw_fd(fd, (unsigned)out) == 9, "stat closed fd EBADF");
    report(raw_fd(99, (unsigned)out) == 9, "stat bad fd EBADF");
    report(raw_fd(0x0103u, (unsigned)out) == 9, "stat bad high fd EBADF");
    e = raw_fd(0, (unsigned)out);
    report(e == 9 || e == 22, "stat tty fd EBADF/EINVAL");

    fd = (unsigned)open(b, O_RDONLY);
    report((int)fd >= 0, "open base dir fd");
    e = raw_fd(fd, (unsigned)out);
    decode(out, &r);
    report(e == 0 && (r.mode & 0170000u) == 0040000u,
           "stat dir fd mode");
    close((int)fd);

    fd = (unsigned)open(p_spu, O_RDONLY);
    fd2 = fd;
    report((int)fd >= 0, "open spu fd");
    report(raw_path(p_spu, (unsigned)out) == 0, "stat spu before unlink");
    decode(out, &r_path);
    report(raw_fd(fd, (unsigned)out) == 0, "stat spu fd before unlink");
    close((int)fd);
    report(unlink(p_spu) == 0, "unlink spu");
    report(raw_path(p_spu, (unsigned)out) == 2, "stat spu gone ENOENT");
    report(raw_access(p_spu, 0) == 2, "access spu gone ENOENT");
    report(raw_fd(fd2, (unsigned)out) == 9, "stat spu closed fd EBADF");

    /* descriptor-backed fstat() and credential-aware access() through the SDK */
    {
        struct stat st;
        int rc, sfd;

        memset(&st, 0, sizeof st);
        errno = 0;
        rc = stat(p_spf, &st);
        report(rc == 0 && st.st_mode == 0100640u && st.st_ino == spf_ino &&
               st.st_uid == 1000 && st.st_gid == 100 && st.st_nlink == 1 &&
               st.st_size == DATALEN && st.st_blocks == 1 &&
               st.st_ptype == 0x04 && st.st_storage == 1 &&
               st.st_access == 0xE3 && st.st_auxtype == 100 &&
               st.st_dev == spf_dev && st.st_mtime == spf_mtime,
               "sdk stat spf");
        memset(&st, 0, sizeof st);
        rc = stat("/", &st);
        report(rc == 0 && S_ISDIR(st.st_mode) && st.st_ptype == 0x0F &&
               st.st_storage == 0x0D && st.st_nlink == 2,
               "sdk stat synthetic root dir");
        memset(&st, 0, sizeof st);
        rc = stat("/dev/null", &st);
        report(rc == 0 && S_ISCHR(st.st_mode) && st.st_storage == 0x0A,
               "sdk stat synthetic chr dev");
        sfd = open(p_spf, O_RDONLY);
        memset(&st, 0, sizeof st);
        rc = sfd >= 0 ? fstat(sfd, &st) : -1;
        report(rc == 0 && st.st_mode == 0100640u && st.st_ino == spf_ino &&
               st.st_uid == 1000 && st.st_gid == 100 && st.st_nlink == 1 &&
               st.st_size == DATALEN && st.st_blocks == 1 &&
               st.st_dev == spf_dev, "sdk fstat spf");
        if (sfd >= 0)
            close(sfd);
        memset(&st, 0, sizeof st);
        errno = 0;
        rc = fstat(0, &st);
        report(rc == 0 && S_ISCHR(st.st_mode) && st.st_dev >= 0x80 &&
               st.st_nlink == 1 && st.st_blksize == 512,
               "sdk fstat stdio fd");
        errno = 0;
        rc = fstat(sfd, &st);
        report(rc == -1 && errno == EBADF, "sdk fstat closed EBADF");
        report(access(p_spf, R_OK | W_OK) == 0, "sdk root access RW");
        errno = 0;
        rc = access(p_spf, X_OK);
        report(rc == -1 && errno == EACCES, "sdk root access X EACCES");
        errno = 0;
        rc = access(p_missing, F_OK);
        report(rc == -1 && errno == ENOENT, "sdk root access missing ENOENT");
    }
}

int main(int argc, char **argv)
{
    static const unsigned who[3][2] = { { 1000, 100 }, { 1001, 100 }, { 1002, 200 } };
    char u[8], g[8];
    char *child[6];
    int i, pid, status;

    if (argc == 4 || argc == 5) {
        if (strcmp(argv[1], "as"))
            return 2;
        if (argc == 4)
            strcpy(base, "/tmp");
        else {
            strncpy(base, argv[4], sizeof base - 1);
            base[sizeof base - 1] = 0;
        }
        join(p_spf, base, "spf");
        join(p_spx, base, "spx");
        join(p_spo, base, "spo");
        join(p_spu, base, "spu");
        join(p_missing, base, "spmissing");
        join(p_sub, p_spf, "x");
        child_checks((unsigned)atoi(argv[2]), (unsigned)atoi(argv[3]));
        return failed != 0;
    }
    if (argc == 1) {
        strcpy(base, "/tmp");
    } else if (argc == 2) {
        strncpy(base, argv[1], sizeof base - 1);
        base[sizeof base - 1] = 0;
    } else {
        return 2;
    }
    join(p_spf, base, "spf");
    join(p_spx, base, "spx");
    join(p_spo, base, "spo");
    join(p_spu, base, "spu");
    join(p_missing, base, "spmissing");
    join(p_sub, p_spf, "x");

    report(getuid() == 0 && getgid() == 0, "started as root");
    root_checks(base);
    for (i = 0; i < 3; i++) {
        numstr(u, who[i][0]);
        numstr(g, who[i][1]);
        child[0] = "/root/statprobe";
        child[1] = "as";
        child[2] = u;
        child[3] = g;
        child[4] = base;
        child[5] = 0;
        pid = maux_spawn(child[0], child, 0, maux_environ);
        report(pid > 0, "spawn child");
        if (pid > 0) {
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
                ;
            report(((status >> 8) & 0xFF) == 0, "child passed");
        }
    }
    str("statprobe: ");
    num((unsigned long)checks);
    str(" checks, ");
    num((unsigned long)failed);
    str(" failed");
    tf_nl(outfd);
    return failed != 0;
}
