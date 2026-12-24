/* cmdsim_a2_3062 -- run a shipped maux 65C02 /bin binary (loaded at $0800)
 * under vrEmu6502 with a host-side $FF00 syscall shim (A2-3062).
 *
 * This is the minimal, deterministic HOST runner for the shipped
 * /bin/{echo,printf,true,false} option suite. It stages argv exactly as the
 * maux startup ABI expects (argc at $0200, pointers at $0201, NUL-terminated
 * high-bit bytes from $0300) and watches the PC each tick; when the guest
 * calls JSR $FF00 the harness emulates the call in C against host buffers
 * and resumes through a mailbox trampoline at $FFE0 that restores A/X/carry
 * and RTSes (vrEmu6502 has no register setters).
 *
 * Implemented calls (numbers from sdk/maux + liba):
 *   SYS_EXIT(2), SYS_FDSTAT(11), SYS_SIGNAL(14), SYS_WRITE($CB),
 *   SYS_CLOSE($CC), SYS_FLUSH($CD).
 * The suite's guest binaries use only FDSTAT, WRITE and EXIT. Anything else
 * returns carry + $45 and is logged to stderr as "unimplemented syscall".
 *
 * Usage: cmdsim_a2_3062 BIN STDINFILE|- STDOUTFILE STDERRFILE MAXCYCLES \
 *                        --arg A1 [--arg A2 ...]
 * Exit status of the harness itself: the guest SYS_EXIT status byte (0/1),
 * 124 on cycle timeout, 125 on harness/argument failure.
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
#define MAXARGS 32

static uint8_t ram[65536];
static VrEmu6502 *cpu;

static uint8_t *in_data; static size_t in_len;
static uint8_t *out_data; static size_t out_len, out_cap;
static uint8_t *err_data; static size_t err_len, err_cap;
static const char *out_path, *err_path;
static int guest_status = -1;
static long syscall_count;

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n);
    if (!q) { perror("realloc"); exit(125); }
    return q;
}
static void append(uint8_t **buf, size_t *len, size_t *cap,
                   const uint8_t *src, size_t n) {
    if (*len + n > *cap) {
        *cap = (*len + n) * 2 + 64;
        *buf = xrealloc(*buf, *cap);
    }
    memcpy(*buf + *len, src, n);
    *len += n;
}
static uint16_t rdw(uint16_t a) { return ram[a] | (ram[a + 1] << 8); }
static void wrw(uint16_t a, uint16_t v) {
    ram[a] = v & 0xFF;
    ram[a + 1] = v >> 8;
}

static uint8_t ret_a, ret_x; static int ret_carry;
static void sys_ok(void) { ret_a = 0; ret_x = 0; ret_carry = 0; }
static void sys_err(uint8_t e) { ret_a = e; ret_x = 0; ret_carry = 1; }

static void do_syscall(void) {
    uint8_t y = vrEmu6502GetY(cpu);
    uint16_t parm = (vrEmu6502GetX(cpu) << 8) | vrEmu6502GetAcc(cpu);
    syscall_count++;
    switch (y) {
    case 2: /* SYS_EXIT: parm points at the status byte */
        guest_status = ram[parm];
        return;
    case 11: { /* SYS_FDSTAT: parm byte = fd; A = type, carry = error bit */
        uint8_t fd = ram[parm];
        if (fd >= MAXFDS) { sys_err(0x43); return; }
        ret_a = (fd < 3) ? 0x80 : 3;
        ret_x = 0;
        ret_carry = 0;
        return;
    }
    case 14: /* SYS_SIGNAL: best-effort, always succeeds here */
    case 0xCC: /* SYS_CLOSE */
    case 0xCD: /* SYS_FLUSH */
        sys_ok();
        return;
    case 0xCB: { /* SYS_WRITE */
        uint8_t fd = ram[parm + 1];
        uint16_t buf = rdw(parm + 2);
        unsigned req = rdw(parm + 4) & 0x7FFF;
        if (fd == 1) {
            append(&out_data, &out_len, &out_cap, ram + buf, req);
        } else if (fd == 2) {
            append(&err_data, &err_len, &err_cap, ram + buf, req);
        } else {
            sys_err(0x43);
            return;
        }
        wrw(parm + 6, (uint16_t)req);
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

static uint8_t shim_read(uint16_t a, bool dbg) { (void)dbg; return ram[a]; }
static void shim_write(uint16_t a, uint8_t v) { ram[a] = v; }

static uint8_t *readfile(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(125); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fprintf(stderr, "cmdsim: cannot size %s\n", path); exit(125); }
    uint8_t *b = xrealloc(NULL, n > 0 ? (size_t)n : 1);
    if (n > 0 && fread(b, 1, (size_t)n, f) != (size_t)n) {
        perror("fread");
        exit(125);
    }
    fclose(f);
    *len = (size_t)n;
    return b;
}
static void writefile(const char *path, const uint8_t *b, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(125); }
    if (n && fwrite(b, 1, n, f) != n) { perror("fwrite"); exit(125); }
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc < 6) {
        fprintf(stderr,
                "usage: cmdsim_a2_3062 BIN IN OUT ERR MAXCYCLES "
                "[--arg A]...\n");
        return 125;
    }
    const char *binpath = argv[1], *inpath = argv[2];
    out_path = argv[3];
    err_path = argv[4];
    long maxcycles = atol(argv[5]);
    if (maxcycles <= 0) { fprintf(stderr, "cmdsim: bad maxcycles\n"); return 125; }
    const char *args[MAXARGS];
    int nargs = 0;
    for (int i = 6; i < argc; i++) {
        if (!strcmp(argv[i], "--arg") && i + 1 < argc) {
            if (nargs >= MAXARGS) { fprintf(stderr, "cmdsim: too many args\n"); return 125; }
            args[nargs++] = argv[++i];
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
    if (strcmp(inpath, "-")) in_data = readfile(inpath, &in_len);

    /* argv staging: argc $0200, ptrs $0201, envc=0 after, strings $0300+ hi-bit */
    ram[0x0200] = (uint8_t)nargs;
    uint16_t sp = 0x0300;
    for (int i = 0; i < nargs; i++) {
        wrw(0x0201 + 2 * i, sp);
        for (const unsigned char *s = (const unsigned char *)args[i]; *s; s++) {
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
    wrw(0x0201 + 2 * nargs, 0);
    ram[0x0201 + 2 * nargs + 2] = 0; /* envc = 0 */

    /* return trampoline at $FFE0:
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
    if (!cpu) { fprintf(stderr, "cmdsim: no cpu\n"); return 125; }
    vrEmu6502Reset(cpu);
    long cycles = 0;
    while (cycles < maxcycles) {
        if (vrEmu6502GetPC(cpu) == SYSCALL_PC) {
            do_syscall();
            if (guest_status >= 0) break;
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
    free(out_data);
    free(err_data);
    free(in_data);
    free(bin);
    vrEmu6502Destroy(cpu);
    fprintf(stderr, "cmdsim: cycles=%ld syscalls=%ld status=%d\n",
            cycles, syscall_count, guest_status);
    if (guest_status < 0) return 124;
    return guest_status;
}
