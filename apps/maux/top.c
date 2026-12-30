/* top -- native interactive and batch process/resource monitor for maux
 *   top [-b] [-c] [-n count] [-d secs] [-s cpu|pid|mem]
 * Works on the Apple IIe local 80-col console, remote VT100 terminals, and
 * non-interactive batch mode (-b). All counters are measured directly from
 * SYS_KSTAT (patch 0008). Interactive keys: q quit, c/p/m sort, x toggle
 * the coprocessor panel, Space refresh.
 *
 * A2-1469: -c adds the coprocessor & expansion telemetry panel -- the op-3
 * hardware capability/slot map, RamWorks ProcBanks/DataPool, the 60 Hz tick
 * source, the SYS_NET link counters and, when the map proves an A2CoGS, one
 * STATUS transaction on the owned async service (heap, sockets, link/RSSI,
 * temperature, 5 V rail). Every row degrades to a clean absent/unavailable
 * line; nothing probes a bus and no kernel bytes are involved. */

#include "cli_help.h"
#include <errno.h>
#include <kstat.h>
#include <maux.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <cogs.h>
#include <cogs_port.h>

#include "tui_diff.h"
#include "top_core.h"

/* SYS_NET (call 28, patch 0005) read-only operations, netstat's own. */
#define TOP_SYS_NET_CALL 28
#define TOP_NETOP_STATS  5
#define TOP_NETOP_AVAIL  1

/* Rows build_hw_panel() emits: hw, slots, mem, timer, net, CoGS, and the
 * CoGS detail row when the card's reply carries one. */
#define TOP_HW_PANEL_ROWS 7

static volatile sig_atomic_t got_quit = 0;
static void on_sigint(int sig) { (void)sig; got_quit = 1; }

enum { SORT_CPU = 0, SORT_PID, SORT_MEM };

struct prow {
    unsigned char slot, pid, ppid, state, bank, brk, fds;
    signed char ni;             /* A2-1619: nice, SYS_CRED op 7 */
    unsigned long cpu_ticks;
    unsigned long delta_ticks;
    char cmd[36];
};

static char state_ch(unsigned char s)
{
    switch (s) {
    case MAUX_PCB_RUNNING:  return 'R';
    case MAUX_PCB_RUNNABLE: return 'r';
    case MAUX_PCB_BLOCKED:  return 'S';
    case MAUX_PCB_ZOMBIE:   return 'Z';
    case MAUX_PCB_STOPPED:  return 'T';
    default:                return '?';
    }
}

static void sort_rows(struct prow *rows, int n, int sort_by)
{
    int i, j;
    for (i = 0; i < n; ++i) {
        for (j = i + 1; j < n; ++j) {
            int swap = 0;
            if (sort_by == SORT_PID) {
                swap = rows[j].pid < rows[i].pid;
            } else if (sort_by == SORT_MEM) {
                swap = rows[j].brk > rows[i].brk ||
                       (rows[j].brk == rows[i].brk && rows[j].pid < rows[i].pid);
            } else {
                swap = rows[j].delta_ticks > rows[i].delta_ticks ||
                       (rows[j].delta_ticks == rows[i].delta_ticks &&
                        rows[j].cpu_ticks > rows[i].cpu_ticks);
            }
            if (swap) {
                struct prow tmp = rows[i];
                rows[i] = rows[j];
                rows[j] = tmp;
            }
        }
    }
}

/* Decimal into buf, space/zero padded to width: the "%2lu"/"%02u" forms
 * of the old sprintf, without pulling in sprintf (A2-1082). */
static char *fmt_u(char *p, unsigned long v, int width, char pad)
{
    char tmp[12];
    int i = 0;

    if (v == 0)
        tmp[i++] = '0';
    while (v > 0) {
        tmp[i++] = (char)('0' + (int)(v % 10UL));
        v /= 10UL;
    }
    while (i < width) {
        *p++ = pad;
        width--;
    }
    while (i > 0)
        *p++ = tmp[--i];
    return p;
}

static void fmt_time(unsigned long ticks, char *buf)
{
    unsigned long ds = (ticks * 10UL) / 60UL;
    unsigned long sec = ds / 10UL;
    char *p = buf;

    p = fmt_u(p, sec / 60UL, 2, ' ');
    *p++ = ':';
    p = fmt_u(p, sec % 60UL, 2, '0');
    *p++ = '.';
    p = fmt_u(p, ds % 10UL, 1, '0');
    *p = '\0';
}

/* Wait up to `ticks` for a key: the key, -1 for none (or no timer), -2 if
 * the kernel cannot poll the console (only the direct-boot kernel can). */
static int key_within(unsigned ticks)
{
    struct maux_tickinfo ti;
    unsigned char c;
    int r;

    if (maux_tick(&ti) != 0)
        return -2;
    r = maux_poll(1, ti.ticks + ticks);
    if (r > 0 && read(0, &c, 1) == 1)
        return c;
    return r < 0 && errno != EINTR ? -2 : -1;
}

/* ---- A2-1469: the -c coprocessor/expansion panel ----------------------- */

/* Read-only SYS_NET link counters (netstat's query): 0 = stats read,
 * 1 = inactive (no SSC initialized), 2 = unavailable. */
static int net_link_stats(unsigned *irqs, unsigned *avail,
                          unsigned *overruns, unsigned *drops)
{
    unsigned char parm[6], st[7];
    unsigned char e;
    unsigned r;

    memset(parm, 0, sizeof parm);
    memset(st, 0, sizeof st);
    parm[0] = TOP_NETOP_STATS;
    parm[2] = (unsigned char)(unsigned long)st;
    parm[3] = (unsigned char)((unsigned long)st >> 8);
    e = maux_syscall(TOP_SYS_NET_CALL, parm);
    if (e == 0xE1)
        return 1;
    if (e != 0)
        return 2;
    *irqs = (unsigned)st[0] | ((unsigned)st[1] << 8);
    *overruns = (unsigned)st[2] | ((unsigned)st[3] << 8);
    *drops = (unsigned)st[4] | ((unsigned)st[5] << 8);
    memset(parm, 0, sizeof parm);
    parm[0] = TOP_NETOP_AVAIL;
    r = maux_syscall_a(TOP_SYS_NET_CALL, parm);
    *avail = (r & 0x100) == 0 ? (r & 0xFF) : 0;
    return 0;
}

/* Yield between two empty CoGS polls, cogsfetch's tick_wait idiom. */
static void tick_yield(void *ctx)
{
    struct maux_tickinfo t;
    (void)ctx;
    if (maux_tick(&t) == 0)
        (void)maux_poll(0, t.ticks + 6);
}

static void copy_row(char *dst, const char *src)
{
    unsigned i = 0;

    while (i < TUI_DIFF_MAXCOLS && src[i]) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

/* The A2CoGS row: the only part of top that drives the owned async engine.
 * It lives in the Language Card overlay (.lc.text at $D000) together with
 * that engine, like httpget's https glue (A2-1397): the engine's own cost
 * (lease directory + VFS + FIFO transport) is far larger than a flat top can
 * hold, and the overlay keeps the flat image's soft-stack room intact. */
#if defined(TOP_USE_LC) && defined(__clang__)
#pragma clang attribute push(__attribute__((section(".lc.text"), noinline)), apply_to = function)
#endif
static int hw_cogs_row(char rows[][TUI_DIFF_MAXCOLS + 1], int r0, int have_hw,
                       const struct maux_kstat_hw *hw)
{
    struct top_cogs_status st;
    int state;

    memset(&st, 0, sizeof st);
    if (have_hw && !maux_hw_has(hw, MAUX_CAP_COGS)) {
        /* The map proves there is no card: never touch the bus. */
        state = TOP_COGS_ABSENT;
    } else {
        struct cogs_aq aq;
        struct cogs_port port;

        if (cogs_open_default(&aq, &port, 0) == 0) {
            state = top_cogs_probe(&aq, TOP_COGS_TIMEOUT_MS, tick_yield, NULL, &st);
            cogs_aq_close(&aq);
        } else if (errno == EBUSY) {
            state = TOP_COGS_BUSY;
        } else if (errno == ENODEV) {
            state = TOP_COGS_ABSENT;
        } else {
            state = TOP_COGS_UNAVAIL;
        }
    }
    top_fmt_cogs(rows[r0], TUI_DIFF_MAXCOLS + 1, state, &st);
    if (state == TOP_COGS_OK &&
        top_fmt_cogs_detail(rows[r0 + 1], TUI_DIFF_MAXCOLS + 1, &st) > 0)
        return 2;
    return 1;
}
#if defined(TOP_USE_LC) && defined(__clang__)
#pragma clang attribute pop
#endif

/* Fill TOP_HW_PANEL_ROWS rows at frame[r0] and return the count. */
static int build_hw_panel(char (*frame)[TUI_DIFF_MAXCOLS + 1], int r0,
                          const struct maux_kstat_sys *sys)
{
    struct maux_kstat_hw hw;
    struct maux_tickinfo ti;
    int have_hw = (maux_kstat_hw(&hw) == 0);
    int have_tick = (maux_tick(&ti) == 0);
    unsigned irqs = 0, avail = 0, overruns = 0, drops = 0;
    int link_state = net_link_stats(&irqs, &avail, &overruns, &drops);
    unsigned tmode = have_tick ? ti.mode : (have_hw ? hw.timer_mode : 0);
    int n = 0;
    char row[TUI_DIFF_MAXCOLS + 1];

    top_fmt_hw(row, sizeof row, have_hw ? &hw : NULL);
    copy_row(frame[r0 + n++], row);
    top_fmt_slots(row, sizeof row, have_hw ? &hw : NULL);
    copy_row(frame[r0 + n++], row);
    top_fmt_mem(row, sizeof row, sys);
    copy_row(frame[r0 + n++], row);
    top_fmt_timer(row, sizeof row, tmode);
    copy_row(frame[r0 + n++], row);
    top_fmt_net(row, sizeof row, have_hw ? &hw : NULL, link_state,
                irqs, avail, overruns, drops);
    copy_row(frame[r0 + n++], row);
    n += hw_cogs_row(frame, r0 + n, have_hw, have_hw ? &hw : NULL);
    return n;
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: top [-b] [-c] [-n count] [-d secs] [-s cpu|pid|mem]\n");
        return 0;
    }
    int batch = 0, count = 0, delay = 1, sort_by = SORT_CPU, c;
    int rows_max = 24, iter = 0, have_prev = 0, tty_saved = 0, show_hw = 0;
    struct maux_kstat_sys prev_sys, cur_sys;
    unsigned long prev_pticks[MAUX_PCB_MAX];
    struct prow list[MAUX_PCB_MAX];
    struct winsize ws;
    struct termios orig, raw;

    memset(prev_pticks, 0, sizeof prev_pticks);

    while ((c = getopt(argc, argv, "bcn:d:s:")) != -1) {
        switch (c) {
        case 'b': batch = 1; break;
        case 'c': show_hw = 1; break;
        case 'n': count = atoi(optarg); break;
        case 'd': delay = atoi(optarg); if (delay < 1) delay = 1; break;
        case 's':
            if (strcmp(optarg, "pid") == 0) sort_by = SORT_PID;
            else if (strcmp(optarg, "mem") == 0) sort_by = SORT_MEM;
            else sort_by = SORT_CPU;
            break;
        default:
            fprintf(stderr, "usage: top [-b] [-c] [-n count] [-d secs] [-s cpu|pid|mem]\n");
            return 1;
        }
    }

    if (!isatty(1))
        batch = 1;
    if (batch && count <= 0)
        count = 1;

    if (!batch) {
        signal(SIGINT, on_sigint);
        if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_row >= 10)
            rows_max = ws.ws_row;
        if (tcgetattr(0, &orig) == 0) {
            raw = orig;
            raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
            tcsetattr(0, TCSANOW, &raw);
            tty_saved = 1;
        }
    }

    while (!got_quit) {
        unsigned char slot;
        int nlist = 0, i, show;
        unsigned nrun = 0, nslp = 0, nstp = 0, nzmb = 0;
        unsigned long dt = 0, didle = 0, dkern = 0, dsw = 0, dsys = 0;
        unsigned us_p = 0, sy_p = 0, id_p = 0;
        unsigned proc_tot, proc_used;
        unsigned long sec;

        if (maux_kstat_sys(&cur_sys) < 0) {
            fprintf(stderr, "top: SYS_KSTAT unavailable (%s)\n", strerror(errno));
            if (tty_saved) tcsetattr(0, TCSANOW, &orig);
            return 1;
        }

        if (have_prev) {
            dt = cur_sys.ticks - prev_sys.ticks;
            didle = cur_sys.idle_ticks - prev_sys.idle_ticks;
            dkern = cur_sys.kern_ticks - prev_sys.kern_ticks;
            dsw = cur_sys.switches - prev_sys.switches;
            dsys = cur_sys.syscalls - prev_sys.syscalls;
        } else {
            dt = cur_sys.ticks;
            didle = cur_sys.idle_ticks;
            dkern = cur_sys.kern_ticks;
            dsw = cur_sys.switches;
            dsys = cur_sys.syscalls;
        }
        if (dt > 0) {
            unsigned long busy = (dt > didle) ? (dt - didle) : 0;
            unsigned long dus = (busy > dkern) ? (busy - dkern) : 0;
            us_p = (unsigned)((dus * 100UL) / dt);
            sy_p = (unsigned)((dkern * 100UL) / dt);
            id_p = (unsigned)((didle * 100UL) / dt);
        }

        /* A2-1103: one op-2 scan skips the free slots; without
         * the op the loop still probes every slot (the op-1 call
         * below is unchanged either way). */
        struct maux_kstat_mask mask;
        int have_mask = (maux_kstat_mask(&mask) == 0);
        for (slot = 0; slot < MAUX_PCB_MAX; ++slot) {
            struct maux_kstat_proc kp;
            if ((have_mask && !maux_kstat_live(&mask, slot)) ||
                maux_kstat_proc(slot, &kp) < 0 || kp.state == MAUX_PCB_UNUSED) {
                prev_pticks[slot] = 0;
                continue;
            }
            if (kp.state == MAUX_PCB_RUNNING || kp.state == MAUX_PCB_RUNNABLE) ++nrun;
            else if (kp.state == MAUX_PCB_BLOCKED) ++nslp;
            else if (kp.state == MAUX_PCB_STOPPED) ++nstp;
            else if (kp.state == MAUX_PCB_ZOMBIE) ++nzmb;

            list[nlist].slot = slot;
            list[nlist].pid = kp.pid;
            list[nlist].ppid = kp.parent;
            list[nlist].state = kp.state;
            list[nlist].bank = kp.bank;
            errno = 0;
            {
                int ni = maux_getpriority(kp.pid);
                list[nlist].ni = (signed char)(ni == -1 && errno ? 0 : ni);
            }
            list[nlist].brk = kp.brk_pages;
            list[nlist].fds = kp.open_fds;
            list[nlist].cpu_ticks = kp.cpu_ticks;
            list[nlist].delta_ticks = have_prev && kp.cpu_ticks >= prev_pticks[slot]
                                          ? (kp.cpu_ticks - prev_pticks[slot])
                                          : kp.cpu_ticks;
            prev_pticks[slot] = kp.cpu_ticks;
            maux_pstat_cmd(slot, list[nlist].cmd, sizeof list[nlist].cmd);
            ++nlist;
        }

        sort_rows(list, nlist, sort_by);

        show = nlist;
        if (!batch) {
            int room = rows_max - 5 - (show_hw ? TOP_HW_PANEL_ROWS : 0);
            if (room < 0)
                room = 0;
            if (show > room)
                show = room;
        }

        /* Format the whole frame first (A2-1082). Batch mode writes the
         * same byte stream as the old printf block. Interactive mode runs
         * the dirty-row cache: unchanged rows emit 0 bytes, and when more
         * than three quarters of the rows changed (first frame, resort,
         * big churn) it falls back to the old clear + sequential repaint,
         * so a full-change frame is never slower on the wire. */
        {
            static char frame[4 + TOP_HW_PANEL_ROWS + MAUX_PCB_MAX][TUI_DIFF_MAXCOLS + 1];
            static tui_diff_t diff;
            unsigned char flags[4 + MAUX_PCB_MAX];
            int nrows = 0, changed = 0, r, prev_rows;

            sec = cur_sys.ticks / 60UL;
            snprintf(frame[nrows], sizeof frame[nrows],
                     "top - up %02lu:%02lu:%02lu | procs: %d (%u run, %u slp, %u stp, %u zmb)",
                     sec / 3600UL, (sec % 3600UL) / 60UL, sec % 60UL,
                     nlist, nrun, nslp, nstp, nzmb);
            nrows++;
            snprintf(frame[nrows], sizeof frame[nrows],
                     "CPU(meas): %3u%% us, %3u%% sy, %3u%% id | cs:%lu sys:%lu io:%lu/%lu",
                     us_p, sy_p, id_p, dsw, dsys,
                     cur_sys.mli_reads, cur_sys.mli_writes);
            nrows++;

            if (show_hw)
                nrows += build_hw_panel(frame, nrows, &cur_sys);

            proc_tot = (cur_sys.banks_total > cur_sys.pool_total)
                           ? (unsigned)(cur_sys.banks_total - cur_sys.pool_total) : 0;
            proc_used = (proc_tot > (unsigned)cur_sys.banks_free + (unsigned)cur_sys.banks_lazy)
                            ? (proc_tot - cur_sys.banks_free - cur_sys.banks_lazy) : 0;
            snprintf(frame[nrows], sizeof frame[nrows],
                     "Mem(banks): %u/%u proc (%u free, %u cache) | pool %u/%u free | oft %u/%u pip %u/%u",
                     proc_used, proc_tot,
                     (unsigned)cur_sys.banks_free, (unsigned)cur_sys.banks_lazy,
                     (unsigned)cur_sys.pool_free, (unsigned)cur_sys.pool_total,
                     (unsigned)cur_sys.oft_used, (unsigned)cur_sys.oft_max,
                     (unsigned)cur_sys.pipes_used, (unsigned)cur_sys.pipes_max);
            nrows++;
            snprintf(frame[nrows], sizeof frame[nrows],
                     "%3s %3s %2s %3s %3s %4s %2s %7s %4s %s",
                     "PID", "PPID", "ST", "BNK", "NI", "BRK", "FD", "TIME", "%CPU", "COMMAND");
            nrows++;

            for (i = 0; i < show; ++i) {
                char tbuf[16], brkbuf[8];
                unsigned pct = dt > 0 ? (unsigned)((list[i].delta_ticks * 100UL) / dt) : 0;
                fmt_time(list[i].cpu_ticks, tbuf);
                if (list[i].brk > 8) {
                    char *p = fmt_u(brkbuf, (list[i].brk - 8 + 3) / 4, 1, '0');
                    *p++ = 'K';
                    *p = '\0';
                } else {
                    strcpy(brkbuf, "-");
                }
                snprintf(frame[nrows], sizeof frame[nrows],
                         "%3u %3u  %c %3u %3d %4s %2u %7s %3u%% %.35s",
                         (unsigned)list[i].pid, (unsigned)list[i].ppid,
                         state_ch(list[i].state), (unsigned)list[i].bank,
                         (int)list[i].ni,
                         brkbuf, (unsigned)list[i].fds, tbuf, pct, list[i].cmd);
                nrows++;
            }

            if (batch) {
                for (r = 0; r < nrows; ++r) {
                    fputs(frame[r], stdout);
                    putchar('\n');
                }
                fflush(stdout);
                goto frame_done;
            }

            tui_diff_begin(&diff, 0, 0);
            for (r = 0; r < nrows; ++r) {
                flags[r] = (unsigned char)tui_diff_take(&diff, r, frame[r]);
                changed += flags[r];
            }
            prev_rows = tui_diff_end(&diff, nrows);

            if (changed * 4 > nrows * 3) {
                /* First frame or near-total churn: old full repaint. */
                fputs("\033[2J\033[H", stdout);
                for (r = 0; r < nrows; ++r) {
                    fputs(frame[r], stdout);
                    putchar('\n');
                }
            } else {
                for (r = 0; r < nrows; ++r) {
                    if (!flags[r])
                        continue;
                    /* Rows past the cache always take() as changed. */
                    printf("\033[%d;1H%s\033[K", r + 1, frame[r]);
                }
                for (r = nrows; r < prev_rows && r < TUI_DIFF_MAXROWS; ++r)
                    printf("\033[%d;1H\033[K", r + 1);
                /* Park the cursor at column 0 below the table, where the
                 * old newline-terminated repaint left it: when top quits,
                 * the shell prompt and echo start on their own line
                 * instead of appending to the last emitted row. */
                printf("\033[%d;1H", nrows + 1);
            }
            fflush(stdout);
        }
frame_done:

        prev_sys = cur_sys;
        have_prev = 1;
        ++iter;
        if (count > 0 && iter >= count)
            break;

        if (batch) {
            sleep((unsigned)delay);
            continue;
        }
        /* q, Esc or ^C quits; c, p, m sort; space refreshes now */
        {
            int k = key_within((unsigned)delay * 60u);

            if (k == -2)
                sleep((unsigned)delay);
            else if (k == 'q' || k == 'Q' || k == 3)
                break;
            else if (k == 27) {         /* an arrow is ESC [ x: ignore it */
                if (key_within(3) != '[')
                    break;
                (void)key_within(3);
            } else if (k == 'c')
                sort_by = SORT_CPU;
            else if (k == 'p')
                sort_by = SORT_PID;
            else if (k == 'm')
                sort_by = SORT_MEM;
            else if (k == 'x' || k == 'X')
                show_hw = !show_hw;
        }
    }

    if (tty_saved)
        tcsetattr(0, TCSANOW, &orig);
    return 0;
}
