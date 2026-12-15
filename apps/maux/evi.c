/* evi -- compact vi-compatible C developer editor for maux (Apple IIe 65C02).
 *
 * Complements stock /bin/vi (25.7 KiB swap-backed assembly, preserved untouched
 * for huge >20 KiB files) with C-development ergonomics in a flat ~18 KiB BIN
 * (zero stdio, zero LC overlay, no EX.SWPxx litter in CWD):
 *   - +N startup line jump (evi +12 hello.c from compiler diagnostics)
 *   - Explicit --INSERT-- / --REPLACE-- status indicator & line:col readout
 *   - Full R overwrite mode, gg/G, h/j/k/l/arrows/w/b/0/^/$/^F/^B/^D/^U
 *   - i/a/I/A/o/O/r/R, x/X/dd/yy/p/P/J, /search/n, :s/old/new/[g], :%s/...
 *   - Single-level undo (u), C auto-indent (:set ai / :set noai), :w/:wq/:q!/:N
 *   - Adapts to 40-col CRT, 80-col terminal, and VT100 Telnet via TIOCGWINSZ
 *     with horizontal viewport scrolling for long lines.
 *
 * Build (maux LLVM-MOS): MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Oz -o evi.bin apps/maux/evi.c
 * Build (Linux host):    gcc -O2 -Wall -Wextra -DEVI_HOST -o build/host/evi apps/maux/evi.c
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#ifndef EVI_HOST
#include <maux.h>
#endif

typedef uint8_t  u8;
typedef uint16_t u16;

#define MAX_LINES 512
#define MAX_LINE  250
#define OUT_CAP   1024

enum { M_NORM = 0, M_INS = 1, M_REP = 2 };
enum { U_NONE = 0, U_LINE = 1, U_DEL = 2, U_INS = 3 };

static char *lines[MAX_LINES];
static u16   nlines;
static u16   cy, cx;        /* cursor line (0-based), byte col */
static u16   row_off, col_off;
static u8    scr_rows = 23, scr_cols = 80;
static u8    mode = M_NORM, dirty = 0, autoindent = 1;
static char  fname[64];
static char  msg[80];
static char  search_pat[48];
static char  yank_buf[MAX_LINE + 1];
static u8    has_yank = 0;

/* O(1) single-level undo state */
static u8    u_kind = U_NONE;
static u16   u_row;
static char  u_text[MAX_LINE + 1];

/* Buffered VT100 output to minimize write() syscalls per repaint */
static char  obuf[OUT_CAP];
static u16   olen;
static unsigned oflush_seq;     /* bumped by o_flush: cache validity guard */

static void o_flush(void)
{
    oflush_seq++;
    u16 off = 0;
    while (off < olen) {
        u16 ch = (olen - off) > 255 ? 255 : (u16)(olen - off);
        int r = (int)write(1, obuf + off, ch);
        if (r <= 0) break;
        off = (u16)(off + (u16)r);
    }
    olen = 0;
}

static void o_mem(const char *s, u16 n)
{
    while (n) {
        u16 sp = (u16)(OUT_CAP - olen);
        u16 c = n < sp ? n : sp;
        memcpy(obuf + olen, s, c);
        olen = (u16)(olen + c);
        s += c; n = (u16)(n - c);
        if (olen == OUT_CAP) o_flush();
    }
}

static void o_str(const char *s) { o_mem(s, (u16)strlen(s)); }
static void o_ch(char c) { o_mem(&c, 1); }

static void o_u16(u16 v)
{
    char b[6];
    int i = 0;
    if (!v) { o_ch('0'); return; }
    while (v) { b[i++] = (char)('0' + (v % 10)); v = (u16)(v / 10); }
    while (i--) o_ch(b[i]);
}

static void o_cup(u8 r1, u8 c1)
{
    o_str("\033["); o_u16(r1); o_ch(';'); o_u16(c1); o_ch('H');
}

static void set_msg(const char *s)
{
    u16 n = (u16)strlen(s);
    if (n >= sizeof(msg)) n = sizeof(msg) - 1;
    memcpy(msg, s, n); msg[n] = 0;
}

/* ---- Line buffer operations ---- */

static char *xdup(const char *s, u16 n)
{
    char *p;
    if (n > MAX_LINE) n = MAX_LINE;
    p = (char *)malloc(n + 1);
    if (!p) { set_msg("Out of memory"); return 0; }
    if (n) memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static void save_undo_line(u16 r)
{
    u_kind = U_LINE; u_row = r;
    strcpy(u_text, lines[r]);
}

static int replace_line(u16 r, const char *s, u16 n)
{
    char *p = xdup(s, n);
    if (!p) return -1;
    free(lines[r]);
    lines[r] = p;
    dirty = 1;
    return 0;
}

static int insert_line(u16 at, const char *s, u16 n)
{
    char *p;
    u16 i;
    if (nlines >= MAX_LINES) { set_msg("Max lines reached"); return -1; }
    p = xdup(s, n);
    if (!p) return -1;
    for (i = nlines; i > at; --i) lines[i] = lines[i - 1];
    lines[at] = p;
    ++nlines;
    dirty = 1;
    return 0;
}

static void delete_line(u16 at)
{
    u16 i;
    if (nlines <= 1) {
        replace_line(0, "", 0);
        cx = 0;
        return;
    }
    free(lines[at]);
    for (i = at; i + 1 < nlines; ++i) lines[i] = lines[i + 1];
    --nlines;
    if (cy >= nlines) cy = (u16)(nlines - 1);
    dirty = 1;
}

static void clamp_cx(void)
{
    u16 len = (u16)strlen(lines[cy]);
    if (mode == M_NORM) {
        if (len == 0) cx = 0;
        else if (cx >= len) cx = (u16)(len - 1);
    } else {
        if (cx > len) cx = len;
    }
}

/* ---- File load / save ---- */

static char edit_nb[MAX_LINE + 1]; /* shared leaf line-staging buffer (replaces 7 disjoint statics) */

static void load_file(const char *path)
{
    static char rbuf[256];
    char *lbuf = edit_nb;
    int fd = open(path, O_RDONLY);
    int n, i;
    u16 ll = 0;
    if (fd < 0) {
        insert_line(0, "", 0);
        dirty = 0;
        set_msg("[New File]");
        return;
    }
#ifndef EVI_HOST
    maux_set_binary(fd, 1);
#endif
    while ((n = (int)read(fd, rbuf, sizeof rbuf)) > 0) {
        for (i = 0; i < n; ++i) {
            char c = (char)(rbuf[i] & 0x7F);
            if (c == '\r' || c == '\n') {
                if (insert_line(nlines, lbuf, ll) < 0) { close(fd); goto done; }
                ll = 0;
            } else if (ll < MAX_LINE) {
                lbuf[ll++] = c;
            }
        }
    }
    close(fd);
    if (ll > 0 || nlines == 0) insert_line(nlines, lbuf, ll);
done:
    dirty = 0;
}

static int save_file(const char *path)
{
    int fd;
    u16 i;
    if (!path || !*path) { set_msg("No file name"); return -1; }
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) { set_msg("Write failed"); return -1; }
    for (i = 0; i < nlines; ++i) {
        u16 l = (u16)strlen(lines[i]);
        if (l && write(fd, lines[i], l) != (int)l) { close(fd); set_msg("Write error"); return -1; }
        if (write(fd, "\n", 1) != 1) { close(fd); set_msg("Write error"); return -1; }
    }
    close(fd);
    dirty = 0;
    set_msg("Written");
    return 0;
}

/* ---- Screen rendering (40-col, 80-col, VT100) ---- */

static void adjust_scroll(void)
{
    u8 text_rows = (u8)(scr_rows > 2 ? scr_rows - 1 : 1);
    if (cy < row_off) row_off = cy;
    if (cy >= (u16)(row_off + text_rows)) row_off = (u16)(cy - text_rows + 1);
    if (cx < col_off) col_off = cx;
    if (cx >= (u16)(col_off + scr_cols)) col_off = (u16)(cx - scr_cols + 1);
}

/* A2-1082: last emitted screen line. redraw_cur() runs on every keystroke;
 * a cursor move within an unchanged line re-emitted the whole line plus
 * ESC[K. Cache the exact emitted slice (srow, idx, col_off, bytes) and
 * skip the emit on an exact hit. One entry only: the common case is the
 * cursor line repeated, and it costs 80 B of BSS. */
static char dl_cache[80];
static u8   dl_cache_srow;
static u16  dl_cache_idx, dl_cache_coloff, dl_cache_len;
static u8   dl_cache_valid;

static void draw_line(u8 srow, u16 idx)
{
    const char *s = NULL;
    u16 l = 0, w = 0;

    if (idx < nlines) {
        s = lines[idx];
        l = (u16)strlen(s);
        if (col_off < l) {
            u16 avail = (u16)(l - col_off);
            w = avail < scr_cols ? avail : scr_cols;
        }
    }
    if (dl_cache_valid && dl_cache_srow == srow && dl_cache_idx == idx &&
        dl_cache_coloff == col_off && (!s || w <= sizeof dl_cache) &&
        dl_cache_len == (s ? w : 1) &&
        (s ? (w == 0 || memcmp(dl_cache, s + col_off, w) == 0)
           : dl_cache[0] == '~'))
        return;

    o_cup((u8)(srow + 1), 1);
    if (s) {
        if (w) {
            o_mem(s + col_off, w);
            if (w <= sizeof dl_cache)
                memcpy(dl_cache, s + col_off, w);
        }
    } else {
        o_ch('~');
        dl_cache[0] = '~';
    }
    dl_cache_srow = srow;
    dl_cache_idx = idx;
    dl_cache_coloff = col_off;
    dl_cache_len = s ? w : 1;
    dl_cache_valid = 1;
    o_str("\033[K");
}

static char st_cache[96];
static u16  st_cache_len;
static u8   st_cache_valid;

static void draw_status(void)
{
    u8 maxw = scr_cols;
    u16 start = olen;
    unsigned seq0 = oflush_seq;
    o_cup(scr_rows, 1);
    o_str("\033[K");
    if (msg[0]) {
        u16 ml = (u16)strlen(msg);
        if (ml > maxw) ml = maxw;
        o_mem(msg, ml);
        /* A2-1082: suppress an identical status emit (no flush mid-build). */
        if (oflush_seq == seq0 && (u16)(olen - start) <= sizeof st_cache) {
            u16 n = (u16)(olen - start);
            if (st_cache_valid && st_cache_len == n &&
                memcmp(st_cache, obuf + start, n) == 0)
                olen = start;
            else {
                memcpy(st_cache, obuf + start, n);
                st_cache_len = n;
                st_cache_valid = 1;
            }
        }
        return;
    }
    if (mode == M_INS) o_str("--INSERT-- ");
    else if (mode == M_REP) o_str("--REPLACE-- ");
    else {
        const char *fn = fname[0] ? fname : "[No Name]";
        u16 fl = (u16)strlen(fn);
        if (fl > 20) fl = 20;
        o_mem(fn, fl);
        if (dirty) o_str("[+]");
        o_ch(' ');
    }
    o_u16((u16)(cy + 1)); o_ch(':'); o_u16((u16)(cx + 1));
    o_ch('/'); o_u16(nlines);
    if (oflush_seq == seq0 && (u16)(olen - start) <= sizeof st_cache) {
        u16 n = (u16)(olen - start);
        if (st_cache_valid && st_cache_len == n &&
            memcmp(st_cache, obuf + start, n) == 0)
            olen = start;
        else {
            memcpy(st_cache, obuf + start, n);
            st_cache_len = n;
            st_cache_valid = 1;
        }
    }
}

static void redraw_all(void)
{
    u8 text_rows = (u8)(scr_rows > 2 ? scr_rows - 1 : 1);
    u8 r;
    adjust_scroll();
    for (r = 0; r < text_rows; ++r)
        draw_line(r, (u16)(row_off + r));
    draw_status();
    o_cup((u8)(cy - row_off + 1), (u8)(cx - col_off + 1));
    o_flush();
}

static void redraw_cur(void)
{
    u16 old_ro = row_off, old_co = col_off;
    adjust_scroll();
    if (row_off != old_ro || col_off != old_co) {
        redraw_all();
        return;
    }
    draw_line((u8)(cy - row_off), cy);
    draw_status();
    o_cup((u8)(cy - row_off + 1), (u8)(cx - col_off + 1));
    o_flush();
}

/* ---- Raw key reader (handles maux 3-byte CSI arrows + host 1-byte) ---- */

enum { K_UP = 0x101, K_DN = 0x102, K_RT = 0x103, K_LT = 0x104 };

static u8 kq[4], kq_pos, kq_len;

static int read_key(void)
{
    if (kq_pos >= kq_len) {
        int n = (int)read(0, kq, 3);
        if (n <= 0) return -1;
        kq_pos = 0;
        kq_len = (u8)n;
        if (n == 3 && kq[0] == 27 && kq[1] == '[') {
            kq_pos = kq_len;
            if (kq[2] == 'A') return K_UP;
            if (kq[2] == 'B') return K_DN;
            if (kq[2] == 'C') return K_RT;
            if (kq[2] == 'D') return K_LT;
            return 27;
        }
    }
    if (kq_pos + 2 < kq_len && kq[kq_pos] == 27 && kq[kq_pos + 1] == '[') {
        u8 code = kq[kq_pos + 2];
        kq_pos = (u8)(kq_pos + 3);
        if (code == 'A') return K_UP;
        if (code == 'B') return K_DN;
        if (code == 'C') return K_RT;
        if (code == 'D') return K_LT;
    }
    return (int)(kq[kq_pos++] & 0x7F);
}

static int prompt_line(char prefix, char *dst, u16 cap)
{
    u16 len = 0;
    o_cup(scr_rows, 1); o_str("\033[K"); o_ch(prefix); o_flush();
    for (;;) {
        int k = read_key();
        if (k < 0 || k == 27 || k == 3) { dst[0] = 0; return -1; }
        if (k == '\r' || k == '\n') { dst[len] = 0; return (int)len; }
        if (k == 8 || k == 127) {
            if (len) { --len; o_str("\b \b"); o_flush(); }
        } else if (k >= 32 && k < 127 && len + 1 < cap) {
            dst[len++] = (char)k;
            o_ch((char)k); o_flush();
        }
    }
}

/* ---- Search & Substitute ---- */

static void do_search(const char *pat)
{
    u16 i, start = cy;
    if (!pat[0]) return;
    for (i = 0; i < nlines; ++i) {
        u16 r = (u16)((start + i) % nlines);
        const char *hay = lines[r] + (i == 0 && (size_t)(cx + 1) < strlen(lines[r]) ? cx + 1 : 0);
        const char *hit = strstr(hay, pat);
        if (hit) {
            cy = r;
            cx = (u16)(hit - lines[r]);
            msg[0] = 0;
            return;
        }
    }
    set_msg("Pattern not found");
}

static int subst_one(u16 r, const char *old, const char *rep, u8 glob)
{
    char *nb = edit_nb;
    const char *s = lines[r], *p;
    u16 ol = (u16)strlen(old), rl = (u16)strlen(rep), dl = 0, hits = 0;
    if (!ol) return 0;
    while ((p = strstr(s, old)) != 0) {
        u16 pre = (u16)(p - s);
        if (dl + pre + rl > MAX_LINE) break;
        memcpy(nb + dl, s, pre); dl = (u16)(dl + pre);
        memcpy(nb + dl, rep, rl); dl = (u16)(dl + rl);
        s = p + ol;
        ++hits;
        if (!glob) break;
    }
    if (!hits) return 0;
    {
        u16 tail = (u16)strlen(s);
        if (dl + tail > MAX_LINE) tail = (u16)(MAX_LINE - dl);
        memcpy(nb + dl, s, tail); dl = (u16)(dl + tail);
        nb[dl] = 0;
    }
    replace_line(r, nb, dl);
    return (int)hits;
}

static int do_colon(const char *cmd)
{
    while (*cmd == ' ') ++cmd;
    if (!*cmd) return 0;
    if (!strcmp(cmd, "q")) {
        if (dirty) { set_msg("Unsaved changes (use :q!)"); return 0; }
        return 1;
    }
    if (!strcmp(cmd, "q!")) return 1;
    if (!strcmp(cmd, "wq") || !strcmp(cmd, "x")) {
        return save_file(fname) == 0 ? 1 : 0;
    }
    if (cmd[0] == 'w' && (cmd[1] == 0 || cmd[1] == ' ')) {
        const char *p = cmd + 1;
        while (*p == ' ') ++p;
        if (*p && strlen(p) < sizeof(fname)) strcpy(fname, p);
        save_file(fname);
        return 0;
    }
    if (!strcmp(cmd, "set ai")) { autoindent = 1; set_msg("autoindent on"); return 0; }
    if (!strcmp(cmd, "set noai")) { autoindent = 0; set_msg("autoindent off"); return 0; }
    if (cmd[0] >= '0' && cmd[0] <= '9') {
        int ln = atoi(cmd);
        if (ln < 1) ln = 1;
        if (ln > (int)nlines) ln = (int)nlines;
        cy = (u16)(ln - 1); cx = 0;
        return 0;
    }
    if ((cmd[0] == 's' && cmd[1] == '/') || (cmd[0] == '%' && cmd[1] == 's' && cmd[2] == '/')) {
        u8 all = (cmd[0] == '%');
        const char *p = cmd + (all ? 3 : 2);
        const char *s2 = strchr(p, '/');
        if (s2) {
            char old[48], rep[48];
            const char *s3 = strchr(s2 + 1, '/');
            u16 ol = (u16)(s2 - p);
            u16 rl = s3 ? (u16)(s3 - (s2 + 1)) : (u16)strlen(s2 + 1);
            u8 glob = (s3 && strchr(s3 + 1, 'g') != 0);
            int tot = 0;
            u16 r;
            if (ol >= sizeof(old)) ol = sizeof(old) - 1;
            if (rl >= sizeof(rep)) rl = sizeof(rep) - 1;
            memcpy(old, p, ol); old[ol] = 0;
            memcpy(rep, s2 + 1, rl); rep[rl] = 0;
            if (all) {
                for (r = 0; r < nlines; ++r) tot += subst_one(r, old, rep, glob);
            } else {
                save_undo_line(cy);
                tot = subst_one(cy, old, rep, glob);
            }
            set_msg(tot ? "Substituted" : "No match");
            return 0;
        }
    }
    set_msg("Unknown command");
    return 0;
}

static void do_undo(void)
{
    if (u_kind == U_LINE && u_row < nlines) {
        char cur[MAX_LINE + 1];
        strcpy(cur, lines[u_row]);
        replace_line(u_row, u_text, (u16)strlen(u_text));
        strcpy(u_text, cur);
        cy = u_row; clamp_cx();
        set_msg("Undone");
    } else if (u_kind == U_DEL && u_row <= nlines) {
        if (insert_line(u_row, u_text, (u16)strlen(u_text)) == 0) {
            cy = u_row; cx = 0; u_kind = U_INS;
            set_msg("Undone");
        }
    } else if (u_kind == U_INS && u_row < nlines) {
        strcpy(u_text, lines[u_row]);
        delete_line(u_row);
        u_kind = U_DEL;
        set_msg("Undone");
    } else {
        set_msg("Nothing to undo");
    }
}

/* ---- Insert / Replace editing ---- */

static void insert_char(char c)
{
    char *nb = edit_nb;
    u16 l = (u16)strlen(lines[cy]);
    if (mode == M_REP && cx < l) {
        lines[cy][cx++] = c;
        dirty = 1;
        return;
    }
    if (l >= MAX_LINE) return;
    memcpy(nb, lines[cy], cx);
    nb[cx] = c;
    memcpy(nb + cx + 1, lines[cy] + cx, (u16)(l - cx + 1));
    if (replace_line(cy, nb, (u16)(l + 1)) == 0) ++cx;
}

static void split_line(void)
{
    char *nb = edit_nb;
    const char *cur = lines[cy];
    u16 l = (u16)strlen(cur), ind = 0, tail = (u16)(l - cx);
    if (autoindent) {
        while (ind < cx && (cur[ind] == ' ' || cur[ind] == '\t') && ind < 32) ++ind;
    }
    if (ind + tail > MAX_LINE) tail = (u16)(MAX_LINE - ind);
    if (ind) memcpy(nb, cur, ind);
    if (tail) memcpy(nb + ind, cur + cx, tail);
    nb[ind + tail] = 0;
    if (insert_line((u16)(cy + 1), nb, (u16)(ind + tail)) == 0) {
        replace_line(cy, cur, cx);
        ++cy; cx = ind;
    }
}

static void backspace_char(void)
{
    char *nb = edit_nb;
    u16 l = (u16)strlen(lines[cy]);
    if (cx > 0) {
        if (mode == M_REP) { --cx; return; }
        memcpy(nb, lines[cy], (u16)(cx - 1));
        memcpy(nb + cx - 1, lines[cy] + cx, (u16)(l - cx + 1));
        if (replace_line(cy, nb, (u16)(l - 1)) == 0) --cx;
    } else if (cy > 0 && mode == M_INS) {
        u16 pl = (u16)strlen(lines[cy - 1]);
        u16 add = l;
        if (pl + add > MAX_LINE) add = (u16)(MAX_LINE - pl);
        memcpy(nb, lines[cy - 1], pl);
        memcpy(nb + pl, lines[cy], add);
        nb[pl + add] = 0;
        if (replace_line((u16)(cy - 1), nb, (u16)(pl + add)) == 0) {
            delete_line(cy);
            --cy; cx = pl;
        }
    }
}

int main(int argc, char **argv)
{
    struct termios orig, raw;
    struct winsize ws;
    int start_line = 1, i, raw_ok = 0;
    u16 count = 0;
    char pending = 0;

    for (i = 1; i < argc; ++i) {
        if (argv[i][0] == '+' && argv[i][1] >= '0' && argv[i][1] <= '9') {
            start_line = atoi(argv[i] + 1);
        } else if (!fname[0] && strlen(argv[i]) < sizeof(fname)) {
            strcpy(fname, argv[i]);
        }
    }

    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 20 && ws.ws_row >= 6) {
        scr_cols = (u8)(ws.ws_col > 120 ? 120 : ws.ws_col);
        scr_rows = (u8)(ws.ws_row > 48 ? 48 : ws.ws_row);
    }

    if (fname[0]) load_file(fname);
    else { insert_line(0, "", 0); dirty = 0; }
    if (start_line > 1) {
        if (start_line > (int)nlines) start_line = (int)nlines;
        cy = (u16)(start_line - 1);
    }

    if (tcgetattr(0, &orig) == 0) {
        raw = orig;
        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        if (tcsetattr(0, TCSANOW, &raw) == 0) raw_ok = 1;
    }

    o_str("\033[2J\033[H");
    redraw_all();

    for (;;) {
        int k = read_key();
        if (k < 0) break;
        msg[0] = 0;

        if (mode != M_NORM) {
            if (k == 27) {
                mode = M_NORM;
                if (cx > 0) --cx;
                clamp_cx();
                redraw_cur();
            } else if (k == '\r' || k == '\n') {
                if (mode == M_REP) {
                    if (cy + 1 < nlines) { ++cy; cx = 0; }
                    redraw_cur();
                } else {
                    split_line();
                    redraw_all();
                }
            } else if (k == 8 || k == 127) {
                u16 old_n = nlines;
                backspace_char();
                if (nlines != old_n) redraw_all(); else redraw_cur();
            } else if (k == '\t' || (k >= 32 && k < 127)) {
                insert_char((char)k);
                redraw_cur();
            }
            continue;
        }

        /* Normal mode */
        if (pending) {
            char p = pending; pending = 0;
            if (p == 'd' && k == 'd') {
                strcpy(yank_buf, lines[cy]); has_yank = 1;
                u_kind = U_DEL; u_row = cy; strcpy(u_text, lines[cy]);
                delete_line(cy); clamp_cx(); redraw_all();
            } else if (p == 'y' && k == 'y') {
                strcpy(yank_buf, lines[cy]); has_yank = 1;
                set_msg("1 line yanked"); redraw_cur();
            } else if (p == 'g' && k == 'g') {
                cy = 0; cx = 0; redraw_all();
            } else if (p == 'Z' && k == 'Z') {
                if (!dirty || save_file(fname) == 0) break;
                redraw_cur();
            } else if (p == 'r' && k >= 32 && k < 127) {
                if (lines[cy][cx]) {
                    save_undo_line(cy);
                    lines[cy][cx] = (char)k; dirty = 1;
                }
                redraw_cur();
            }
            count = 0;
            continue;
        }

        if (k >= '1' && k <= '9' && !count) { count = (u16)(k - '0'); continue; }
        if (k >= '0' && k <= '9' && count) { count = (u16)(count * 10 + (k - '0')); continue; }

        switch (k) {
        case 'h': case K_LT: if (cx > 0) --cx; redraw_cur(); break;
        case 'l': case K_RT: if (lines[cy][cx] && lines[cy][cx + 1]) ++cx; redraw_cur(); break;
        case 'j': case K_DN: if (cy + 1 < nlines) { ++cy; clamp_cx(); } redraw_cur(); break;
        case 'k': case K_UP: if (cy > 0) { --cy; clamp_cx(); } redraw_cur(); break;
        case '0': cx = 0; redraw_cur(); break;
        case '^': cx = 0; while (lines[cy][cx] == ' ' || lines[cy][cx] == '\t') ++cx; clamp_cx(); redraw_cur(); break;
        case '$': cx = (u16)strlen(lines[cy]); clamp_cx(); redraw_cur(); break;
        case 'w': {
            const char *s = lines[cy];
            while (s[cx] && s[cx] != ' ' && s[cx] != '\t') ++cx;
            while (s[cx] == ' ' || s[cx] == '\t') ++cx;
            clamp_cx(); redraw_cur(); break;
        }
        case 'b': {
            const char *s = lines[cy];
            if (cx) --cx;
            while (cx && (s[cx] == ' ' || s[cx] == '\t')) --cx;
            while (cx && s[cx - 1] != ' ' && s[cx - 1] != '\t') --cx;
            redraw_cur(); break;
        }
        case 'G':
            cy = count ? (u16)(count > nlines ? nlines - 1 : count - 1) : (u16)(nlines - 1);
            cx = 0; redraw_all(); break;
        case 6: { /* ^F */
            u8 pg = (u8)(scr_rows > 3 ? scr_rows - 2 : 1);
            cy = (u16)(cy + pg < nlines ? cy + pg : nlines - 1);
            clamp_cx(); redraw_all(); break;
        }
        case 2: { /* ^B */
            u8 pg = (u8)(scr_rows > 3 ? scr_rows - 2 : 1);
            cy = (u16)(cy > pg ? cy - pg : 0);
            clamp_cx(); redraw_all(); break;
        }
        case 4: { /* ^D */
            u8 pg = (u8)(scr_rows > 4 ? (scr_rows - 1) / 2 : 1);
            cy = (u16)(cy + pg < nlines ? cy + pg : nlines - 1);
            clamp_cx(); redraw_all(); break;
        }
        case 21: { /* ^U */
            u8 pg = (u8)(scr_rows > 4 ? (scr_rows - 1) / 2 : 1);
            cy = (u16)(cy > pg ? cy - pg : 0);
            clamp_cx(); redraw_all(); break;
        }
        case 'i': save_undo_line(cy); mode = M_INS; redraw_cur(); break;
        case 'a': save_undo_line(cy); if (lines[cy][cx]) ++cx; mode = M_INS; redraw_cur(); break;
        case 'I': save_undo_line(cy); cx = 0; while (lines[cy][cx] == ' ' || lines[cy][cx] == '\t') ++cx; mode = M_INS; redraw_cur(); break;
        case 'A': save_undo_line(cy); cx = (u16)strlen(lines[cy]); mode = M_INS; redraw_cur(); break;
        case 'R': save_undo_line(cy); mode = M_REP; redraw_cur(); break;
        case 'o':
            if (insert_line((u16)(cy + 1), "", 0) == 0) {
                ++cy; cx = 0; u_kind = U_INS; u_row = cy; mode = M_INS;
            }
            redraw_all(); break;
        case 'O':
            if (insert_line(cy, "", 0) == 0) {
                cx = 0; u_kind = U_INS; u_row = cy; mode = M_INS;
            }
            redraw_all(); break;
        case 'x': {
            u16 l = (u16)strlen(lines[cy]);
            if (cx < l) {
                char *nb = edit_nb;
                save_undo_line(cy);
                memcpy(nb, lines[cy], cx);
                memcpy(nb + cx, lines[cy] + cx + 1, (u16)(l - cx));
                replace_line(cy, nb, (u16)(l - 1));
                clamp_cx();
            }
            redraw_cur(); break;
        }
        case 'J':
            if (cy + 1 < nlines) {
                char *nb = edit_nb;
                u16 l1 = (u16)strlen(lines[cy]), l2 = (u16)strlen(lines[cy + 1]);
                save_undo_line(cy);
                if (l1 + l2 + 1 <= MAX_LINE) {
                    memcpy(nb, lines[cy], l1);
                    nb[l1] = ' ';
                    memcpy(nb + l1 + 1, lines[cy + 1], (u16)(l2 + 1));
                    replace_line(cy, nb, (u16)(l1 + l2 + 1));
                    delete_line((u16)(cy + 1));
                }
            }
            redraw_all(); break;
        case 'p':
            if (has_yank && insert_line((u16)(cy + 1), yank_buf, (u16)strlen(yank_buf)) == 0) {
                ++cy; cx = 0; u_kind = U_INS; u_row = cy;
            }
            redraw_all(); break;
        case 'P':
            if (has_yank && insert_line(cy, yank_buf, (u16)strlen(yank_buf)) == 0) {
                cx = 0; u_kind = U_INS; u_row = cy;
            }
            redraw_all(); break;
        case 'u': do_undo(); redraw_all(); break;
        case 'd': case 'y': case 'g': case 'r': case 'Z': pending = (char)k; break;
        case '/':
            if (prompt_line('/', search_pat, sizeof(search_pat)) > 0) do_search(search_pat);
            redraw_all(); break;
        case 'n': do_search(search_pat); redraw_all(); break;
        case ':': {
            char cmd[72];
            if (prompt_line(':', cmd, sizeof(cmd)) > 0 && do_colon(cmd)) goto exit_ok;
            redraw_all(); break;
        }
        case 12: o_str("\033[2J\033[H"); redraw_all(); break; /* ^L */
        default: break;
        }
        count = 0;
    }

exit_ok:
    o_cup(scr_rows, 1); o_str("\033[K\n"); o_flush();
    if (raw_ok) tcsetattr(0, TCSANOW, &orig);
    return 0;
}
