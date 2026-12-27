/* cmdsim_a2_3188 -- deterministic HOST runner for the shipped maux 65C02
 * /bin/{netstat,ping,ifconfig,route} binaries, loaded at $0800 under
 * vrEmu6502 with a host-side $FF00 syscall shim (A2-3188; shim adapted from
 * cmdsim_a2_3170, itself from cmdsim_a2_3154/cmdsim_a2_3141).
 *
 * Guest binaries enter at $0800 with maux's startup ABI: argc at $0200,
 * argv pointers at $0201, optional env count at $0201+2*argc, env pointers
 * after it, and NUL-terminated high-bit strings from $0300.  The runner
 * watches the PC each tick; when the guest calls JSR $FF00 it emulates the
 * call in C against host buffers and resumes through a mailbox trampoline at
 * $FFE0 that restores A/X/carry and RTSes (vrEmu6502 has no register
 * setters).  C tools get the libc startup wrapper that clears bit 7 of argv;
 * BANK_ID ($FF2E) defaults to 1 (a spawned process, so getpid() is 1).
 *
 * Implemented calls: SYS_EXIT(2), SYS_BRK(5), SYS_PSTAT(6), SYS_CLOCK(7), SYS_DUP2(9),
 * SYS_TICK(10), SYS_FDSTAT(11), SYS_TTYGEO(12), SYS_SIGNAL(14),
 * SYS_SIGPEND(15), SYS_TTYMODE(16), SYS_SLPUNTIL(26), SYS_NET(28),
 * SYS_KSTAT(29), SYS_POLL(30), MLI CREAT($C0), UNLINK($C1), GFI($C4),
 * SETPFX($C6)/GETPFX($C7), OPEN($C8), READ($CA), WRITE($CB), CLOSE($CC),
 * FLUSH($CD), SETMARK($CE)/GETMARK($CF), SETEOF($D0)/GETEOF($D1).
 * Anything else returns carry + $45 and is logged to stderr as
 * "unimplemented syscall".
 *
 * Deterministic fixture hooks:
 *   --rfile NAME=HOSTPATH   read-only guest file (basename match, uppercase)
 *   --wfile NAME=HOSTPATH   writable guest file, dumped back after the run
 *   --dir NAME              guest path exists as a directory
 *   --in-fd FD:PATH         read data for guest fd FD (0..7) from PATH
 *   --fdstat FD:TYPE        override SYS_FDSTAT result (default fd<3 0x80,
 *                           fd>=3 3; pipe read 1, pipe write 2, file 3)
 *   --ttygeo FD:COLSxROWS   SYS_TTYGEO result for FD (default 80x24)
 *   --ttygeo-fail FD        SYS_TTYGEO fails EINVAL for FD
 *   --create-error NAME:CODE  fail SYS_CREAT for NAME with CODE
 *   --unlink-error NAME:CODE  fail SYS_UNLINK for NAME with CODE
 *   --open-error NAME:CODE    fail SYS_OPEN for NAME with CODE
 *   --read-error NAME:CODE    fail SYS_READ from NAME with CODE
 *   --write-error NAME:CODE   fail SYS_WRITE to NAME with CODE
 *   --read-error-fd FD:CODE   fail SYS_READ on fd FD with CODE
 *   --write-error-fd FD:CODE  fail SYS_WRITE on fd FD with CODE
 *   --read-chunk FD:N         cap SYS_READ transfers on fd FD at N bytes
 *   --write-chunk FD:N        cap SYS_WRITE transfers on fd FD at N bytes
 *   --env NAME=VALUE          stage a high-bit environment entry
 *   --bank-id N               $FF2E / getpid() value (default 1)
 *   --tick-step N             SYS_TICK increment per call (default 1, mode 2)
 *   --poll-ready MASK         SYS_POLL ready bits (ANDed with the mask)
 *   --net-op OP:RET           SYS_NET op succeeds with A=RET
 *   --net-error OP:CODE       SYS_NET op fails carry+A=CODE
 *   --net-stats IRQS:OVERRUNS:DROPS:HOLDER  SYS_NET op5 success data
 *   --net-avail N             SYS_NET op1 success A=N
 *   --pstat PID:STATE:PARENT  SYS_PSTAT normal record
 *   --pstat-path PATH         SYS_PSTAT 0x80 path-tag mode result
 *   --kstat-sys HEX100        SYS_KSTAT op0 success 50-byte record
 *   --kstat-sys-error CODE    SYS_KSTAT op0 failure
 *   --kstat-hw HEX32          SYS_KSTAT op3 success 16-byte record
 *   --kstat-hw-error CODE     SYS_KSTAT op3 failure
 *   --w5100 SLOT:HEX144       W5100 indirect register model snapshot
 *   --sock-read HEX           bytes returned by a successful ksock read
 *   --poke ADDR:HEX           write bytes into guest RAM before reset
 *   --log-io                log successful SYS_READ/WRITE lines to --log
 *   --log PATH              write semantic events + final exit status line
 *
 * Usage: cmdsim_a2_3188 BIN STDINFILE|- STDOUTFILE STDERRFILE MAXCYCLES
 *                        [options above] [--arg A1 ...]
 * Exit status of cmdsim itself: the guest SYS_EXIT status byte, 124 on cycle
 * timeout, 125 on harness/argument failure.
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vrEmu6502.h"

#define LOAD_BASE 0x0800
#define SYSCALL_PC 0xFF00
#define STUB_PC 0xFFE0
#define MB_A 0xFE00
#define MB_X 0xFE01
#define MB_C 0xFE02
#define INIT_PC 0xFE10
#define MAXFDS 8
#define MAXFILES 16
#define MAXARGS 64
#define MAXERRRULES 16
#define ERR_EOF 0x4C
#define ERR_NOMEM 0xE0
#define ERR_INVAL 0xE1
#define FD_DEV_BASE 0x80

static uint8_t ram[65536];
static VrEmu6502 *cpu;

typedef struct {
    char name[512];  /* A2-3724: host-side lookup must represent >191 B list-line names */
    uint8_t *data;
    size_t len, cap;
    int is_dir;
    int present;
} File;
static File files[MAXFILES];
static int nfiles;

typedef struct {
    int open;
    int fileidx;
    size_t pos;
    int writable;
} Fd;
static Fd fds[MAXFDS];

typedef struct {
    char name[512];  /* A2-3724: host-side lookup must represent >191 B list-line names */
    uint8_t code;
} NameErr;
static NameErr create_errs[MAXERRRULES];
static int n_create_errs;
static NameErr unlink_errs[MAXERRRULES];
static int n_unlink_errs;
static NameErr open_errs[MAXERRRULES];
static int n_open_errs;
static NameErr read_errs[MAXERRRULES];
static int n_read_errs;
static NameErr write_errs[MAXERRRULES];
static int n_write_errs;

static int fdstat_override[MAXFDS];
static int ttygeo_fail[MAXFDS];
static int tty_cols[MAXFDS];
static int tty_rows[MAXFDS];
static int tty_mode[MAXFDS];
static int read_err_fd[MAXFDS];
static int write_err_fd[MAXFDS];
static int read_chunk[MAXFDS];
static int write_chunk[MAXFDS];

static uint8_t *fd_in[MAXFDS];
static size_t fd_in_len[MAXFDS];
static size_t fd_in_pos[MAXFDS];
static const char *fd_in_path[MAXFDS];

static uint8_t *out_data;
static size_t out_len, out_cap;
static uint8_t *err_data;
static size_t err_len, err_cap;
static const char *out_path, *err_path;
static FILE *logf;
static int log_io;
static uint8_t clockbuf[4] = {0, 0, 0, 0};
static uint8_t tick_mode = 2;
static uint32_t tick_value = 0;
static uint32_t tick_step = 1;
static uint8_t poll_ready = 0;
static uint8_t bank_id = 1;
static const char *envs[32];
static int nenv;
static uint8_t net_op_mode[256];
static uint8_t net_op_val[256];
static uint8_t net_stats[7];
static uint8_t kstat_sys_mode, kstat_sys_err = 0x45;
static uint8_t kstat_sys[50];
static uint8_t kstat_hw_mode, kstat_hw_err = 0x45;
static uint8_t kstat_hw[16];
static uint8_t pstat_pid, pstat_state, pstat_parent;
static char pstat_path[128];
static int have_pstat_path;
static int w5100_enable;
static uint8_t w5100_slot = 3;
static uint8_t w5100_regs[4];
static uint16_t w5100_ptr;
static uint8_t w5100_mem[2048];  /* pages $0000-$07FF (10-bit mask would hide page bugs) */
static int sock_fd = -1;
static uint8_t *sock_read_data;
static size_t sock_read_len, sock_read_pos;
typedef struct {
    uint16_t addr;
    uint8_t *data;
    size_t len;
} Poke;
static Poke pokes[64];
static int npokes;
static int guest_status = -1;
static long syscall_count;

static void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n);
    if (!q) {
        perror("realloc");
        exit(125);
    }
    return q;
}

static void append(uint8_t **buf, size_t *len, size_t *cap,
                   const uint8_t *src, size_t n)
{
    if (*len + n > *cap) {
        *cap = (*len + n) * 2 + 64;
        *buf = xrealloc(*buf, *cap);
    }
    if (n)
        memcpy(*buf + *len, src, n);
    *len += n;
}

static uint16_t rdw(uint16_t a)
{
    return (uint16_t)(ram[a] | (ram[a + 1] << 8));
}

static void wrw(uint16_t a, uint16_t v)
{
    ram[a] = (uint8_t)(v & 0xFF);
    ram[a + 1] = (uint8_t)(v >> 8);
}

static uint32_t rd24(uint16_t a)
{
    return (uint32_t)ram[a] | ((uint32_t)ram[a + 1] << 8) |
           ((uint32_t)ram[a + 2] << 16);
}

static void wr24(uint16_t a, uint32_t v)
{
    ram[a] = (uint8_t)(v & 0xFF);
    ram[a + 1] = (uint8_t)((v >> 8) & 0xFF);
    ram[a + 2] = (uint8_t)((v >> 16) & 0xFF);
}

/* count-prefixed MLI pathname -> basename, ProDOS uppercase. */
static void mli_path(uint16_t parm, char *dst, size_t cap)
{
    uint8_t n = ram[parm];
    size_t i, o = 0;
    for (i = 0; i < n; i++) {
        uint8_t c = ram[parm + 1 + i] & 0x7F;
        if (c == '/') {
            o = 0;
            continue;
        }
        if (o + 1 < cap)
            dst[o++] = (char)c;
    }
    dst[o] = 0;
    for (i = 0; dst[i]; i++)
        if (dst[i] >= 'a' && dst[i] <= 'z')
            dst[i] = (char)(dst[i] - 32);
}

static void upper_name(char *s)
{
    for (; *s; s++)
        if (*s >= 'a' && *s <= 'z')
            *s = (char)(*s - 32);
}

static int find_file(const char *name)
{
    int i;
    for (i = 0; i < nfiles; i++)
        if (files[i].present && !strcmp(files[i].name, name))
            return i;
    return -1;
}

static void file_need(File *f, size_t need)
{
    if (need > f->cap) {
        f->cap = need + 64;
        f->data = xrealloc(f->data, f->cap);
    }
}

static uint8_t ret_a, ret_x;
static int ret_carry;
static uint16_t brk_page;   /* SYS_BRK: break in 256-byte pages (0 = unset) */
static void sys_ok(void)
{
    ret_a = 0;
    ret_x = 0;
    ret_carry = 0;
}
static void sys_err(uint8_t e)
{
    ret_a = e;
    ret_x = 0;
    ret_carry = 1;
}
static void sys_ok_a(uint8_t a)
{
    ret_a = a;
    ret_x = 0;
    ret_carry = 0;
}

static void logline(const char *fmt, ...)
{
    if (!logf)
        return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(logf, fmt, ap);
    va_end(ap);
    fputc('\n', logf);
}

static int find_name_err(const NameErr *arr, int n, const char *name)
{
    int i;
    for (i = 0; i < n; i++)
        if (!strcmp(arr[i].name, name))
            return arr[i].code;
    return -1;
}

static int eff_fdstat(uint8_t fd)
{
    if (fdstat_override[fd] >= 0)
        return fdstat_override[fd];
    return fd < 3 ? FD_DEV_BASE : 3;
}

static void do_syscall(void)
{
    uint8_t y = vrEmu6502GetY(cpu);
    uint16_t parm = (uint16_t)((vrEmu6502GetX(cpu) << 8) |
                               vrEmu6502GetAcc(cpu));
    int trace = getenv("CMDSIM_TRACE") != NULL;
    syscall_count++;
    if (trace)
        fprintf(stderr, "SYS y=%02X parm=%04X [%02X %02X %02X %02X %02X %02X %02X %02X]\n",
                y, parm, ram[parm], ram[parm + 1], ram[parm + 2],
                ram[parm + 3], ram[parm + 4], ram[parm + 5],
                ram[parm + 6], ram[parm + 7]);
    switch (y) {
    case 2: /* SYS_EXIT: parm points at the status byte */
        guest_status = ram[parm];
        if (w5100_enable)
            logline("w5100_final mr=%02X ar0=%02X ar1=%02X ptr=%04X",
                    w5100_regs[0], w5100_regs[1], w5100_regs[2], w5100_ptr);
        return;
    case 5: { /* SYS_BRK (A2-3934): value(2), mode(1); mode 0 = SET
                 address, nonzero = GROW by count. Break is page-granular;
                 success writes the OLD break back over [0..1]. */
        uint16_t val = rdw(parm);
        uint8_t mode = ram[parm + 2];
        uint16_t old = brk_page;
        uint16_t pg = (uint16_t)(val >> 8);
        if (val & 0xFF)             /* round bytes up to a page */
            pg++;
        if (mode) {
            if (!old) { sys_err(ERR_INVAL); return; }
            pg = (uint16_t)(old + pg);
        }
        if (pg < (LOAD_BASE >> 8)) { sys_err(ERR_INVAL); return; }
        if (pg > 0xBF) { sys_err(ERR_NOMEM); return; }
        brk_page = pg;
        ram[parm] = 0;
        ram[parm + 1] = (uint8_t)old;
        sys_ok();
        return;
    }
    case 6: { /* SYS_PSTAT: normal record, mode1 fail, or mode2 path tag */
        uint8_t op = ram[parm];
        uint16_t dst = rdw((uint16_t)(parm + 1));
        if (op >= 64 && (op & 0x80)) {
            if (!have_pstat_path) {
                sys_err(ERR_INVAL);
                return;
            }
            size_t n = strlen(pstat_path);
            if (n > 64)
                n = 64;
            ram[dst] = (uint8_t)n;
            for (size_t i = 0; i < n; i++)
                ram[(uint16_t)(dst + 1 + i)] =
                    (uint8_t)(pstat_path[i] | 0x80);
            sys_ok();
            return;
        }
        if (op >= 64) {
            sys_err(ERR_INVAL);
            return;
        }
        ram[dst] = pstat_pid;
        ram[(uint16_t)(dst + 1)] = pstat_state;
        ram[(uint16_t)(dst + 2)] = 0;
        ram[(uint16_t)(dst + 3)] = 1;
        ram[(uint16_t)(dst + 4)] = pstat_parent;
        ram[(uint16_t)(dst + 5)] = 0;
        sys_ok();
        return;
    }
    case 7: { /* SYS_CLOCK: buf=rdw(parm), 4-byte image */
        uint16_t dst = rdw(parm);
        ram[dst] = clockbuf[0];
        ram[(uint16_t)(dst + 1)] = clockbuf[1];
        ram[(uint16_t)(dst + 2)] = clockbuf[2];
        ram[(uint16_t)(dst + 3)] = clockbuf[3];
        sys_ok();
        return;
    }
    case 9: { /* SYS_DUP2: parm+0=oldfd, parm+1=newfd */
        uint8_t o = ram[parm], n = ram[parm + 1];
        if (o >= MAXFDS || n >= MAXFDS || !fds[o].open) {
            sys_err(0x43);
            return;
        }
        if (o != n)
            fds[n] = fds[o];
        sys_ok_a(n);
        logline("dup2 old=%u new=%u result=ok", o, n);
        return;
    }
    case 10: { /* SYS_TICK: mode + incrementing 32-bit 60 Hz counter */
        uint16_t dst = rdw(parm);
        tick_value += tick_step;
        ram[dst] = tick_mode;
        ram[(uint16_t)(dst + 1)] = (uint8_t)(tick_value & 0xFF);
        ram[(uint16_t)(dst + 2)] = (uint8_t)((tick_value >> 8) & 0xFF);
        ram[(uint16_t)(dst + 3)] = (uint8_t)((tick_value >> 16) & 0xFF);
        ram[(uint16_t)(dst + 4)] = (uint8_t)((tick_value >> 24) & 0xFF);
        sys_ok();
        return;
    }
    case 11: { /* SYS_FDSTAT: parm byte = fd; A = type, carry = error */
        uint8_t fd = ram[parm];
        if (fd >= MAXFDS) {
            sys_err(0x43);
            return;
        }
        sys_ok_a((uint8_t)eff_fdstat(fd));
        return;
    }
    case 12: { /* SYS_TTYGEO: parm=ptr(2), fd(1) */
        uint16_t dst = rdw(parm);
        uint8_t fd = ram[parm + 2];
        if (fd >= MAXFDS || eff_fdstat(fd) < FD_DEV_BASE ||
            ttygeo_fail[fd]) {
            logline("ttygeo fd=%u result=err", fd);
            sys_err(ERR_INVAL);
            return;
        }
        ram[dst] = (uint8_t)tty_cols[fd];
        ram[(uint16_t)(dst + 1)] = (uint8_t)tty_rows[fd];
        ram[(uint16_t)(dst + 2)] = 0;
        ram[(uint16_t)(dst + 3)] = 0;
        logline("ttygeo fd=%u cols=%d rows=%d result=ok",
                fd, tty_cols[fd], tty_rows[fd]);
        sys_ok();
        return;
    }
    case 14: /* SYS_SIGNAL: best-effort, always succeeds here */
        sys_ok();
        return;
    case 15: /* SYS_SIGPEND: no signals pending */
        sys_ok();
        return;
    case 26: { /* SYS_SLPUNTIL: deadline is the 4-byte value at parm */
        tick_value = (uint32_t)ram[parm] |
                     ((uint32_t)ram[parm + 1] << 8) |
                     ((uint32_t)ram[parm + 2] << 16) |
                     ((uint32_t)ram[parm + 3] << 24);
        sys_ok();
        return;
    }
    case 28: { /* SYS_NET: deterministic per-op fixture */
        uint8_t op = ram[parm];
        uint8_t mode = net_op_mode[op];
        uint8_t val = net_op_val[op];
        if (!mode) {
            mode = 2;
            val = 0x45;
        }
        if (mode == 2) {
            logline("net op=%u result=err=0x%02X", op, val);
            sys_err(val);
            return;
        }
        if (op == 5) {
            uint16_t dst = rdw((uint16_t)(parm + 2));
            for (int i = 0; i < 7; i++)
                ram[(uint16_t)(dst + i)] = net_stats[i];
            logline("net op=5 result=ok");
            sys_ok();
            return;
        }
        if (op == 1) {
            logline("net op=1 result=ok avail=%u", val);
            sys_ok_a(val);
            return;
        }
        if ((op == 7 || op == 9) && val > 0 && val < MAXFDS)
            sock_fd = val;
        logline("net op=%u result=ok ret=%u", op, val);
        sys_ok_a(val);
        return;
    }
    case 29: { /* SYS_KSTAT: op0 sys record and op3 hardware map */
        uint8_t op = ram[parm];
        uint16_t dst = rdw((uint16_t)(parm + 2));
        if (op == 0) {
            if (kstat_sys_mode == 1) {
                for (int i = 0; i < 50; i++)
                    ram[(uint16_t)(dst + i)] = kstat_sys[i];
                logline("kstat op=0 result=ok");
                sys_ok();
            } else {
                uint8_t e = kstat_sys_mode == 2 ? kstat_sys_err : 0x45;
                logline("kstat op=0 result=err=0x%02X", e);
                sys_err(e);
            }
            return;
        }
        if (op == 3) {
            if (kstat_hw_mode == 1) {
                for (int i = 0; i < 16; i++)
                    ram[(uint16_t)(dst + i)] = kstat_hw[i];
                logline("kstat op=3 result=ok");
                sys_ok();
            } else {
                uint8_t e = kstat_hw_mode == 2 ? kstat_hw_err : 0x45;
                logline("kstat op=3 result=err=0x%02X", e);
                sys_err(e);
            }
            return;
        }
        sys_err(0x45);
        return;
    }
    case 30: { /* SYS_POLL: ready mask AND the requested fd mask */
        uint8_t mask = ram[parm];
        uint8_t ready = (uint8_t)(poll_ready & mask);
        if (sock_fd >= 0 && sock_fd < 8 &&
            (ready & (uint8_t)(1u << sock_fd)) &&
            sock_read_pos >= sock_read_len)
            ready &= (uint8_t)~(1u << sock_fd);
        sys_ok_a(ready);
        return;
    }
    case 16: { /* SYS_TTYMODE: parm=fd(1), flags(1); A = old flags */
        uint8_t fd = ram[parm];
        uint8_t flags = ram[parm + 1];
        if (fd >= MAXFDS || eff_fdstat(fd) < FD_DEV_BASE) {
            logline("ttymode fd=%u flags=%u result=err", fd, flags);
            sys_err(ERR_INVAL);
            return;
        }
        uint8_t old = (uint8_t)tty_mode[fd];
        tty_mode[fd] = flags;
        logline("ttymode fd=%u old=%u new=%u result=ok", fd, old, flags);
        sys_ok_a(old);
        return;
    }
    case 0xC0: { /* SYS_CREAT: ProDOS CREATE: duplicate -> $47 */
        char name[512];  /* A2-3724: host-side lookup must represent >191 B list-line names */
        mli_path(rdw((uint16_t)(parm + 1)), name, sizeof name);
        int ge = find_name_err(create_errs, n_create_errs, name);
        if (ge >= 0) {
            logline("creat name=%s result=err=0x%02X", name, ge);
            sys_err((uint8_t)ge);
            return;
        }
        int idx = find_file(name);
        if (idx >= 0) {
            logline("creat name=%s result=err=0x%02X", name,
                    files[idx].is_dir ? 0x44 : 0x47);
            sys_err(files[idx].is_dir ? 0x44 : 0x47);
            return;
        }
        if (nfiles >= MAXFILES) {
            sys_err(0x46);
            return;
        }
        idx = nfiles++;
        memset(&files[idx], 0, sizeof files[idx]);
        snprintf(files[idx].name, sizeof files[idx].name, "%s", name);
        files[idx].data = xrealloc(NULL, 64);
        files[idx].cap = 64;
        files[idx].present = 1;
        logline("creat name=%s result=ok", name);
        sys_ok();
        return;
    }
    case 0xC1: { /* SYS_UNLINK: DESTROY (path ptr at parm+1) */
        char name[512];  /* A2-3724: host-side lookup must represent >191 B list-line names */
        mli_path(rdw((uint16_t)(parm + 1)), name, sizeof name);
        int ge = find_name_err(unlink_errs, n_unlink_errs, name);
        if (ge >= 0) {
            logline("unlink name=%s result=err=0x%02X", name, ge);
            sys_err((uint8_t)ge);
            return;
        }
        int idx = find_file(name);
        if (idx < 0) {
            logline("unlink name=%s result=err=0x44", name);
            sys_err(0x44);
            return;
        }
        files[idx].present = 0;
        logline("unlink name=%s result=ok", name);
        sys_ok();
        return;
    }
    case 0xC4: { /* SYS_GFI: storage_type at parm+7, blocks at parm+8 */
        char name[512];  /* A2-3724: host-side lookup must represent >191 B list-line names */
        mli_path(rdw((uint16_t)(parm + 1)), name, sizeof name);
        int idx = find_file(name);
        if (idx < 0) {
            sys_err(0x44);
            return;
        }
        ram[parm + 7] = files[idx].is_dir ? 0x0D : 0x01;
        wrw((uint16_t)(parm + 8),
            (uint16_t)((files[idx].len + 511) / 512));
        sys_ok();
        return;
    }
    case 0xC7: { /* SYS_GETPFX: parm+1 = buffer, count-prefixed "/IN" */
        uint16_t buf = rdw((uint16_t)(parm + 1));
        ram[buf] = 3;
        memcpy(ram + buf + 1, "/IN", 3);
        sys_ok();
        return;
    }
    case 0xC6: /* SYS_SETPFX */
        sys_ok();
        return;
    case 0xC8: { /* SYS_OPEN: ref_num out at parm+5 */
        char name[512];  /* A2-3724: host-side lookup must represent >191 B list-line names */
        mli_path(rdw((uint16_t)(parm + 1)), name, sizeof name);
        int ge = find_name_err(open_errs, n_open_errs, name);
        if (ge >= 0) {
            logline("open name=%s result=err=0x%02X", name, ge);
            sys_err((uint8_t)ge);
            return;
        }
        int idx = find_file(name);
        if (idx < 0 || files[idx].is_dir) {
            logline("open name=%s result=err=0x44", name);
            sys_err(0x44);
            return;
        }
        int fd = -1;
        for (int i = 3; i < MAXFDS; i++)
            if (!fds[i].open) {
                fd = i;
                break;
            }
        if (fd < 0) {
            sys_err(0x46);
            return;
        }
        fds[fd].open = 1;
        fds[fd].fileidx = idx;
        fds[fd].pos = 0;
        fds[fd].writable = (ram[parm] != 0x83);
        ram[parm + 5] = (uint8_t)fd;
        logline("open name=%s fd=%d access=0x%02X result=ok",
                name, fd, ram[parm]);
        sys_ok();
        return;
    }
    case 0xCC: { /* SYS_CLOSE */
        uint8_t fd = ram[parm + 1];
        if (fd == sock_fd)
            sock_fd = -1;
        if (fd < MAXFDS)
            fds[fd].open = 0;
        sys_ok();
        return;
    }
    case 0xCD: /* SYS_FLUSH */
        sys_ok();
        return;
    case 0xCE:
    case 0xCF:
    case 0xD0:
    case 0xD1: {
        uint8_t fd = ram[parm + 1];
        if (fd >= MAXFDS) {
            sys_err(0x43);
            return;
        }
        if (fd >= 3) {
            if (!fds[fd].open) {
                sys_err(0x43);
                return;
            }
            File *f = &files[fds[fd].fileidx];
            if (y == 0xCE) {
                fds[fd].pos = rd24((uint16_t)(parm + 2));
            } else if (y == 0xCF) {
                wr24((uint16_t)(parm + 2), (uint32_t)fds[fd].pos);
            } else if (y == 0xD0) {
                size_t n = rd24((uint16_t)(parm + 2));
                file_need(f, n);
                if (n > f->len)
                    memset(f->data + f->len, 0, n - f->len);
                f->len = n;
                if (fds[fd].pos > n)
                    fds[fd].pos = n;
            } else {
                wr24((uint16_t)(parm + 2), (uint32_t)f->len);
            }
            sys_ok();
            return;
        }
        /* fd 0..2: only a file-backed fd0 supports marks in this shim */
        if (fd != 0 || (fd_in_len[0] == 0 && !fd_in[0])) {
            sys_err(0x43);
            return;
        }
        if (y == 0xCE) {
            fd_in_pos[0] = rd24((uint16_t)(parm + 2));
            if (fd_in_pos[0] > fd_in_len[0])
                fd_in_pos[0] = fd_in_len[0];
        } else if (y == 0xCF) {
            wr24((uint16_t)(parm + 2), (uint32_t)fd_in_pos[0]);
        } else if (y == 0xD0) {
            sys_err(0x43);
            return;
        } else {
            wr24((uint16_t)(parm + 2), (uint32_t)fd_in_len[0]);
        }
        sys_ok();
        return;
    }
    case 0xDE: { /* SYS PD_STAT: unsupported in this harness; 0xE2 makes the
                     SDK fall back to the legacy GFI stat/access paths that
                     the A2-3866 oracle models (incl. the gfi access-byte
                     quirk). Donor harnesses 3155/3157 implement it fully. */
        sys_err(0xE2);
        return;
    }
    case 0xCA: { /* SYS_READ */
        uint8_t fd = ram[parm + 1];
        uint16_t buf = rdw((uint16_t)(parm + 2));
        unsigned req = rdw((uint16_t)(parm + 4)) & 0x7FFF;
        size_t avail = 0;
        const uint8_t *src = NULL;
        if (fd >= MAXFDS) {
            sys_err(0x43);
            return;
        }
        if (read_err_fd[fd] >= 0) {
            if (log_io)
                logline("read fd=%u req=%u trans=0 err=0x%02X",
                        fd, req, read_err_fd[fd]);
            sys_err((uint8_t)read_err_fd[fd]);
            return;
        }
        if (fd == sock_fd) {
            size_t n = sock_read_pos < sock_read_len
                           ? sock_read_len - sock_read_pos : 0;
            if (n > req)
                n = req;
            for (size_t i = 0; i < n; i++)
                ram[(uint16_t)(buf + i)] = sock_read_data[sock_read_pos + i];
            sock_read_pos += n;
            wrw((uint16_t)(parm + 6), (uint16_t)n);
            logline("sock_read fd=%u req=%u trans=%zu", fd, req, n);
            sys_ok();
            return;
        }
        if (fd < 3) {
            avail = fd_in_pos[fd] < fd_in_len[fd]
                        ? fd_in_len[fd] - fd_in_pos[fd] : 0;
            src = fd_in[fd] ? fd_in[fd] + fd_in_pos[fd] : NULL;
        } else if (fds[fd].open) {
            File *f = &files[fds[fd].fileidx];
            int ge = find_name_err(read_errs, n_read_errs, f->name);
            if (ge >= 0) {
                if (log_io)
                    logline("read fd=%u req=%u trans=0 err=0x%02X",
                            fd, req, ge);
                sys_err((uint8_t)ge);
                return;
            }
            avail = fds[fd].pos < f->len ? f->len - fds[fd].pos : 0;
            src = f->data + fds[fd].pos;
        } else {
            sys_err(0x43);
            return;
        }
        if (!avail) {
            if (log_io)
                logline("read fd=%u req=%u trans=0 err=0x4C", fd, req);
            sys_err(ERR_EOF);
            return;
        }
        size_t n = avail < req ? avail : req;
        if (read_chunk[fd] > 0 && n > (size_t)read_chunk[fd])
            n = (size_t)read_chunk[fd];
        for (size_t i = 0; i < n; i++)
            ram[(uint16_t)(buf + i)] = src[i];
        wrw((uint16_t)(parm + 6), (uint16_t)n);
        if (fd < 3)
            fd_in_pos[fd] += n;
        else
            fds[fd].pos += n;
        if (log_io)
            logline("read fd=%u req=%u trans=%zu", fd, req, n);
        sys_ok();
        return;
    }
    case 0xCB: { /* SYS_WRITE */
        uint8_t fd = ram[parm + 1];
        uint16_t buf = rdw((uint16_t)(parm + 2));
        unsigned req = rdw((uint16_t)(parm + 4)) & 0x7FFF;
        if (fd < MAXFDS && write_err_fd[fd] >= 0) {
            if (log_io)
                logline("write fd=%u req=%u trans=0 err=0x%02X",
                        fd, req, write_err_fd[fd]);
            sys_err((uint8_t)write_err_fd[fd]);
            return;
        }
        size_t n = req;
        if (fd < MAXFDS && write_chunk[fd] > 0 &&
            n > (size_t)write_chunk[fd])
            n = (size_t)write_chunk[fd];
        if (fd == sock_fd) {
            logline("sock_write fd=%u len=%zu", fd, n);
            wrw((uint16_t)(parm + 6), (uint16_t)n);
            sys_ok();
            return;
        }
        if (fd == 1) {
            append(&out_data, &out_len, &out_cap, ram + buf, n);
        } else if (fd == 2) {
            append(&err_data, &err_len, &err_cap, ram + buf, n);
        } else if (fd >= 3 && fd < MAXFDS && fds[fd].open) {
            File *f = &files[fds[fd].fileidx];
            int ge = find_name_err(write_errs, n_write_errs, f->name);
            if (ge >= 0) {
                if (log_io)
                    logline("write fd=%u req=%u trans=0 err=0x%02X",
                            fd, req, ge);
                sys_err((uint8_t)ge);
                return;
            }
            size_t end = fds[fd].pos + n;
            file_need(f, end);
            if (end > f->len) {
                if (fds[fd].pos > f->len)
                    memset(f->data + f->len, 0, fds[fd].pos - f->len);
                f->len = end;
            }
            if (n)
                memcpy(f->data + fds[fd].pos, ram + buf, n);
            fds[fd].pos = end;
        } else {
            sys_err(0x43);
            return;
        }
        wrw((uint16_t)(parm + 6), (uint16_t)n);
        if (log_io)
            logline("write fd=%u req=%u trans=%zu", fd, req, n);
        sys_ok();
        return;
    }
    case 37: /* SYS_XUNLINK: sim kernel has no typed destroy; NOSYS
       so SDK unlink/rmdir degrade to bare DESTROY (0xC1) */
        sys_err(0xE2);
        return;
    default:
        fprintf(stderr, "cmdsim: unimplemented syscall Y=%u parm=%04X\n",
                y, parm);
        sys_err(0x45);
        return;
    }
}

static int w5100_addr(uint16_t a, uint8_t *reg)
{
    if (!w5100_enable)
        return 0;
    uint16_t base = (uint16_t)(0xC084u + 16u * w5100_slot);
    if (a < base || a > (uint16_t)(base + 3))
        return 0;
    *reg = (uint8_t)(a - base);
    return 1;
}

static uint8_t shim_read(uint16_t a, bool dbg)
{
    (void)dbg;
    uint8_t reg;
    if (w5100_addr(a, &reg)) {
        if (reg < 3)
            return w5100_regs[reg];
        uint8_t v = w5100_mem[w5100_ptr & 0x7FFu];
        w5100_ptr = (uint16_t)((w5100_ptr + 1u) & 0x7FFu);
        return v;
    }
    return ram[a];
}

static void shim_write(uint16_t a, uint8_t v)
{
    uint8_t reg;
    if (w5100_addr(a, &reg)) {
        if (reg < 3) {
            w5100_regs[reg] = v;
            if (reg == 1)
                w5100_ptr = (uint16_t)((w5100_ptr & 0x00FFu) |
                                       ((uint16_t)v << 8));
            else if (reg == 2)
                w5100_ptr = (uint16_t)((w5100_ptr & 0xFF00u) | v);
        } else {
            ram[a] = v;
        }
        return;
    }
    ram[a] = v;
}

static uint8_t *readfile(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        exit(125);
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        perror("fseek");
        exit(125);
    }
    long n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) {
        perror("ftell");
        exit(125);
    }
    uint8_t *b = xrealloc(NULL, n > 0 ? (size_t)n : 1);
    if (n > 0 && fread(b, 1, (size_t)n, f) != (size_t)n) {
        perror("fread");
        exit(125);
    }
    fclose(f);
    *len = (size_t)n;
    return b;
}

static void writefile(const char *path, const uint8_t *b, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        exit(125);
    }
    if (n && fwrite(b, 1, n, f) != n) {
        perror("fwrite");
        exit(125);
    }
    fclose(f);
}

static void load_named(const char *spec, int writable, int is_dir)
{
    const char *eq = strchr(spec, '=');
    if (nfiles >= MAXFILES) {
        fprintf(stderr, "cmdsim: too many files\n");
        exit(125);
    }
    File *f = &files[nfiles];
    memset(f, 0, sizeof *f);
    if (!eq)
        eq = spec + strlen(spec);
    size_t nl = (size_t)(eq - spec);
    if (nl >= sizeof f->name)
        nl = sizeof f->name - 1;
    memcpy(f->name, spec, nl);
    f->name[nl] = 0;
    upper_name(f->name);
    f->is_dir = is_dir;
    f->present = 1;
    if (!is_dir) {
        if (writable) {
            FILE *probe = fopen(eq + 1, "rb");
            if (probe) {
                fclose(probe);
                f->data = readfile(eq + 1, &f->len);
                f->cap = f->len > 64 ? f->len : 64;
                if (f->cap > f->len)
                    f->data = xrealloc(f->data, f->cap);
            } else {
                f->data = xrealloc(NULL, 64);
                f->cap = 64;
                f->len = 0;
            }
        } else {
            f->data = readfile(eq + 1, &f->len);
            f->cap = f->len;
        }
    }
    nfiles++;
}

static int split_ints(const char *spec, long *v, int n, int base)
{
    const char *p = spec;
    for (int i = 0; i < n; i++) {
        char *end;
        v[i] = strtol(p, &end, base);
        if (end == p)
            return 0;
        if (i == n - 1) {
            if (*end)
                return 0;
        } else {
            if (*end != ':')
                return 0;
            p = end + 1;
        }
    }
    return 1;
}

static int add_name_err(NameErr *arr, int *n, const char *spec)
{
    const char *colon = strchr(spec, ':');
    if (!colon || colon == spec || *n >= MAXERRRULES)
        return 0;
    size_t nl = (size_t)(colon - spec);
    if (nl >= sizeof arr[*n].name)
        return 0;
    memcpy(arr[*n].name, spec, nl);
    arr[*n].name[nl] = 0;
    upper_name(arr[*n].name);
    char *end;
    long code = strtol(colon + 1, &end, 0);
    if (end == colon + 1 || *end || code < 0 || code > 255)
        return 0;
    arr[*n].code = (uint8_t)code;
    (*n)++;
    return 1;
}

static int parse_fd_pair(const char *spec, long *v)
{
    return split_ints(spec, v, 2, 0) || split_ints(spec, v, 2, 10);
}

static int hex_nibble(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int parse_hex_fixed(const char *s, uint8_t *out, size_t n)
{
    if (strlen(s) != n * 2)
        return 0;
    for (size_t i = 0; i < n; i++) {
        int hi = hex_nibble(s[2 * i]);
        int lo = hex_nibble(s[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return 0;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 1;
}

static uint8_t *parse_hex_alloc(const char *s, size_t *out_len)
{
    size_t len = strlen(s);
    if ((len & 1) || len == 0)
        return NULL;
    uint8_t *buf = xrealloc(NULL, len / 2);
    if (!parse_hex_fixed(s, buf, len / 2)) {
        free(buf);
        return NULL;
    }
    *out_len = len / 2;
    return buf;
}

static int parse_ttygeo(const char *spec, long *fd, long *cols, long *rows)
{
    const char *colon = strchr(spec, ':');
    if (!colon || colon == spec)
        return 0;
    const char *x = strchr(colon + 1, 'x');
    if (!x)
        x = strchr(colon + 1, 'X');
    if (!x)
        return 0;
    char *e1, *e2, *e3;
    *fd = strtol(spec, &e1, 0);
    *cols = strtol(colon + 1, &e2, 10);
    *rows = strtol(x + 1, &e3, 10);
    if (e1 != colon || e2 == colon + 1 || e2 != x || e3 == x + 1 ||
        *e3)
        return 0;
    return *fd >= 0 && *fd < MAXFDS && *cols >= 0 && *cols <= 255 &&
           *rows >= 0 && *rows <= 255;
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr,
                "usage: cmdsim_a2_3188 BIN IN OUT ERR MAXCYCLES "
                "[--arg A] [--rfile N=P] [--wfile N=P] [--dir N] "
                "[--in-fd FD:P] [--fdstat FD:TYPE] [--ttygeo FD:CxR] "
                "[--ttygeo-fail FD] [--open-error N:CODE] "
                "[--read-error N:CODE] [--write-error N:CODE] "
                "[--read-error-fd FD:CODE] [--write-error-fd FD:CODE] "
                "[--read-chunk FD:N] [--write-chunk FD:N] "
                "[--env NAME=VALUE] [--bank-id N] [--tick-step N] "
                "[--poll-ready MASK] [--net-op OP:RET] [--net-error OP:CODE] "
                "[--net-stats IRQS:OVERRUNS:DROPS:HOLDER] [--net-avail N] "
                "[--pstat PID:STATE:PARENT] [--pstat-path PATH] "
                "[--kstat-sys HEX] [--kstat-sys-error CODE] "
                "[--kstat-hw HEX] [--kstat-hw-error CODE] "
                "[--w5100 SLOT:HEX72] [--w5100page SLOT:PAGE:HEX72] [--sock-read HEX] [--poke ADDR:HEX] "
                "[--log-io] [--log PATH]\n");
        return 125;
    }
    for (int i = 0; i < MAXFDS; i++) {
        fdstat_override[i] = -1;
        tty_cols[i] = 80;
        tty_rows[i] = 24;
        tty_mode[i] = 3;
        read_err_fd[i] = -1;
        write_err_fd[i] = -1;
        read_chunk[i] = -1;
        write_chunk[i] = -1;
    }
    memset(net_op_mode, 0, sizeof net_op_mode);
    memset(net_op_val, 0, sizeof net_op_val);
    memset(net_stats, 0, sizeof net_stats);
    memset(kstat_sys, 0, sizeof kstat_sys);
    memset(kstat_hw, 0, sizeof kstat_hw);
    memset(w5100_mem, 0, sizeof w5100_mem);
    memset(w5100_regs, 0, sizeof w5100_regs);
    const char *binpath = argv[1];
    const char *inpath = argv[2];
    out_path = argv[3];
    err_path = argv[4];
    long maxcycles = atol(argv[5]);
    if (maxcycles <= 0) {
        fprintf(stderr, "cmdsim: bad maxcycles\n");
        return 125;
    }
    const char *args[MAXARGS];
    int nargs = 0;
    const char *log_path = NULL;
    for (int i = 6; i < argc; i++) {
        if (!strcmp(argv[i], "--arg") && i + 1 < argc) {
            if (nargs >= MAXARGS) {
                fprintf(stderr, "cmdsim: too many args\n");
                return 125;
            }
            args[nargs++] = argv[++i];
        } else if (!strcmp(argv[i], "--rfile") && i + 1 < argc) {
            load_named(argv[++i], 0, 0);
        } else if (!strcmp(argv[i], "--wfile") && i + 1 < argc) {
            load_named(argv[++i], 1, 0);
        } else if (!strcmp(argv[i], "--dir") && i + 1 < argc) {
            load_named(argv[++i], 0, 1);
        } else if (!strcmp(argv[i], "--in-fd") && i + 1 < argc) {
            const char *spec = argv[++i];
            const char *colon = strchr(spec, ':');
            if (!colon || colon == spec || !colon[1]) {
                fprintf(stderr, "cmdsim: bad --in-fd %s\n", spec);
                return 125;
            }
            char fdbuf[16];
            size_t nl = (size_t)(colon - spec);
            if (nl >= sizeof fdbuf)
                return 125;
            memcpy(fdbuf, spec, nl);
            fdbuf[nl] = 0;
            char *end;
            long fd = strtol(fdbuf, &end, 0);
            if (*end || fd < 0 || fd >= MAXFDS) {
                fprintf(stderr, "cmdsim: bad --in-fd %s\n", spec);
                return 125;
            }
            fd_in_path[fd] = colon + 1;
        } else if (!strcmp(argv[i], "--fdstat") && i + 1 < argc) {
            long v[2];
            if (!parse_fd_pair(argv[++i], v) || v[0] < 0 ||
                v[0] >= MAXFDS || v[1] < 0 || v[1] > 255) {
                fprintf(stderr, "cmdsim: bad --fdstat %s\n", argv[i]);
                return 125;
            }
            fdstat_override[v[0]] = (int)v[1];
        } else if (!strcmp(argv[i], "--ttygeo") && i + 1 < argc) {
            long fd, cols, rows;
            if (!parse_ttygeo(argv[++i], &fd, &cols, &rows)) {
                fprintf(stderr, "cmdsim: bad --ttygeo %s\n", argv[i]);
                return 125;
            }
            tty_cols[fd] = (int)cols;
            tty_rows[fd] = (int)rows;
            ttygeo_fail[fd] = 0;
        } else if (!strcmp(argv[i], "--ttygeo-fail") && i + 1 < argc) {
            long fd;
            if (!split_ints(argv[++i], &fd, 1, 0) || fd < 0 ||
                fd >= MAXFDS) {
                fprintf(stderr, "cmdsim: bad --ttygeo-fail %s\n",
                        argv[i]);
                return 125;
            }
            ttygeo_fail[fd] = 1;
        } else if (!strcmp(argv[i], "--create-error") && i + 1 < argc) {
            if (!add_name_err(create_errs, &n_create_errs, argv[++i])) {
                fprintf(stderr, "cmdsim: bad --create-error %s\n",
                        argv[i]);
                return 125;
            }
        } else if (!strcmp(argv[i], "--unlink-error") && i + 1 < argc) {
            if (!add_name_err(unlink_errs, &n_unlink_errs, argv[++i])) {
                fprintf(stderr, "cmdsim: bad --unlink-error %s\n",
                        argv[i]);
                return 125;
            }
        } else if (!strcmp(argv[i], "--open-error") && i + 1 < argc) {
            if (!add_name_err(open_errs, &n_open_errs, argv[++i])) {
                fprintf(stderr, "cmdsim: bad --open-error %s\n", argv[i]);
                return 125;
            }
        } else if (!strcmp(argv[i], "--read-error") && i + 1 < argc) {
            if (!add_name_err(read_errs, &n_read_errs, argv[++i])) {
                fprintf(stderr, "cmdsim: bad --read-error %s\n", argv[i]);
                return 125;
            }
        } else if (!strcmp(argv[i], "--write-error") && i + 1 < argc) {
            if (!add_name_err(write_errs, &n_write_errs, argv[++i])) {
                fprintf(stderr, "cmdsim: bad --write-error %s\n",
                        argv[i]);
                return 125;
            }
        } else if (!strcmp(argv[i], "--read-error-fd") && i + 1 < argc) {
            long v[2];
            if (!parse_fd_pair(argv[++i], v) || v[0] < 0 ||
                v[0] >= MAXFDS || v[1] < 0 || v[1] > 255) {
                fprintf(stderr, "cmdsim: bad --read-error-fd %s\n",
                        argv[i]);
                return 125;
            }
            read_err_fd[v[0]] = (int)v[1];
        } else if (!strcmp(argv[i], "--write-error-fd") &&
                   i + 1 < argc) {
            long v[2];
            if (!parse_fd_pair(argv[++i], v) || v[0] < 0 ||
                v[0] >= MAXFDS || v[1] < 0 || v[1] > 255) {
                fprintf(stderr, "cmdsim: bad --write-error-fd %s\n",
                        argv[i]);
                return 125;
            }
            write_err_fd[v[0]] = (int)v[1];
        } else if (!strcmp(argv[i], "--read-chunk") && i + 1 < argc) {
            long v[2];
            if (!parse_fd_pair(argv[++i], v) || v[0] < 0 ||
                v[0] >= MAXFDS || v[1] < 1 || v[1] > 32767) {
                fprintf(stderr, "cmdsim: bad --read-chunk %s\n", argv[i]);
                return 125;
            }
            read_chunk[v[0]] = (int)v[1];
        } else if (!strcmp(argv[i], "--write-chunk") && i + 1 < argc) {
            long v[2];
            if (!parse_fd_pair(argv[++i], v) || v[0] < 0 ||
                v[0] >= MAXFDS || v[1] < 1 || v[1] > 32767) {
                fprintf(stderr, "cmdsim: bad --write-chunk %s\n",
                        argv[i]);
                return 125;
            }
            write_chunk[v[0]] = (int)v[1];
        } else if (!strcmp(argv[i], "--clock") && i + 1 < argc) {
            const char *h = argv[++i];
            for (int k = 0; k < 4; k++) {
                unsigned v;
                if (sscanf(h + 2 * k, "%2x", &v) != 1) {
                    fprintf(stderr, "cmdsim: bad --clock %s\n", h);
                    return 125;
                }
                clockbuf[k] = (uint8_t)v;
            }
        } else if (!strcmp(argv[i], "--env") && i + 1 < argc) {
            const char *spec = argv[++i];
            if (nenv >= 32 || !strchr(spec, '=') || spec[0] == '=') {
                fprintf(stderr, "cmdsim: bad --env %s\n", spec);
                return 125;
            }
            envs[nenv++] = spec;
        } else if (!strcmp(argv[i], "--bank-id") && i + 1 < argc) {
            long v;
            if (!split_ints(argv[++i], &v, 1, 0) || v < 0 || v > 255) {
                fprintf(stderr, "cmdsim: bad --bank-id %s\n", argv[i]);
                return 125;
            }
            bank_id = (uint8_t)v;
        } else if (!strcmp(argv[i], "--tick-step") && i + 1 < argc) {
            long v;
            if (!split_ints(argv[++i], &v, 1, 0) || v < 0 || v > 1000000) {
                fprintf(stderr, "cmdsim: bad --tick-step %s\n", argv[i]);
                return 125;
            }
            tick_step = (uint32_t)v;
        } else if (!strcmp(argv[i], "--poll-ready") && i + 1 < argc) {
            long v;
            if (!split_ints(argv[++i], &v, 1, 0) || v < 0 || v > 255) {
                fprintf(stderr, "cmdsim: bad --poll-ready %s\n", argv[i]);
                return 125;
            }
            poll_ready = (uint8_t)v;
        } else if (!strcmp(argv[i], "--net-op") && i + 1 < argc) {
            long v[2];
            if (!split_ints(argv[++i], v, 2, 0) || v[0] < 0 ||
                v[0] > 255 || v[1] < 0 || v[1] > 255) {
                fprintf(stderr, "cmdsim: bad --net-op %s\n", argv[i]);
                return 125;
            }
            net_op_mode[v[0]] = 1;
            net_op_val[v[0]] = (uint8_t)v[1];
        } else if (!strcmp(argv[i], "--net-error") && i + 1 < argc) {
            long v[2];
            if (!split_ints(argv[++i], v, 2, 0) || v[0] < 0 ||
                v[0] > 255 || v[1] < 0 || v[1] > 255) {
                fprintf(stderr, "cmdsim: bad --net-error %s\n", argv[i]);
                return 125;
            }
            net_op_mode[v[0]] = 2;
            net_op_val[v[0]] = (uint8_t)v[1];
        } else if (!strcmp(argv[i], "--net-stats") && i + 1 < argc) {
            long v[4];
            if (!split_ints(argv[++i], v, 4, 10) || v[0] < 0 ||
                v[0] > 65535 || v[1] < 0 || v[1] > 65535 ||
                v[2] < 0 || v[2] > 65535 || v[3] < 0 || v[3] > 255) {
                fprintf(stderr, "cmdsim: bad --net-stats %s\n", argv[i]);
                return 125;
            }
            net_stats[0] = (uint8_t)(v[0] & 0xFF);
            net_stats[1] = (uint8_t)((v[0] >> 8) & 0xFF);
            net_stats[2] = (uint8_t)(v[1] & 0xFF);
            net_stats[3] = (uint8_t)((v[1] >> 8) & 0xFF);
            net_stats[4] = (uint8_t)(v[2] & 0xFF);
            net_stats[5] = (uint8_t)((v[2] >> 8) & 0xFF);
            net_stats[6] = (uint8_t)v[3];
            net_op_mode[5] = 1;
            net_op_val[5] = 0;
        } else if (!strcmp(argv[i], "--net-avail") && i + 1 < argc) {
            long v;
            if (!split_ints(argv[++i], &v, 1, 0) || v < 0 || v > 255) {
                fprintf(stderr, "cmdsim: bad --net-avail %s\n", argv[i]);
                return 125;
            }
            net_op_mode[1] = 1;
            net_op_val[1] = (uint8_t)v;
        } else if (!strcmp(argv[i], "--pstat") && i + 1 < argc) {
            long v[3];
            if (!split_ints(argv[++i], v, 3, 0) || v[0] < 0 ||
                v[0] > 255 || v[1] < 0 || v[1] > 255 ||
                v[2] < 0 || v[2] > 255) {
                fprintf(stderr, "cmdsim: bad --pstat %s\n", argv[i]);
                return 125;
            }
            pstat_pid = (uint8_t)v[0];
            pstat_state = (uint8_t)v[1];
            pstat_parent = (uint8_t)v[2];
        } else if (!strcmp(argv[i], "--pstat-path") && i + 1 < argc) {
            const char *p = argv[++i];
            if (strlen(p) >= sizeof pstat_path) {
                fprintf(stderr, "cmdsim: bad --pstat-path %s\n", p);
                return 125;
            }
            strcpy(pstat_path, p);
            have_pstat_path = 1;
        } else if (!strcmp(argv[i], "--kstat-sys") && i + 1 < argc) {
            if (!parse_hex_fixed(argv[++i], kstat_sys, 50)) {
                fprintf(stderr, "cmdsim: bad --kstat-sys %s\n", argv[i]);
                return 125;
            }
            kstat_sys_mode = 1;
        } else if (!strcmp(argv[i], "--kstat-sys-error") &&
                   i + 1 < argc) {
            long v;
            if (!split_ints(argv[++i], &v, 1, 0) || v < 0 || v > 255) {
                fprintf(stderr, "cmdsim: bad --kstat-sys-error %s\n",
                        argv[i]);
                return 125;
            }
            kstat_sys_mode = 2;
            kstat_sys_err = (uint8_t)v;
        } else if (!strcmp(argv[i], "--kstat-hw") && i + 1 < argc) {
            if (!parse_hex_fixed(argv[++i], kstat_hw, 16)) {
                fprintf(stderr, "cmdsim: bad --kstat-hw %s\n", argv[i]);
                return 125;
            }
            kstat_hw_mode = 1;
        } else if (!strcmp(argv[i], "--kstat-hw-error") &&
                   i + 1 < argc) {
            long v;
            if (!split_ints(argv[++i], &v, 1, 0) || v < 0 || v > 255) {
                fprintf(stderr, "cmdsim: bad --kstat-hw-error %s\n",
                        argv[i]);
                return 125;
            }
            kstat_hw_mode = 2;
            kstat_hw_err = (uint8_t)v;
        } else if (!strcmp(argv[i], "--w5100") && i + 1 < argc) {
            const char *spec = argv[++i];
            const char *colon = strchr(spec, ':');
            uint8_t raw[72];
            if (!colon || colon == spec) {
                fprintf(stderr, "cmdsim: bad --w5100 %s\n", spec);
                return 125;
            }
            char *end;
            long slot = strtol(spec, &end, 0);
            if (end != colon || slot < 1 || slot > 7 ||
                !parse_hex_fixed(colon + 1, raw, sizeof raw)) {
                fprintf(stderr, "cmdsim: bad --w5100 %s\n", spec);
                return 125;
            }
            memset(w5100_mem, 0, sizeof w5100_mem);
            for (int s = 0; s < 4; s++)
                for (int k = 0; k < 18; k++)
                    w5100_mem[(4 + s) * 256 + k] = raw[s * 18 + k];
            w5100_slot = (uint8_t)slot;
            w5100_ptr = 0;
            memset(w5100_regs, 0, sizeof w5100_regs);
            w5100_enable = 1;
        } else if (!strcmp(argv[i], "--w5100page") && i + 1 < argc) {
            /* SLOT:PAGE:HEX144 -- load the four 18-byte socket fixtures at
             * register pages PAGE..PAGE+3 (A2-3479 negative mutation: fake
             * socket state at page 0 must not be read as socket 0). */
            const char *spec = argv[++i];
            const char *colon = strchr(spec, ':');
            const char *colon2 = colon ? strchr(colon + 1, ':') : NULL;
            uint8_t raw[72];
            if (!colon || !colon2 || colon == spec) {
                fprintf(stderr, "cmdsim: bad --w5100page %s\n", spec);
                return 125;
            }
            char *end;
            long slot = strtol(spec, &end, 0);
            long page = strtol(colon + 1, &end, 0);
            if (end != colon2 || slot < 1 || slot > 7 || page < 0 || page > 4 ||
                !parse_hex_fixed(colon2 + 1, raw, sizeof raw)) {
                fprintf(stderr, "cmdsim: bad --w5100page %s\n", spec);
                return 125;
            }
            memset(w5100_mem, 0, sizeof w5100_mem);
            for (int s = 0; s < 4; s++)
                for (int k = 0; k < 18; k++)
                    w5100_mem[(page + s) * 256 + k] = raw[s * 18 + k];
            w5100_slot = (uint8_t)slot;
            w5100_ptr = 0;
            memset(w5100_regs, 0, sizeof w5100_regs);
            w5100_enable = 1;
        } else if (!strcmp(argv[i], "--sock-read") && i + 1 < argc) {
            size_t n = 0;
            uint8_t *b = parse_hex_alloc(argv[++i], &n);
            if (!b) {
                fprintf(stderr, "cmdsim: bad --sock-read %s\n", argv[i]);
                return 125;
            }
            free(sock_read_data);
            sock_read_data = b;
            sock_read_len = n;
            sock_read_pos = 0;
        } else if (!strcmp(argv[i], "--poke") && i + 1 < argc) {
            const char *spec = argv[++i];
            const char *colon = strchr(spec, ':');
            if (!colon || colon == spec || npokes >= 64) {
                fprintf(stderr, "cmdsim: bad --poke %s\n", spec);
                return 125;
            }
            char *end;
            long addr = strtol(spec, &end, 0);
            size_t n = 0;
            uint8_t *b = end == colon ? parse_hex_alloc(colon + 1, &n) : NULL;
            if (!b || addr < 0 || addr > 0xFFFF || n > (size_t)(0x10000 - addr)) {
                free(b);
                fprintf(stderr, "cmdsim: bad --poke %s\n", spec);
                return 125;
            }
            pokes[npokes].addr = (uint16_t)addr;
            pokes[npokes].data = b;
            pokes[npokes].len = n;
            npokes++;
        } else if (!strcmp(argv[i], "--log-io")) {
            log_io = 1;
        } else if (!strcmp(argv[i], "--log") && i + 1 < argc) {
            log_path = argv[++i];
        } else {
            fprintf(stderr, "cmdsim: bad option %s\n", argv[i]);
            return 125;
        }
    }
    if (log_path) {
        logf = fopen(log_path, "w");
        if (!logf) {
            perror(log_path);
            return 125;
        }
    }
    if (strcmp(inpath, "-") && fd_in_path[0] == NULL)
        fd_in[0] = readfile(inpath, &fd_in_len[0]);
    for (int fd = 0; fd < MAXFDS; fd++)
        if (fd_in_path[fd] != NULL)
            fd_in[fd] = readfile(fd_in_path[fd], &fd_in_len[fd]);

    size_t binlen;
    uint8_t *bin = readfile(binpath, &binlen);
    if (binlen == 0 || LOAD_BASE + binlen > 0xBF00) {
        fprintf(stderr, "cmdsim: binary size %zu out of window\n", binlen);
        return 125;
    }
    memcpy(ram + LOAD_BASE, bin, binlen);
    fds[0].open = fds[1].open = fds[2].open = 1;

    ram[0x0200] = (uint8_t)nargs;
    uint16_t sp = 0x0300;
    for (int i = 0; i < nargs; i++) {
        wrw((uint16_t)(0x0201 + 2 * i), sp);
        for (const unsigned char *s = (const unsigned char *)args[i]; *s;
             s++) {
            if (sp >= LOAD_BASE) {
                fprintf(stderr, "cmdsim: argv staging overflows $0800\n");
                return 125;
            }
            ram[sp++] = (uint8_t)(*s | 0x80);
        }
        if (sp >= LOAD_BASE) {
            fprintf(stderr, "cmdsim: argv staging overflows $0800\n");
            return 125;
        }
        ram[sp++] = 0;
    }
    {
        uint16_t blk = (uint16_t)(0x0201 + 2 * nargs);
        uint16_t envp_end = (uint16_t)(blk + 1 + 2 * (nenv + 1));
        if (envp_end >= 0x0300) {
            fprintf(stderr, "cmdsim: argv+env staging overflows $0300\n");
            return 125;
        }
        ram[blk] = (uint8_t)nenv;
        uint16_t esp = sp;
        if (esp < envp_end)
            esp = envp_end;
        for (int i = 0; i < nenv; i++) {
            wrw((uint16_t)(blk + 1 + 2 * i), esp);
            for (const unsigned char *s = (const unsigned char *)envs[i];
                 *s; s++) {
                if (esp >= LOAD_BASE) {
                    fprintf(stderr, "cmdsim: env staging overflows $0800\n");
                    return 125;
                }
                ram[esp++] = (uint8_t)(*s | 0x80);
            }
            if (esp >= LOAD_BASE) {
                fprintf(stderr, "cmdsim: env staging overflows $0800\n");
                return 125;
            }
            ram[esp++] = 0;
        }
        wrw((uint16_t)(blk + 1 + 2 * nenv), 0);
    }
    ram[0xFF2E] = bank_id;
    for (int i = 0; i < npokes; i++)
        memcpy(ram + pokes[i].addr, pokes[i].data, pokes[i].len);

    uint8_t stub[] = {0x48, 0xAD, 0x02, 0xFE, 0xC9, 0x01, 0x68,
                      0xAE, 0x01, 0xFE, 0xAD, 0x00, 0xFE, 0x60};
    memcpy(ram + STUB_PC, stub, sizeof stub);
    uint8_t initstub[] = {0x58, 0xA2, 0xFF, 0x9A, 0x4C, 0x00, 0x08};
    memcpy(ram + INIT_PC, initstub, sizeof initstub);
    ram[0xFFFC] = INIT_PC & 0xFF;
    ram[0xFFFD] = INIT_PC >> 8;

    cpu = vrEmu6502New(CPU_W65C02, shim_read, shim_write);
    if (!cpu) {
        fprintf(stderr, "cmdsim: no cpu\n");
        return 125;
    }
    vrEmu6502Reset(cpu);
    long cycles = 0;
    int trace = getenv("CMDSIM_TRACE") != NULL;
    while (cycles < maxcycles) {
        if (trace && cycles && cycles % 100000 == 0)
            fprintf(stderr, "CYC %ld pc=%04X\n", cycles,
                    vrEmu6502GetPC(cpu));
        if (vrEmu6502GetPC(cpu) == SYSCALL_PC) {
            do_syscall();
            if (guest_status >= 0)
                break;
            ram[MB_A] = ret_a;
            ram[MB_X] = ret_x;
            ram[MB_C] = ret_carry ? 1 : 0;
            vrEmu6502SetPC(cpu, STUB_PC);
        }
        vrEmu6502Tick(cpu);
        cycles++;
    }
    writefile(out_path, out_data, out_len);
    writefile(err_path, err_data, err_len);
    for (int i = 6; i < argc; i++) {
        if (!strcmp(argv[i], "--wfile") && i + 1 < argc) {
            const char *spec = argv[++i];
            const char *eq = strchr(spec, '=');
            char name[512];  /* A2-3724: host-side lookup must represent >191 B list-line names */
            size_t nl = eq ? (size_t)(eq - spec) : strlen(spec);
            if (nl >= sizeof name)
                nl = sizeof name - 1;
            memcpy(name, spec, nl);
            name[nl] = 0;
            upper_name(name);
            int idx = find_file(name);
            if (idx >= 0 && eq)
                writefile(eq + 1, files[idx].data, files[idx].len);
        }
    }
    logline("exit status=%d cycles=%ld syscalls=%ld", guest_status, cycles,
            syscall_count);
    if (logf)
        fclose(logf);
    fprintf(stderr, "cmdsim: cycles=%ld syscalls=%ld status=%d pc=%04X\n",
            cycles, syscall_count, guest_status, vrEmu6502GetPC(cpu));
    if (guest_status < 0)
        return 124;
    return guest_status;
}
