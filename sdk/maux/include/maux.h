/* maux 1.0 extras for C programs: environment, processes, directories.
 * Shared by the cc65 and LLVM-MOS SDKs (sdk/maux/README.md). The ABI comes
 * from the maux tree: docs/SYSCALL.md items 7, 9, 10 and 13c, and
 * inc/sc.proc.equ. */
#ifndef MAUX_H
#define MAUX_H

#ifndef __CC65__
#ifndef __fastcall__
#define __fastcall__
#endif
#endif

/* Raw system call: Y = call, A/X = parm. Returns 0 or the maux/MLI error
 * code. */
unsigned char __fastcall__ maux_syscall(unsigned char call, void *parm);
/* Same, keeping the kernel's result: low byte = A, bit 8 set = error (A is
 * then the code). spawn, wait and dup2 return their result in A. */
unsigned __fastcall__ maux_syscall_a(unsigned char call, void *parm);

/* The last maux/MLI error code (the libc's _oserror / __oserror). errno
 * holds the nearest C errno; maux-only codes such as MAUX_ERR_CHILD
 * have no exact errno, so check this for them. */
unsigned char maux_oserror(void);

/* A2-2085: lstat() minus st_size/st_blocks (GET_FILE_INFO only, no
 * OPEN+GET_EOF).  On the Minix VFS a directory OPEN synthesizes the whole
 * listing, so this is the cheap way to learn an operand's type. */
struct stat;
int maux_lstat_type(const char *path, struct stat *st);

/* SYS_FDSTAT descriptor kind (zero new syscalls): regular files report
 * MAUX_FDSTAT_FILE; pipes, character devices/TTYs, sockets and devices
 * report other kinds; -1 = closed or invalid fd.  Use this for an explicit
 * regular-file gate instead of probing lseek() failure. */
#define MAUX_FDSTAT_FILE 3
int maux_fdstat(int fd);

/* Phase 4b VFS-native metadata/rename (lab patch 0024, A2-732): wrappers
 * for SYS_VSETATTR (32) and SYS_VRENAME (33) in vfs_sys.o (linked only by
 * binaries that call them), plus SYS_CUTOVER (31). On a stock/pre-0024
 * kernel every call fails cleanly with ENOSYS. Path arguments are taken
 * as ordinary C strings; the length-prefixed wire encoding is internal.
 *
 * maux_vsetattr applies the fields named by a.mask (VSA_M_* bits) to the
 * Minix file at a.path. Unmasked fields are ignored by the engine but
 * the 14-byte wire block always carries every field. */
#define VSA_M_MODE  1
#define VSA_M_UID   2
#define VSA_M_GID   4
#define VSA_M_MTIME 8
struct maux_vsetattr {
    const char *path;
    unsigned int mask;    /* VSA_M_* bits */
    unsigned int mode;    /* VSA_M_MODE */
    unsigned int uid;     /* VSA_M_UID */
    unsigned int gid;     /* VSA_M_GID */
    unsigned long mtime;  /* VSA_M_MTIME, seconds */
};
int maux_vsetattr(const struct maux_vsetattr *a);
/* Set the system clock to Unix seconds (root only; the direct kernel's pdos
 * takes it as a setattr with this as its whole mask and no file). */
#define VSA_M_CLOCK 0x80
int maux_settime(unsigned long secs);
/* Flush the file layer and mark the volume clean (anyone; the same way, with
 * VSA_M_SYNC as the whole mask). sync(2) is this. */
#define VSA_M_SYNC 0x40
int maux_syncfs(void);
/* Cross-directory VFS rename (Bank-59 VFS_RENAME $0A). */
int maux_vrename(const char *from, const char *to);
/* VFS statfs (Bank-59 VFS_STATFS $10, SYS_VSTATFS 34): the mounted
 * Minix fs's geometry. The path only selects the mount -- the op always
 * reads the mount root, so any servable VFS path returns the same block.
 * 28-byte LE mx_statfs_t: total/free blocks, total/free inodes,
 * block_size, s_state, first_data_zone, reserved. Since A2-1355 the
 * reserved word carries the mounted-root identity stamped by the
 * Bank-59 handler: LE bytes [root_slot 1..7, root_unit 1..8, 'S', 'P'],
 * or 0 when the integrator recorded none (old kernel) -- decode it
 * fail-closed, never guess. In-memory size
 * varies (64-bit `long` on the host); the wire block is always 28
 * and every field crosses through explicit LE get/put. */
struct maux_vstatfs {
    unsigned long total_blocks;
    unsigned long free_blocks;
    unsigned long total_inodes;
    unsigned long free_inodes;
    unsigned int block_size;
    unsigned int s_state;
    unsigned long first_data_zone;
    unsigned long reserved;
};
int maux_vstatfs(const char *path, struct maux_vstatfs *out);
/* VFS hard link (Bank-59 VFS_LINK $11, SYS_VLINK 35): OLD must exist,
 * NEW must not. The engine takes OLD in PTR1, NEW in PTR2. */
int maux_vlink(const char *oldpath, const char *newpath);
/* Retire ProDOS and switch to the VFS image (SYS_CUTOVER, no parm). */
int maux_cutover(void);

/* A2-1619: process priority (nice), SYS_CRED ops 7/8 of the direct-boot
 * kernel. A signed value a process, MAUX_NICE_MIN..MAUX_NICE_MAX (default 0,
 * inherited by spawn and fork); the scheduler gives a lower nice a longer
 * timeslice. pid 0 = the caller. maux_getpriority returns the nice or -1 with
 * errno set (clear errno first: -1 is also a nice); maux_setpriority clamps,
 * returns 0 or -1 (EPERM: not root and lowering, or another user's process;
 * ESRCH: no such pid; EINVAL: a kernel without the call); maux_nice adds inc
 * to the caller's and returns the new value. */
#define MAUX_NICE_MIN   (-20)
#define MAUX_NICE_MAX   19
int maux_getpriority(int pid);
int maux_setpriority(int pid, int prio);
int maux_nice(int inc);

#define MAUX_ERR_NOMEM  0xE0
#define MAUX_ERR_INVAL  0xE1
#define MAUX_ERR_NOSYS  0xE2
#define MAUX_ERR_CHILD  0xE3    /* wait(): no children */
#define MAUX_ERR_AGAIN  0xE4    /* no free RamWorks bank */
#define MAUX_ERR_PIPE   0xE5    /* write to a pipe with no reader */
#define MAUX_ERR_2BIG   0xE7    /* spawn(): argv + environment > ARG_MAX */
#define MAUX_ERR_INTR   0xE8
#define MAUX_ERR_NFILE  0xE9
#define MAUX_ERR_NOEXEC 0xEB    /* spawn(): not an executable */

/* ---- environment -------------------------------------------------------
 * The kernel stages the environment after argv ($0200: argc, argv[],
 * envc, envp[]; strings at $0300+). Startup copies the envp pointers into
 * a NULL-terminated table (at most MAUX_ENV_MAX - 1 entries, cc65's own
 * putenv cap), clears bit 7 of each string, and NUL-terminates argv. Each
 * entry is "NAME=value". getenv() works with both toolchains; cc65's
 * putenv() works too. */
#define MAUX_ENV_MAX 64
extern char **maux_environ;

/* ---- processes ---------------------------------------------------------
 * maux_spawn: run PATH (a maux path, e.g. "/bin/echo") in a new process.
 * argv and envp are NULL-terminated; envp NULL means "no environment"
 * (pass maux_environ to inherit). fdact is NULL or a list of 3-byte
 * records ending in MAUX_FDACT_END: DUP(target, source) makes the child's
 * fd target a copy of the parent's fd source; CLOSE(target, 0) closes the
 * child's fd. Without actions the child gets copies of fds 0-2 only.
 * Strings are converted to maux text (bit 7 set) for the child.
 * Returns the child's pid, or -1 with errno and maux_oserror() set. */
#define MAUX_FDACT_END   0
#define MAUX_FDACT_DUP   1
#define MAUX_FDACT_CLOSE 2
int maux_spawn(const char *path, char *const argv[], const unsigned char *fdact,
               char *const envp[]);
/* A2-3525: no-allocator spawn into caller scratch (returns ENOMEM if BUF/CAP
 * cannot hold the maux-text path, argv and envp). */
int maux_spawn_buf(const char *path, char *const argv[], const unsigned char *fdact,
                   char *const envp[], char *buf, unsigned cap);

/* maux_wait: wait for any child of this process to exit. Stores its exit
 * status byte (0x80|signo if it was killed) and returns its pid; -1 with
 * maux_oserror() == MAUX_ERR_CHILD if there are no children. */
int maux_wait(unsigned char *status);

/* maux_pipe: fds[0] = read end, fds[1] = write end. Pipe fds are >= 3, so
 * the SDK passes their bytes through untranslated. */
int maux_pipe(int fds[2]);

/* maux_dup2: make newfd refer to what oldfd refers to; returns newfd. */
int maux_dup2(int oldfd, int newfd);

/* Per-fd binary mode for fds 0-2 (default 0 = maux text translation).
 * Returns previous mode (0 or 1), or -1/EBADF on invalid fd. fds 3+ are
 * always binary (returns 1). */
int __fastcall__ maux_set_binary(int fd, int on);
int __fastcall__ maux_get_binary(int fd);

/* ---- readiness polling (SYS_POLL, call 30, patch 0010) -----------------
 * maux_poll: wait for any descriptor in mask (bit n = fd n, fds 0-7) to
 * become ready, or until the 32-bit absolute 60 Hz tick deadline is
 * reached (deadline == 0 means no timeout: block until ready or signal).
 * For a non-blocking readiness check, pass the current tick count (e.g.
 * from maux_tick()).
 *
 * Ready conditions (kernel v1, procpoll.s):
 *   - pipe read end: bytes buffered OR no writer remaining (EOF)
 *   - /dev/ttya0 (SSC): receive ring non-empty
 *   - /dev/null, regular files, block devices: always ready
 *   - pipe write end: always ready; on the direct-boot kernel with patch
 *     0013 (A2-961), only with PIPE_BUF (128) bytes of room, or no reader
 * <poll.h> has POSIX poll() over this (POLLIN/OUT/ERR/HUP/NVAL, timeouts in
 * milliseconds, gateway connections).
 *   - console tty, direct-boot kernel only (A2-885): the console is on
 *     screen and a line (one byte when !ICANON) or an EOF is waiting
 *   - closed fd, or a console on other kernels: fails with -1, errno =
 *     EINVAL (maux_oserror() == MAUX_ERR_INVAL); no partial result.
 *   - kernel without patch 0010 (or timer disabled with nonzero deadline):
 *     fails with -1, errno = ENOSYS (maux_oserror() == MAUX_ERR_NOSYS).
 *   - held signal while blocked: dispatches signal handlers and returns -1,
 *     errno = EINTR (maux_oserror() == MAUX_ERR_INTR).
 *
 * Returns: bitmask of ready fds (1..255), 0 if the deadline passed with no
 * descriptor ready, or -1 on error with errno and maux_oserror() set. */
#define MAUX_POLL_FD(fd) ((unsigned char)(1u << (fd)))
int maux_poll(unsigned char mask, unsigned long deadline);

/* ---- randomness (A2-1397) ----------------------------------------------
 * A seed/entropy source for userland PRNGs. When the SYS_KSTAT op-3 map
 * proves a resident CoGS the bytes come from the card's RANDOM ($31)
 * hardware TRNG over the owned async service; otherwise (no card, older
 * kernel, busy FIFO lease, any card error) a splitmix-style software mixer
 * over SYS_TICK, the pid and a call counter takes over. The fallback is a
 * seed source, not a CSPRNG; both paths return success. */
int maux_random_bytes(void *buf, unsigned len);   /* 0, or -1/EINVAL */
unsigned long maux_random_seed(void);             /* 32 bits, never fails */

/* ---- directories -------------------------------------------------------
 * A ProDOS directory read through maux (OPEN + READ of 512-byte blocks,
 * docs/SYSCALL.md item 7). Deleted entries and the header are skipped;
 * names come back case-decoded (ProDOS 2.5 / GS/OS case bits) and plain
 * ASCII. Each open directory holds one fd and a malloc'd 512-byte block. The synthetic directories
 * "/", "/dev" and "/mnt" have no ProDOS directory and are not supported
 * (maux's own liba walks them in user space). */
struct maux_dirent {
    char d_name[31];            /* NUL-terminated; Minix v2 names reach 30 */
    unsigned char d_type;       /* ProDOS file type ($0F = directory) */
    unsigned char d_storage;    /* storage type ($D = subdirectory) */
    unsigned d_aux;             /* aux type */
    unsigned long d_size;       /* EOF in bytes */
    unsigned d_blocks;          /* blocks used */
};
typedef struct maux_dir MAUX_DIR;
MAUX_DIR *maux_opendir(const char *path);
struct maux_dirent *maux_readdir(MAUX_DIR *dir);  /* NULL at the end or on error */
int maux_closedir(MAUX_DIR *dir);

#endif
