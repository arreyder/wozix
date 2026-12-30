/* Kernel status & telemetry wrappers: SYS_PSTAT, SYS_TICK, SYS_TTYGEO,
 * SYS_DEVLIST, and SYS_KSTAT (call 29, local kernel patch 0008). */
#include <errno.h>
#include <string.h>
#include <kstat.h>
#include "internal.h"

int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    unsigned char p[3], e;
    if (slot >= 64) {
        errno = EINVAL;
        return -1;
    }
    p[0] = slot;
    p[1] = (unsigned char)(unsigned)out;
    p[2] = (unsigned)out >> 8;
    if ((e = maux_syscall(SYS_PSTAT, p)) != 0)
        return maux_fail(e);
    return 0;
}

/* Extract display command string for a PCB slot (matching maux ps.s):
 * [init]/[idle] for ppid 0, <defunct> for zombie, validated $0200 argv
 * block (mode 1), else (basename) of spawn pathname tag (mode 2), else "?". */
int maux_pstat_cmd(unsigned char slot, char *buf, unsigned buflen)
{
    static unsigned char blk[320];
    static unsigned char pth[65];
    struct maux_pstat st;
    unsigned char p[3], argc, i, pos, outn;

    if (!buf || buflen < 2) {
        errno = EINVAL;
        return -1;
    }
    if (maux_pstat(slot, &st) < 0)
        return -1;
    if (st.state == MAUX_PCB_ZOMBIE) {
        strncpy(buf, "<defunct>", buflen - 1);
        buf[buflen - 1] = 0;
        return 0;
    }
    if (st.parent == 0) {
        strncpy(buf, st.pid == 1 ? "[init]" : "[idle]", buflen - 1);
        buf[buflen - 1] = 0;
        return 0;
    }
    /* Mode 1: raw $0200..$033F argv block */
    p[0] = (unsigned char)((slot & 0x3F) | 0x40);
    p[1] = (unsigned char)(unsigned)blk;
    p[2] = (unsigned)blk >> 8;
    if (maux_syscall(SYS_PSTAT, p) == 0) {
        argc = blk[0];
        if (argc >= 1 && argc <= 63) {
            int ok = 1;
            pos = 0;
            outn = 0;
            for (i = 0; i < argc && pos < 64 && outn < buflen - 1; ++i) {
                unsigned ptr = blk[1 + 2 * i] | ((unsigned)blk[2 + 2 * i] << 8);
                if (ptr != (unsigned)(0x0300 + pos)) {
                    ok = 0;
                    break;
                }
                if (i && outn < buflen - 1)
                    buf[outn++] = ' ';
                while (pos < 64 && blk[0x100 + pos] != 0) {
                    unsigned char c = blk[0x100 + pos] & 0x7F;
                    if (c < 0x20 || c >= 0x7F) {
                        ok = 0;
                        break;
                    }
                    if (outn < buflen - 1)
                        buf[outn++] = (char)c;
                    ++pos;
                }
                if (!ok)
                    break;
                if (pos < 64 && blk[0x100 + pos] == 0)
                    ++pos;
            }
            while (outn > 0 && buf[outn - 1] == ' ')
                --outn;
            if (ok && outn > 0) {
                buf[outn] = 0;
                return 0;
            }
        }
    }
    /* Mode 2: spawn pathname tag */
    p[0] = (unsigned char)((slot & 0x3F) | 0x80);
    p[1] = (unsigned char)(unsigned)pth;
    p[2] = (unsigned)pth >> 8;
    if (maux_syscall(SYS_PSTAT, p) == 0 && pth[0] > 0) {
        unsigned char n = pth[0], start;
        if (n > 64)
            n = 64;
        start = n;
        while (start > 0 && (pth[start] & 0x7F) != '/')
            --start;
        outn = 0;
        if (outn < buflen - 1)
            buf[outn++] = '(';
        for (i = (unsigned char)(start + 1); i <= n && outn < buflen - 2; ++i)
            buf[outn++] = (char)(pth[i] & 0x7F);
        if (outn < buflen - 1)
            buf[outn++] = ')';
        buf[outn] = 0;
        return 0;
    }
    buf[0] = '?';
    buf[1] = 0;
    return 0;
}

int maux_tick(struct maux_tickinfo *out)
{
    unsigned char raw[5], e;
    void *parm[1];
    parm[0] = raw;
    if ((e = maux_syscall(SYS_TICK, parm)) != 0)
        return maux_fail(e);
    out->mode = raw[0];
    out->ticks = raw[1] | ((unsigned)raw[2] << 8)
                 | ((unsigned long)raw[3] << 16)
                 | ((unsigned long)raw[4] << 24);
    return 0;
}

int maux_ttygeo(int fd, struct maux_ttygeo *out)
{
    unsigned char p[3], e;
    if (fd < 0 || fd > 7) {
        errno = EBADF;
        return -1;
    }
    p[0] = (unsigned char)(unsigned)out;
    p[1] = (unsigned)out >> 8;
    p[2] = (unsigned char)fd;
    if ((e = maux_syscall(SYS_TTYGEO, p)) != 0)
        return maux_fail(e);
    return 0;
}

int maux_devlist(unsigned char *buf, unsigned maxn)
{
    unsigned char tmp[32];
    void *parm[1];
    unsigned r, n;
    parm[0] = tmp;
    r = maux_syscall_a(SYS_DEVLIST, parm);
    if (r & 0x100)
        return maux_fail((unsigned char)r);
    n = r & 0xFF;
    if (n > maxn)
        n = maxn;
    memcpy(buf, tmp, n);
    return (int)n;
}

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    unsigned char p[4], e;
    p[0] = 0;                       /* KSTAT_SYS */
    p[1] = 0;
    p[2] = (unsigned char)(unsigned)out;
    p[3] = (unsigned)out >> 8;
    if ((e = maux_syscall(SYS_KSTAT, p)) != 0)
        return maux_fail(e);
    return 0;
}

int maux_kstat_proc(unsigned char slot, struct maux_kstat_proc *out)
{
    unsigned char p[4], e;
    if (slot >= 64) {
        errno = EINVAL;
        return -1;
    }
    p[0] = 1;                       /* KSTAT_PROC */
    p[1] = slot;
    p[2] = (unsigned char)(unsigned)out;
    p[3] = (unsigned)out >> 8;
    if ((e = maux_syscall(SYS_KSTAT, p)) != 0)
        return maux_fail(e);
    return 0;
}

/* A2-1103: batched live-slot snapshot (KSTAT_MASK = 2). One call,
 * 8 bytes out; -1/ENOSYS on kernels without the op. */
int maux_kstat_mask(struct maux_kstat_mask *out)
{
    unsigned char p[4], e;
    p[0] = 2;                       /* KSTAT_MASK */
    p[1] = 0;
    p[2] = (unsigned char)(unsigned)out;
    p[3] = (unsigned)out >> 8;
    if ((e = maux_syscall(SYS_KSTAT, p)) != 0)
        return maux_fail(e);
    return 0;
}

/* A2-1384: boot-discovered hardware capability map (KSTAT_HW = 3). One
 * call, 16 bytes out; -1/ENOSYS on kernels without patch 0039, which is
 * the caller's cue to probe the bus itself. */
int maux_kstat_hw(struct maux_kstat_hw *out)
{
    unsigned char p[4], e;
    p[0] = 3;                       /* KSTAT_HW */
    p[1] = 0;
    p[2] = (unsigned char)(unsigned)out;
    p[3] = (unsigned)out >> 8;
    if ((e = maux_syscall(SYS_KSTAT, p)) != 0)
        return maux_fail(e);
    return 0;
}
