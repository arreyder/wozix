/* tui.h -- a small curses-like layer for maux programs (A2-655).
 *
 * libtui is a separate object in the maux SDK: a program that never calls it
 * pays 0 bytes, because the object carries -ffunction-sections and the link
 * runs --gc-sections (the same mechanism as net_udp/net_ping/net_resolve).
 *
 * Output is buffered and written once by tui_refresh(), so a redraw costs one
 * write instead of one per cell. The documented maux console escapes are
 * ESC[2J, ESC[H and ESC[r;cH; tui_clrtoeol() and the attribute calls emit the
 * usual sequences too, but a backend may ignore them.
 *
 * The names are tui_*-prefixed to keep the SDK namespace clear. Compile with
 * -DTUI_CURSES_NAMES to also get initscr/endwin/move/addstr/printw/clear/
 * clrtoeol/attron/attroff/box/getch/refresh as macros.
 */
#ifndef TUI_H
#define TUI_H

#include "tui_core.h"

/* Attributes (see tui_core.h). */
#define A_NORMAL  TUI_ATTR_NORMAL
#define A_REVERSE TUI_ATTR_REVERSE
#define A_BOLD    TUI_ATTR_BOLD

/* Start/stop. tui_initscr() asks the kernel for the window geometry and
 * returns 0, or -1 when stdin is not a tty (geometry then stays 24x80). */
int  tui_initscr(void);
void tui_endwin(void);

/* Cursor and text (all buffered until tui_refresh()). */
void tui_move(int row, int col);
void tui_addch(int ch);
void tui_addstr(const char *s);
int  tui_printw(const char *fmt, ...);   /* %d %u %x %s %c %% -- no stdio varargs */
void tui_clear(void);
void tui_clrtoeol(void);
void tui_attron(int attr);
/* attroff ignores its argument: one reset sequence turns every attribute
 * off, which is a superset of removing just the named one. */
void tui_attroff(int attr);

/* Box drawing. mouse_text selects the glyph set registered by
 * tui_set_glyphs(); without one it falls back to ASCII. */
void tui_box(int row, int col, int h, int w, int mouse_text);
void tui_set_glyphs(const struct tui_glyphs *g);

/* Flush the buffer with one write. */
void tui_refresh(void);

/* Keyboard. tui_getch() blocks for one byte on stdin. tui_getch_nb() returns
 * -1 when nothing is ready; note the maux console tty cannot be polled
 * (maux_poll fails EINVAL on it), so non-blocking input needs a pollable
 * descriptor (e.g. /dev/ttya0) rather than the console. */
int  tui_getch(void);
int  tui_getch_nb(void);

int  tui_rows(void);
int  tui_cols(void);

#ifdef TUI_CURSES_NAMES
#define initscr   tui_initscr
#define endwin    tui_endwin
#define move      tui_move
#define addch     tui_addch
#define addstr    tui_addstr
#define printw    tui_printw
#define clear     tui_clear
#define clrtoeol  tui_clrtoeol
#define attron    tui_attron
#define attroff   tui_attroff
#define box       tui_box
#define refresh   tui_refresh
#define getch     tui_getch
#endif

#endif /* TUI_H */
