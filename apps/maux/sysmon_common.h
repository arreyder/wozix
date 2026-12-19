/* sysmon_common.h: pure display math shared by sysmon.c and motd.c (and the
 * host unit test). No maux headers, no syscalls: plain ISO C only.
 * All functions are static so each translation unit gets its own copy.
 */
#ifndef SYSMON_COMMON_H
#define SYSMON_COMMON_H

#include <stddef.h>
#include <stdio.h>

/* Dashboard geometry (must satisfy the burn-in box: r+H<=24, c+W<=80). */
#define SYSMON_WIDTH 72
#define SYSMON_HEIGHT 9
#define SYSMON_SHIFT_SECS 10

/* Fill buf (size >= width+1) with an ASCII utilization bar: '#' for the
 * filled fraction, '-' for the rest. pct is clamped to 0..100. */
static void sysmon_bar(int pct, int width, char *buf)
{
    int fill, i;
    if (pct < 0)
        pct = 0;
    if (pct > 100)
        pct = 100;
    if (width < 0)
        width = 0;
    fill = (pct * width) / 100;
    for (i = 0; i < width; i++)
        buf[i] = i < fill ? '#' : '-';
    buf[width] = '\0';
}

/* Burn-in shift: deterministic top-left (row, col) from elapsed seconds.
 * Steps every SYSMON_SHIFT_SECS; row cycles 0..24-h, col strides by 7
 * mod (81-w) so adjacent steps move diagonally. h and w are clamped into
 * range so the box always holds. */
static void sysmon_shift(unsigned long elapsed, int h, int w, int *r, int *c)
{
    unsigned long step;
    if (h < 1)
        h = 1;
    if (h > 24)
        h = 24;
    if (w < 1)
        w = 1;
    if (w > 80)
        w = 80;
    step = elapsed / SYSMON_SHIFT_SECS;
    *r = (int)(step % (unsigned)(25 - h));
    *c = (int)((step * 7u) % (unsigned)(81 - w));
}

/* Format ticks (60 Hz) as "H:MM:SS" (hours unbounded). Always NUL-terminates;
 * buf should hold at least 12 bytes. */
static void sysmon_uptime(unsigned long ticks, char *buf, size_t n)
{
    unsigned long sec = ticks / 60UL;
    unsigned long hh = sec / 3600UL;
    unsigned mm = (unsigned)((sec / 60UL) % 60UL);
    unsigned ss = (unsigned)(sec % 60UL);
    if (n == 0)
        return;
    snprintf(buf, n, "%lu:%02u:%02u", hh, mm, ss);
}

/* Render the live summary block (used when /etc/motd is absent). osname is
 * e.g. "Wozix workstation"; pass have_mem=0 when KSTAT is unavailable. */
static void motd_summary(char *buf, size_t n, const char *osname,
                         int banks_total, int banks_free, int have_mem,
                         unsigned long upticks, int have_up)
{
    char up[16] = "?";
    size_t used = 0;
    if (have_up)
        sysmon_uptime(upticks, up, sizeof up);
    used += (size_t)snprintf(buf + used, n > used ? n - used : 0, "%s\n", osname);
    if (have_mem) {
        used += (size_t)snprintf(buf + used, n > used ? n - used : 0,
            "RamWorks: %d/%d banks free (%d KiB of %d KiB)\n",
            banks_free, banks_total, banks_free * 64, banks_total * 64);
    } else {
        used += (size_t)snprintf(buf + used, n > used ? n - used : 0,
            "RamWorks: unknown (no SYS_KSTAT)\n");
    }
    snprintf(buf + used, n > used ? n - used : 0,
        "up %s | try: vidmode 80 | sysmon | dmesg | pkg list\n", up);
}

#endif
