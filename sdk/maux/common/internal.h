/* Internal helpers shared by the maux SDK's C files (not for programs). */
#ifndef MAUX_INTERNAL_H
#define MAUX_INTERNAL_H
#include "../include/maux.h"

#ifdef __CC65__
#define OSERROR _oserror
#else
extern unsigned char __oserror;
#define OSERROR __oserror
int __osmaperrno(unsigned char oserror);
#endif

/* fileio.c */
extern unsigned char maux_path[65];
unsigned maux_spawn_need(const char *path, char *const argv[],
                         char *const envp[], unsigned char *argc,
                         unsigned char *envc);
int maux_spawn_fill(char *buf, const char *path, char *const argv[],
                    const unsigned char *fdact, char *const envp[],
                    unsigned char argc, unsigned char envc);
unsigned char maux_mkpath(unsigned char *dst, const char *name);
int maux_fail(unsigned char code);                /* sets errno, returns -1 */
/* vfs_sys.c: pure splitter for the 28-byte LE statfs wire block into the
 * public struct (host-testable; the mock cannot reach the stack outbuf). */
void maux_vstatfs_fill(struct maux_vstatfs *out, const unsigned char sfs[28]);
extern void (*maux_intr_hook)(void);              /* posixproc.c sets it */
void __fastcall__ maux_rw_reset(int fd);          /* rw.c / maux.s */
extern signed char maux_fdopen_fd;                /* fileio.c: one-shot open() hijack for fdopen */

/* envinit.c (shared with env.c) */
extern char *maux_envtab[MAUX_ENV_MAX];
extern unsigned char maux_envowned[MAUX_ENV_MAX];
extern unsigned char maux_envcount;
#ifdef __CC65__
void maux_env_sync_cc65(void);
#else
#define maux_env_sync_cc65() ((void)0)
#endif

/* MLI call numbers maux forwards (inc/sc.file.equ) */
#define MLI_CREATE  0xC0
#define MLI_DESTROY 0xC1
#define MLI_RENAME  0xC2
#define MLI_SETINFO 0xC3
#define MLI_GETINFO 0xC4
#define MLI_ONLINE  0xC5
#define MLI_SETPFX  0xC6
#define MLI_GETPFX  0xC7
#define MLI_OPEN    0xC8
#define MLI_CLOSE   0xCC
#define MLI_FLUSH   0xCD
#define MLI_SETEOF  0xD0
#define MLI_GETEOF  0xD1
/* PD_GETDENTS (0xDC, gh#33/34): direct-boot pdos native directory read,
 * reached via PRC_GETDENTS (kernel patch 0048) which translates the
 * caller's fd to its ProDOS refnum. Parm (9 bytes): count=9, fd,
 * buffer(2), buf_len(2, <=512), flags(1), transferred(2, out).
 * Flags: PD_GD_NO_TYPE=1 (no inode load), PD_GD_WITH_STAT=2 (plus
 * records). Errors the SDK reader treats as "fall back to legacy
 * directory blocks": ERR_NOSYS $E2, ERR_INVAL $E1 (non-OFT_FILE fd),
 * ERR_P8_UNWIRE $E6 (pre-0048 kernel), $01 (stock ProDOS bad command). */
#define MLI_GETDENTS   0xDC
#define PD_GD_NO_TYPE  0x01
#define PD_GD_WITH_STAT 0x02
#define GD_ERR_INVAL   0xE1
#define GD_ERR_UNWIRE  0xE6
#define GD_ERR_BADCMD  0x01

/* PD_STAT (0xDE, gh#35/A2-3860): direct-boot native stat/access, reached
 * through PRC_STAT (kernel patch 0061) and the Bank-59/Minix and Bank-58
 * tmpfs backends. Parm (6 bytes): kind, a(2), b(2), pad.
 *   kind 2 path stat (a = MLI-shaped path, b = 22-byte out)
 *   kind 3 fd stat   (a = fd, b = 22-byte out)
 *   kind 4 access    (a = MLI-shaped path, b low byte = F/R/W/X mask)
 * Replies are direct POSIX errno values (not ProDOS codes) for kernels
 * that implement 0xDE; unsupported codes fall back to the legacy MLI
 * path. Out is 22 bytes LE: ino u16, mode u16, uid u16, gid u16,
 * nlink u16, size u32, blocks u16, mtime u32, dev u16. Consumed by the
 * LLVM-MOS SDK path only: cc65 keeps the legacy MLI stat/fstat/access
 * path to preserve ld65 whole-object image size (cposix2 MAIN margin). */
#define MLI_STAT       0xDE
#define PD_STAT_PATH   2
#define PD_STAT_REF    3
#define PD_STAT_ACCESS 4
#define PD_STAT_LEN    22
int maux_native_fail(unsigned char e);
int maux_native_unsupported(unsigned char e);

/* SYS_XUNLINK (37, kernel patch 0047): atomic type-checked
 * DESTROY; parm [mode, pathname_lo, pathname_hi]. 37 is the
 * next free dispatch slot on current main (31-35 are the
 * merged CUTOVER/VSETATTR/VRENAME/VSTATFS/VLINK; direct
 * images own 36 for SYS_CRED). */
#define SYS_XUNLINK    37
#define XUNLINK_FILE   1          /* refuse directories (EISDIR) */
#define XUNLINK_DIR    2          /* refuse non-dirs (ENOTDIR) */
#define MLI_ERR_ISDIR  0xED       /* kernel ERR_ISDIR (VFS gap code) */
#define MLI_ERR_NOTDIR 0xEC       /* kernel ERR_NOTDIR (VFS gap code) */

/* maux process calls (inc/sc.proc.equ) */
#define SYS_PSTAT   6
#define SYS_CLOCK   7
#define SYS_FORK    8
#define SYS_TICK    10
#define SYS_FDSTAT  11
#define SYS_TTYGEO  12
#define SYS_KILL    13
#define SYS_SIGNAL  14
#define SYS_SIGPEND 15
#define SYS_TTYMODE 16
#define SYS_TCSETFG 17
#define SYS_CONT    18
#define SYS_WAITJOB 19
#define SYS_STOP    20
#define SYS_DEVLIST 24
#define SYS_VROOT   25
#define SYS_SLPUNTIL 26
#define SYS_KSTAT   29
#define SYS_POLL    30
/* A2-893: process credentials (direct-boot kernel; others refuse the call) */
#define SYS_CRED    36
/* Lab patch 0024 (A2-721/A2-732, inc/sc.proc.equ): CSEG handlers in the
 * LC-resident cutseg; stub twins answer ERR_NOSYS ($E2) on kernels whose
 * manifest lacks the segment, and the dispatch entries do not exist at
 * all pre-0024. All three return ENOSYS cleanly through maux_fail. */
#define SYS_CUTOVER   31
#define SYS_VSETATTR  32
#define SYS_VRENAME   33
/* Lab patch 0025 (A2-730/A2-738, inc/sc.proc.equ): CSEG_SF/CSEG_LK in
 * the LC-resident cutseg; stub twins answer ERR_NOSYS ($E2) on kernels
 * whose manifest lacks the segment, and the dispatch entries do not
 * exist at all pre-0025. Both return ENOSYS cleanly through maux_fail. */
#define SYS_VSTATFS   34
#define SYS_VLINK     35

/* SYS_VSETATTR parm block (14 bytes): {pcount=6, path(2), mask, mode(2),
 * uid(2), gid(2), mtime(4 LE)}. Path offset matches MLI_PATHLO so the
 * kernel's PCPY_MLI_PATH slot copy works unmodified; the path itself is
 * length-prefixed (maux_mkpath), like every fs.c MLI path. */
#define VSA_PCOUNT    6
#define VSA_OFF_MASK  3
#define VSA_OFF_MODE  4
#define VSA_OFF_UID   6
#define VSA_OFF_GID   8
#define VSA_OFF_MTIME 10
#define VSA_BLOCK_LEN 14
/* SYS_VRENAME parm block (6 bytes): {pcount=2, old(2), new(2), pad} --
 * MLI-RENAME-shaped (offsets match MLI_PATHLO/MLI_NPATHLO). */
#define VRN_PCOUNT    2
#define VRN_BLOCK_LEN 6
/* MLIE_NOVOL ($45, inc/mli.const.equ): CSEG_SA/CSEG_RN/CSEG_SF/CSEG_LK
 * answer this when no VFS mount serves the path -- the "try ProDOS
 * instead" signal for the fs.c fallbacks and df(1)'s Minix lane. Maps
 * to ENOENT in osmaperrno.c. */
#define MLI_ERR_NOVOL 0x45
/* SYS_VSTATFS parm block (5 bytes): {pcount=2, path(2), outbuf(2)} -- the
 * path only selects the mount (the op always reads the mount root into
 * the caller's 28-byte mx_statfs_t LE block). Path offset matches
 * MLI_PATHLO. */
#define MSA_PCOUNT    2
#define MSA_OFF_PATH  1
#define MSA_OFF_OUT   3
#define MSA_BLOCK_LEN 5
/* SYS_VLINK parm block (6 bytes): {pcount=2, old(2), new(2), pad} --
 * MLI-RENAME-shaped. The engine takes OLD in PTR1, NEW in PTR2 (the
 * mended 0025 order, probed new-first). */
#define MLK_PCOUNT    2
#define MLK_OFF_OLD   1
#define MLK_OFF_NEW   3
#define MLK_BLOCK_LEN 6

/* nonblock.c (A2-961) */
extern unsigned char maux_nbmask;       /* bit n: fd n has O_NONBLOCK */
void maux_nb_set(int fd, int on);
int maux_nb_get(int fd);
/* net.c: NET_POLL_* bits of a connection or listener, or -1; its O_NONBLOCK (set < 0 asks).
 * pollfd.c and posixextra.c take them weakly (LLVM-MOS; cc65 has no sockets in poll). */
int maux_sock_nonblock(unsigned char id, int set);
int maux_sock_poll(unsigned char id);
#ifdef __CC65__
#define MAUX_HAS_SOCKETS 0
#define MAUX_WEAK
#else
#define MAUX_HAS_SOCKETS (maux_sock_poll != 0)
#define MAUX_WEAK __attribute__((weak))
#endif

#define FDST_PIPE_R 1
#define FDST_PIPE_W 2
#define FDST_FILE   3
#define FDST_BLK    4
#define FDST_SOCK   6           /* a socket on the network chip (A2-982, <ksock.h>) */

#define SYS_NET     28
#define NETOP_SOCK  7           /* open one: protocol, then the 8-byte address block */
#define NETOP_SSTAT 8           /* its KSOCK_* bits */
#define NETOP_LISTEN 9          /* a listener: the address block's local port */
#define NETOP_ACCEPT 10         /* a connection from one: EAGAIN when none waits */
/* A2-3525: quota-aware direct listeners (see sock-abi.md). */
#define NETOP_LISTEN_Q 11       /* listener with reserve byte in block[2] */
#define NETOP_ACCEPT_NOARM 12   /* accept without re-arming the listener */
#define NETOP_ARM 13            /* explicitly arm a claimed listener */
#define NETOP_DISARM 14         /* explicitly disarm a listener */
#define NETOP_QUOTA 15          /* claim/register listener reserve */
#define FD_DEV_BASE 0x80

#define BANK_ID (*(volatile unsigned char *)0xFF2E)   /* this process's bank = pid */

/* time.c: ProDOS date/time words -> seconds since 1970 (UTC; ProDOS has no
 * zone). 0 when the date word is 0 (no clock). */
unsigned long maux_prodos_time(unsigned date, unsigned time);
/* tty.c / fs.c: SYS_FDSTAT; -1 = closed or invalid fd */
int maux_fdstat(int fd);

/* net.c: frame exchange over the serial line (lock/init/sync handled
 * inside xact). Shared with net_udp.c so UDP datagrams reuse the exact
 * same path as every other command; zero new syscalls. */
int xact(unsigned char cmd, unsigned char id, const void *p, unsigned char n);
int status_error(void);         /* maps lasterr to errno, returns -1 */
extern unsigned char lasterr;   /* last FujiNet status byte */
/* net.c: frame exchange + status mapping, shared with net_listen.c (M6
 * inbound listeners) so it reuses the exact serial path with zero new
 * syscalls. net_reply_payload copies the last reply payload (after the
 * status byte) for commands whose reply carries data. */
/* net_listen.c bridge: thin NEW functions so net.c's internals stay static
 * (unchanged codegen -> anc.bin byte-identical) while listening lives in a
 * separate object. Each is its own -ffunction-sections section, so
 * --gc-sections drops them for non-callers. */
/* net_ping.c bridge: thin NEW functions (own -ffunction-sections, GC-able)
 * so net.c's internals stay static while ping lives in a separate object. */
int maux_xact(unsigned char cmd, unsigned char id, const void *p, unsigned char n);
int maux_status_error(void);
int maux_lasterr(void);
int maux_net_reply(const unsigned char **out);
void maux_set_conn(unsigned id);
unsigned maux_get_conn(void);
extern int (*maux_chip_open)(const char *spec, unsigned port, unsigned timeout);
extern int (*maux_chip_listen)(unsigned port, unsigned reserve);
#define MAUX_CHIP_FALLBACK (-2)
int maux_ksock_try_accept(int fd);
#endif
