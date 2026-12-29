/*
 * cmdsim_a2_4144 -- deterministic HOST runner for the shipped 65C02
 * crtblank.bin and mshwrap.bin guest binaries (A2-4135, A2-4144).
 *
 * Loads an LLVM-MOS maux flat binary at $0800, boots it with the maux
 * startup block (argc $0200, argv $0201, env block after argv) plus the
 * $FF00 syscall shim below, and runs at 1 instruction = 1 cycle on a
 * 65C02 (vrEmu6502).  It is a narrow behavioral fixture for the
 * crtblank/mshwrap guest paths: MLI file calls (CREAT/UNLINK/OPEN/READ/
 * WRITE/CLOSE/SETEOF/GETMARK/SETMARK/GFI/pfx), SYS_POLL with scripted
 * prompt/EOF/SIGUSR1 events, SYS_TICK, SYS_KILL (raw and libc),
 * SYS_SIGNAL/SIGPEND, SYS_SPAWN/WAITJOB, SYS_DUP2, SYS_TTYGEO/TTYMODE/
 * TCSETFG, SYS_FDSTAT, SYS_PSTAT/CLOCK/KSTAT (zeros), SYS_CRED and
 * SYS_EXIT.  Unimplemented calls print a diagnostic and return error
 * 0x45 so a missing shim fails loudly instead of passing silently.
 *
 * Usage:
 *   cmdsim_a2_4144 BIN OUT ERR MAXCYCLES [options]
 *
 * Options:
 *   --arg S               guest argv entry (repeat; argv[0] is staged here)
 *   --env NAME=VALUE      guest environment entry (repeat)
 *   --rfile NAME=PATH     read-only existing file fixture
 *   --wfile NAME=PATH     read/write existing file fixture (empty if missing)
 *   --wnew NAME=PATH      read/write file fixture initially absent
 *   --dir NAME            directory entry
 *   --fdstat FD:TYPE      maux_fdstat override (e.g. 3:0x86 / 4:0x8A)
 *   --ttygeo FD:CxR       SYS_TTYGEO result (default fail EINVAL)
 *   --ttygeo-fail FD      SYS_TTYGEO fails for FD
 *   --poke ADDR:VALUE     RAM byte patch applied after load (e.g. 0xC01A:0x80)
 *   --bank-id N           BANK_ID ($FF2E, getpid) value (default 1)
 *   --tick-start N        initial 60 Hz tick value (default 0)
 *   --tick-step N         SYS_TICK increment (default 1)
 *   --poll-at N:MODE[:ARG] scripted SYS_POLL call N (1-based):
 *                            ready[:MASK]   return ready mask (default 1)
 *                            eof[:MASK]     console EOF, return mask (default 1)
 *                            usr1:TICK      set tick, hold SIGUSR1, ERR_INTR
 *                          an unscripted nonzero deadline returns 0 (timeout)
 *   --kill-rule PID:CODE  SYS_KILL override (CODE 0 = success, else error)
 *   --create-error NAME:CODE / --unlink-error NAME:CODE
 *   --open-error NAME:CODE / --read-error NAME:CODE
 *   --write-error NAME:CODE / --read-error-fd FD:CODE
 *   --write-error-fd FD:CODE
 *   --read-chunk N / --write-chunk N  cap per READ/WRITE transfer
 *   --eagain-fd FD        fd 3+ returns ERR_AGAIN (0xE4) instead of EOF
 *   --log PATH            write guest-visible event log
 *   --log-io              include READ/WRITE byte transfers in the log
 *
 * Exit status is the guest SYS_EXIT byte; 124 = cycle cap, 125 = harness.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vrEmu6502.h"

#define LOAD_BASE 0x0800u
#define SYSCALL_PC 0xFF00u
#define STUB_PC 0xFFE0u
#define MB_A 0xFE00u
#define MB_X 0xFE01u
#define MB_C 0xFE02u
#define INIT_PC 0xFE10u
#define MAXFDS 8
#define MAXFILES 16
#define MAXARGS 64
#define MAXENV 16
#define MAXERRRULES 16
#define MAXPOLLEV 32
#define POLL_MAX_N 1000
#define MAXKILL 16
#define MAXPOKE 16
#define MAXCHILD 8
#define NSIG 16

#define ERR_NOMEM 0xE0u
#define ERR_INVAL 0xE1u
#define ERR_NOSYS 0xE2u
#define ERR_CHILD 0xE3u
#define ERR_AGAIN 0xE4u
#define ERR_SRCH 0xE7u
#define ERR_INTR 0xE8u
#define ERR_EOF 0x4Cu
#define FD_DEV_BASE 0x80

static uint8_t ram[65536];
static VrEmu6502 *cpu;

typedef struct {
    char name[64];
    uint8_t *data;
    size_t len, cap;
    int present, is_dir, writable;
    char host[512];
    int have_host;
} File;

typedef struct {
    int open, fileidx, writable;
    size_t pos;
} Fd;

typedef struct { char name[64]; uint8_t code; } NameErr;
typedef struct { int pid; uint8_t code; } KillRule;
typedef struct { int n, mode; unsigned arg; } PollEv;
typedef struct { uint16_t addr; uint8_t val; } Poke;
typedef struct { int pid, state; uint8_t kind, code; } Child;

static File files[MAXFILES];
static int nfiles;
static Fd fds[MAXFDS];
static NameErr create_errs[MAXERRRULES], unlink_errs[MAXERRRULES];
static NameErr open_errs[MAXERRRULES], read_errs[MAXERRRULES];
static NameErr write_errs[MAXERRRULES];
static int n_create_err, n_unlink_err, n_open_err, n_read_err, n_write_err;
static int read_err_fd[MAXFDS], write_err_fd[MAXFDS];
static int eagain_fd[MAXFDS];
static int fdstat_override[MAXFDS];
static int ttygeo_fail[MAXFDS];
static int tty_cols[MAXFDS], tty_rows[MAXFDS];
static int tty_mode[MAXFDS];
static PollEv poll_ev[MAXPOLLEV];
static int npoll_ev, poll_count;
static int have_poll_at[POLL_MAX_N + 1];
static KillRule kill_rules[MAXKILL];
static int nkill_rules;
static Poke pokes[MAXPOKE];
static int npokes;
static Child children[MAXCHILD];
static int next_pid = 2;
static char arg_buf[MAXARGS][256];
static int argc_guest;
static char env_buf[MAXENV][128];
static int nenv_guest;
static uint32_t tick_value, tick_step = 1;
static int bank_id = 1;
static int console_eof;
static uint8_t sig_action[NSIG];
static unsigned sig_pending;
static int read_chunk, write_chunk;
static int log_io;
static FILE *logf;
static int guest_status = -1;
static long syscall_count;
static uint8_t *out_data, *err_data;
static size_t out_len, out_cap, err_len, err_cap;

static void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        fprintf(stderr, "cmdsim_a2_4144: out of memory\n");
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
    return (uint16_t)(ram[a] | ((uint16_t)ram[(uint16_t)(a + 1)] << 8));
}

static void wrw(uint16_t a, uint16_t v)
{
    ram[a] = (uint8_t)(v & 0xFFu);
    ram[(uint16_t)(a + 1)] = (uint8_t)(v >> 8);
}

static uint32_t rd24(uint16_t a)
{
    return (uint32_t)ram[a] | ((uint32_t)ram[(uint16_t)(a + 1)] << 8) |
           ((uint32_t)ram[(uint16_t)(a + 2)] << 16);
}

static uint32_t rd32(uint16_t a)
{
    return rd24(a) | ((uint32_t)ram[(uint16_t)(a + 3)] << 24);
}

static void wr32(uint16_t a, uint32_t v)
{
    ram[a] = (uint8_t)v;
    ram[(uint16_t)(a + 1)] = (uint8_t)(v >> 8);
    ram[(uint16_t)(a + 2)] = (uint8_t)(v >> 16);
    ram[(uint16_t)(a + 3)] = (uint8_t)(v >> 24);
}

static void logline(const char *fmt, ...)
{
    va_list ap;

    if (!logf)
        return;
    va_start(ap, fmt);
    vfprintf(logf, fmt, ap);
    va_end(ap);
    fputc('\n', logf);
}

static uint8_t ret_a, ret_x;
static int ret_carry;

static void sys_ok(void)
{
    ret_a = 0;
    ret_x = 0;
    ret_carry = 0;
}

static void sys_ok_a(uint8_t a)
{
    ret_a = a;
    ret_x = 0;
    ret_carry = 0;
}

static void sys_err(uint8_t e)
{
    ret_a = e;
    ret_x = 0;
    ret_carry = 1;
}

/* Count-prefixed MLI pathname at guest parm -> uppercase basename. */
static void mli_path(uint16_t parm, char *dst, size_t cap)
{
    uint8_t n = ram[parm];
    size_t i, o = 0;

    for (i = 0; i < n; ++i) {
        uint8_t c = ram[(uint16_t)(parm + 1 + i)] & 0x7Fu;
        if (c == '/') {
            o = 0;
            continue;
        }
        if (o + 1 < cap)
            dst[o++] = (char)c;
    }
    dst[o] = 0;
    for (i = 0; dst[i]; ++i)
        if (dst[i] >= 'a' && dst[i] <= 'z')
            dst[i] = (char)(dst[i] - 32);
}

static void upper_name(char *s)
{
    for (; *s; ++s)
        if (*s >= 'a' && *s <= 'z')
            *s = (char)(*s - 32);
}

static int find_file(const char *name)
{
    int i;

    for (i = 0; i < nfiles; ++i)
        if (files[i].present && !strcmp(files[i].name, name))
            return i;
    return -1;
}

static int find_any_file(const char *name)
{
    int i;

    for (i = 0; i < nfiles; ++i)
        if (!strcmp(files[i].name, name))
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

static int find_name_err(const NameErr *arr, int n, const char *name)
{
    int i;

    for (i = 0; i < n; ++i)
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

static uint8_t *readfile(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    long n;
    uint8_t *b;

    if (!f) {
        perror(path);
        exit(125);
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        perror("fseek");
        exit(125);
    }
    n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) {
        perror("ftell");
        exit(125);
    }
    b = xrealloc(NULL, n > 0 ? (size_t)n : 1);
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

static void load_named(const char *spec, int writable, int is_dir, int absent)
{
    const char *eq = strchr(spec, '=');
    size_t nl;
    File *f;

    if (nfiles >= MAXFILES) {
        fprintf(stderr, "cmdsim_a2_4144: too many files\n");
        exit(125);
    }
    f = &files[nfiles];
    memset(f, 0, sizeof *f);
    if (!eq)
        eq = spec + strlen(spec);
    nl = (size_t)(eq - spec);
    if (nl >= sizeof f->name)
        nl = sizeof f->name - 1;
    memcpy(f->name, spec, nl);
    f->name[nl] = 0;
    upper_name(f->name);
    f->is_dir = is_dir;
    f->writable = writable;
    f->present = absent ? 0 : 1;
    if (is_dir) {
        nfiles++;
        return;
    }
    if (!eq || eq[0] != '=' || !eq[1]) {
        fprintf(stderr, "cmdsim_a2_4144: bad file fixture %s\n", spec);
        exit(125);
    }
    snprintf(f->host, sizeof f->host, "%s", eq + 1);
    f->have_host = 1;
    if (absent) {
        nfiles++;
        return;
    }
    if (writable) {
        FILE *probe = fopen(f->host, "rb");
        if (probe) {
            fclose(probe);
            f->data = readfile(f->host, &f->len);
            f->cap = f->len > 64 ? f->len : 64;
            if (f->cap > f->len)
                f->data = xrealloc(f->data, f->cap);
        } else {
            f->data = xrealloc(NULL, 64);
            f->cap = 64;
            f->len = 0;
        }
    } else {
        f->data = readfile(f->host, &f->len);
        f->cap = f->len;
    }
    nfiles++;
}

static int add_fd_file(int fileidx, int writable)
{
    int fd;

    for (fd = 3; fd < MAXFDS; ++fd) {
        if (!fds[fd].open) {
            fds[fd].open = 1;
            fds[fd].fileidx = fileidx;
            fds[fd].writable = writable;
            fds[fd].pos = 0;
            return fd;
        }
    }
    return -1;
}

static void guest_cstr(uint16_t addr, char *dst, size_t cap)
{
    size_t i = 0;

    while (i + 1 < cap) {
        uint8_t c = ram[(uint16_t)(addr + i)];
        if (!c)
            break;
        dst[i++] = (char)(c & 0x7Fu);
    }
    dst[i] = 0;
}

static int parse_u32(const char *s, unsigned long *out)
{
    char *e;
    unsigned long v;

    if (!s || !*s)
        return -1;
    errno = 0;
    v = strtoul(s, &e, 0);
    if (e == s || *e || errno)
        return -1;
    *out = v;
    return 0;
}

static int parse_pair(const char *spec, unsigned long *a, unsigned long *b)
{
    const char *colon = strchr(spec, ':');
    char buf[32];
    size_t nl;

    if (!colon || colon == spec)
        return -1;
    nl = (size_t)(colon - spec);
    if (nl >= sizeof buf)
        return -1;
    memcpy(buf, spec, nl);
    buf[nl] = 0;
    return (parse_u32(buf, a) == 0 && parse_u32(colon + 1, b) == 0) ? 0 : -1;
}

static void parse_name_err(const char *spec, NameErr *arr, int *n)
{
    const char *colon = strchr(spec, ':');
    unsigned long code;
    char name[64];
    size_t nl;

    if (!colon || *n >= MAXERRRULES ||
        parse_u32(colon + 1, &code) != 0 || code > 0xFF) {
        fprintf(stderr, "cmdsim_a2_4144: bad error fixture %s\n", spec);
        exit(125);
    }
    nl = (size_t)(colon - spec);
    if (!nl || nl >= sizeof name) {
        fprintf(stderr, "cmdsim_a2_4144: bad error fixture name %s\n", spec);
        exit(125);
    }
    memcpy(name, spec, nl);
    name[nl] = 0;
    upper_name(name);
    snprintf(arr[*n].name, sizeof arr[*n].name, "%s", name);
    arr[*n].code = (uint8_t)code;
    ++*n;
}

static void parse_poll_ev(const char *spec)
{
    char buf[64], *p, *parts[3];
    int nparts = 0;
    unsigned long n, arg = 0;

    if (strlen(spec) >= sizeof buf) {
        fprintf(stderr, "cmdsim_a2_4144: poll event too long\n");
        exit(125);
    }
    strcpy(buf, spec);
    p = buf;
    while (nparts < 3) {
        char *colon;
        parts[nparts++] = p;
        colon = strchr(p, ':');
        if (!colon)
            break;
        *colon = 0;
        p = colon + 1;
    }
    if (nparts < 2 || npoll_ev >= MAXPOLLEV ||
        parse_u32(parts[0], &n) != 0 || n < 1 || n > POLL_MAX_N) {
        fprintf(stderr, "cmdsim_a2_4144: bad --poll-at %s\n", spec);
        exit(125);
    }
    if (have_poll_at[n]) {
        fprintf(stderr, "cmdsim_a2_4144: duplicate poll event %lu\n", n);
        exit(125);
    }
    have_poll_at[n] = 1;
    poll_ev[npoll_ev].n = (int)n;
    if (!strcmp(parts[1], "ready")) {
        poll_ev[npoll_ev].mode = 0;
        arg = 1;
    } else if (!strcmp(parts[1], "eof")) {
        poll_ev[npoll_ev].mode = 1;
        arg = 1;
    } else if (!strcmp(parts[1], "usr1")) {
        poll_ev[npoll_ev].mode = 2;
        arg = 59;
    } else {
        fprintf(stderr, "cmdsim_a2_4144: bad --poll-at mode %s\n", spec);
        exit(125);
    }
    if (nparts == 3 && parse_u32(parts[2], &arg) != 0) {
        fprintf(stderr, "cmdsim_a2_4144: bad --poll-at arg %s\n", spec);
        exit(125);
    }
    poll_ev[npoll_ev].arg = (unsigned)arg;
    npoll_ev++;
}

static void parse_kill_rule(const char *spec)
{
    unsigned long pid, code;

    if (nkill_rules >= MAXKILL ||
        parse_pair(spec, &pid, &code) != 0 || pid > 255 || code > 0xFF) {
        fprintf(stderr, "cmdsim_a2_4144: bad --kill-rule %s\n", spec);
        exit(125);
    }
    kill_rules[nkill_rules].pid = (int)pid;
    kill_rules[nkill_rules].code = (uint8_t)code;
    nkill_rules++;
}

static void parse_poke(const char *spec)
{
    unsigned long addr, val;

    if (npokes >= MAXPOKE || parse_pair(spec, &addr, &val) != 0 ||
        addr > 0xFFFF || val > 0xFF) {
        fprintf(stderr, "cmdsim_a2_4144: bad --poke %s\n", spec);
        exit(125);
    }
    pokes[npokes].addr = (uint16_t)addr;
    pokes[npokes].val = (uint8_t)val;
    npokes++;
}

static void parse_fd_pair(const char *spec, int *fd, unsigned long *val,
                          const char *what)
{
    unsigned long f, v;

    if (parse_pair(spec, &f, &v) != 0 || f >= MAXFDS) {
        fprintf(stderr, "cmdsim_a2_4144: bad %s %s\n", what, spec);
        exit(125);
    }
    *fd = (int)f;
    *val = v;
}

static int parse_ttygeo(const char *spec, int *fd, int *cols, int *rows)
{
    const char *colon = strchr(spec, ':');
    const char *x;
    char buf[32], cbuf[32], rbuf[32];
    size_t nl, cl;
    unsigned long f, c, r;

    if (!colon || colon == spec)
        return 0;
    x = strchr(colon + 1, 'x');
    if (!x)
        x = strchr(colon + 1, 'X');
    if (!x)
        return 0;
    nl = (size_t)(colon - spec);
    cl = (size_t)(x - (colon + 1));
    if (nl >= sizeof buf || cl >= sizeof cbuf ||
        strlen(x + 1) >= sizeof rbuf || !cl)
        return 0;
    memcpy(buf, spec, nl);
    buf[nl] = 0;
    memcpy(cbuf, colon + 1, cl);
    cbuf[cl] = 0;
    snprintf(rbuf, sizeof rbuf, "%s", x + 1);
    if (parse_u32(buf, &f) != 0 || parse_u32(cbuf, &c) != 0 ||
        parse_u32(rbuf, &r) != 0 || f >= MAXFDS || c > 255 || r > 255)
        return 0;
    *fd = (int)f;
    *cols = (int)c;
    *rows = (int)r;
    return 1;
}

static int parse_options(int argc, char **argv)
{
    int i;

    for (i = 5; i < argc; ++i) {
        const char *a = argv[i];
        const char *v = (i + 1 < argc) ? argv[i + 1] : NULL;
        unsigned long u, u2;
        int fd, cols, rows;

        if (!strcmp(a, "--log-io")) {
            log_io = 1;
        } else if (!strcmp(a, "--arg") && v) {
            if (argc_guest >= MAXARGS || strlen(v) >= sizeof arg_buf[0]) {
                fprintf(stderr, "cmdsim_a2_4144: bad --arg\n");
                return 125;
            }
            strcpy(arg_buf[argc_guest++], v);
            ++i;
        } else if (!strcmp(a, "--env") && v) {
            if (nenv_guest >= MAXENV || !strchr(v, '=') ||
                strlen(v) >= sizeof env_buf[0]) {
                fprintf(stderr, "cmdsim_a2_4144: bad --env %s\n", v);
                return 125;
            }
            strcpy(env_buf[nenv_guest++], v);
            ++i;
        } else if (!strcmp(a, "--rfile") && v) {
            load_named(v, 0, 0, 0);
            ++i;
        } else if (!strcmp(a, "--wfile") && v) {
            load_named(v, 1, 0, 0);
            ++i;
        } else if (!strcmp(a, "--wnew") && v) {
            load_named(v, 1, 0, 1);
            ++i;
        } else if (!strcmp(a, "--dir") && v) {
            load_named(v, 0, 1, 0);
            ++i;
        } else if (!strcmp(a, "--fdstat") && v) {
            parse_fd_pair(v, &fd, &u, "--fdstat");
            if (u > 0xFF)
                return 125;
            fdstat_override[fd] = (int)u;
            ++i;
        } else if (!strcmp(a, "--ttygeo") && v) {
            if (!parse_ttygeo(v, &fd, &cols, &rows)) {
                fprintf(stderr, "cmdsim_a2_4144: bad --ttygeo %s\n", v);
                return 125;
            }
            tty_cols[fd] = cols;
            tty_rows[fd] = rows;
            ttygeo_fail[fd] = 0;
            ++i;
        } else if (!strcmp(a, "--ttygeo-fail") && v) {
            if (parse_u32(v, &u) != 0 || u >= MAXFDS) {
                fprintf(stderr, "cmdsim_a2_4144: bad --ttygeo-fail %s\n", v);
                return 125;
            }
            ttygeo_fail[u] = 1;
            ++i;
        } else if (!strcmp(a, "--poke") && v) {
            parse_poke(v);
            ++i;
        } else if (!strcmp(a, "--bank-id") && v) {
            if (parse_u32(v, &u) != 0 || u > 255) {
                fprintf(stderr, "cmdsim_a2_4144: bad --bank-id %s\n", v);
                return 125;
            }
            bank_id = (int)u;
            ++i;
        } else if (!strcmp(a, "--tick-start") && v) {
            if (parse_u32(v, &u) != 0) {
                fprintf(stderr, "cmdsim_a2_4144: bad --tick-start %s\n", v);
                return 125;
            }
            tick_value = (uint32_t)u;
            ++i;
        } else if (!strcmp(a, "--tick-step") && v) {
            if (parse_u32(v, &u) != 0 || !u) {
                fprintf(stderr, "cmdsim_a2_4144: bad --tick-step %s\n", v);
                return 125;
            }
            tick_step = (uint32_t)u;
            ++i;
        } else if (!strcmp(a, "--poll-at") && v) {
            parse_poll_ev(v);
            ++i;
        } else if (!strcmp(a, "--kill-rule") && v) {
            parse_kill_rule(v);
            ++i;
        } else if (!strcmp(a, "--create-error") && v) {
            parse_name_err(v, create_errs, &n_create_err);
            ++i;
        } else if (!strcmp(a, "--unlink-error") && v) {
            parse_name_err(v, unlink_errs, &n_unlink_err);
            ++i;
        } else if (!strcmp(a, "--open-error") && v) {
            parse_name_err(v, open_errs, &n_open_err);
            ++i;
        } else if (!strcmp(a, "--read-error") && v) {
            parse_name_err(v, read_errs, &n_read_err);
            ++i;
        } else if (!strcmp(a, "--write-error") && v) {
            parse_name_err(v, write_errs, &n_write_err);
            ++i;
        } else if (!strcmp(a, "--read-error-fd") && v) {
            parse_fd_pair(v, &fd, &u, "--read-error-fd");
            if (u > 0xFF)
                return 125;
            read_err_fd[fd] = (int)u;
            ++i;
        } else if (!strcmp(a, "--write-error-fd") && v) {
            parse_fd_pair(v, &fd, &u, "--write-error-fd");
            if (u > 0xFF)
                return 125;
            write_err_fd[fd] = (int)u;
            ++i;
        } else if (!strcmp(a, "--read-chunk") && v) {
            if (parse_u32(v, &u) != 0 || !u || u > 0x7FFF)
                return 125;
            read_chunk = (int)u;
            ++i;
        } else if (!strcmp(a, "--write-chunk") && v) {
            if (parse_u32(v, &u) != 0 || !u || u > 0x7FFF)
                return 125;
            write_chunk = (int)u;
            ++i;
        } else if (!strcmp(a, "--eagain-fd") && v) {
            if (parse_u32(v, &u) != 0 || u >= MAXFDS)
                return 125;
            eagain_fd[u] = 1;
            ++i;
        } else if (!strcmp(a, "--log") && v) {
            logf = fopen(v, "w");
            if (!logf) {
                perror(v);
                return 125;
            }
            ++i;
        } else {
            fprintf(stderr, "cmdsim_a2_4144: bad option %s\n", a);
            return 125;
        }
        (void)u2;
    }
    return 0;
}

/* ---- syscalls ---------------------------------------------------------- */

static void do_creat(uint16_t parm)
{
    char name[64];
    int idx, e;

    mli_path(rdw((uint16_t)(parm + 1)), name, sizeof name);
    e = find_name_err(create_errs, n_create_err, name);
    if (e >= 0) {
        logline("creat name=%s result=err=0x%02X", name, e);
        sys_err((uint8_t)e);
        return;
    }
    idx = find_any_file(name);
    if (idx >= 0 && files[idx].present) {
        logline("creat name=%s result=err=0x47", name);
        sys_err(0x47);
        return;
    }
    if (idx < 0) {
        if (nfiles >= MAXFILES) {
            sys_err(ERR_NOMEM);
            return;
        }
        idx = nfiles++;
        memset(&files[idx], 0, sizeof files[idx]);
        snprintf(files[idx].name, sizeof files[idx].name, "%s", name);
    }
    files[idx].present = 1;
    files[idx].is_dir = 0;
    files[idx].writable = 1;
    files[idx].len = 0;
    if (!files[idx].data) {
        files[idx].cap = 64;
        files[idx].data = xrealloc(NULL, files[idx].cap);
    }
    logline("creat name=%s result=ok", name);
    sys_ok();
}

static void do_unlink(uint16_t parm)
{
    char name[64];
    int idx, e, fd;

    mli_path(rdw((uint16_t)(parm + 1)), name, sizeof name);
    e = find_name_err(unlink_errs, n_unlink_err, name);
    if (e >= 0) {
        logline("unlink name=%s result=err=0x%02X", name, e);
        sys_err((uint8_t)e);
        return;
    }
    idx = find_file(name);
    if (idx < 0) {
        logline("unlink name=%s result=err=0x44", name);
        sys_err(0x44);
        return;
    }
    for (fd = 3; fd < MAXFDS; ++fd) {
        if (fds[fd].open && fds[fd].fileidx == idx) {
            logline("unlink name=%s result=err=0x50", name);
            sys_err(0x50);
            return;
        }
    }
    files[idx].present = 0;
    logline("unlink name=%s result=ok", name);
    sys_ok();
}

static void do_open(uint16_t parm)
{
    char name[64];
    int idx, fd, e;
    uint8_t access = ram[parm];

    mli_path(rdw((uint16_t)(parm + 1)), name, sizeof name);
    e = find_name_err(open_errs, n_open_err, name);
    if (e >= 0) {
        logline("open name=%s result=err=0x%02X", name, e);
        sys_err((uint8_t)e);
        return;
    }
    idx = find_file(name);
    if (idx < 0 || files[idx].is_dir) {
        logline("open name=%s result=err=0x44", name);
        sys_err(0x44);
        return;
    }
    fd = add_fd_file(idx, access != 0x83);
    if (fd < 0) {
        logline("open name=%s result=err=0x46", name);
        sys_err(0x46);
        return;
    }
    ram[(uint16_t)(parm + 5)] = (uint8_t)fd;
    logline("open name=%s fd=%d access=0x%02X result=ok", name, fd, access);
    sys_ok();
}

static void do_close(uint16_t parm)
{
    uint8_t fd = ram[(uint16_t)(parm + 1)];

    if (fd < MAXFDS && fds[fd].open) {
        fds[fd].open = 0;
        fds[fd].fileidx = -1;
        logline("close fd=%u result=ok", fd);
        sys_ok();
    } else {
        logline("close fd=%u result=err=0x43", fd);
        sys_err(0x43);
    }
}

static void do_getinfo(uint16_t parm)
{
    char name[64];
    int idx;

    mli_path(rdw((uint16_t)(parm + 1)), name, sizeof name);
    idx = find_file(name);
    if (idx < 0) {
        sys_err(0x44);
        return;
    }
    ram[(uint16_t)(parm + 7)] = files[idx].is_dir ? 0x0D : 0x01;
    wrw((uint16_t)(parm + 8),
        (uint16_t)((files[idx].len + 511) / 512));
    sys_ok();
}

static void do_getprefix(uint16_t parm)
{
    uint16_t buf = rdw((uint16_t)(parm + 1));
    const char pfx[] = "/";

    ram[buf] = (uint8_t)strlen(pfx);
    memcpy(ram + buf + 1, pfx, strlen(pfx));
    sys_ok();
}

static void do_syscall(void)
{
    uint8_t y = vrEmu6502GetY(cpu);
    uint16_t parm = (uint16_t)((vrEmu6502GetX(cpu) << 8) |
                               vrEmu6502GetAcc(cpu));
    int trace = getenv("CMDSIM_TRACE") != NULL;
    uint8_t fd;

    syscall_count++;
    if (trace)
        fprintf(stderr, "SYS y=%02X parm=%04X [%02X %02X %02X %02X %02X %02X %02X %02X]\n",
                y, parm, ram[parm], ram[(uint16_t)(parm + 1)],
                ram[(uint16_t)(parm + 2)], ram[(uint16_t)(parm + 3)],
                ram[(uint16_t)(parm + 4)], ram[(uint16_t)(parm + 5)],
                ram[(uint16_t)(parm + 6)], ram[(uint16_t)(parm + 7)]);
    switch (y) {
    case 1: { /* SYS_SPAWN */
        char path[128], av[256];
        uint16_t avp;
        Child *c = NULL;
        int i, pid;

        guest_cstr(rdw(parm), path, sizeof path);
        avp = rdw((uint16_t)(parm + 2));
        av[0] = 0;
        for (i = 0; i < 8; ++i) {
            uint16_t p = rdw((uint16_t)(avp + 2u * (uint16_t)i));
            char one[64];
            size_t l;
            if (!p)
                break;
            guest_cstr(p, one, sizeof one);
            l = strlen(av);
            if (l && l + 1 < sizeof av) {
                av[l] = ' ';
                av[l + 1] = 0;
            }
            l = strlen(av);
            if (l + strlen(one) < sizeof av)
                strcpy(av + l, one);
        }
        for (i = 0; i < MAXCHILD; ++i)
            if (!children[i].state) {
                c = &children[i];
                break;
            }
        if (!c || next_pid > 255) {
            logline("spawn path=%s result=err=0x%02X", path, ERR_NOMEM);
            sys_err(ERR_NOMEM);
            return;
        }
        pid = next_pid++;
        c->pid = pid;
        if (strstr(path, "crtblank")) {
            c->state = 2;
            c->kind = 0;
            c->code = 0;
        } else {
            c->state = 1;
            c->kind = 1;
            c->code = 0;
        }
        logline("spawn pid=%d path=%s argv=%s tick=%u result=ok",
                pid, path, av, tick_value);
        sys_ok_a((uint8_t)pid);
        return;
    }
    case 2: /* SYS_EXIT */
        guest_status = ram[parm];
        return;
    case 3: /* SYS_WAIT (legacy) */
        sys_err(ERR_CHILD);
        return;
    case 4: /* SYS_PIPE */
    case 8: /* SYS_FORK */
        sys_err(ERR_NOSYS);
        return;
    case 5: /* SYS_BRK */
        wrw(parm, 0x1000);
        sys_ok();
        return;
    case 6: { /* SYS_PSTAT: zero 6 bytes at ptr+1 */
        uint16_t dst = rdw((uint16_t)(parm + 1));
        int i;
        for (i = 0; i < 6; ++i)
            ram[(uint16_t)(dst + i)] = 0;
        sys_ok();
        return;
    }
    case 7: /* SYS_CLOCK: zeros at ptr */
        wr32(rdw(parm), 0);
        sys_ok();
        return;
    case 9: { /* SYS_DUP2 */
        uint8_t oldfd = ram[parm], newfd = ram[(uint16_t)(parm + 1)];
        if (oldfd >= MAXFDS || newfd >= MAXFDS || !fds[oldfd].open) {
            logline("dup2 old=%u new=%u result=err=0x43", oldfd, newfd);
            sys_err(0x43);
            return;
        }
        fds[newfd] = fds[oldfd];
        fds[newfd].open = 1;
        logline("dup2 old=%u new=%u result=ok", oldfd, newfd);
        sys_ok();
        return;
    }
    case 10: { /* SYS_TICK: 5-byte tickinfo at ptr */
        uint16_t dst = rdw(parm);
        tick_value += tick_step;
        ram[dst] = 2;
        wr32((uint16_t)(dst + 1), tick_value);
        sys_ok();
        return;
    }
    case 11: /* SYS_FDSTAT */
        fd = ram[parm];
        if (fd >= MAXFDS) {
            sys_err(ERR_INVAL);
            return;
        }
        sys_ok_a((uint8_t)eff_fdstat(fd));
        return;
    case 12: { /* SYS_TTYGEO */
        uint16_t dst = rdw(parm);
        fd = ram[(uint16_t)(parm + 2)];
        if (fd >= MAXFDS || ttygeo_fail[fd] || eff_fdstat(fd) < FD_DEV_BASE) {
            logline("ttygeo fd=%u result=err=0x%02X", fd, ERR_INVAL);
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
    case 13: { /* SYS_KILL */
        unsigned pid = ram[parm], signo = ram[(uint16_t)(parm + 1)];
        int i;

        for (i = 0; i < nkill_rules; ++i) {
            if (kill_rules[i].pid == (int)pid) {
                if (kill_rules[i].code == 0) {
                    logline("kill pid=%u signo=%u result=ok", pid, signo);
                    sys_ok();
                } else {
                    logline("kill pid=%u signo=%u result=err=0x%02X",
                            pid, signo, kill_rules[i].code);
                    sys_err(kill_rules[i].code);
                }
                return;
            }
        }
        for (i = 0; i < MAXCHILD; ++i) {
            if (children[i].state && children[i].pid == (int)pid) {
                if (signo == 0 && children[i].state == 1) {
                    logline("kill pid=%u signo=0 result=ok", pid);
                    sys_ok();
                } else if (children[i].state == 2) {
                    logline("kill pid=%u signo=%u result=err=0x%02X",
                            pid, signo, ERR_SRCH);
                    sys_err(ERR_SRCH);
                } else {
                    children[i].state = 2;
                    children[i].kind = 1;
                    children[i].code = (uint8_t)signo;
                    logline("kill pid=%u signo=%u result=ok", pid, signo);
                    sys_ok();
                }
                return;
            }
        }
        if (pid != 0 && pid <= 255 && pid == (unsigned)bank_id && signo == 0) {
            logline("kill pid=%u signo=0 result=ok", pid);
            sys_ok();
            return;
        }
        logline("kill pid=%u signo=%u result=err=0x%02X",
                pid, signo, ERR_SRCH);
        sys_err(ERR_SRCH);
        return;
    }
    case 14: { /* SYS_SIGNAL */
        unsigned signo = ram[parm], action = ram[(uint16_t)(parm + 1)];
        uint8_t old;

        if (signo == 0 || signo >= NSIG) {
            logline("signal signo=%u action=%u result=err=0x%02X",
                    signo, action, ERR_INVAL);
            sys_err(ERR_INVAL);
            return;
        }
        old = sig_action[signo];
        sig_action[signo] = (uint8_t)action;
        logline("signal signo=%u action=%u old=%u result=ok",
                signo, action, old);
        sys_ok_a(old);
        return;
    }
    case 15: { /* SYS_SIGPEND */
        int s;

        for (s = 1; s < NSIG; ++s) {
            if (sig_pending & (1u << s)) {
                sig_pending &= ~(1u << s);
                logline("sigpend signo=%d result=ok", s);
                sys_ok_a((uint8_t)s);
                return;
            }
        }
        sys_ok_a(0);
        return;
    }
    case 16: { /* SYS_TTYMODE */
        uint8_t flags = ram[(uint16_t)(parm + 1)];
        uint8_t old;

        fd = ram[parm];
        if (fd >= MAXFDS || eff_fdstat(fd) < FD_DEV_BASE) {
            logline("ttymode fd=%u flags=0x%02X result=err=0x%02X",
                    fd, flags, ERR_INVAL);
            sys_err(ERR_INVAL);
            return;
        }
        old = (uint8_t)tty_mode[fd];
        tty_mode[fd] = flags;
        logline("ttymode fd=%u flags=0x%02X old=0x%02X result=ok",
                fd, flags, old);
        sys_ok_a(old);
        return;
    }
    case 17: /* SYS_TCSETFG */
        logline("tcsetfg count=%u result=ok", ram[parm]);
        sys_ok();
        return;
    case 18: /* SYS_CONT */
    case 20: /* SYS_STOP */
        sys_err(ERR_NOSYS);
        return;
    case 19: { /* SYS_WAITJOB */
        uint16_t kindp = rdw(parm);
        unsigned opts = ram[(uint16_t)(parm + 2)];
        int i;

        for (i = 0; i < MAXCHILD; ++i) {
            if (children[i].state == 2) {
                int pid = children[i].pid;
                ram[kindp] = children[i].kind;
                ram[(uint16_t)(kindp + 1)] = children[i].code;
                children[i].state = 0;
                logline("waitjob pid=%d kind=%u code=%u options=%u result=ok",
                        pid, children[i].kind, children[i].code, opts);
                sys_ok_a((uint8_t)pid);
                return;
            }
        }
        if (opts & 1u) {
            logline("waitjob options=%u result=nohang", opts);
            sys_ok_a(0);
            return;
        }
        logline("waitjob options=%u result=err=0x%02X", opts, ERR_CHILD);
        sys_err(ERR_CHILD);
        return;
    }
    case 29: /* SYS_KSTAT */
        wrw(parm, 0);
        sys_ok();
        return;
    case 30: { /* SYS_POLL */
        unsigned mask = ram[parm];
        uint32_t deadline = rd32((uint16_t)(parm + 1));
        int i, ev = -1;

        poll_count++;
        for (i = 0; i < npoll_ev; ++i)
            if (poll_ev[i].n == poll_count) {
                ev = i;
                break;
            }
        if (ev >= 0) {
            PollEv *e = &poll_ev[ev];
            if (e->mode == 0) {
                uint8_t ready = (uint8_t)(e->arg & mask);
                logline("poll n=%d mask=0x%02X deadline=%u tick=%u result=ready:0x%02X",
                        poll_count, mask, deadline, tick_value, ready);
                sys_ok_a(ready);
            } else if (e->mode == 1) {
                uint8_t ready = (uint8_t)((e->arg ? e->arg : 1u) & mask);
                console_eof = 1;
                logline("poll n=%d mask=0x%02X deadline=%u tick=%u result=eof:0x%02X",
                        poll_count, mask, deadline, tick_value, ready);
                sys_ok_a(ready);
            } else {
                tick_value = e->arg;
                sig_pending |= (1u << 10);
                logline("poll n=%d mask=0x%02X deadline=%u tick=%u result=intr:sig=10",
                        poll_count, mask, deadline, tick_value);
                sys_err(ERR_INTR);
            }
            return;
        }
        if (deadline != 0) {
            tick_value = deadline + 2u;
            logline("poll n=%d mask=0x%02X deadline=%u tick=%u result=timeout",
                    poll_count, mask, deadline, tick_value);
            sys_ok_a(0);
            return;
        }
        logline("poll n=%d mask=0x%02X deadline=0 tick=%u result=unhandled-blocking",
                poll_count, mask, tick_value);
        fprintf(stderr, "cmdsim_a2_4144: unhandled blocking poll #%d\n",
                poll_count);
        sys_err(0x45);
        return;
    }
    case 36: { /* SYS_CRED */
        unsigned op = ram[parm];
        logline("cred op=%u result=ok", op);
        sys_ok_a(op == 6 ? (uint8_t)bank_id : 0);
        return;
    }
    case 37: /* SYS_XUNLINK */
        sys_err(ERR_NOSYS);
        return;
    case 0xC0:
        do_creat(parm);
        return;
    case 0xC1:
        do_unlink(parm);
        return;
    case 0xC4:
        do_getinfo(parm);
        return;
    case 0xC6: /* SETPFX */
        sys_ok();
        return;
    case 0xC7:
        do_getprefix(parm);
        return;
    case 0xC8:
        do_open(parm);
        return;
    case 0xCA: { /* MLI_READ: count=4, ref, buf, req, trans */
        uint8_t count = ram[parm];
        uint8_t ref = ram[(uint16_t)(parm + 1)];
        uint16_t buf = rdw((uint16_t)(parm + 2));
        unsigned req = rdw((uint16_t)(parm + 4));
        unsigned n, avail;
        File *f;
        int e;

        if (count != 4) {
            sys_err(0x45);
            return;
        }
        fd = ref;
        if (fd >= MAXFDS) {
            sys_err(0x43);
            return;
        }
        if (fd < 3) {
            if (fd == 0) {
                if (console_eof) {
                    sys_err(ERR_EOF);
                } else {
                    sys_err(ERR_AGAIN);
                }
                return;
            }
            sys_err(0x43);
            return;
        }
        if (!fds[fd].open) {
            sys_err(0x43);
            return;
        }
        f = &files[fds[fd].fileidx];
        e = find_name_err(read_errs, n_read_err, f->name);
        if (e < 0 && read_err_fd[fd] >= 0)
            e = read_err_fd[fd];
        if (e >= 0) {
            logline("read fd=%u name=%s req=%u result=err=0x%02X",
                    fd, f->name, req, e);
            sys_err((uint8_t)e);
            return;
        }
        avail = fds[fd].pos < f->len
                    ? (unsigned)(f->len - fds[fd].pos) : 0;
        if (!avail) {
            if (eagain_fd[fd]) {
                if (log_io)
                    logline("read fd=%u name=%s req=%u result=err=0x%02X",
                            fd, f->name, req, ERR_AGAIN);
                sys_err(ERR_AGAIN);
            } else {
                if (log_io)
                    logline("read fd=%u name=%s req=%u result=err=0x%02X",
                            fd, f->name, req, ERR_EOF);
                sys_err(ERR_EOF);
            }
            return;
        }
        n = avail < req ? avail : req;
        if (read_chunk > 0 && n > (unsigned)read_chunk)
            n = (unsigned)read_chunk;
        memcpy(ram + buf, f->data + fds[fd].pos, n);
        fds[fd].pos += n;
        wrw((uint16_t)(parm + 6), (uint16_t)n);
        if (log_io)
            logline("read fd=%u name=%s req=%u trans=%u", fd, f->name, req, n);
        sys_ok();
        return;
    }
    case 0xCB: { /* MLI_WRITE: count=4, ref, buf, req, trans */
        uint8_t count = ram[parm];
        uint8_t ref = ram[(uint16_t)(parm + 1)];
        uint16_t buf = rdw((uint16_t)(parm + 2));
        unsigned req = rdw((uint16_t)(parm + 4));
        unsigned n = req;
        File *f;
        size_t end;
        int e;

        if (count != 4) {
            sys_err(0x45);
            return;
        }
        if (ref >= MAXFDS) {
            sys_err(0x43);
            return;
        }
        if (ref < 3) {
            if (write_chunk > 0 && n > (unsigned)write_chunk)
                n = (unsigned)write_chunk;
            if (ref == 1)
                append(&out_data, &out_len, &out_cap, ram + buf, n);
            else if (ref == 2)
                append(&err_data, &err_len, &err_cap, ram + buf, n);
            else {
                sys_err(0x43);
                return;
            }
            wrw((uint16_t)(parm + 6), (uint16_t)n);
            if (log_io)
                logline("write fd=%u req=%u trans=%u", ref, req, n);
            sys_ok();
            return;
        }
        if (!fds[ref].open || !fds[ref].writable) {
            sys_err(0x43);
            return;
        }
        f = &files[fds[ref].fileidx];
        e = find_name_err(write_errs, n_write_err, f->name);
        if (e < 0 && write_err_fd[ref] >= 0)
            e = write_err_fd[ref];
        if (e >= 0) {
            logline("write fd=%u name=%s req=%u result=err=0x%02X",
                    ref, f->name, req, e);
            sys_err((uint8_t)e);
            return;
        }
        if (write_chunk > 0 && n > (unsigned)write_chunk)
            n = (unsigned)write_chunk;
        end = fds[ref].pos + n;
        file_need(f, end);
        if (end > f->len) {
            if (fds[ref].pos > f->len)
                memset(f->data + f->len, 0, fds[ref].pos - f->len);
            f->len = end;
        }
        if (n)
            memcpy(f->data + fds[ref].pos, ram + buf, n);
        fds[ref].pos = end;
        wrw((uint16_t)(parm + 6), (uint16_t)n);
        if (log_io)
            logline("write fd=%u name=%s req=%u trans=%u",
                    ref, f->name, req, n);
        sys_ok();
        return;
    }
    case 0xCC:
        do_close(parm);
        return;
    case 0xCD:
        sys_ok();
        return;
    case 0xCE:
    case 0xCF:
    case 0xD0:
    case 0xD1: {
        uint8_t ref = ram[(uint16_t)(parm + 1)];
        File *f;

        if (ref < 3 || ref >= MAXFDS || !fds[ref].open) {
            sys_err(0x43);
            return;
        }
        f = &files[fds[ref].fileidx];
        if (y == 0xCE) {
            fds[ref].pos = rd24((uint16_t)(parm + 2));
        } else if (y == 0xCF) {
            uint32_t pos = (uint32_t)fds[ref].pos;
            ram[(uint16_t)(parm + 2)] = (uint8_t)pos;
            ram[(uint16_t)(parm + 3)] = (uint8_t)(pos >> 8);
            ram[(uint16_t)(parm + 4)] = (uint8_t)(pos >> 16);
        } else if (y == 0xD0) {
            uint32_t eof = rd24((uint16_t)(parm + 2));
            file_need(f, eof);
            if (eof > f->len)
                memset(f->data + f->len, 0, eof - f->len);
            f->len = eof;
            if (fds[ref].pos > eof)
                fds[ref].pos = eof;
        } else {
            uint32_t len = (uint32_t)f->len;
            ram[(uint16_t)(parm + 2)] = (uint8_t)len;
            ram[(uint16_t)(parm + 3)] = (uint8_t)(len >> 8);
            ram[(uint16_t)(parm + 4)] = (uint8_t)(len >> 16);
        }
        sys_ok();
        return;
    }
    default:
        fprintf(stderr, "cmdsim_a2_4144: unimplemented syscall Y=%u parm=%04X\n",
                y, parm);
        sys_err(0x45);
        return;
    }
}

static uint8_t shim_read(uint16_t a, bool dbg)
{
    (void)dbg;
    return ram[a];
}

static void shim_write(uint16_t a, uint8_t v)
{
    ram[a] = v;
}

static void setup_guest(const char *binpath, size_t *binlen_out)
{
    size_t len = 0, i, sp;
    uint8_t *bin;
    uint16_t envcount;

    bin = readfile(binpath, &len);
    if (len == 0 || LOAD_BASE + len > 0xBF00u) {
        fprintf(stderr, "cmdsim_a2_4144: bad bin size %zu\n", len);
        exit(125);
    }
    memcpy(ram + LOAD_BASE, bin, len);
    free(bin);
    *binlen_out = len;
    ram[0xFF2E] = (uint8_t)bank_id;
    for (i = 0; i < (size_t)npokes; ++i) {
        ram[pokes[i].addr] = pokes[i].val;
        logline("poke addr=0x%04X value=0x%02X",
                pokes[i].addr, pokes[i].val);
    }

    ram[0x0200] = (uint8_t)argc_guest;
    sp = 0x0300;
    for (i = 0; i < (size_t)argc_guest; ++i) {
        size_t j;
        wrw((uint16_t)(0x0201 + 2u * i), (uint16_t)sp);
        for (j = 0; arg_buf[i][j]; ++j) {
            if (sp >= LOAD_BASE) {
                fprintf(stderr, "cmdsim_a2_4144: argv overflow\n");
                exit(125);
            }
            ram[sp++] = (uint8_t)((unsigned char)arg_buf[i][j] | 0x80u);
        }
        if (sp >= LOAD_BASE) {
            fprintf(stderr, "cmdsim_a2_4144: argv overflow\n");
            exit(125);
        }
        ram[sp++] = 0;
    }
    /* env count byte + pointer array live right after the argv vector;
     * envinit reads them before zeroing ARGV[argc]. */
    envcount = (uint16_t)(0x0201 + 2u * (size_t)argc_guest);
    ram[envcount] = (uint8_t)nenv_guest;
    for (i = 0; i < (size_t)nenv_guest; ++i) {
        size_t j;
        wrw((uint16_t)(envcount + 1u + 2u * i), (uint16_t)sp);
        for (j = 0; env_buf[i][j]; ++j) {
            if (sp >= LOAD_BASE) {
                fprintf(stderr, "cmdsim_a2_4144: env overflow\n");
                exit(125);
            }
            ram[sp++] = (uint8_t)((unsigned char)env_buf[i][j] | 0x80u);
        }
        if (sp >= LOAD_BASE) {
            fprintf(stderr, "cmdsim_a2_4144: env overflow\n");
            exit(125);
        }
        ram[sp++] = 0;
    }
    wrw((uint16_t)(envcount + 1u + 2u * (size_t)nenv_guest), 0);

    {
        static const uint8_t stub[] = {
            0x48, 0xAD, 0x02, 0xFE, 0xC9, 0x01, 0x68, 0xAE, 0x01, 0xFE,
            0xAD, 0x00, 0xFE, 0x60
        };
        memcpy(ram + STUB_PC, stub, sizeof stub);
    }
    {
        static const uint8_t initstub[] = {
            0x58, 0xA2, 0xFF, 0x9A, 0x4C, 0x00, 0x08
        };
        memcpy(ram + INIT_PC, initstub, sizeof initstub);
        ram[0xFFFC] = INIT_PC & 0xFF;
        ram[0xFFFD] = INIT_PC >> 8;
    }
    cpu = vrEmu6502New(CPU_W65C02, shim_read, shim_write);
    if (!cpu) {
        fprintf(stderr, "cmdsim_a2_4144: no cpu\n");
        exit(125);
    }
    vrEmu6502Reset(cpu);
}

int main(int argc, char **argv)
{
    size_t binlen = 0;
    unsigned long max_cycles;
    long cycles = 0;
    int i;

    if (argc < 5) {
        fprintf(stderr, "usage: %s BIN OUT ERR MAXCYCLES [options]\n",
                argv[0]);
        return 125;
    }
    memset(ram, 0, sizeof ram);
    for (i = 0; i < MAXFDS; ++i) {
        fdstat_override[i] = -1;
        ttygeo_fail[i] = 1;
        tty_cols[i] = 80;
        tty_rows[i] = 24;
        tty_mode[i] = 3;
        read_err_fd[i] = -1;
        write_err_fd[i] = -1;
    }
    for (i = 0; i < 3; ++i) {
        fds[i].open = 1;
        fds[i].fileidx = -1;
        fds[i].writable = i != 0;
    }
    if (parse_options(argc, argv) != 0)
        return 125;
    if (parse_u32(argv[4], &max_cycles) != 0 || !max_cycles) {
        fprintf(stderr, "cmdsim_a2_4144: bad MAXCYCLES %s\n", argv[4]);
        return 125;
    }
    setup_guest(argv[1], &binlen);

    while (cycles < (long)max_cycles) {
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

    for (i = 0; i < nfiles; ++i)
        if (files[i].present && files[i].writable && files[i].have_host)
            writefile(files[i].host, files[i].data, files[i].len);
    writefile(argv[2], out_data ? out_data : (const uint8_t *)"", out_len);
    writefile(argv[3], err_data ? err_data : (const uint8_t *)"", err_len);
    logline("exit status=%d cycles=%ld syscalls=%ld tick=%u",
            guest_status, cycles, syscall_count, tick_value);
    if (logf)
        fclose(logf);
    if (guest_status < 0) {
        fprintf(stderr, "cmdsim_a2_4144: cycle limit %lu reached (bin=%zu B)\n",
                max_cycles, binlen);
        vrEmu6502Destroy(cpu);
        return 124;
    }
    fprintf(stderr, "cmdsim_a2_4144: cycles=%ld syscalls=%ld status=%d\n",
            cycles, syscall_count, guest_status);
    vrEmu6502Destroy(cpu);
    return guest_status & 0xFF;
}
