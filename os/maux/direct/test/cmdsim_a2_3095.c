/* cmdsim_a2_3095 -- deterministic HOST runner for shipped maux 65C02
 * /bin binaries (comm, join, expand, tr), loaded at $0800 under vrEmu6502
 * with a host-side $FF00 syscall shim (A2-3095).
 *
 * Guest binaries enter at $0800 with maux's startup ABI: argc at $0200,
 * argv pointers at $0201, NUL-terminated high-bit strings from $0300.  The
 * runner watches the PC each tick; when the guest calls JSR $FF00 it emulates
 * the call in C against host buffers and resumes through a mailbox trampoline
 * at $FFE0 that restores A/X/carry and RTSes (vrEmu6502 has no register
 * setters).
 *
 * Implemented calls (numbers from sdk/maux + liba): SYS_EXIT(2),
 * SYS_FDSTAT(11), SYS_SIGNAL(14), SYS_CREAT($C0), SYS_GFI($C4),
 * SYS_SETPFX($C6)/GETPFX($C7), SYS_OPEN($C8), SYS_READ($CA),
 * SYS_WRITE($CB), SYS_CLOSE($CC), SYS_FLUSH($CD), SYS_SETMARK($CE),
 * SYS_GETMARK($CF), SYS_SETEOF($D0), SYS_GETEOF($D1).  Anything else returns
 * carry + $45 and is logged to stderr as "unimplemented syscall".
 *
 * Usage: cmdsim_a2_3095 BIN STDINFILE|- STDOUTFILE STDERRFILE MAXCYCLES
 *                         --arg A1 [--arg A2 ...]
 *                         --rfile NAME=HOSTPATH [--rfile ...]
 *                         --wfile NAME=HOSTPATH [--wfile ...]
 *                         [--dir NAME]
 * Exit status of cmdsim itself: the guest SYS_EXIT status byte, 124 on cycle
 * timeout, 125 on harness/argument failure.
 */
#define _GNU_SOURCE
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

/* count-prefixed MLI pathname -> match by basename (driver passes unique
 * guest names).  ProDOS names are uppercase, filesystem is case-insensitive
 * for the fixtures. */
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
    case 14: /* SYS_SIGNAL: best-effort, always succeeds here */
        sys_ok();
        return;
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
        char name[64];
        mli_path(rdw(parm + 1), name, sizeof name);
        if (trace)
            fprintf(stderr, "OPEN path='%s'\n", name);
        int idx = find_file(name);
        if (idx < 0) {
            sys_err(0x44);
            return;
        }
        if (files[idx].is_dir) {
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
        fds[fd].writable = (ram[parm] != 0x83 /* OPEN_RO */);
        ram[parm + 5] = (uint8_t)fd;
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

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr,
                "usage: cmdsim_a2_3095 BIN IN OUT ERR MAXCYCLES "
                "[--arg A] [--rfile N=P] [--wfile N=P] [--dir N]\n");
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
        } else {
            fprintf(stderr, "cmdsim: bad option %s\n", argv[i]);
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
    fprintf(stderr, "cmdsim: cycles=%ld syscalls=%ld status=%d pc=%04X\n",
            cycles, syscall_count, guest_status, vrEmu6502GetPC(cpu));
    if (guest_status < 0)
        return 124;
    return guest_status;
}
