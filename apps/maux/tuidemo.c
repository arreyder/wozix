/* tuidemo -- draw a box with libtui (A2-655).
 *
 *   tuidemo        draw, refresh, wait for one key, clean up
 *   tuidemo -n     draw and refresh only (no waiting: for scripted runs)
 *
 * Prints "TUIDEMO OK" once the screen has been flushed, so a serial capture
 * can assert the demo reached the end.
 */

#include "cli_help.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tui.h"

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs("usage: tuidemo [-n]\n", stderr);
        return 0;
    }
    int wait = 1;

    if (argc > 1 && strcmp(argv[1], "-n") == 0)
        wait = 0;

    (void)tui_initscr();
    tui_clear();
    tui_box(1, 2, 6, 40, 0);
    tui_move(2, 4);
    tui_addstr("libtui demo");
    tui_move(3, 4);
    tui_printw("screen %dx%d, pid %d", tui_cols(), tui_rows(), (int)getpid());
    tui_move(4, 4);
    tui_attron(A_REVERSE);
    tui_addstr(" reverse ");
    tui_attroff(A_REVERSE);
    tui_refresh();
    printf("TUIDEMO OK\n");
    if (wait)
        (void)tui_getch();
    tui_endwin();
    return 0;
}
