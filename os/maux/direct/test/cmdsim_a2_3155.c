/* cmdsim_a2_3155 -- deterministic HOST runner for the shipped maux 65C02
 * /bin/{dirname,basename,realpath,readlink} binaries, loaded at $0800 under
 * vrEmu6502 with a host-side $FF00 syscall shim (A2-3155).
 *
 * Guest binaries enter at $0800 with maux's startup ABI: argc at $0200,
 * argv pointers at $0201, NUL-terminated high-bit strings from $0300.  The
 * runner watches the PC each tick; when the guest calls JSR $FF00 it emulates
 * the call in C against host buffers and resumes through a mailbox trampoline
 * at $FFE0 that restores A/X/carry and RTSes (vrEmu6502 has no register
 * setters).  C tools get the libc startup wrapper that clears bit 7 of argv;
 * the assembly liba tools (dirname/basename/realpath) see raw high-bit argv.
 *
 * Implemented calls: SYS_EXIT(2), SYS_PSTAT(6), SYS_SIGNAL(14),
 * SYS_SIGPEND(15), SYS_FDSTAT(11), SYS_CRED(36), MLI CREAT($C0),
 * GFI($C4), SETPFX($C6)/GETPFX($C7), OPEN($C8), READ($CA), WRITE($CB),
 * CLOSE($CC), FLUSH($CD), SETMARK($CE)/GETMARK($CF),
 * SETEOF($D0)/GETEOF($D1), native PD_STAT($DE) path/fd/access (22-byte LE
 * reply, direct POSIX errno).  Anything else returns carry + $45 and is
 * logged to stderr as "unimplemented syscall".
 *
 * Deterministic fixture hooks (guest paths are normalized absolute,
 * ProDOS-uppercase, slash-collapsed; relative MLI paths resolve against the
 * GETPFX prefix):
 *   --prefix TEXT           GETPFX reply (default /IN; empty = no prefix)
 *   --prefix-error CODE     make GETPFX fail with CODE
 *   --rfile NAME=HOSTPATH   read-only guest file
 *   --wfile NAME=HOSTPATH   writable guest file, dumped back after the run
 *   --dir NAME              guest path exists as a directory
 *   --cred U:G              SYS_CRED uid/gid (default 0:0)
 *   --cred-fail-op OP       every SYS_CRED op OP fails 0xE2
 *   --cred-fail-call OP:N   the Nth call of SYS_CRED op OP fails 0xE2
 *   --fdstat FD:TYPE        override SYS_FDSTAT result (default fd<3 0x80,
 *                           fd>=3 3; pipe write is 2, read is 1, file is 3)
 *   --create-error NAME:CODE  fail SYS_CREAT for NAME with CODE
 *   --open-error NAME:CODE    fail SYS_OPEN for NAME with CODE
 *   --read-error NAME:CODE    fail SYS_READ from NAME with CODE
 *   --write-error NAME:CODE   fail SYS_WRITE to NAME with CODE
 *   --write-error-fd FD:CODE  fail SYS_WRITE on fd FD with CODE
 *   --log-io                log successful SYS_READ/WRITE lines to --log
 *   --log PATH              write semantic events + final exit status line
 *
 * Usage: cmdsim_a2_3155 BIN STDINFILE|- STDOUTFILE STDERRFILE MAXCYCLES
 *                         [options above] [--arg A1 ...]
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
#define MAXCREDCALLS 32
#define ERR_INVAL 0xE1
#define ERR_NOSYS 0xE2
#define ERR_EOF 0x4C

static uint8_t ram[65536];
static VrEmu6502 *cpu;

typedef struct {
    char name[256];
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

typedef struct {
    char name[64];
    uint8_t code;
} NameErr;
static NameErr create_errs[MAXERRRULES];
static int n_create_errs;
static NameErr open_errs[MAXERRRULES];
static int n_open_errs;
static NameErr read_errs[MAXERRRULES];
static int n_read_errs;
static NameErr write_errs[MAXERRRULES];
static int n_write_errs;
static int write_err_fd[MAXFDS];
static int write_err_fd_code[MAXFDS];

static int fdstat_override[MAXFDS];
static char pfx_buf[80] = "/IN";
static size_t pfx_len = 3;
static int pfx_error = -1;
static uint16_t cred_uid, cred_gid;
static int fail_cred_op[256];
static struct {
    int op;
    int call;
} fail_cred_calls[MAXCREDCALLS];
static int n_fail_cred_calls;
static int cred_calls[256];

static uint8_t *in_data;
static size_t in_len, in_pos;
static uint8_t *out_data;
static size_t out_len, out_cap;
static uint8_t *err_data;
static size_t err_len, err_cap;
static const char *out_path, *err_path;
static FILE *logf;
static int log_io;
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

/* Normalize a guest path: 7-bit, ProDOS uppercase, leading '/', collapsed
 * slashes, no trailing slash except "/". */
static void norm_guest_path(const char *in, char *out, size_t cap)
{
    char tmp[512];
    size_t n = 0;
    for (size_t i = 0; in[i] && n + 2 < sizeof tmp; i++) {
        unsigned char c = (unsigned char)in[i] & 0x7F;
        if (c >= 'a' && c <= 'z')
            c = (unsigned char)(c - 32);
        if (c == '/') {
            if (n == 0 || tmp[n - 1] != '/')
                tmp[n++] = '/';
        } else {
            tmp[n++] = (char)c;
        }
    }
    if (n == 0) {
        tmp[0] = '/';
        n = 1;
    } else if (n > 1 && tmp[n - 1] == '/') {
        n--;
    }
    if (tmp[0] != '/') {
        if (n + 2 >= sizeof tmp)
            n = sizeof tmp - 3;
        memmove(tmp + 1, tmp, n);
        tmp[0] = '/';
        n++;
    }
    if (n >= cap)
        n = cap - 1;
    memcpy(out, tmp, n);
    out[n] = 0;
}

/* count-prefixed MLI pathname -> normalized full guest path. */
static void mli_path(uint16_t parm, char *dst, size_t cap)
{
    char raw[512], joined[512];
    size_t rn = 0;
    uint8_t n = ram[parm];
    for (size_t i = 0; i < n && rn + 1 < sizeof raw; i++)
        raw[rn++] = (char)(ram[parm + 1 + i] & 0x7F);
    raw[rn] = 0;
    if (raw[0] && raw[0] != '/') {
        if (pfx_len && pfx_len + 2 + rn < sizeof joined) {
            memcpy(joined, pfx_buf, pfx_len);
            size_t j = pfx_len;
            if (joined[j - 1] != '/')
                joined[j++] = '/';
            memcpy(joined + j, raw, rn + 1);
            norm_guest_path(joined, dst, cap);
            return;
        }
        if (!pfx_len && 2 + rn < sizeof joined) {
            joined[0] = '/';
            memcpy(joined + 1, raw, rn + 1);
            norm_guest_path(joined, dst, cap);
            return;
        }
    }
    norm_guest_path(raw, dst, cap);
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

static int find_name_err(const NameErr *arr, int n, const char *name)
{
    int i;
    for (i = 0; i < n; i++)
        if (!strcmp(arr[i].name, name))
            return arr[i].code;
    return -1;
}

static int cred_call_fails(int op, int call)
{
    int i;
    for (i = 0; i < n_fail_cred_calls; i++)
        if (fail_cred_calls[i].op == op && fail_cred_calls[i].call == call)
            return 1;
    return 0;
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
        return;
    case 6: { /* SYS_PSTAT: zeroed record on buf=parm+1 */
        uint16_t dst = rdw((uint16_t)(parm + 1));
        int i;
        for (i = 0; i < 6; i++)
            ram[(uint16_t)(dst + i)] = 0;
        sys_ok();
        return;
    }
    case 11: { /* SYS_FDSTAT: parm byte = fd; A = type, carry = error */
        uint8_t fd = ram[parm];
        if (fd >= MAXFDS) {
            sys_err(0x43);
            return;
        }
        ret_a = fdstat_override[fd] >= 0 ? (uint8_t)fdstat_override[fd]
                                         : (uint8_t)(fd < 3 ? 0x80 : 3);
        ret_x = 0;
        ret_carry = 0;
        return;
    }
    case 14: /* SYS_SIGNAL: best-effort, always succeeds here */
        sys_ok();
        return;
    case 15: /* SYS_SIGPEND: no signals pending */
        sys_ok();
        return;
    case 36: { /* SYS_CRED: parm = op, a, b */
        uint8_t op = ram[parm];
        uint8_t a = ram[parm + 1];
        uint8_t b = ram[parm + 2];
        uint8_t e = 0;
        uint8_t val = 0;
        cred_calls[op]++;
        if (fail_cred_op[op] ||
            cred_call_fails(op, cred_calls[op])) {
            e = ERR_NOSYS;
        } else if (op == 0) {
            val = (uint8_t)(cred_uid & 0xFF);
        } else if (op == 1) {
            val = (uint8_t)(cred_uid >> 8);
        } else if (op == 2) {
            val = (uint8_t)(cred_gid & 0xFF);
        } else if (op == 7) {
            if (a >= 48)
                e = ERR_INVAL;
            else
                val = 0;
        } else {
            e = ERR_INVAL;
        }
        if (e) {
            logline("cred op=%u a=%u b=%u result=0x%02X", op, a, b, e);
            sys_err(e);
        } else {
            logline("cred op=%u a=%u b=%u result=ok val=%u",
                    op, a, b, val);
            sys_ok_a(val);
        }
        return;
    }
    case 0xC0: { /* SYS_CREAT: ProDOS CREATE: duplicate -> $47 */
        char name[256];
        mli_path(rdw(parm + 1), name, sizeof name);
        int ge = find_name_err(create_errs, n_create_errs, name);
        if (ge >= 0) {
            sys_err((uint8_t)ge);
            return;
        }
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
        char name[256];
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
    case 0xC7: { /* SYS_GETPFX: parm+1 = buffer, count-prefixed prefix */
        if (pfx_error >= 0) {
            sys_err((uint8_t)pfx_error);
            return;
        }
        uint16_t buf = rdw((uint16_t)(parm + 1));
        ram[buf] = (uint8_t)pfx_len;
        memcpy(ram + buf + 1, pfx_buf, pfx_len);
        sys_ok();
        return;
    }
    case 0xC6: /* SYS_SETPFX */
        sys_ok();
        return;
    case 0xC8: { /* SYS_OPEN: ref_num out at parm+5 */
        char name[256];
        mli_path(rdw(parm + 1), name, sizeof name);
        int ge = find_name_err(open_errs, n_open_errs, name);
        if (ge >= 0) {
            sys_err((uint8_t)ge);
            return;
        }
        int idx = find_file(name);
        if (idx < 0 || files[idx].is_dir) {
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
        sys_ok();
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
    case 0xDE: { /* SYS PD_STAT: kind 2 path, 3 fd, 4 access; 22-byte LE out */
        uint8_t kind = ram[parm];
        uint16_t a = rdw((uint16_t)(parm + 1));
        uint16_t b = rdw((uint16_t)(parm + 3));
        int idx = -1;
        if (kind != 2 && kind != 3 && kind != 4) {
            sys_err(22); /* N_EINVAL */
            return;
        }
        if (kind == 2 || kind == 4) {
            char name[256];
            if (kind == 4 && (ram[parm + 4] || (ram[parm + 3] & 0xF8))) {
                sys_err(22);
                return;
            }
            mli_path(a, name, sizeof name);
            idx = find_file(name);
            if (idx < 0) {
                sys_err(2); /* N_ENOENT */
                return;
            }
            if (kind == 4) {
                uint8_t want = ram[parm + 3] & 7;
                if ((want & 1) && !files[idx].is_dir) {
                    sys_err(13); /* N_EACCES: fixture files are non-exec */
                    return;
                }
                sys_ok();
                return;
            }
        } else { /* kind 3: open fd; non-file/tty/pipe keeps legacy fallback */
            if (a < 3) {
                sys_err(22); /* N_EINVAL: stdio -> legacy fallback */
                return;
            }
            if (a >= MAXFDS || !fds[a].open) {
                sys_err(9); /* N_EBADF */
                return;
            }
            idx = fds[a].fileidx;
        }
        {
            File *f = &files[idx];
            uint16_t mode = f->is_dir ? 0x41ED : 0x81A4;
            uint32_t size = f->is_dir ? 0 : (uint32_t)f->len;
            uint16_t blocks = (uint16_t)(size ? (uint16_t)((size + 511) >> 9) : 1);
            if (b < 0x200 || b >= 0xC000 || b + 22 > 0xC000) {
                sys_err(22);
                return;
            }
            memset(ram + b, 0, 22);
            wrw(b, (uint16_t)(idx + 1));
            wrw((uint16_t)(b + 2), mode);
            wrw((uint16_t)(b + 4), cred_uid);
            wrw((uint16_t)(b + 6), cred_gid);
            wrw((uint16_t)(b + 8), f->is_dir ? 2 : 1);
            ram[b + 10] = (uint8_t)size;
            ram[b + 11] = (uint8_t)(size >> 8);
            ram[b + 12] = (uint8_t)(size >> 16);
            ram[b + 13] = (uint8_t)(size >> 24);
            wrw((uint16_t)(b + 14), blocks);
            wrw((uint16_t)(b + 20), 0); /* Minix dev = 0 */
            sys_ok();
            return;
        }
    }
    case 0xCA: { /* SYS_READ */
        uint8_t fd = ram[parm + 1];
        uint16_t buf = rdw((uint16_t)(parm + 2));
        unsigned req = rdw((uint16_t)(parm + 4)) & 0x7FFF;
        size_t avail = 0;
        const uint8_t *src = NULL;
        if (fd == 0) {
            avail = in_pos < in_len ? in_len - in_pos : 0;
            src = in_data ? in_data + in_pos : NULL;
        } else if (fd >= 3 && fd < MAXFDS && fds[fd].open) {
            File *f = &files[fds[fd].fileidx];
            int ge = find_name_err(read_errs, n_read_errs, f->name);
            if (ge >= 0) {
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
            sys_err(ERR_EOF); /* MLI EOF */
            return;
        }
        size_t n = avail < req ? avail : req;
        for (size_t i = 0; i < n; i++)
            ram[(uint16_t)(buf + i)] = src[i];
        wrw((uint16_t)(parm + 6), (uint16_t)n);
        if (fd == 0)
            in_pos += n;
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
            sys_err((uint8_t)write_err_fd_code[fd]);
            return;
        }
        if (fd == 1) {
            append(&out_data, &out_len, &out_cap, ram + buf, req);
        } else if (fd == 2) {
            append(&err_data, &err_len, &err_cap, ram + buf, req);
        } else if (fd >= 3 && fd < MAXFDS && fds[fd].open) {
            File *f = &files[fds[fd].fileidx];
            int ge = find_name_err(write_errs, n_write_errs, f->name);
            if (ge >= 0) {
                sys_err((uint8_t)ge);
                return;
            }
            size_t end = fds[fd].pos + req;
            file_need(f, end);
            if (end > f->len) {
                if (fds[fd].pos > f->len)
                    memset(f->data + f->len, 0, fds[fd].pos - f->len);
                f->len = end;
            }
            if (req)
                memcpy(f->data + fds[fd].pos, ram + buf, req);
            fds[fd].pos = end;
        } else {
            sys_err(0x43);
            return;
        }
        wrw((uint16_t)(parm + 6), (uint16_t)req);
        if (log_io)
            logline("write fd=%u req=%u", fd, req);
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
    char rawname[512];
    if (nl >= sizeof rawname)
        nl = sizeof rawname - 1;
    memcpy(rawname, spec, nl);
    rawname[nl] = 0;
    norm_guest_path(rawname, f->name, sizeof f->name);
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

static int parse_cred_opt(const char *spec)
{
    long v[2];
    if (!split_ints(spec, v, 2, 10) && !split_ints(spec, v, 2, 0))
        return 0;
    if (v[0] < 0 || v[0] > 65535 || v[1] < 0 || v[1] > 65535)
        return 0;
    cred_uid = (uint16_t)v[0];
    cred_gid = (uint16_t)v[1];
    return 1;
}

static int parse_cred_fail_call(const char *spec)
{
    long v[2];
    if (!split_ints(spec, v, 2, 10))
        return 0;
    if (v[0] < 0 || v[0] > 255 || v[1] < 1 || v[1] > 1000000 ||
        n_fail_cred_calls >= MAXCREDCALLS)
        return 0;
    fail_cred_calls[n_fail_cred_calls].op = (int)v[0];
    fail_cred_calls[n_fail_cred_calls].call = (int)v[1];
    n_fail_cred_calls++;
    return 1;
}

static int parse_fdstat_opt(const char *spec)
{
    long v[2];
    if (!split_ints(spec, v, 2, 0))
        return 0;
    if (v[0] < 0 || v[0] >= MAXFDS || v[1] < 0 || v[1] > 255)
        return 0;
    fdstat_override[v[0]] = (int)v[1];
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr,
                "usage: cmdsim_a2_3155 BIN IN OUT ERR MAXCYCLES "
                "[--arg A] [--prefix TEXT] [--prefix-error CODE] "
                "[--rfile N=P] [--wfile N=P] [--dir N] "
                "[--cred U:G] [--cred-fail-op OP] [--cred-fail-call OP:N] "
                "[--fdstat FD:TYPE] [--create-error N:CODE] "
                "[--open-error N:CODE] [--read-error N:CODE] "
                "[--write-error N:CODE] [--write-error-fd FD:CODE] "
                "[--log-io] [--log PATH]\n");
        return 125;
    }
    for (int i = 0; i < MAXFDS; i++) {
        fdstat_override[i] = -1;
        write_err_fd[i] = -1;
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
        } else if (!strcmp(argv[i], "--prefix") && i + 1 < argc) {
            const char *s = argv[++i];
            size_t l = strlen(s);
            if (l >= sizeof pfx_buf) {
                fprintf(stderr, "cmdsim: prefix too long\n");
                return 125;
            }
            memcpy(pfx_buf, s, l);
            pfx_len = l;
        } else if (!strcmp(argv[i], "--prefix-error") && i + 1 < argc) {
            long e;
            if (!split_ints(argv[++i], &e, 1, 0) || e < 0 || e > 255) {
                fprintf(stderr, "cmdsim: bad --prefix-error\n");
                return 125;
            }
            pfx_error = (int)e;
        } else if (!strcmp(argv[i], "--rfile") && i + 1 < argc) {
            load_named(argv[++i], 0, 0);
        } else if (!strcmp(argv[i], "--wfile") && i + 1 < argc) {
            load_named(argv[++i], 1, 0);
        } else if (!strcmp(argv[i], "--dir") && i + 1 < argc) {
            load_named(argv[++i], 0, 1);
        } else if (!strcmp(argv[i], "--cred") && i + 1 < argc) {
            if (!parse_cred_opt(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --cred %s\n", argv[i]);
                return 125;
            }
        } else if (!strcmp(argv[i], "--cred-fail-op") && i + 1 < argc) {
            long op;
            if (!split_ints(argv[++i], &op, 1, 10) || op < 0 || op > 255) {
                fprintf(stderr, "cmdsim: bad --cred-fail-op\n");
                return 125;
            }
            fail_cred_op[op] = 1;
        } else if (!strcmp(argv[i], "--cred-fail-call") && i + 1 < argc) {
            if (!parse_cred_fail_call(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --cred-fail-call %s\n",
                        argv[i]);
                return 125;
            }
        } else if (!strcmp(argv[i], "--fdstat") && i + 1 < argc) {
            if (!parse_fdstat_opt(argv[++i])) {
                fprintf(stderr, "cmdsim: bad --fdstat %s\n", argv[i]);
                return 125;
            }
        } else if (!strcmp(argv[i], "--create-error") && i + 1 < argc) {
            if (!add_name_err(create_errs, &n_create_errs, argv[++i])) {
                fprintf(stderr, "cmdsim: bad --create-error %s\n",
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
        } else if (!strcmp(argv[i], "--write-error-fd") && i + 1 < argc) {
            long v[2];
            if (!split_ints(argv[++i], v, 2, 0) || v[0] < 0 ||
                v[0] >= MAXFDS || v[1] < 0 || v[1] > 255) {
                fprintf(stderr, "cmdsim: bad --write-error-fd %s\n",
                        argv[i]);
                return 125;
            }
            write_err_fd[v[0]] = (int)v[1];
            write_err_fd_code[v[0]] = (int)v[1];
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
    ram[0x0201 + 2 * nargs + 2] = 0;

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
            char rawname[512], name[256];
            size_t nl = eq ? (size_t)(eq - spec) : strlen(spec);
            if (nl >= sizeof rawname)
                nl = sizeof rawname - 1;
            memcpy(rawname, spec, nl);
            rawname[nl] = 0;
            norm_guest_path(rawname, name, sizeof name);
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
