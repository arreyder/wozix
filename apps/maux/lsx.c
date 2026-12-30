/* lsx -- POSIX-style ls (A2-704, M7+ Minix userland).
 *
 *   lsx [-lani−dR1C] [--color[=...]] [path...]
 *
 * Named lsx so the C port can sit beside the native assembly `ls` on
 * images that want both; the native ls keeps its own device heuristics.
 * A2-1637: the direct-boot workstation image also stages this source as
 * /bin/ls (apps/maux/ls.c includes this file), because `ls -l` is the
 * timezone-aware long listing there.  This tool is the testable C core.
 *
 *   A2-1841: plain listings default to column-major multi-column output
 *   when stdout is a terminal (unless -l/-1 says otherwise); -C forces
 *   the columns even on a pipe and $COLUMNS (80 default) sets the width.
 *   Entries carry their color/recurse kind from the dirent's d_type, so
 *   plain listings do not lstat each entry.
 *   A2-1857: -R gives every recursion level its own slice of the shared
 *   name/cell store, so a nested listing cannot clobber a pending
 *   sibling directory (the A2-1841 cells[].name aliasing regression).
 *   -l  long format: type+perms (incl. s/S/t/T), nlink, owner/group
 *       (names via /etc/passwd+/etc/group, numeric with -n or on lookup
 *       miss), right-aligned nlink/size (fixed min widths 2/6),
 *       padded user/group (min 4), 12-char "Mon DD HH:MM" or
 *       "Mon DD  YYYY" mtime, name, and
 *       "-> target" for symlinks (omitted when readlink is ENOSYS).
 *   -a  include dot entries (and . / ..)   -i  inode number ('?' when
 *       stat carries none — the SDK zeroes st_ino today)
 *   -d  list directories themselves        -R  recurse (depth < 4)
 *   -n  numeric uid/gid (implies -l)       -1  one per line
 *   -C  multi-column (column-major; the tty default without -l/-1)
 *
 * Entries are collected (cap LSX_MAX_ENTRIES), sorted by name, then
 * statted for display. Symlink operands are listed, not followed.
 * Date dashes mean stat carried no date (st_mtime == 0 through GFI).
 * Exit: 0 ok, 1 any operand/entry error, 2 usage.
 */

#include "cli_help.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <grp.h>
#include <pwd.h>
#include <stdlib.h>
#include <time.h>
#include "tinyfmt.h"

#include "lsx_core.h"
#include "tz.h"

/* A2-1860: the A2-1841/1857 multi-column cells and the A2-1637 timezone
 * -l together overflow the flat link by ~3.7 KB, so the target build links
 * against link-lc.ld and runs list_dir and print_entry from the
 * Language Card ($D000); .bss then overlays their low copy. Empty on host. */
#ifdef LSX_USE_LC
#define LSX_LC __attribute__((section(".lc.text"), noinline))
#else
#define LSX_LC
#endif

#ifndef LSX_PROG
#define LSX_PROG "lsx"
#endif

/* A2-2085: crt0 zeroes .bss byte by byte (~27 cycles a byte in sim.c),
 * and lsx's scratch tables are ~16 KB of it -- ~0.44 M cycles before
 * main() on every run, even `ls` of an empty directory.  Every table
 * tagged LSX_NOINIT is written before it is read (names/cells by the
 * collector, path_pool by join_path, the I/O buffers by read()/readlink,
 * the id tables by lsx_idtab_init), so on the target they live in the
 * link script's .noinit (NOLOAD, never cleared).  Host builds keep the
 * plain zeroed .bss. */
#ifdef __mos__
#define LSX_NOINIT __attribute__((section(".noinit")))
#else
#define LSX_NOINIT
#endif


/* A2-1841: the host differential suite counts lstat calls by compiling
 * with -DLSX_LSTAT=lsx_test_lstat, proving a plain listing stats nothing
 * per entry. */
#ifndef LSX_LSTAT
#define LSX_LSTAT lstat
#else
#define LSX_LSTAT_OVERRIDE 1
extern int LSX_LSTAT(const char *path, struct stat *st);
#endif

/* A2-2085: an operand's type comes from GET_FILE_INFO alone
 * (maux_lstat_type): the full lstat's OPEN+GET_EOF of a directory makes
 * the Minix VFS synthesize the whole listing (~1.12 M cycles for /bin),
 * and a directory operand never prints its size.  Host builds use the
 * ordinary (or test-counting) lstat. */
#ifndef LSX_TYPESTAT
#if defined(__mos__) && !defined(LSX_LSTAT_OVERRIDE)
#include <maux.h>
#define LSX_TYPESTAT maux_lstat_type
#define LSX_TYPESTAT_PARTIAL 1
#else
#define LSX_TYPESTAT LSX_LSTAT
#endif
#endif
#ifndef LSX_TYPESTAT_PARTIAL
#define LSX_TYPESTAT_PARTIAL 0
#endif

/* A2-2085: pass 1's directory flag per operand (a maux argv holds at most
 * 63; on a host any operand past 64 is type-statted again in pass 2). */
#define LSX_OPDIR_MAX 64
static unsigned char lx_opdir[LSX_OPDIR_MAX];

/* A2-1775: batched stdout.  print_entry issued a tinyfmt write per
 * fragment and per digit (~15-30 guest writes per long entry); fd-1
 * output now accumulates in a 512-byte buffer flushed when full, before
 * any fd-2 diagnostic, at the end of each directory, and at every
 * main() exit.  A2-1841 removed the per-entry flush so a listing leaves
 * in directory-sized write() chunks. */
static const char lx_dec2[201] =
    "00010203040506070809"
    "10111213141516171819"
    "20212223242526272829"
    "30313233343536373839"
    "40414243444546474849"
    "50515253545556575859"
    "60616263646566676869"
    "70717273747576777879"
    "80818283848586878889"
    "90919293949596979899";
LSX_NOINIT static char lx_buf[512];
static unsigned lx_len;

static void lx_flush(void)
{
    if (lx_len) {
        if (write(1, lx_buf, lx_len) < 0) {}
        lx_len = 0;
    }
}

static void lx_ch(char c)
{
    if (lx_len == sizeof lx_buf)
        lx_flush();
    lx_buf[lx_len++] = c;
}

static void lx_str(const char *s)
{
    while (*s)
        lx_ch(*s++);
}

/* A2-4194: one decimal conversion, shared by lx_u() and the fixed-width
 * long-format helpers so print_right()/print_owner() never divide twice. */
LSX_LC static unsigned lx_udec(unsigned long v, char *d)
{
    unsigned nd = 0;
    if (v == 0) {
        d[nd++] = '0';
    } else {
        while (v >= 100UL) {
            unsigned long q = v / 100UL;
            unsigned r = (unsigned)(v - q * 100UL);
            d[nd++] = lx_dec2[r * 2 + 1];
            d[nd++] = lx_dec2[r * 2];
            v = q;
        }
        if (v >= 10UL) {
            unsigned r = (unsigned)v;
            d[nd++] = lx_dec2[r * 2 + 1];
            d[nd++] = lx_dec2[r * 2];
        } else {
            d[nd++] = (char)('0' + (int)v);
        }
    }
    return nd;
}

static void lx_u(unsigned long v)
{
    char d[20];
    unsigned nd = lx_udec(v, d);
    while (nd > 0)
        lx_ch(d[--nd]);
}

#define LSX_PATH_LEN 192

/* A2-1857: names[] and cells[] are one store shared by the whole
 * recursion chain.  list_dir() gets a `base` slice: it writes
 * names[base..base+count-1] and hands a nested call base+count, so a
 * child can never overwrite a name an outer level still has to read.
 * (A2-1841's cells[].name pointers into the single global let a nested
 * listing clobber the outer level's pending siblings.)  A flat listing
 * still gets all LSX_MAX_ENTRIES slots; the budget is shared only while
 * directories are actually being recursed (depth < LSX_MAX_DEPTH). */
LSX_NOINIT static char names[LSX_MAX_ENTRIES][LSX_NAME_CAP];
LSX_NOINIT static char path_pool[LSX_MAX_DEPTH + 1][LSX_PATH_LEN];
LSX_NOINIT static char link_buf[128];
static struct lsx_opts opts;
static struct maux_tz lsx_tz;   /* A2-1637: $TZ -> /etc/timezone -> UTC */
static int lsx_tz_loaded;       /* A2-2085: loaded on the first dated -l line */
static int color_on;   /* A2-1470: resolved --color gate */
static int lx_multi;   /* A2-1841: resolved layout mode */
static int lx_width;   /* A2-1841: resolved $COLUMNS width */
static long lx_now;    /* A2-4194: SYS_CLOCK/time() read once per run */
static int lx_now_loaded;
static int rc;
static int operand_count;

/* A2-1841: render cells for the multi-column layout.  names[] stays the
 * primary store (lsx_add_name's cap is host-tested); the cells carry the
 * sortable name pointer plus the kind/ino/width the layout needs. */
LSX_NOINIT static struct lx_cell cells[LSX_MAX_ENTRIES];

/* A2-894: /etc/passwd and /etc/group are read once per run and parsed once into
 * these tables; print_owner then never touches the filesystem again. The old
 * path called getpwuid/getgrgid per entry, which re-walked both files 168
 * times for `lsx -l /bin`. */
#define LSX_IDBUF 1024
/* One parse scratch buffer: lsx_idtab_load() copies both name and id into
 * the table, so the passwd/group raw text is dead before the next slurp.
 * Sharing it keeps 1 KiB of .noinit out of the flat image (lsx heap). */
LSX_NOINIT static char id_buf[LSX_IDBUF];
LSX_NOINIT static struct lsx_idtab pw_tab, gr_tab;
static int pw_tried, gr_tried;

static int slurp(const char *path, char *buf, int cap)
{
    int fd, n, off = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    while (off < cap - 1) {
        n = (int)read(fd, buf + off, (unsigned)(cap - 1 - off));
        if (n <= 0)
            break;
        off += n;
    }
    close(fd);
    buf[off] = '\0';
    return off;
}

/* A2-2085: the one "lsx: <what> '<path>'" diagnostic (flushes stdout first,
 * sets rc 1); seven call sites used to spell it out inline. */
__attribute__((noinline)) static void lx_diag(const char *what, const char *path)
{
    lx_flush();
    tf_puts(2, what);
    tf_puts(2, path);
    tf_puts(2, "'\n");
    rc = 1;
}

/* A2-1841: decimal digit count for the -i cell width. */
static __attribute__((always_inline)) inline unsigned lx_digits(unsigned long v)
{
    unsigned n = 1;
    while (v >= 10UL) {
        v /= 10UL;
        n++;
    }
    return n;
}

__attribute__((noinline)) static unsigned print_owner(unsigned long id, int is_group)
{
    if (!opts.numeric) {
        struct lsx_idtab *t = is_group ? &gr_tab : &pw_tab;
        int *tried = is_group ? &gr_tried : &pw_tried;
        if (!*tried) {
            /* first -l lookup for this file: read and parse it once */
            int len;
            *tried = 1;
            lsx_idtab_init(t);
            len = slurp(is_group ? "/etc/group" : "/etc/passwd", id_buf, LSX_IDBUF);
            lsx_idtab_load(t, id_buf, len);   /* len<0 -> loaded, empty table */
        }
        {
            const char *nm = lsx_idtab_get(t, id);
            if (nm) {
                lx_str(nm);
                return (unsigned)strlen(nm);
            }
        }
    }
    {
        char d[20];
        unsigned nd = lx_udec(id, d), n = nd;
        while (nd > 0)
            lx_ch(d[--nd]);
        return n;
    }
}

/* A2-4194: read the current UTC epoch once per run.  On the target use
 * SYS_CLOCK 7 + the already-linked maux_prodos_time() so adding the clock
 * pulls no extra low-RAM libc code; host builds use libc time(). */
LSX_LC static long lx_now_secs(void)
{
#ifdef __mos__
    unsigned char c[4];
    void *parm[1];
    extern unsigned long maux_prodos_time(unsigned date, unsigned time);
    parm[0] = c;
    if (maux_syscall(7, parm) != 0)
        return 0;
    {
        long now = (long)maux_prodos_time((unsigned)c[0] | ((unsigned)c[1] << 8),
                                          (unsigned)c[2] | ((unsigned)c[3] << 8));
        /* A2-4208: SYS_CLOCK's ProDOS date/time is minute-resolution.  A
         * file written later in the current minute carries seconds > :00,
         * so round now up to the end of that minute or it looks future. */
        return now > 0 ? now + 59 : 0;
    }
#else
    return (long)time((time_t *)0);
#endif
}

/* A2-4194: right-align a number to a fixed minimum width. */
LSX_LC static void print_right(unsigned long v, unsigned minw)
{
    char d[20];
    unsigned nd = lx_udec(v, d);
    unsigned n = nd;
    while (n < minw) {
        lx_ch(' ');
        n++;
    }
    while (nd > 0)
        lx_ch(d[--nd]);
}

/* A2-4194: print owner/group then pad left-aligned to min width 4. */
LSX_LC static void print_owner_pad(unsigned long id, int is_group)
{
    unsigned n = print_owner(id, is_group);
    while (n < 4) {
        lx_ch(' ');
        n++;
    }
}

/* Color/recurse class from a stat mode (the A2-704 rules). */
static int lx_kind_from_mode(unsigned mode)
{
    unsigned t = mode & 0170000u;
    if (t == 0040000u)
        return 1;
    if (t == 0120000u)
        return 2;
    return (mode & 0111u) ? 3 : 0;
}

/* A2-1841: class from a directory entry without statting it.  d_type is
 * always DIR/REG through the SDK (ProDOS and Minix); the ProDOS exec
 * convention ($06 BIN / $FF SYS) is the same ptype mapping stat.c uses
 * for S_IXUSR, and only exists in the target's struct dirent.  DT_UNKNOWN
 * (host filesystems) stays unknown and falls back to one stat when color
 * or -R actually needs the answer. */
static int lx_kind_from_dirent(const struct dirent *de)
{
    if (de->d_type == DT_DIR)
        return 1;
    if (de->d_type == DT_REG) {
#ifdef __mos__
        if (de->d_ptype == 0x06 || de->d_ptype == 0xFF)
            return 3;
#endif
        return 0;
    }
#ifdef DT_LNK
    if (de->d_type == DT_LNK)
        return 2;
#endif
    return LX_KIND_UNKNOWN;
}

static void lx_cell_init(struct lx_cell *cell, const char *name, int kind,
                         unsigned long ino)
{
    cell->name = name;
    cell->ino = ino;
    cell->kind = (unsigned char)kind;
    cell->w = 0;
}

/* Display width of a cell: the name plus the "-i" inode prefix and its
 * separator.  ANSI escapes are never part of the width. */
static void lx_cell_width(struct lx_cell *cell)
{
    unsigned w = (unsigned)strlen(cell->name);
    if (opts.inode) {
        w += 1;                             /* inode/name separator */
        w += (cell->ino == 0) ? 1u : lx_digits(cell->ino);
    }
    cell->w = (unsigned char)(w > 255u ? 255u : w);
}

/* Color-wrapped display text (A2-1470 rules; A2-1841 factored out). */
static void print_name(const char *display, int kind)
{
    const char *esc = lsx_color_escape(kind, color_on);
    if (*esc)
        lx_str(esc);
    lx_str(display);
    if (*esc)
        lx_str(LSX_COLOR_RESET);
}

static void lx_render_cell(const struct lx_cell *cell)
{
    if (opts.inode) {
        if (cell->ino == 0)
            lx_ch('?');
        else
            lx_u(cell->ino);
        lx_ch(' ');
    }
    print_name(cell->name, cell->kind == LX_KIND_UNKNOWN ? 0 : cell->kind);
}

/* Column-major render of `n` cells: the first row-height entries fill
 * column 0, the next column continues below it, and only the last column
 * may be short. */
static void print_multi(const struct lx_cell *list, int n)
{
    unsigned char colw[LSX_MAX_COLS];
    int cols, rows, r, c;
    if (n <= 0)
        return;
    cols = lsx_cols(list, n, lx_width, colw, LSX_MAX_COLS);
    rows = (n + cols - 1) / cols;
    for (r = 0; r < rows; r++) {
        for (c = 0; c < cols; c++) {
            int idx = c * rows + r;
            if (idx >= n)
                continue;
            lx_render_cell(&list[idx]);
            if (c + 1 < cols && idx + rows < n) {
                unsigned pad = (unsigned)colw[c] - (unsigned)list[idx].w;
                while (pad-- > 0)
                    lx_ch(' ');
                lx_ch(' ');
                lx_ch(' ');
            }
        }
        lx_ch('\n');
    }
}

LSX_LC static void print_entry(const char *display, const struct stat *st,
                        const char *fullpath)
{
    if (opts.inode) {
        if (st->st_ino == 0)
            lx_ch('?');
        else
            lx_u((unsigned long)st->st_ino);
        lx_ch(' ');
    }
    if (opts.long_fmt) {
        char perm[11];
        char date[13];
        lsx_perm_string((unsigned)st->st_mode, perm);
        lx_str(perm);
        lx_ch(' ');
        print_right((unsigned long)st->st_nlink, 2);
        lx_ch(' ');
        print_owner_pad((unsigned long)st->st_uid, 0);
        lx_ch(' ');
        print_owner_pad((unsigned long)st->st_gid, 1);
        lx_ch(' ');
        print_right((unsigned long)st->st_size, 6);
        lx_ch(' ');
        /* A2-1775: cache the formatted minute — listing entries cluster
         * within the same minute, and the civil-date conversion is the
         * per-entry hot spot once output is batched. */
        {
            static unsigned long last_min = (unsigned long)-1;
            static char last_date[12];
            unsigned long minute = (unsigned long)st->st_mtime / 60UL;
            if (minute != last_min) {
                long off = 0;
                /* A2-2085: the zone is read on the first line that has a
                 * date to shift -- a listing of undated entries (the
                 * synthetic root, stat with no GFI date) never opens
                 * /etc/timezone.  t == 0 renders dashes whatever the
                 * offset, so skipping the lookup there changes nothing. */
                if (st->st_mtime != 0) {
                    if (!lsx_tz_loaded) {
                        maux_tz_load(&lsx_tz, 0, 0);
                        lsx_tz_loaded = 1;
                    }
                    if (!lx_now_loaded) {
                        lx_now = lx_now_secs();
                        lx_now_loaded = 1;
                    }
                    off = maux_tz_offset(&lsx_tz, (long)st->st_mtime);
                }
                lsx_format_date_off((long)st->st_mtime, off, lx_now, date);
                memcpy(last_date, date, 12);
                last_min = minute;
            } else {
                memcpy(date, last_date, 12);
                date[12] = '\0';
            }
        }
        lx_str(date);
        lx_ch(' ');
    }
    print_name(display, lx_kind_from_mode((unsigned)st->st_mode));
    if (opts.long_fmt && (st->st_mode & 0170000u) == 0120000u) {
        /* Raw mode check, not S_ISLNK: the SDK macro is 0 (no links on
         * ProDOS) while a Minix stat may still carry S_IFLNK bits. */
        int n = (int)readlink(fullpath, link_buf, sizeof link_buf - 1);
        if (n >= 0) {
            if (n >= (int)sizeof link_buf)
                n = (int)sizeof link_buf - 1;
            link_buf[n] = '\0';
            lx_str(" -> ");
            lx_str(link_buf);
        }
        /* ENOSYS (SDK stub until Phase 3b): omit the arrow cleanly. */
    }
    lx_ch('\n');
    /* A2-1841: no per-entry flush -- the 512-byte buffer batches the
     * whole directory (and anything short of a full buffer) into one
     * write. */
}

static int join_path(char *dst, const char *dir, const char *name)
{
    unsigned n = 0;
    while (dir[n] && n < LSX_PATH_LEN - 2) {
        dst[n] = dir[n];
        n++;
    }
    if (n == 0 || dst[n - 1] != '/')
        dst[n++] = '/';
    while (*name && n < LSX_PATH_LEN - 1)
        dst[n++] = *name++;
    dst[n] = '\0';
    return *name != '\0';
}

LSX_LC static void list_dir(const char *path, int depth, int base);

LSX_LC static void list_dir(const char *path, int depth, int base)
{
    DIR *d;
    struct dirent *de;
    int next = base, count, shown, truncated = 0, i;
    int saw_dot = 0, saw_dotdot = 0;
    struct lx_cell *cl = cells + base;

    d = opendir(path);
    if (!d) {
        lx_diag("lsx: cannot open '", path);
        return;
    }
    if (opts.recursive && depth > 0) {
        lx_str(path);
        lx_str(":\n");
    } else if (operand_count > 1 && depth == 0) {
        lx_str(path);
        lx_str(":\n");
    }
    while ((de = readdir(d)) != (struct dirent *)0) {
        const char *name = de->d_name;
        int is_dot = name[0] == '.' &&
                     (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'));
        if (is_dot) {
            if (name[1] == '\0')
                saw_dot = 1;
            else
                saw_dotdot = 1;
        }
        if (is_dot && !opts.all)
            continue;
        if (name[0] == '.' && !is_dot && !opts.all)
            continue;
        /* A2-1857: `next` is the absolute slot, so lsx_add_name's own
         * LSX_MAX_ENTRIES check bounds the whole recursion chain. */
        if (!lsx_add_name(names, &next, name)) {
            truncated = 1;
            continue;
        }
        /* A2-1841: the kind comes with the dirent, so a plain listing
         * never stats an entry just to color it or to recurse into it. */
        lx_cell_init(&cells[next - 1], names[next - 1],
                     lx_kind_from_dirent(de), 0);
    }
    closedir(d);
    /* A2-2800: the direct kernel's ProDOS directory listing (pdos.c
     * make_dirblk) has only real entries, so a guest readdir yields no . or
     * ..; POSIX ls -a must still list both.  Host glibc readdir supplies
     * them and the flags above keep this from duplicating them. */
    if (opts.all) {
        if (!saw_dot) {
            if (lsx_add_name(names, &next, "."))
                lx_cell_init(&cells[next - 1], names[next - 1], 4, 0);
            else
                truncated = 1;
        }
        if (!saw_dotdot) {
            if (lsx_add_name(names, &next, ".."))
                lx_cell_init(&cells[next - 1], names[next - 1], 4, 0);
            else
                truncated = 1;
        }
    }
    if (truncated) {
        lx_flush();
        tf_puts(2, "lsx: '");
        tf_puts(2, path);
        tf_puts(2, "': listing truncated at ");
        tf_u32(2, LSX_MAX_ENTRIES);
        tf_puts(2, " entries\n");
        rc = 1;
    }
    count = next - base;
    lsx_sort_cells(cl, count);
    shown = count;

    if (lx_multi) {
        /* The first row cannot print before every width is known.  -i
         * keeps the exact lstat metadata (and its diagnostics); a kind
         * the dirent could not supply costs one fallback stat only when
         * color actually needs it. */
        char *child = path_pool[depth + 1];
        int n = 0;
        for (i = 0; i < count; i++) {
            if (opts.inode) {
                struct stat st;
                if (join_path(child, path, cl[i].name)) {
                    lx_diag("lsx: path too long at '", cl[i].name);
                    continue;
                }
                if (LSX_LSTAT(child, &st) != 0) {
                    lx_diag("lsx: cannot stat '", child);
                    continue;
                }
                cl[i].ino = (unsigned long)st.st_ino;
                cl[i].kind =
                    (unsigned char)lx_kind_from_mode((unsigned)st.st_mode);
            } else if (cl[i].kind == LX_KIND_UNKNOWN && color_on) {
                struct stat st;
                if (!join_path(child, path, cl[i].name) &&
                    LSX_LSTAT(child, &st) == 0)
                    cl[i].kind =
                        (unsigned char)lx_kind_from_mode((unsigned)st.st_mode);
            }
            lx_cell_width(&cl[i]);
            if (n != i)
                cl[n] = cl[i];              /* drop skipped entries */
            n++;
        }
        shown = n;
        print_multi(cl, shown);
    } else {
        char *child = path_pool[depth + 1];
        for (i = 0; i < count; i++) {
            const char *name = cl[i].name;
            struct stat st;
            if (join_path(child, path, name)) {
                lx_diag("lsx: path too long at '", name);
                continue;
            }
            if (opts.long_fmt || opts.inode) {
                if (LSX_LSTAT(child, &st) != 0) {
                    lx_diag("lsx: cannot stat '", child);
                    continue;
                }
                print_entry(name, &st, child);
            } else {
                int kind = cl[i].kind;
                if (kind == LX_KIND_UNKNOWN) {
                    if (color_on && LSX_LSTAT(child, &st) == 0)
                        kind = lx_kind_from_mode((unsigned)st.st_mode);
                    else
                        kind = 0;
                }
                print_name(name, kind);
                lx_ch('\n');
            }
        }
    }
    if (opts.recursive && lsx_depth_ok(depth + 1)) {
        char *child = path_pool[depth + 1];
        /* A2-1857: `next` (the absolute slot after this level's names)
         * is the child's base, so a nested call cannot touch a name this
         * level still reads after it returns. */
        for (i = 0; i < shown; i++) {
            const char *name = cl[i].name;
            int isdir;
            if (name[0] == '.' &&
                (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
                continue;
            isdir = cl[i].kind == 1;
            if (cl[i].kind == LX_KIND_UNKNOWN) {
                struct stat st;
                if (join_path(child, path, name))
                    continue;
                if (LSX_LSTAT(child, &st) != 0)
                    continue;
                isdir = (st.st_mode & 0170000u) == 0040000u;
            }
            if (!isdir)
                continue;
            if (join_path(child, path, name))
                continue;
            lx_ch('\n');
            lx_flush();
            list_dir(child, depth + 1, next);
        }
    }
    lx_flush();
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_RESERVED_H)) {
        tf_puts(2, "usage: " LSX_PROG " [-lani-dR1C] [--color[=auto|always|never]] [path...]\n");
        return 0;
    }
    int first, i, nops;
    int have_dirs = 0;

    if (lsx_parse(argc, argv, &opts, &first) != 0) {
        tf_puts(2, "usage: " LSX_PROG " [-lani-dR1C] [--color[=auto|always|never]] [path...]\n");
        return 2;
    }
    /* A2-1637 local -l timestamps: A2-2085 loads the zone lazily in
     * print_entry, so plain listings never open /etc/timezone. */
    color_on = color_gate_on(opts.color_mode, isatty(1), getenv("TERM"),
                             getenv("NO_COLOR") != (char *)0);
    /* A2-1841: a terminal defaults to multi-column unless -l/-1 says
     * otherwise; -C forces the columns even on a pipe.  $COLUMNS (80
     * default) sets the layout width in every multi-column case. */
    lx_width = lsx_parse_width(getenv("COLUMNS"), 80);
    lx_multi = !opts.long_fmt &&
               (opts.multi_col || (isatty(1) && !opts.one_per_line));
    rc = 0;
    nops = argc - first;
    operand_count = nops > 0 ? nops : 1;

    if (nops == 0) {
        list_dir(".", 0, 0);
        lx_flush();
        return rc;
    }
    /* Pass 1: operands that are not descended (files, -d dirs, errors).
     * A2-2085: one type stat per operand (GET_FILE_INFO only on the
     * target); pass 2 reads the directory bit cached here instead of
     * statting every operand a second time.  Only a long-format line
     * needs st_size, so only that re-stats in full. */
    {
        int ncell = 0;
        for (i = first; i < argc; i++) {
            struct stat st;
            int k = i - first;
            if (LSX_TYPESTAT(argv[i], &st) != 0) {
                lx_diag("lsx: cannot access '", argv[i]);
                continue;
            }
            if ((st.st_mode & 0170000u) == 0040000u && !opts.dir_only) {
                have_dirs = 1;
                if (k < LSX_OPDIR_MAX)
                    lx_opdir[k] = 1;
                continue;
            }
            if (lx_multi) {
                lx_cell_init(&cells[ncell], argv[i],
                             lx_kind_from_mode((unsigned)st.st_mode),
                             (unsigned long)st.st_ino);
                lx_cell_width(&cells[ncell]);
                ncell++;
            } else {
#if LSX_TYPESTAT_PARTIAL
                if (opts.long_fmt && LSX_LSTAT(argv[i], &st) != 0) {
                    lx_diag("lsx: cannot access '", argv[i]);
                    continue;
                }
#endif
                print_entry(argv[i], &st, argv[i]);
            }
        }
        if (ncell)
            print_multi(cells, ncell);
    }
    /* Pass 2: descend directory operands in order. */
    if (have_dirs) {
        for (i = first; i < argc; i++) {
            int k = i - first;
            if (k < LSX_OPDIR_MAX) {
                if (!lx_opdir[k])
                    continue;
            } else {
                struct stat st;
                if (LSX_TYPESTAT(argv[i], &st) != 0)
                    continue;
                if ((st.st_mode & 0170000u) != 0040000u || opts.dir_only)
                    continue;
            }
            if (operand_count > 1)
                lx_ch('\n');
            list_dir(argv[i], 0, 0);
        }
    }
    lx_flush();
    return rc;
}
