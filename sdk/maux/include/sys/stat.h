/* maux SDK: stat() over ProDOS GET_FILE_INFO (+ GET_EOF). See
 * sdk/maux/POSIX.md for the field mapping. */
#ifndef _MAUX_SYS_STAT_H
#define _MAUX_SYS_STAT_H
#ifndef _STAT_H
#define _STAT_H
#endif
#include <sys/types.h>
#include <time.h>

#define S_IFMT   0xF000
#define S_IFIFO  0x1000
#define S_IFCHR  0x2000
#define S_IFDIR  0x4000
#define S_IFBLK  0x6000
#define S_IFREG  0x8000
#define S_ISFIFO(m) (((m) & S_IFMT) == S_IFIFO)
#define S_ISCHR(m)  (((m) & S_IFMT) == S_IFCHR)
#define S_ISDIR(m)  (((m) & S_IFMT) == S_IFDIR)
#define S_ISBLK(m)  (((m) & S_IFMT) == S_IFBLK)
#define S_ISREG(m)  (((m) & S_IFMT) == S_IFREG)
#define S_ISLNK(m)  0
#define S_ISSOCK(m) 0
#define S_ISUID 04000
#define S_ISGID 02000
#define S_ISVTX 01000
#define S_IRWXU 0700
#define S_IRUSR 0400
#define S_IWUSR 0200
#define S_IXUSR 0100
#define S_IRWXG 0070
#define S_IRWXO 0007

struct stat {
    /* Native PD_STAT (0xDE) fills st_dev (0 for Minix/synthetic, $80 for
     * tmpfs); the legacy MLI fallback leaves it 0 for directories/regular
     * files and fstat() sets it for character devices. Do not use
     * stat().st_dev to identify a mounted root/boot unit (A2-1299). */
    dev_t st_dev;
    ino_t st_ino;
    mode_t st_mode;
    nlink_t st_nlink;
    uid_t st_uid;
    gid_t st_gid;
    off_t st_size;
    blkcnt_t st_blocks;     /* 512-byte blocks */
    blksize_t st_blksize;
    time_t st_mtime;
    time_t st_atime;        /* ProDOS has none: = st_mtime */
    time_t st_ctime;        /* ProDOS creation time */
    /* ProDOS extras */
    unsigned char st_ptype; /* file type ($04 TXT, $06 BIN, $0F DIR, $FF SYS) */
    unsigned st_auxtype;
    unsigned char st_access;
    unsigned char st_storage;
};

int stat(const char *path, struct stat *st);
int lstat(const char *path, struct stat *st);
int fstat(int fd, struct stat *st);
int fstatat(int dirfd, const char *path, struct stat *st, int flags);
int mkdir(const char *path, ...);
int mkdirat(int dirfd, const char *path, mode_t mode);
mode_t umask(mode_t mask);
int chmod(const char *path, mode_t mode);
/* ownership (A2-701): ENOSYS stubs until the VFS setattr path lands;
 * (uid_t)-1 / (gid_t)-1 leaves that side unchanged, per POSIX. */
int chown(const char *path, uid_t uid, gid_t gid);
int lchown(const char *path, uid_t uid, gid_t gid);
#endif
