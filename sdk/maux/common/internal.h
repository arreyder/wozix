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
unsigned char maux_mkpath(unsigned char *dst, const char *name);
int maux_fail(unsigned char code);                /* sets errno, returns -1 */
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

#define FDST_PIPE_R 1
#define FDST_PIPE_W 2
#define FDST_FILE   3
#define FDST_BLK    4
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
void maux_set_conn(unsigned char id);
unsigned char maux_get_conn(void);
#endif
