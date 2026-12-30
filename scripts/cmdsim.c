/* cmdsim -- run a shipped maux 65C02 /bin binary (loaded at $0800) under
 * vrEmu6502 with a host-side $FF00 syscall shim (A2-3051).
 *
 * The guest binary issues file/process syscalls as JSR $FF00 with Y = call
 * number and A/X = parameter block (docs/SYSCALL.md via liba). This harness
 * watches the PC each tick; on fetching at $FF00 it emulates the call in C
 * against host buffers and resumes through a mailbox trampoline stub at
 * $FFF0 that restores A/X/carry and RTSes (vrEmu6502 has no register setters).
 *
 * Implemented calls (numbers from sdk/maux + liba): SYS_SPAWN(1)/
 * SYS_EXIT(2)/SYS_WAIT(3) (A2-3063: spawn runs the resolved shipped
 * binary as a child cmdsim via CMDSIM_BINDIR with guest argv/env lists;
 * --env stages the env block, --clock sets the SYS_CLOCK image),
 * SYS_PSTAT(6)/CLOCK(7)/DUP2(9)/TICK(10)/FDSTAT(11)/TTYGEO(12)/
 * SIGNAL(14)/SIGPEND(15)/TTYMODE(16) (A2-3056 sh-startup stubs:
 * ttygeo fills 80x24, tick reports 0, sigpend reports none),
 * SYS_VLINK(35)/SYS_DESTROY($C1) (A2-3201: hard-link create + unlink
 * tombstone for the shipped ln(1) suite; --lfile NAME=HOSTPATH writes
 * back a VLINK-created entry only if it still exists at exit),
 * SYS_CREAT($C0), SYS_GFI($C4, access/file_type/blocks fields),
 * SYS_SETPFX($C6)/GETPFX($C7), SYS_OPEN($C8), SYS_READ($CA),
 * SYS_WRITE($CB), SYS_CLOSE($CC), SYS_FLUSH($CD), SYS_SETMARK($CE),
 * SYS_GETMARK($CF), SYS_SETEOF($D0), SYS_GETEOF($D1), native
 * PD_STAT($DE) path/fd/access (22-byte LE reply, direct POSIX errno).
 * Anything else returns carry + $45 and is logged to stderr.
 *
 * Usage: cmdsim BIN STDINFILE|- STDOUTFILE STDERRFILE MAXCYCLES \
 *              --arg A1 [--arg A2 ...] \
 *              --rfile NAME=HOSTPATH [--rfile ...] \
 *              --wfile NAME=HOSTPATH [--wfile ...] \
 *              [--dir NAME]
 * Exit status of cmdsim itself: the guest exit status (SYS_EXIT byte),
 * or 124 on cycle timeout, 125 on shim-internal failure.
 */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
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

static uint8_t ram[65536];
static VrEmu6502 *cpu;

typedef struct { char name[64]; uint8_t *data; size_t len, cap; int is_dir; uint8_t ftyp, acc; int blks_ovr; int deleted; char hostpath[256]; } File; /* A2-3201: deleted = MLI_DESTROY tombstone; hostpath = --lfile writeback target set by SYS_VLINK */
/* A2-3201: --lfile NAME=HOSTPATH writeback targets for files created by
 * SYS_VLINK (the link destination is not staged input, so it cannot be
 * a --rfile/--wfile; it is written out only if the link was created). */
static struct { char name[64]; char hostpath[256]; } lfiles[16];
static int nlfiles;
static File files[MAXFILES]; static int nfiles;
typedef struct { int open; int fileidx; size_t pos; int writable; } Fd;
static Fd fds[MAXFDS];

static uint8_t *in_data; static size_t in_len, in_pos;
static uint8_t *out_data; static size_t out_len, out_cap;
static uint8_t *err_data; static size_t err_len, err_cap;
static const char *out_path, *err_path;
static uint8_t clockbuf[4] = {0, 0, 0, 0};   /* --clock HH*4: $BF90..$BF93 image */
static const char *g_self;
static char *fwd_tokens[128]; static int nfwd;  /* --rfile/--wfile/... forwarded to SPAWN children */
static char g_prefix[66] = "/IN";               /* A2-3187: SYS_GETPFX prefix state */
static int spawn_status;                        /* SYS_WAIT result byte */
static int wj_consumed;                         /* A2-3128: SYS_WAITJOB delivered for current spawn */
static void fwd_push(const char *a, const char *b) {
    if (nfwd + 2 <= 128) { fwd_tokens[nfwd++] = (char *)a; fwd_tokens[nfwd++] = (char *)b; }
}
static int guest_status = -1;
static long syscall_count;

static void *xrealloc(void *p, size_t n) { void *q = realloc(p, n); if (!q) { perror("realloc"); exit(125); } return q; }
static void append(uint8_t **buf, size_t *len, size_t *cap, const uint8_t *src, size_t n) {
    if (*len + n > *cap) { *cap = (*len + n) * 2 + 64; *buf = xrealloc(*buf, *cap); }
    memcpy(*buf + *len, src, n); *len += n;
}
static uint16_t rdw(uint16_t a) { return ram[a] | (ram[a + 1] << 8); }
static void wrw(uint16_t a, uint16_t v) { ram[a] = v & 0xFF; ram[a + 1] = v >> 8; }
static uint32_t rd24(uint16_t a) { return ram[a] | (ram[a + 1] << 8) | ((uint32_t)ram[a + 2] << 16); }
static void wr24(uint16_t a, uint32_t v) { ram[a] = v & 0xFF; ram[a + 1] = (v >> 8) & 0xFF; ram[a + 2] = (v >> 16) & 0xFF; }

/* count-prefixed MLI pathname -> match by basename (driver passes unique names) */
static void mli_path(uint16_t parm, char *dst, size_t cap) {
    uint8_t n = ram[parm];
    size_t i, o = 0, seg = 0;
    for (i = 0; i < n; i++) {
        uint8_t c = ram[parm + 1 + i] & 0x7F;
        if (c == '/') { seg = o; continue; }
        if (o + 1 < cap) dst[o++] = (char)c;
    }
    /* basename = final segment (A2-3063 fix: the A2-3051 version aliased
       `last` to dst itself, so "/bin/printf" matched as "PRI") */
    memmove(dst, dst + seg, o - seg);
    dst[o - seg] = 0;
    for (size_t i = 0; dst[i]; i++)                 /* ProDOS names are uppercase */
        if (dst[i] >= 'a' && dst[i] <= 'z') dst[i] -= 32;
}
static int find_file(const char *name) {
    for (int i = 0; i < nfiles; i++) if (!files[i].deleted && !strcmp(files[i].name, name)) return i;
    return -1;
}
static const char *lfile_hostpath(const char *name) {
    for (int i = 0; i < nlfiles; i++) if (!strcmp(lfiles[i].name, name)) return lfiles[i].hostpath;
    return NULL;
}
static void file_reserve(File *f, size_t n) {
    if (f->len + n > f->cap) { f->cap = (f->len + n) * 2 + 64; f->data = xrealloc(f->data, f->cap); }
}

static uint8_t ret_a, ret_x; static int ret_carry;
static uint8_t *readfile(const char *path, size_t *len);
static void sys_ok(void) { ret_a = 0; ret_x = 0; ret_carry = 0; }
static void sys_err(uint8_t e) { ret_a = e; ret_x = 0; ret_carry = 1; }

static void do_syscall(void) {
    if (getenv("CMDSIM_TRACE")) {
        int sp = vrEmu6502GetStackPointer(cpu);
        uint16_t pp = (vrEmu6502GetX(cpu) << 8) | vrEmu6502GetAcc(cpu);
        fprintf(stderr, "syscall intercept y=%u sp=%02X stk=%02X %02X %02X %02X parm=%04X p=%02X %02X %02X %02X %02X %02X %02X %02X stubtail=%02X %02X %02X %02X\n",
                vrEmu6502GetY(cpu), sp, ram[0x100 + ((sp + 1) & 0xFF)], ram[0x100 + ((sp + 2) & 0xFF)],
                ram[0x100 + ((sp + 3) & 0xFF)], ram[0x100 + ((sp + 4) & 0xFF)], pp,
                ram[pp], ram[pp+1], ram[pp+2], ram[pp+3], ram[pp+4], ram[pp+5], ram[pp+6], ram[pp+7],
                ram[0xFFFA], ram[0xFFFB], ram[0xFFFC], ram[0xFFFD]);
    }
    uint8_t y = vrEmu6502GetY(cpu);
    uint16_t parm = (vrEmu6502GetX(cpu) << 8) | vrEmu6502GetAcc(cpu);
    syscall_count++;
    switch (y) {
    case 2: /* SYS_EXIT: parm points at the status byte */
        guest_status = ram[parm];
        return;
    case 11: { /* SYS_FDSTAT: parm byte = fd; A = type, carry = error bit */
        uint8_t fd = ram[parm];
        if (fd >= MAXFDS) { ret_a = 0x43; ret_x = 1; ret_carry = 0; return; }
        ret_a = (fd == 0 && getenv("CMDSIM_STDIN_PIPE")) ? 1 : (fd < 3) ? 0x80 : 3; ret_x = 0; ret_carry = 0; return;
    }
    case 14: /* SYS_SIGNAL: best-effort, always succeeds here */
        sys_ok(); return;
    case 15: /* SYS_SIGPEND: no signals ever pending in the sim */
        ret_a = 0; ret_x = 0; ret_carry = 0; return;
    case 6: { /* SYS_PSTAT: zero the 6-byte record at buf=parm+1 */
        uint16_t buf = rdw(parm + 1);
        for (int i = 0; i < 6; i++) ram[buf + i] = 0;
        sys_ok(); return;
    }
    case 7: { /* SYS_CLOCK: buf=parm (2-byte ptr); write the --clock image */
        uint16_t buf = rdw(parm);
        ram[buf] = clockbuf[0]; ram[buf+1] = clockbuf[1]; ram[buf+2] = clockbuf[2]; ram[buf+3] = clockbuf[3];
        sys_ok(); return;
    }
    case 4: /* SYS_PIPE (A2-3187): pipes cannot cross the spawn-child
               * process boundary, so fail the call (carry+$45, the same
               * result as the previous unimplemented path) and let the
               * guest exercise its own pipe-failure handling. */
        sys_err(0x45); return;
    case 1: { /* SYS_SPAWN (A2-3063): parm=+0 path,+2 argv,+4 fdactions,+6 envp.
                 Runs the resolved shipped binary as a child cmdsim process
                 (same harness, CMDSIM_BINDIR) with the guest argv/env lists;
                 child stdout/stderr append to our fd1/fd2 buffers, stdin is
                 our remaining input. Status is delivered by SYS_WAIT.
                 A2-3187: FDACT_DUP (op=1,dst,src) onto fd 0/1/2 is now
                 honoured -- child stdin is seeded from the source file,
                 child stdout/stderr land in the source file at its pos
                 (truncating the tail) instead of our stdio buffers. */
        char path_s[256], base[128];
        uint16_t argvp = rdw(parm + 2), envp = rdw(parm + 6);
        int redir_fd[3] = {-1, -1, -1}; /* child fd -> parent fd for DUPs */
        if (rdw(parm + 4)) {
            uint16_t fa = rdw(parm + 4);
            for (int i = 0; i < 12; i++) {
                uint8_t op = ram[fa], dst = ram[fa + 1], src = ram[fa + 2];
                fa += 3;
                if (op == 0) break;
                if (op == 1 && dst < 3 && src < MAXFDS && fds[src].open)
                    redir_fd[dst] = src;
            }
        }
        {   /* read path string (hi-bit -> low) */
            uint16_t a = rdw(parm); int o = 0;
            while (ram[a] && o < 250) { path_s[o++] = (char)(ram[a++] & 0x7F); }
            path_s[o] = 0;
        }
        char *argv_s[40]; int nargv = 0;
        for (uint16_t a = argvp; a && nargv < 40; a += 2) {
            uint16_t sp = rdw(a); if (!sp) break;
            char *s = xrealloc(NULL, 512); int o = 0;
            while (ram[sp] && o < 500) { s[o++] = (char)(ram[sp++] & 0x7F); } s[o] = 0;
            argv_s[nargv++] = s;
        }
        char *env_s[64]; int nenv = 0;
        if (envp) for (uint16_t a = envp; a && nenv < 64; a += 2) {
            uint16_t sp = rdw(a); if (!sp) break;
            char *s = xrealloc(NULL, 512); int o = 0;
            while (ram[sp] && o < 500) { s[o++] = (char)(ram[sp++] & 0x7F); } s[o] = 0;
            env_s[nenv++] = s;
        }
        const char *bd = getenv("CMDSIM_BINDIR");
        const char *slash = strrchr(path_s, '/');
        const char *bn = slash ? slash + 1 : path_s;
        { size_t o = 0; while (bn[o] && o + 1 < sizeof base) { base[o] = bn[o]; o++; } base[o] = 0; }
        for (int i = 0; base[i]; i++) if (base[i] >= 'A' && base[i] <= 'Z') base[i] += 32;
        char childbin[512];
        if (bd) {
            size_t o = 0; const char *p = bd;
            while (*p && o + 1 < sizeof childbin) childbin[o++] = *p++;
            if (o && childbin[o - 1] != '/' && o + 1 < sizeof childbin) childbin[o++] = '/';
            p = base;
            while (*p && o + 1 < sizeof childbin) childbin[o++] = *p++;
            childbin[o] = 0;
        } else childbin[0] = 0;
        FILE *probe = bd ? fopen(childbin, "rb") : NULL;
        if (!probe) { sys_err(0x44); return; }
        fclose(probe);
        char intmpl[] = "/tmp/cmdsim-spawn-in-XXXXXX", outtmpl[] = "/tmp/cmdsim-spawn-out-XXXXXX", errtmpl[] = "/tmp/cmdsim-spawn-err-XXXXXX";
        int ifd = mkstemp(intmpl), ofd = mkstemp(outtmpl), efd = mkstemp(errtmpl);
        if (ifd < 0 || ofd < 0 || efd < 0) { sys_err(0x46); return; }
        if (redir_fd[0] >= 0) {
            File *rf = &files[fds[redir_fd[0]].fileidx];
            size_t from = fds[redir_fd[0]].pos;
            if (from < rf->len) { ssize_t w = write(ifd, rf->data + from, rf->len - from); (void)w; }
        } else if (in_data && in_len > in_pos) { ssize_t w = write(ifd, in_data + in_pos, in_len - in_pos); (void)w; }
        close(ifd); close(ofd); close(efd);
        pid_t pid = fork();
        if (pid == 0) {
            char selfbuf[512];
            ssize_t n = readlink("/proc/self/exe", selfbuf, sizeof selfbuf - 1);
            const char *exe = "/proc/self/exe";
            if (n > 0) { selfbuf[n] = 0; exe = selfbuf; }
            char *cargv[220]; int ci = 0;
            cargv[ci++] = (char *)exe; cargv[ci++] = childbin; cargv[ci++] = intmpl; cargv[ci++] = outtmpl; cargv[ci++] = errtmpl; cargv[ci++] = "20000000";
            for (int i = 0; i < nargv && ci < 200; i++) { cargv[ci++] = "--arg"; cargv[ci++] = argv_s[i]; }
            for (int i = 0; i < nenv && ci < 200; i++) { cargv[ci++] = "--env"; cargv[ci++] = env_s[i]; }
            for (int i = 0; i < nfwd && ci < 210; i++) cargv[ci++] = fwd_tokens[i];
            cargv[ci] = NULL;
            execv(exe, cargv);
            _exit(125);
        }
        int wst = 0; waitpid(pid, &wst, 0);
        spawn_status = WIFEXITED(wst) ? WEXITSTATUS(wst) : 125; wj_consumed = 0;
        {   size_t n; uint8_t *b = readfile(outtmpl, &n);
            if (redir_fd[1] >= 0) {
                File *rf = &files[fds[redir_fd[1]].fileidx];
                size_t at = fds[redir_fd[1]].pos;
                file_reserve(rf, n);
                if (at + n > rf->cap) { rf->cap = at + n + 64; rf->data = xrealloc(rf->data, rf->cap); }
                memcpy(rf->data + at, b, n);
                fds[redir_fd[1]].pos = at + n; rf->len = at + n;
            } else append(&out_data, &out_len, &out_cap, b, n);
            free(b);
            b = readfile(errtmpl, &n);
            if (redir_fd[2] >= 0) {
                File *rf = &files[fds[redir_fd[2]].fileidx];
                size_t at = fds[redir_fd[2]].pos;
                file_reserve(rf, n);
                if (at + n > rf->cap) { rf->cap = at + n + 64; rf->data = xrealloc(rf->data, rf->cap); }
                memcpy(rf->data + at, b, n);
                fds[redir_fd[2]].pos = at + n; rf->len = at + n;
            } else append(&err_data, &err_len, &err_cap, b, n);
            free(b); }
        unlink(intmpl); unlink(outtmpl); unlink(errtmpl);
        for (int i = 0; i < nargv; i++) free(argv_s[i]);
        for (int i = 0; i < nenv; i++) free(env_s[i]);
        ret_a = 1; ret_x = 0; ret_carry = 0; return;
    }
    case 17: /* SYS_TCSETFG: parm = {count, pid...}; accept (fg_job) */
        sys_ok(); return;
    case 19: { /* SYS_WAITJOB (posixproc waitpid): parm=+0 kindbuf ptr,
                  +2 options. A = pid (1), kind = {0 exited, status}. */
        uint16_t kb = rdw(parm);
        if (wj_consumed) { ret_a = 0; ret_x = 0; ret_carry = 0; return; }
        wj_consumed = 1;
        ram[kb] = 0; ram[kb + 1] = (uint8_t)spawn_status;
        ret_a = 1; ret_x = 0; ret_carry = 0; return;
    }
    case 3: { /* SYS_WAIT: parm = ptr to 1-byte status-out */
        uint16_t sp = rdw(parm);
        ram[sp] = (uint8_t)spawn_status;
        sys_ok(); return;
    }
    case 9: { /* SYS_DUP2: parm+0=oldfd, parm+1=newfd; returns newfd */
        uint8_t o = ram[parm], n = ram[parm + 1];
        if (o >= MAXFDS || n >= MAXFDS || !fds[o].open) { sys_err(0x43); return; }
        if (o != n) fds[n] = fds[o];
        ret_a = n; ret_x = 0; ret_carry = 0; return;
    }
    case 10: { /* SYS_TICK: buf=parm (2-byte ptr); deterministic 0 ticks */
        uint16_t buf = rdw(parm);
        ram[buf] = 0; ram[buf+1] = 0;
        sys_ok(); return;
    }
    case 12: { /* SYS_TTYGEO: buf=parm, fd=parm+2; 80x24, backend 0, discipline 0 */
        uint16_t buf = rdw(parm);
        ram[buf] = 80; ram[buf+1] = 24; ram[buf+2] = 0; ram[buf+3] = 0;
        sys_ok(); return;
    }
    case 16: /* SYS_TTYMODE: accept, no state */
        sys_ok(); return;
    case 0xC0: { /* SYS_CREAT: ProDOS CREATE: duplicate name -> $47, no truncation */
        char name[64]; mli_path(rdw(parm + 1), name, sizeof name);
        int idx = find_file(name);
        if (idx >= 0) {
            if (files[idx].is_dir) { sys_err(0x44); return; }
            sys_err(0x47); return;
        }
        if (nfiles >= MAXFILES) { sys_err(0x46); return; }
        idx = nfiles++;
        memset(&files[idx], 0, sizeof files[idx]);
        snprintf(files[idx].name, sizeof files[idx].name, "%s", name);
        files[idx].data = xrealloc(files[idx].data, 64); files[idx].cap = 64;
        files[idx].blks_ovr = -1;
        sys_ok(); return;
    }
    case 35: { /* SYS_VLINK (A2-3201): parm block {pcount=2, old(2), new(2), pad};
                  * paths are count-prefixed (maux_mkpath), matched by basename
                  * like every other MLI path here. Missing old -> $44,
                  * existing new -> $47, directory old -> $44. The created
                  * entry copies the old file's bytes (hard-link aliasing is
                  * not observable within a single ln(1) run). */
        char oldn[64], newn[64];
        mli_path(rdw(parm + 1), oldn, sizeof oldn);
        mli_path(rdw(parm + 3), newn, sizeof newn);
        int oi = find_file(oldn);
        if (oi < 0 || files[oi].is_dir) { sys_err(0x44); return; }
        if (find_file(newn) >= 0) { sys_err(0x47); return; }
        int idx = -1;
        for (int i = 0; i < nfiles; i++) if (files[i].deleted) { idx = i; break; }
        if (idx < 0) {
            if (nfiles >= MAXFILES) { sys_err(0x46); return; }
            idx = nfiles++;
        }
        memset(&files[idx], 0, sizeof files[idx]);
        snprintf(files[idx].name, sizeof files[idx].name, "%s", newn);
        files[idx].ftyp = files[oi].ftyp; files[idx].acc = files[oi].acc; files[idx].blks_ovr = -1;
        files[idx].len = files[oi].len;
        files[idx].cap = files[oi].len > 64 ? files[oi].len : 64;
        files[idx].data = xrealloc(NULL, files[idx].cap);
        if (files[oi].len) memcpy(files[idx].data, files[oi].data, files[oi].len);
        const char *hp = lfile_hostpath(newn);
        if (hp) snprintf(files[idx].hostpath, sizeof files[idx].hostpath, "%s", hp);
        sys_ok(); return;
    }
    case 0xC1: { /* SYS_DESTROY (A2-3201): unlink(2) -> MLI_DESTROY; tombstone the
                  * staged entry so a following VLINK/CREAT can reuse the name.
                  * Missing -> $44; directory -> $4E (ENOTEMPTY, as fs.c maps). */
        char name[64]; mli_path(rdw(parm + 1), name, sizeof name);
        int idx = find_file(name);
        if (idx < 0) { sys_err(0x44); return; }
        if (files[idx].is_dir) { sys_err(0x4E); return; }
        files[idx].deleted = 1;
        sys_ok(); return;
    }
    case 0xC4: { /* SYS_GFI: storage_type at parm+7 */
        char name[64]; mli_path(rdw(parm + 1), name, sizeof name);
        int idx = find_file(name);
        if (idx < 0) {
            /* A2-3128: shell PATH probe (msh find_cmd file_kind) for a
             * bindir binary not staged as --rfile: report it as a regular
             * SYS file so SYS_SPAWN can resolve the child itself. */
            const char *bd = getenv("CMDSIM_BINDIR");
            if (bd) {
                char base[72]; size_t o = 0; const char *sl = strrchr(name, '/');
                const char *bn = sl ? sl + 1 : name;
                while (bn[o] && o + 1 < sizeof base) { char c = bn[o]; base[o++] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
                base[o] = 0;
                char hostpath[512]; snprintf(hostpath, sizeof hostpath, "%s/%s", bd, base);
                FILE *f = fopen(hostpath, "rb");
                if (f) { fseek(f, 0, SEEK_END); long sz = ftell(f); fclose(f);
                    ram[parm + 3] = 0xC3; ram[parm + 4] = 0x06; ram[parm + 7] = 0x01;
                    wrw(parm + 8, (uint16_t)((sz + 511) / 512)); sys_ok(); return; }
            }
            sys_err(0x44); return;
        }
        ram[parm + 3] = files[idx].acc;
        ram[parm + 4] = files[idx].ftyp;
        ram[parm + 7] = files[idx].is_dir ? 0x0D : 0x01;
        wrw(parm + 8, (uint16_t)(files[idx].blks_ovr >= 0 ? (size_t)files[idx].blks_ovr : (files[idx].len + 511) / 512));
        sys_ok(); return;
    }
    case 0xC7: { /* SYS_GETPFX: parm+1 = buffer, count-prefixed current prefix */
        uint16_t buf = rdw(parm + 1);
        size_t n = strlen(g_prefix);
        ram[buf] = (uint8_t)n; memcpy(ram + buf + 1, g_prefix, n);
        sys_ok(); return;
    }
    case 0xC6: { /* SYS_SETPFX (A2-3187): validate against the workstation
                  * directory inventory + staged --dir entries, then store
                  * the normalized (uppercased, no trailing '/') prefix so
                  * a later GETPFX (getcwd / mkpath dot handling) observes
                  * the cd. Unknown path -> ProDOS $44, like SETPFX. */
        uint16_t pp = rdw(parm + 1);
        uint8_t n = ram[pp];
        char path[66]; size_t o = 0;
        for (uint8_t i = 0; i < n && o + 1 < sizeof path; i++) {
            char c = (char)(ram[pp + 1 + i] & 0x7F);
            if (c >= 'a' && c <= 'z') c -= 32;
            path[o++] = c;
        }
        path[o] = 0;
        while (o > 1 && path[o - 1] == '/') path[--o] = 0;
        if (o == 0) { sys_err(0x44); return; }
        static const char *known[] = {"/", "/BIN", "/DEV", "/ETC", "/HOME",
            "/HOME/APPLE", "/IN", "/ROOT", "/TMP", "/USR", "/USR/LOG",
            "/USR/PKG", "/VAR", "/VAR/RUN", "/VAR/WWW", NULL};
        int ok = 0;
        for (int i = 0; known[i]; i++) if (!strcmp(path, known[i])) { ok = 1; break; }
        if (!ok) { /* staged --dir: match full "/NAME" or trailing component */
            const char *base = strrchr(path, '/');
            base = base ? base + 1 : path;
            for (int i = 0; i < nfiles; i++)
                if (files[i].is_dir && (!strcmp(base, files[i].name) ||
                    (path[0] == '/' && !strcmp(path + 1, files[i].name)))) { ok = 1; break; }
        }
        if (!ok) { sys_err(0x44); return; }
        snprintf(g_prefix, sizeof g_prefix, "%s", path);
        sys_ok(); return;
    }
    case 0xC8: { /* SYS_OPEN: ref_num out at parm+5 */
        char name[64]; mli_path(rdw(parm + 1), name, sizeof name);
        if (getenv("CMDSIM_TRACE")) { uint16_t pp = rdw(parm + 1); fprintf(stderr, "OPEN path='%s' raw=%02X %02X %02X %02X %02X %02X %02X %02X\n", name, ram[pp], ram[pp+1], ram[pp+2], ram[pp+3], ram[pp+4], ram[pp+5], ram[pp+6], ram[pp+7]); }
        int idx = find_file(name);
        if (idx < 0) { sys_err(0x44); return; }
        if (files[idx].is_dir && ram[parm] != 0x83) { sys_err(0x44); return; } /* write-open a dir: ProDOS refuses */
        int fd = -1;
        for (int i = 3; i < MAXFDS; i++) if (!fds[i].open) { fd = i; break; }
        if (fd < 0) { sys_err(0x46); return; }
        fds[fd].open = 1; fds[fd].fileidx = idx; fds[fd].pos = 0;
        fds[fd].writable = (ram[parm] != 0x83 /* OPEN_RO */);
        ram[parm + 5] = (uint8_t)fd;
        ret_a = 0; ret_carry = 0; return;
    }
    case 0xCC: { /* SYS_CLOSE */
        uint8_t fd = ram[parm + 1];
        if (fd < MAXFDS) fds[fd].open = 0;
        sys_ok(); return;
    }
    case 0xCD: /* SYS_FLUSH */
        sys_ok(); return;
    case 0xCE: case 0xCF: case 0xD0: case 0xD1: {
        uint8_t fd = ram[parm + 1];
        if (fd >= MAXFDS || !fds[fd].open) { sys_err(0x43); return; }
        File *f = &files[fds[fd].fileidx];
        if (y == 0xCE) { fds[fd].pos = rd24(parm + 2); if (getenv("CMDSIM_TRACE")) fprintf(stderr, "SETMARK fd=%u pos=%zu\n", fd, fds[fd].pos); }
        else if (y == 0xCF) wr24(parm + 2, (uint32_t)fds[fd].pos);
        else if (y == 0xD0) { size_t n = rd24(parm + 2); file_reserve(f, 0); if (n > f->cap) { f->cap = n + 64; f->data = xrealloc(f->data, f->cap); } if (n > f->len) memset(f->data + f->len, 0, n - f->len); f->len = n; }
        else { wr24(parm + 2, (uint32_t)f->len); if (getenv("CMDSIM_TRACE")) fprintf(stderr, "GETEOF fd=%u len=%zu -> %02X %02X %02X\n", fd, f->len, ram[parm+2], ram[parm+3], ram[parm+4]); }
        sys_ok(); return;
    }
    case 0xDE: { /* SYS PD_STAT: kind 2 path, 3 fd, 4 access; 22-byte LE out */
        uint8_t kind = ram[parm];
        uint16_t a = rdw(parm + 1);
        uint16_t b = rdw(parm + 3);
        int idx = -1;
        if (kind != 2 && kind != 3 && kind != 4) { sys_err(22); return; }
        if (kind == 2 || kind == 4) {
            char name[64];
            if (kind == 4 && (ram[parm + 4] || (ram[parm + 3] & 0xF8))) { sys_err(22); return; }
            mli_path(a, name, sizeof name);
            idx = find_file(name);
            if (idx < 0) { sys_err(2); return; } /* N_ENOENT */
            if (kind == 4) {
                uint8_t want = ram[parm + 3] & 7;
                if ((want & 1) && !files[idx].is_dir) { sys_err(13); return; }
                sys_ok(); return;
            }
        } else { /* kind 3: open fd; non-file/tty/pipe keeps legacy fallback */
            if (a < 3) { sys_err(22); return; } /* N_EINVAL: stdio -> legacy fallback */
            if (a >= MAXFDS || !fds[a].open) { sys_err(9); return; } /* N_EBADF */
            idx = fds[a].fileidx;
        }
        {
            File *f = &files[idx];
            uint16_t mode = f->is_dir ? 0x41ED : 0x81A4;
            uint32_t size = f->is_dir ? 0 : (uint32_t)f->len;
            uint16_t blocks = (uint16_t)(f->blks_ovr >= 0 ? f->blks_ovr : (size ? (uint16_t)((size + 511) >> 9) : 1));
            if (b < 0x200 || b >= 0xC000 || b + 22 > 0xC000) { sys_err(22); return; }
            memset(ram + b, 0, 22);
            wrw(b, (uint16_t)(idx + 1));
            wrw((uint16_t)(b + 2), mode);
            wrw((uint16_t)(b + 8), f->is_dir ? 2 : 1);
            ram[b + 10] = (uint8_t)size;
            ram[b + 11] = (uint8_t)(size >> 8);
            ram[b + 12] = (uint8_t)(size >> 16);
            ram[b + 13] = (uint8_t)(size >> 24);
            wrw((uint16_t)(b + 14), blocks);
            wrw((uint16_t)(b + 20), 0); /* Minix dev = 0 */
            sys_ok(); return;
        }
    }
    case 0xCA: { /* SYS_READ */
        uint8_t fd = ram[parm + 1];
        uint16_t buf = rdw(parm + 2);
        unsigned req = rdw(parm + 4) & 0x7FFF;
        size_t avail = 0; const uint8_t *src = NULL;
        if (fd == 0) { avail = in_pos < in_len ? in_len - in_pos : 0; src = in_data ? in_data + in_pos : NULL; }
        else if (fd >= 3 && fd < MAXFDS && fds[fd].open) {
            File *f = &files[fds[fd].fileidx];
            avail = fds[fd].pos < f->len ? f->len - fds[fd].pos : 0; src = f->data + fds[fd].pos;
        } else { sys_err(0x43); return; }
        if (!avail) { sys_err(0x4C); return; } /* MLI EOF */
        size_t n = avail < req ? avail : req;
        for (size_t i = 0; i < n; i++) ram[(uint16_t)(buf + i)] = src[i];
        wrw(parm + 6, (uint16_t)n);
        if (fd == 0) in_pos += n; else fds[fd].pos += n;
        ret_a = 0; ret_carry = 0; return;
    }
    case 0xCB: { /* SYS_WRITE */
        uint8_t fd = ram[parm + 1];
        uint16_t buf = rdw(parm + 2);
        unsigned req = rdw(parm + 4) & 0x7FFF;
        if (fd == 1) append(&out_data, &out_len, &out_cap, ram + buf, req);
        else if (fd == 2) append(&err_data, &err_len, &err_cap, ram + buf, req);
        else if (fd >= 3 && fd < MAXFDS && fds[fd].open) {
            File *f = &files[fds[fd].fileidx];
            file_reserve(f, req);
            if (fds[fd].pos + req > f->len) f->len = fds[fd].pos + req;
            memcpy(f->data + fds[fd].pos, ram + buf, req);
            fds[fd].pos += req;
        } else { sys_err(0x43); return; }
        wrw(parm + 6, (uint16_t)req);
        if (getenv("CMDSIM_TRACE") && fd >= 3) fprintf(stderr, "WRITE fd=%u pos=%zu req=%u\n", fd, fds[fd].pos, req);
        ret_a = 0; ret_carry = 0; return;
    }
    case 37: /* SYS_XUNLINK: no typed destroy here; NOSYS so SDK
       unlink/rmdir degrade to GFI + DESTROY, as on direct images */
        sys_err(0xE2); return;
    case 0xDC: /* PD_GETDENTS (A2-3765): no native dirent model here;
       NOSYS so the SDK dir reader falls back to legacy blocks */
        sys_err(0xE2); return;
    default:
        fprintf(stderr, "cmdsim: unimplemented syscall Y=%u parm=%04X\n", y, parm);
        sys_err(0x45); return;
    }
}

static uint8_t shim_read(uint16_t a, bool dbg) { (void)dbg; return ram[a]; }
static void shim_write(uint16_t a, uint8_t v) { ram[a] = v; }

static uint8_t *readfile(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(125); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = xrealloc(NULL, n > 0 ? n : 1);
    if (n > 0 && fread(b, 1, n, f) != (size_t)n) { perror("fread"); exit(125); }
    fclose(f); *len = (size_t)n; return b;
}
static void writefile(const char *path, const uint8_t *b, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(125); }
    if (n && fwrite(b, 1, n, f) != n) { perror("fwrite"); exit(125); }
    fclose(f);
}
static void load_named(const char *spec, int writable, int is_dir) {
    const char *eq = strchr(spec, '=');
    if (nfiles >= MAXFILES) { fprintf(stderr, "cmdsim: too many files\n"); exit(125); }
    File *f = &files[nfiles];
    memset(f, 0, sizeof *f);
    if (!eq) eq = spec + strlen(spec);
    size_t nl = eq - spec; if (nl >= sizeof f->name) nl = sizeof f->name - 1;
    memcpy(f->name, spec, nl); f->name[nl] = 0;
    for (size_t i = 0; f->name[i]; i++)
        if (f->name[i] >= 'a' && f->name[i] <= 'z') f->name[i] -= 32;
    f->is_dir = is_dir; f->ftyp = 0x04; f->acc = 0xE5; f->blks_ovr = -1;
    if (!is_dir) {
        if (writable) { /* preload existing host content (tee -a / truncate cases) */
            FILE *probe = fopen(eq + 1, "rb");
            if (probe) { fclose(probe); f->data = readfile(eq + 1, &f->len); f->cap = f->len > 64 ? f->len : 64; if (f->cap > f->len) f->data = xrealloc(f->data, f->cap); }
            else { f->data = xrealloc(NULL, 64); f->cap = 64; f->len = 0; }
        }
        else f->data = readfile(eq + 1, &f->len), f->cap = f->len;
    }
    nfiles++;
}

int main(int argc, char **argv) {
    if (argc < 6) { fprintf(stderr, "usage: cmdsim BIN IN OUT ERR MAXCYCLES [--arg A] [--rfile N=P] [--wfile N=P] [--dir N]\n"); return 125; }
    const char *binpath = argv[1], *inpath = argv[2];
    out_path = argv[3]; err_path = argv[4];
    long maxcycles = atol(argv[5]);
    const char *args[32]; int nargs = 0;
    const char *envs[64]; int nenvs = 0;
    g_self = argv[0];
    for (int i = 6; i < argc; i++) {
        if (!strcmp(argv[i], "--arg") && i + 1 < argc) args[nargs++] = argv[++i];
        else if (!strcmp(argv[i], "--env") && i + 1 < argc) envs[nenvs++] = argv[++i];
        else if (!strcmp(argv[i], "--clock") && i + 1 < argc) {
            const char *h = argv[++i]; fwd_push("--clock", (char *)h);
            for (int k = 0; k < 4; k++) { unsigned v; if (sscanf(h + 2 * k, "%2x", &v) != 1) return 125; clockbuf[k] = (uint8_t)v; }
        }
        else if (!strcmp(argv[i], "--rfile") && i + 1 < argc) { fwd_push("--rfile", argv[i + 1]); load_named(argv[++i], 0, 0); }
        else if (!strcmp(argv[i], "--wfile") && i + 1 < argc) { fwd_push("--wfile", argv[i + 1]); load_named(argv[++i], 1, 0); }
        else if (!strcmp(argv[i], "--lfile") && i + 1 < argc) { /* A2-3201: register only; nothing staged */
            fwd_push("--lfile", argv[i + 1]);
            const char *spec = argv[++i]; const char *eq = strchr(spec, '=');
            if (!eq || nlfiles >= 16) return 125;
            char *nm = lfiles[nlfiles].name; size_t nl = (size_t)(eq - spec);
            if (nl >= sizeof lfiles[nlfiles].name) nl = sizeof lfiles[nlfiles].name - 1;
            memcpy(nm, spec, nl); nm[nl] = 0;
            for (size_t k = 0; nm[k]; k++) if (nm[k] >= 'a' && nm[k] <= 'z') nm[k] -= 32;
            snprintf(lfiles[nlfiles].hostpath, sizeof lfiles[nlfiles].hostpath, "%s", eq + 1);
            nlfiles++;
        }
        else if (!strcmp(argv[i], "--dir") && i + 1 < argc) { fwd_push("--dir", argv[i + 1]); load_named(argv[i + 1], 0, 1), i++; }
        else if ((!strcmp(argv[i], "--ftyp") || !strcmp(argv[i], "--acc") || !strcmp(argv[i], "--blks")) && i + 1 < argc) {
            const char *spec = argv[++i]; fwd_push(argv[i - 1], (char *)spec); const char *eq = strchr(spec, '='); if (!eq) return 125;
            char nm[64]; size_t nl = (size_t)(eq - spec); if (nl >= sizeof nm) nl = sizeof nm - 1;
            memcpy(nm, spec, nl); nm[nl] = 0;
            for (size_t k = 0; nm[k]; k++) if (nm[k] >= 'a' && nm[k] <= 'z') nm[k] -= 32;
            int idx = find_file(nm); if (idx < 0) { fprintf(stderr, "cmdsim: attr for unknown file %s\n", nm); return 125; }
            if (!strcmp(argv[i - 1], "--ftyp")) files[idx].ftyp = (uint8_t)strtol(eq + 1, NULL, 0);
            else if (!strcmp(argv[i - 1], "--acc")) files[idx].acc = (uint8_t)strtol(eq + 1, NULL, 0);
            else files[idx].blks_ovr = (int)strtol(eq + 1, NULL, 0);
        }
        else { fprintf(stderr, "cmdsim: bad option %s\n", argv[i]); return 125; }
    }
    size_t binlen; uint8_t *bin = readfile(binpath, &binlen);
    if (binlen == 0 || LOAD_BASE + binlen > 0xBF00) { fprintf(stderr, "cmdsim: binary size %zu out of window\n", binlen); return 125; }
    memcpy(ram + LOAD_BASE, bin, binlen);
    if (strcmp(inpath, "-")) in_data = readfile(inpath, &in_len);
    fds[0].open = fds[1].open = fds[2].open = 1;

    /* argv staging: argc $0200, ptrs $0201, envc=0 after, strings $0300+ hi-bit */
    ram[0x0200] = (uint8_t)nargs;
    uint16_t sp = 0x0300;
    for (int i = 0; i < nargs; i++) {
        wrw(0x0201 + 2 * i, sp);
        for (const char *s = args[i]; *s; s++) ram[sp++] = (uint8_t)(*s | 0x80);
        ram[sp++] = 0;
    }
    wrw(0x0201 + 2 * nargs, 0);
    /* env block (A2-3063): envc at ARGV+2*argc, envp ptrs follow, strings
       continue in the $0300 region after the argv strings. */
    uint16_t envc_at = 0x0201 + 2 * nargs;
    ram[envc_at] = (uint8_t)nenvs;
    for (int i = 0; i < nenvs; i++) {
        wrw(envc_at + 1 + 2 * i, sp);
        for (const char *s = envs[i]; *s; s++) ram[sp++] = (uint8_t)(*s | 0x80);
        ram[sp++] = 0;
    }

    /* return trampoline at $FFE0 (clear of the $FFFC vectors): pha; lda $FE02; cmp #1; pla; ldx $FE01; lda $FE00; rts */
    uint8_t stub[] = {0x48, 0xAD, 0x02, 0xFE, 0xC9, 0x01, 0x68, 0xAE, 0x01, 0xFE, 0xAD, 0x00, 0xFE, 0x60};
    memcpy(ram + STUB_PC, stub, sizeof stub);
    /* init stub at $FE10: cli; ldx #$FF; txs; jmp $0800 */
    uint8_t initstub[] = {0x58, 0xA2, 0xFF, 0x9A, 0x4C, 0x00, 0x08};
    memcpy(ram + INIT_PC, initstub, sizeof initstub);
    ram[0xFFFC] = INIT_PC & 0xFF; ram[0xFFFD] = INIT_PC >> 8;

    cpu = vrEmu6502New(CPU_W65C02, shim_read, shim_write);
    if (!cpu) { fprintf(stderr, "cmdsim: no cpu\n"); return 125; }
    vrEmu6502Reset(cpu);
    long cycles = 0;
    int trace = getenv("CMDSIM_TRACE") != NULL;
    while (cycles < maxcycles) {
        if (trace && (cycles < 300 || cycles % 2000 == 0))
            fprintf(stderr, "trace cyc=%ld pc=%04X sp=%02X a=%02X\n", cycles,
                    vrEmu6502GetPC(cpu), vrEmu6502GetStackPointer(cpu), vrEmu6502GetAcc(cpu));
        if (vrEmu6502GetPC(cpu) == SYSCALL_PC) {
            do_syscall();
            if (guest_status >= 0) break;
            ram[MB_A] = ret_a; ram[MB_X] = ret_x; ram[MB_C] = ret_carry ? 1 : 0;
            vrEmu6502SetPC(cpu, STUB_PC);
        }
        vrEmu6502Tick(cpu);
        cycles++;
    }
    writefile(out_path, out_data, out_len);
    writefile(err_path, err_data, err_len);
    /* write back --wfile buffers to their host paths */
    for (int i = 6; i < argc; i++) {
        if (!strcmp(argv[i], "--wfile") && i + 1 < argc) {
            const char *spec = argv[++i]; const char *eq = strchr(spec, '=');
            char name[64]; size_t nl = eq - spec; if (nl >= 64) nl = 63;
            memcpy(name, spec, nl); name[nl] = 0;
            for (size_t i = 0; name[i]; i++) if (name[i] >= 'a' && name[i] <= 'z') name[i] -= 32;
            int idx = find_file(name);
            if (idx >= 0) writefile(eq + 1, files[idx].data, files[idx].len);
            else unlink(eq + 1); /* A2-3360 EVD-01: destroyed --wfile must not leave stale host bytes */
        }
    }
    /* A2-3201: write back --lfile buffers (created by SYS_VLINK) only when
     * the entry still exists; a failed or destroyed link leaves no file. */
    for (int i = 6; i < argc; i++) {
        if (!strcmp(argv[i], "--lfile") && i + 1 < argc) {
            const char *spec = argv[++i]; const char *eq = strchr(spec, '=');
            char name[64]; size_t nl = eq - spec; if (nl >= 64) nl = 63;
            memcpy(name, spec, nl); name[nl] = 0;
            for (size_t k = 0; name[k]; k++) if (name[k] >= 'a' && name[k] <= 'z') name[k] -= 32;
            int idx = find_file(name);
            if (idx >= 0 && files[idx].hostpath[0]) writefile(files[idx].hostpath, files[idx].data, files[idx].len);
        }
    }
    fprintf(stderr, "cmdsim: cycles=%ld syscalls=%ld status=%d final_pc=%04X\n", cycles, syscall_count, guest_status, vrEmu6502GetPC(cpu));
    if (guest_status < 0) return 124;
    return guest_status;
}
