/* maux SDK: <unistd.h> for cc65 and LLVM-MOS. Replaces each libc's own
 * (which describe a bare machine, not maux). What each call really does
 * on maux, and where it differs from POSIX, is in sdk/maux/POSIX.md. */
#ifndef _MAUX_UNISTD_H
#define _MAUX_UNISTD_H
#ifndef _UNISTD_H
#define _UNISTD_H
#endif
#include <sys/types.h>

#ifndef __CC65__
#ifndef __fastcall__
#define __fastcall__
#endif
#endif

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

#ifndef SEEK_SET               /* each libc's own values (cc65's differ) */
#ifdef __CC65__
#define SEEK_CUR        0
#define SEEK_END        1
#define SEEK_SET        2
#else
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
#endif

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

/* I/O (sdk/maux/{cc65,llvm-mos} + common/fileio.c) */
int __fastcall__ read(int fd, void *buf, unsigned count);
int __fastcall__ write(int fd, const void *buf, unsigned count);
off_t __fastcall__ lseek(int fd, off_t offset, int whence);
int __fastcall__ close(int fd);
int ftruncate(int fd, off_t length);
int truncate(const char *name, off_t length);
int fsync(int fd);
int dup(int fd);
int dup2(int oldfd, int newfd);
int pipe(int fds[2]);
int isatty(int fd);

#ifndef AT_FDCWD
#define AT_FDCWD   (-100)
#endif
#ifndef AT_EACCESS
#define AT_EACCESS 0x0200
#endif
/* N13 *at() flags (Linux values; also in llvm/fcntl.h for POSIX placement).
 * AT_REMOVEDIR shares 0x200 with AT_EACCESS there too; different calls. */
#ifndef AT_SYMLINK_NOFOLLOW
#define AT_SYMLINK_NOFOLLOW 0x0100
#endif
#ifndef AT_REMOVEDIR
#define AT_REMOVEDIR 0x0200
#endif

/* files and directories (common/fs.c, common/at.c) */
int unlink(const char *name);
/* link (A2-738, lab patch 0025): real SYS_VLINK (Bank-59 VFS_LINK)
 * on Minix paths; ENOSYS on stock kernels, no MLI fallback. symlink +
 * readlink stay ENOSYS stubs (A2-701); sync is a void no-op stub
 * (callers pair it with fsync). See stubs in common/. */
int link(const char *oldpath, const char *newpath);
int symlink(const char *target, const char *linkpath);
ssize_t readlink(const char *path, char *buf, size_t bufsiz);
void sync(void);
int rmdir(const char *name);
int unlinkat(int dirfd, const char *path, int flags);
/* POSIX homes openat in <fcntl.h> (declared there too); repeated here so
 * cc65 callers, whose <fcntl.h> is the toolchain's own, still see it. */
int openat(int dirfd, const char *path, int flags, ...);
/* POSIX homes renameat in <stdio.h> (declared there too); repeated here so
 * cc65 callers, whose <stdio.h> is the toolchain's own, still see it. */
int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath);
int chdir(const char *name);
char *getcwd(char *buf, size_t size);
int access(const char *name, int mode);
int faccessat(int dirfd, const char *name, int mode, int flags);

/* processes (common/posixproc.c, common/posixextra.c) */
pid_t getpid(void);
int nice(int inc);                /* A2-1619: <maux.h> maux_nice */
pid_t getppid(void);
uid_t getuid(void);
int setuid(uid_t uid);                /* A2-893: root, or one's own */
int setgid(gid_t gid);
pid_t setsid(void);                   /* A2-896: the direct-boot kernel only */
pid_t getsid(pid_t pid);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
/* A2-3519: read the process uid and gid in one fail-closed call: 0 with the
 * requested ids set, or -1 with errno/maux_oserror on any failed SYS_CRED op
 * (never a partial id or uid/gid 0/root). getuid/geteuid/getgid/getegid
 * return (uid_t)-1/(gid_t)-1 on failure instead of silently reporting root. */
int maux_getcred(uid_t *uid, gid_t *gid);
pid_t fork(void);
int execv(const char *path, char *const argv[]);
int execve(const char *path, char *const argv[], char *const envp[]);
int execvp(const char *file, char *const argv[]);
int execl(const char *path, const char *arg0, ...);
int execlp(const char *file, const char *arg0, ...);
void _exit(int status);
extern char **environ;
int setenv(const char *name, const char *val, int overwrite);
int unsetenv(const char *name);
int mkstemp(char *tmpl);
char *mkdtemp(char *tmpl);
char *realpath(const char *path, char *resolved);

#ifndef F_DUPFD
#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#endif
/* A2-961: fcntl(fd, F_SETFL, O_NONBLOCK): read and write fail EAGAIN where they would
 * wait (pipes, consoles, /dev/ttya0; the direct-boot kernel). F_GETFL reports it. The flag is
 * this program's: dup and dup2 copy it, a spawned program starts without it. */
#ifndef O_NONBLOCK
#define O_NONBLOCK 0x0400
#endif
int fcntl(int fd, int cmd, ...);

/* time (common/time.c) */
unsigned sleep(unsigned seconds);
int usleep(unsigned long usec);

/* options (common/getopt.c) */
extern char *optarg;
extern int optind, opterr, optopt;
int getopt(int argc, char *const argv[], const char *optstring);

#endif
