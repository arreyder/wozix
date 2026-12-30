/* cmdsim_a2_3103 -- deterministic HOST runner for shipped maux 65C02
 * /bin binaries (ps, kill, sleep, whoami), loaded at $0800 under vrEmu6502
 * with a host-side $FF00 syscall shim (A2-3103).
 *
 * Guest binaries enter at $0800 with maux's startup ABI: argc at $0200,
 * argv pointers at $0201, NUL-terminated high-bit strings from $0300.  The
 * runner watches the PC each tick; when the guest calls JSR $FF00 it emulates
 * the call in C against host buffers and resumes through a mailbox trampoline
 * at $FFE0 that restores A/X/carry and RTSes (vrEmu6502 has no register
 * setters).
 *
 * Implemented calls (numbers from sdk/maux + liba): SYS_EXIT(2),
 * SYS_PSTAT(6), SYS_TICK(10), SYS_FDSTAT(11), SYS_TTYGEO(12), SYS_KILL(13),
 * SYS_SIGNAL(14), SYS_SLPUNTIL(26), SYS_CRED(36), SYS_CREAT($C0),
 * SYS_GFI($C4), SYS_SETPFX($C6)/GETPFX($C7), SYS_OPEN($C8),
 * SYS_READ($CA), SYS_WRITE($CB), SYS_CLOSE($CC), SYS_FLUSH($CD),
 * SYS_SETMARK($CE), SYS_GETMARK($CF), SYS_SETEOF($D0), SYS_GETEOF($D1).
 * SYS_PSTAT models the direct kernel's slot/mode contract (head, argv block,
 * pathname tag).  SYS_KILL is a HOST MODEL of a subset of the kernel's
 * PRC_KILL policy (upstream maux pinned 599db10: third_party/src/maux/src/
 * kernel/procspawn2.s PRC_KILL and third_party/src/maux/inc/sc.proc.equ
 * SYS_KILL note): pid 0/out-of-range, unused/zombie slots -> ERR_SRCH
 * (zombie checked BEFORE the parent=0 root-tier refusal), parent pid 0 ->
 * ERR_INVAL, signo 0 = liveness probe (OK, no state change), nonzero signo
 * -> zombie state with status $80|signo.  This is the default-termination/
 * liveness/error lane reachable from these /bin/kill fixtures; PRC_KILL's
 * SYS_SIGNAL trap disposition (IGN/CATCH) and self-pid lane are not modeled.
 * The suite uses this shim only to exercise /bin/kill parsing and
 * error-to-message mapping against that documented policy; it does not prove
 * kernel enforcement.  SYS_TICK, SYS_SLPUNTIL and SYS_CRED are
 * deterministic host fixtures.  SYS_OPEN logs its full normalized path
 * (open path=... result=...) so fixtures assert /etc/passwd itself, not a
 * basename.  Anything else returns carry + $45 and is logged to stderr as
 * "unimplemented syscall".
 *
 * Usage: cmdsim_a2_3103 BIN STDINFILE|- STDOUTFILE STDERRFILE MAXCYCLES
 *                         --arg A1 [--arg A2 ...]
 *                         --rfile NAME=HOSTPATH [--rfile ...]
 *                         --wfile NAME=HOSTPATH [--wfile ...]
 *                         [--dir NAME]
 *                         [--ttygeo COLS[xROWS]]
 *                         [--tick MODE:COUNT] [--tick-fail]
 *                         [--slp ok|nosys|intr|err]
 *                         [--proc SLOT:PID:STATE:BANK:PARENT:NICE]
 *                         [--pstat-block SLOT=HEX]
 *                         [--pstat-tag SLOT=HEX]
 *                         [--pstat-error MODE:SLOT]
 *                         [--cred UID:GID]
 *                         [--cred-fail-op OP]
 *                         [--log PATH]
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

static uint8_t ram[65536];
static VrEmu6502 *cpu;

typedef struct {
    char name[64];
    uint8_t *data;
    size_t len, cap;
    int is_dir;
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

#define PCB_COUNT 48
#define PSTAT_LEN 6
#define PSTAT_BLK 320
#define PSTAT_PTH 65
#define ERR_INVAL 0xE1
#define ERR_NOSYS 0xE2
#define ERR_SRCH 0xE7
#define ERR_INTR 0xE8

typedef struct {
    int present;
    uint8_t pid, state, wchan, bank, parent, exitstat;
    int nice;
    int has_block;
    uint8_t block[PSTAT_BLK];
    int has_tag;
    uint8_t tag[PSTAT_PTH];
} Proc;
static Proc procs[PCB_COUNT];
static int pstat_err[3][PCB_COUNT];

static int ttygeo_enabled;
static uint8_t tty_cols = 80, tty_rows = 24;
static uint8_t tick_mode = 1;
static uint32_t tick_count;
static int tick_fail;
static enum { SLP_OK, SLP_NOSYS, SLP_INTR, SLP_ERR } slp_mode = SLP_OK;
static uint16_t cred_uid = 0, cred_gid = 0;
static int fail_cred[256];
static FILE *logf;

static uint8_t *in_data;
static size_t in_len, in_pos;
static uint8_t *out_data;
static size_t out_len, out_cap;
static uint8_t *err_data;
static size_t err_len, err_cap;
static const char *out_path, *err_path;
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

/* count-prefixed MLI pathname -> full normalized path for fixture matching.
 * maux_mkpath() already yields a leading-slash, slash-separated path; keep
 * every component (not just the basename), collapse duplicate/trailing '/',
 * and uppercase for the case-insensitive ProDOS fixtures. */
static void mli_path(uint16_t parm, char *dst, size_t cap)
{
    uint8_t n = ram[parm];
    size_t i, o = 0;
    if (cap == 0)
        return;
    dst[o++] = '/';
    for (i = 0; i < n; i++) {
        uint8_t c = ram[parm + 1 + i] & 0x7F;
        if (c == '/') {
            if (o == 1)
                continue;
            if (o + 1 < cap)
                dst[o++] = '/';
            continue;
        }
        if (o + 1 < cap) {
            if (c >= 'a' && c <= 'z')
                c = (uint8_t)(c - 32);
            dst[o++] = (char)c;
        }
    }
    while (o > 1 && dst[o - 1] == '/')
        o--;
    dst[o] = 0;
}

static void mli_path_lower(const char *src, char *dst, size_t cap)
{
    size_t i = 0;
    for (; src[i] && i + 1 < cap; i++) {
        char c = src[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
        dst[i] = c;
    }
    dst[i] = 0;
}

static int find_file(const char *name)
{
    int i;
    for (i = 0; i < nfiles; i++)
        if (!strcmp(files[i].name, name))
            return i;
    return -1;
}

static void file_reserve(File *f, size_t n)
{
    if (f->len + n > f->cap) {
        f->cap = (f->len + n) * 2 + 64;
        f->data = xrealloc(f->data, f->cap);
    }
}

static uint8_t ret_a, ret_x;
static int ret_carry;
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

static uint32_t rd32(uint16_t a)
{
    return (uint32_t)ram[a] | ((uint32_t)ram[a + 1] << 8) |
           ((uint32_t)ram[a + 2] << 16) | ((uint32_t)ram[a + 3] << 24);
}

static void wr32(uint16_t a, uint32_t v)
{
    ram[a] = (uint8_t)(v & 0xFF);
    ram[a + 1] = (uint8_t)((v >> 8) & 0xFF);
    ram[a + 2] = (uint8_t)((v >> 16) & 0xFF);
    ram[a + 3] = (uint8_t)((v >> 24) & 0xFF);
}

static void do_syscall(void)
{
    uint8_t y = vrEmu6502GetY(cpu);
    uint16_t parm = (uint16_t)((vrEmu6502GetX(cpu) << 8) | vrEmu6502GetAcc(cpu));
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
        return;
    case 6: { /* SYS_PSTAT: parm = slot|mode, buf lo/hi */
        uint8_t raw = ram[parm];
        uint8_t slot = raw & 0x3F;
        uint8_t modebits = raw & 0xC0;
        uint16_t dst = rdw((uint16_t)(parm + 1));
        int midx = modebits == 0 ? 0 : (modebits == 0x40 ? 1 : 2);
        if (slot >= PCB_COUNT || pstat_err[midx][slot]) {
            sys_err(ERR_INVAL);
            return;
        }
        Proc *p = &procs[slot];
        if (midx == 0) {
            ram[dst] = p->pid;
            ram[dst + 1] = p->state;
            ram[dst + 2] = p->wchan;
            ram[dst + 3] = p->bank;
            ram[dst + 4] = p->parent;
            ram[dst + 5] = p->exitstat;
            sys_ok();
            return;
        }
        if (!p->present || p->state == 0) {
            sys_err(ERR_INVAL);
            return;
        }
        if (midx == 1) {
            for (int i = 0; i < PSTAT_BLK; i++)
                ram[(uint16_t)(dst + i)] = p->has_block ? p->block[i] : 0;
            sys_ok();
            return;
        }
        if (!p->has_tag) {
            sys_err(ERR_INVAL);
            return;
        }
        for (int i = 0; i < PSTAT_PTH; i++)
            ram[(uint16_t)(dst + i)] = p->tag[i];
        sys_ok();
        return;
    }
    case 10: { /* SYS_TICK: parm = 5-byte mode+count buffer */
        uint16_t dst = rdw(parm);
        if (tick_fail) {
            logline("tick mode=%u count=%lu result=0x%02X",
                    tick_mode, (unsigned long)tick_count, ERR_NOSYS);
            sys_err(ERR_NOSYS);
            return;
        }
        ram[dst] = tick_mode;
        wr32((uint16_t)(dst + 1), tick_count);
        logline("tick mode=%u count=%lu result=ok",
                tick_mode, (unsigned long)tick_count);
        sys_ok();
        return;
    }
    case 12: { /* SYS_TTYGEO: parm = buf lo/hi, fd */
        uint16_t dst = rdw(parm);
        uint8_t fd = ram[parm + 2];
        if (!ttygeo_enabled || fd > 2) {
            sys_err(ERR_INVAL);
            return;
        }
        ram[dst] = tty_cols;
        ram[dst + 1] = tty_rows;
        ram[dst + 2] = 0x80; /* 80-col backend, size only matters to ps */
        ram[dst + 3] = 0;
        sys_ok();
        return;
    }
    case 13: { /* SYS_KILL: parm = pid, signo
                 * MODEL ONLY -- mirrors the default-termination/error
                 * subset of maux PRC_KILL (third_party/src/maux/src/kernel/
                 * procspawn2.s, pinned 599db10; policy note in
                 * third_party/src/maux/inc/sc.proc.equ SYS_KILL).  SYS_SIGNAL
                 * trap dispositions and the self-pid lane are not modeled:
                 *   - pid 0 or >= PCB_COUNT -> ERR_SRCH (`:badpid`/
                 *     `:nosuch`, `lda #ERR_SRCH`);
                 *   - unused (state 0) or zombie (PCB_ZOMBIE/4) -> ERR_SRCH
                 *     (`:badpid2`), checked BEFORE root-tier refusal;
                 *   - parent pid 0 -> ERR_INVAL (`:slotok` parent test ->
                 *     `:roottier` `lda #ERR_INVAL`);
                 *   - signo 0 -> liveness probe, OK and no state change
                 *     (`:parmsok lda PRC_PARM+1 / beq :probed`);
                 *   - nonzero signo -> zombie + status $80|signo
                 *     (`:force lda PRC_PARM+1 / and #$7F / ora #$80 /
                 *     jsr PRC_DIE`, then PRC_ADOPT+SCH_WAKEUP).
                 * The suite checks /bin/kill parsing and error-to-message
                 * mapping against this documented policy; it does not prove
                 * kernel enforcement of the policy. */
        uint8_t pid = ram[parm];
        uint8_t signo = ram[parm + 1];
        uint8_t e = 0;
        if (pid == 0 || pid >= PCB_COUNT) {
            e = ERR_SRCH;
        } else {
            Proc *p = &procs[pid];
            if (!p->present || p->state == 0 || p->state == 4)
                e = ERR_SRCH;
            else if (p->parent == 0)
                e = ERR_INVAL;
            else if (signo == 0) {
                /* liveness probe: valid and live, change nothing */
            } else {
                p->state = 4;
                p->exitstat = (uint8_t)(0x80 | (signo & 0x7F));
            }
        }
        uint8_t after = (pid < PCB_COUNT && procs[pid].present)
                            ? procs[pid].state
                            : 0;
        if (e) {
            logline("kill pid=%u signo=%u result=0x%02X state=%u",
                    pid, signo, e, after);
            sys_err(e);
        } else {
            logline("kill pid=%u signo=%u result=ok state=%u",
                    pid, signo, after);
            sys_ok();
        }
        return;
    }
    case 14: /* SYS_SIGNAL: best-effort, always succeeds here */
        sys_ok();
        return;
    case 26: { /* SYS_SLPUNTIL: parm = 4-byte absolute tick target */
        uint32_t target = rd32(parm);
        uint8_t e = 0;
        if (tick_mode != 1 && tick_mode != 2) {
            e = ERR_NOSYS;
        } else if (slp_mode == SLP_NOSYS) {
            e = ERR_NOSYS;
        } else if (slp_mode == SLP_INTR) {
            e = ERR_INTR;
        } else if (slp_mode == SLP_ERR) {
            e = ERR_INVAL;
        }
        if (e) {
            logline("slpuntil target=%lu result=0x%02X",
                    (unsigned long)target, e);
            sys_err(e);
        } else {
            logline("slpuntil target=%lu result=ok",
                    (unsigned long)target);
            sys_ok();
        }
        return;
    }
    case 36: { /* SYS_CRED: parm = op, a, b */
        uint8_t op = ram[parm];
        uint8_t a = ram[parm + 1];
        uint8_t b = ram[parm + 2];
        uint8_t e = 0;
        uint8_t val = 0;
        if (fail_cred[op]) {
            e = ERR_NOSYS;
        } else if (op == 0) {
            val = (uint8_t)(cred_uid & 0xFF);
        } else if (op == 1) {
            val = (uint8_t)(cred_uid >> 8);
        } else if (op == 2) {
            val = (uint8_t)(cred_gid & 0xFF);
        } else if (op == 7) {
            if (a >= PCB_COUNT) {
                e = ERR_INVAL;
            } else {
                val = (uint8_t)(int8_t)procs[a].nice;
            }
        } else {
            e = ERR_INVAL;
        }
        if (e) {
            logline("cred op=%u a=%u b=%u result=0x%02X",
                    op, a, b, e);
            sys_err(e);
        } else {
            logline("cred op=%u a=%u b=%u result=ok val=%u",
                    op, a, b, val);
            sys_ok_a(val);
        }
        return;
    }
    case 11: { /* SYS_FDSTAT: parm byte = fd; A = type, carry = error bit */
        uint8_t fd = ram[parm];
        if (fd >= MAXFDS) {
            sys_err(0x43);
            return;
        }
        ret_a = (fd < 3) ? 0x80 : 3;
        ret_x = 0;
        ret_carry = 0;
        return;
    }
    case 0xC0: { /* SYS_CREAT: ProDOS CREATE: duplicate -> $47 */
        char name[64];
        mli_path(rdw(parm + 1), name, sizeof name);
        int idx = find_file(name);
        if (idx >= 0) {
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
        sys_ok();
        return;
    }
    case 0xC4: { /* SYS_GFI: storage_type at parm+7, blocks at parm+8 */
        char name[64];
        mli_path(rdw(parm + 1), name, sizeof name);
        int idx = find_file(name);
        if (idx < 0) {
            sys_err(0x44);
            return;
        }
        ram[parm + 7] = files[idx].is_dir ? 0x0D : 0x01;
        wrw((uint16_t)(parm + 8), (uint16_t)(files[idx].len / 512));
        sys_ok();
        return;
    }
    case 0xC7: { /* SYS_GETPFX: parm+1 = buffer, count-prefixed "/IN" */
        uint16_t buf = rdw(parm + 1);
        ram[buf] = 3;
        memcpy(ram + buf + 1, "/IN", 3);
        sys_ok();
        return;
    }
    case 0xC6: /* SYS_SETPFX */
        sys_ok();
        return;
    case 0xC8: { /* SYS_OPEN: ref_num out at parm+5 */
        char name[64], shown[64];
        mli_path(rdw(parm + 1), name, sizeof name);
        mli_path_lower(name, shown, sizeof shown);
        if (trace)
            fprintf(stderr, "OPEN path='%s'\n", shown);
        int idx = find_file(name);
        if (idx < 0) {
            logline("open path=%s result=0x44", shown);
            sys_err(0x44);
            return;
        }
        if (files[idx].is_dir) {
            logline("open path=%s result=0x44", shown);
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
            logline("open path=%s result=0x46", shown);
            sys_err(0x46);
            return;
        }
        fds[fd].open = 1;
        fds[fd].fileidx = idx;
        fds[fd].pos = 0;
        fds[fd].writable = (ram[parm] != 0x83 /* OPEN_RO */);
        ram[parm + 5] = (uint8_t)fd;
        logline("open path=%s result=ok", shown);
        ret_a = 0;
        ret_x = 0;
        ret_carry = 0;
        return;
    }
    case 0xCC: { /* SYS_CLOSE */
        uint8_t fd = ram[parm + 1];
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
        if (fd >= MAXFDS || !fds[fd].open) {
            sys_err(0x43);
            return;
        }
        File *f = &files[fds[fd].fileidx];
        if (y == 0xCE) {
            fds[fd].pos = rd24(parm + 2);
        } else if (y == 0xCF) {
            wr24(parm + 2, (uint32_t)fds[fd].pos);
        } else if (y == 0xD0) {
            size_t n = rd24(parm + 2);
            file_reserve(f, 0);
            if (n > f->cap) {
                f->cap = n + 64;
                f->data = xrealloc(f->data, f->cap);
            }
            if (n > f->len)
                memset(f->data + f->len, 0, n - f->len);
            f->len = n;
        } else {
            wr24(parm + 2, (uint32_t)f->len);
        }
        sys_ok();
        return;
    }
    case 0xCA: { /* SYS_READ */
        uint8_t fd = ram[parm + 1];
        uint16_t buf = rdw(parm + 2);
        unsigned req = rdw(parm + 4) & 0x7FFF;
        size_t avail = 0;
        const uint8_t *src = NULL;
        if (fd == 0) {
            avail = in_pos < in_len ? in_len - in_pos : 0;
            src = in_data ? in_data + in_pos : NULL;
        } else if (fd >= 3 && fd < MAXFDS && fds[fd].open) {
            File *f = &files[fds[fd].fileidx];
            avail = fds[fd].pos < f->len ? f->len - fds[fd].pos : 0;
            src = f->data + fds[fd].pos;
        } else {
            sys_err(0x43);
            return;
        }
        if (!avail) {
            sys_err(0x4C); /* MLI EOF */
            return;
        }
        size_t n = avail < req ? avail : req;
        for (size_t i = 0; i < n; i++)
            ram[(uint16_t)(buf + i)] = src[i];
        wrw(parm + 6, (uint16_t)n);
        if (fd == 0)
            in_pos += n;
        else
            fds[fd].pos += n;
        ret_a = 0;
        ret_x = 0;
        ret_carry = 0;
        return;
    }
    case 0xCB: { /* SYS_WRITE */
        uint8_t fd = ram[parm + 1];
        uint16_t buf = rdw(parm + 2);
        unsigned req = rdw(parm + 4) & 0x7FFF;
        if (fd == 1) {
            append(&out_data, &out_len, &out_cap, ram + buf, req);
        } else if (fd == 2) {
            append(&err_data, &err_len, &err_cap, ram + buf, req);
        } else if (fd >= 3 && fd < MAXFDS && fds[fd].open) {
            File *f = &files[fds[fd].fileidx];
            file_reserve(f, req);
            if (fds[fd].pos + req > f->len)
                f->len = fds[fd].pos + req;
            memcpy(f->data + fds[fd].pos, ram + buf, req);
            fds[fd].pos += req;
        } else {
            sys_err(0x43);
            return;
        }
        wrw(parm + 6, (uint16_t)req);
        if (trace)
            fprintf(stderr, "WRITE fd=%u req=%u\n", fd, req);
        ret_a = 0;
        ret_x = 0;
        ret_carry = 0;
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

static uint8_t shim_read(uint16_t a, bool dbg)
{
    (void)dbg;
    return ram[a];
}

static void shim_write(uint16_t a, uint8_t v)
{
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
    for (size_t i = 0; f->name[i]; i++)
        if (f->name[i] >= 'a' && f->name[i] <= 'z')
            f->name[i] = (char)(f->name[i] - 32);
    f->is_dir = is_dir;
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

static int split_longs(const char *spec, long *v, int n)
{
    const char *p = spec;
    for (int i = 0; i < n; i++) {
        char *end;
        v[i] = strtol(p, &end, 10);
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

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int decode_hex(const char *s, uint8_t *dst, size_t cap, size_t *outlen)
{
    size_t n = strlen(s);
    if (n % 2 || n / 2 > cap)
        return 0;
    for (size_t i = 0; i < n / 2; i++) {
        int hi = hexval((unsigned char)s[2 * i]);
        int lo = hexval((unsigned char)s[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return 0;
        dst[i] = (uint8_t)((hi << 4) | lo);
    }
    *outlen = n / 2;
    return 1;
}

static int parse_proc_opt(const char *spec)
{
    long v[6];
    if (!split_longs(spec, v, 6))
        return 0;
    if (v[0] < 0 || v[0] >= PCB_COUNT)
        return 0;
    for (int i = 1; i <= 4; i++)
        if (v[i] < 0 || v[i] > 255)
            return 0;
    if (v[5] < -128 || v[5] > 127)
        return 0;
    Proc *p = &procs[v[0]];
    p->present = 1;
    p->pid = (uint8_t)v[1];
    p->state = (uint8_t)v[2];
    p->bank = (uint8_t)v[3];
    p->parent = (uint8_t)v[4];
    p->nice = (int)v[5];
    return 1;
}

static int parse_pstat_block_opt(const char *spec)
{
    const char *eq = strchr(spec, '=');
    if (!eq || eq == spec)
        return 0;
    char slotbuf[16];
    size_t nl = (size_t)(eq - spec);
    if (nl >= sizeof slotbuf)
        return 0;
    memcpy(slotbuf, spec, nl);
    slotbuf[nl] = 0;
    long slot;
    if (!split_longs(slotbuf, &slot, 1) || slot < 0 || slot >= PCB_COUNT)
        return 0;
    uint8_t tmp[PSTAT_BLK];
    size_t len;
    if (!decode_hex(eq + 1, tmp, sizeof tmp, &len))
        return 0;
    Proc *p = &procs[slot];
    memset(p->block, 0, sizeof p->block);
    memcpy(p->block, tmp, len);
    p->has_block = 1;
    return 1;
}

static int parse_pstat_tag_opt(const char *spec)
{
    const char *eq = strchr(spec, '=');
    if (!eq || eq == spec)
        return 0;
    char slotbuf[16];
    size_t nl = (size_t)(eq - spec);
    if (nl >= sizeof slotbuf)
        return 0;
    memcpy(slotbuf, spec, nl);
    slotbuf[nl] = 0;
    long slot;
    if (!split_longs(slotbuf, &slot, 1) || slot < 0 || slot >= PCB_COUNT)
        return 0;
    uint8_t tmp[PSTAT_PTH - 1];
    size_t len;
    if (!decode_hex(eq + 1, tmp, sizeof tmp, &len))
        return 0;
    Proc *p = &procs[slot];
    memset(p->tag, 0, sizeof p->tag);
    p->tag[0] = (uint8_t)len;
    memcpy(p->tag + 1, tmp, len);
    p->has_tag = 1;
    return 1;
}

static int parse_pstat_error_opt(const char *spec)
{
    long v[2];
    if (!split_longs(spec, v, 2))
        return 0;
    if (v[0] < 0 || v[0] > 2 || v[1] < 0 || v[1] >= PCB_COUNT)
        return 0;
    pstat_err[v[0]][v[1]] = 1;
    return 1;
}

static int parse_cred_opt(const char *spec)
{
    long v[2];
    if (!split_longs(spec, v, 2))
        return 0;
    if (v[0] < 0 || v[0] > 65535 || v[1] < 0 || v[1] > 65535)
        return 0;
    cred_uid = (uint16_t)v[0];
    cred_gid = (uint16_t)v[1];
    return 1;
}

static int parse_tick_opt(const char *spec)
{
    char *end;
    long mode = strtol(spec, &end, 0);
    if (end == spec || *end != ':')
        return 0;
    const char *cs = end + 1;
    unsigned long count = strtoul(cs, &end, 0);
    if (end == cs || *end || mode < 0 || mode > 255 ||
        count > 0xFFFFFFFFUL)
        return 0;
    tick_mode = (uint8_t)mode;
    tick_count = (uint32_t)count;
    return 1;
}

static int parse_ttygeo_opt(const char *spec)
{
    char *end;
    long cols = strtol(spec, &end, 10);
    if (end == spec || cols < 0 || cols > 255)
        return 0;
    long rows = 24;
    if (*end == 'x') {
        const char *rs = end + 1;
        rows = strtol(rs, &end, 10);
        if (end == rs || *end || rows < 0 || rows > 255)
            return 0;
    } else if (*end) {
        return 0;
    }
    ttygeo_enabled = 1;
    tty_cols = (uint8_t)cols;
    tty_rows = (uint8_t)rows;
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr,
                "usage: cmdsim_a2_3103 BIN IN OUT ERR MAXCYCLES "
                "[--arg A] [--rfile N=P] [--wfile N=P] [--dir N] "
                "[--ttygeo C[xR]] [--tick M:C] [--tick-fail] "
                "[--slp ok|nosys|intr|err] [--proc S:P:S:B:PP:N] "
                "[--pstat-block S=HEX] [--pstat-tag S=HEX] "
                "[--pstat-error M:S] [--cred U:G] [--cred-fail-op OP] "
                "[--log PATH]\n");
        return 125;
    }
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
        } else if (!strcmp(argv[i], "--proc") && i + 1 < argc) {
            if (!parse_proc_opt(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --proc %s\n", argv[i]);
                return 125;
            }
        } else if (!strcmp(argv[i], "--pstat-block") && i + 1 < argc) {
            if (!parse_pstat_block_opt(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --pstat-block\n");
                return 125;
            }
        } else if (!strcmp(argv[i], "--pstat-tag") && i + 1 < argc) {
            if (!parse_pstat_tag_opt(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --pstat-tag\n");
                return 125;
            }
        } else if (!strcmp(argv[i], "--pstat-error") && i + 1 < argc) {
            if (!parse_pstat_error_opt(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --pstat-error\n");
                return 125;
            }
        } else if (!strcmp(argv[i], "--cred") && i + 1 < argc) {
            if (!parse_cred_opt(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --cred\n");
                return 125;
            }
        } else if (!strcmp(argv[i], "--cred-fail-op") && i + 1 < argc) {
            long op;
            if (!split_longs(argv[++i], &op, 1) || op < 0 || op > 255) {
                fprintf(stderr, "cmdsim: bad --cred-fail-op\n");
                return 125;
            }
            fail_cred[op] = 1;
        } else if (!strcmp(argv[i], "--tick") && i + 1 < argc) {
            if (!parse_tick_opt(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --tick\n");
                return 125;
            }
        } else if (!strcmp(argv[i], "--tick-fail")) {
            tick_fail = 1;
        } else if (!strcmp(argv[i], "--slp") && i + 1 < argc) {
            const char *v = argv[++i];
            if (!strcmp(v, "ok"))
                slp_mode = SLP_OK;
            else if (!strcmp(v, "nosys"))
                slp_mode = SLP_NOSYS;
            else if (!strcmp(v, "intr"))
                slp_mode = SLP_INTR;
            else if (!strcmp(v, "err"))
                slp_mode = SLP_ERR;
            else {
                fprintf(stderr, "cmdsim: bad --slp %s\n", v);
                return 125;
            }
        } else if (!strcmp(argv[i], "--ttygeo") && i + 1 < argc) {
            if (!parse_ttygeo_opt(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --ttygeo\n");
                return 125;
            }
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
    size_t binlen;
    uint8_t *bin = readfile(binpath, &binlen);
    if (binlen == 0 || LOAD_BASE + binlen > 0xBF00) {
        fprintf(stderr, "cmdsim: binary size %zu out of window\n", binlen);
        return 125;
    }
    memcpy(ram + LOAD_BASE, bin, binlen);
    if (strcmp(inpath, "-"))
        in_data = readfile(inpath, &in_len);
    fds[0].open = fds[1].open = fds[2].open = 1;

    /* argv staging: argc $0200, ptrs $0201, envc=0 after, strings $0300+
     * high-bit */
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
    wrw((uint16_t)(0x0201 + 2 * nargs), 0);
    ram[0x0201 + 2 * nargs + 2] = 0; /* envc = 0 */

    /* return trampoline at $FFE0 (clear of the $FFFC vectors):
     * pha; lda $FE02; cmp #1; pla; ldx $FE01; lda $FE00; rts */
    uint8_t stub[] = {0x48, 0xAD, 0x02, 0xFE, 0xC9, 0x01, 0x68,
                      0xAE, 0x01, 0xFE, 0xAD, 0x00, 0xFE, 0x60};
    memcpy(ram + STUB_PC, stub, sizeof stub);
    /* init stub at $FE10: cli; ldx #$FF; txs; jmp $0800 */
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
            fprintf(stderr, "CYC %ld pc=%04X\n", cycles, vrEmu6502GetPC(cpu));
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
            char name[64];
            size_t nl = (size_t)(eq - spec);
            if (nl >= sizeof name)
                nl = sizeof name - 1;
            memcpy(name, spec, nl);
            name[nl] = 0;
            for (size_t j = 0; name[j]; j++)
                if (name[j] >= 'a' && name[j] <= 'z')
                    name[j] = (char)(name[j] - 32);
            int idx = find_file(name);
            if (idx >= 0)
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
