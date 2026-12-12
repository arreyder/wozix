/* settime -- set the system clock (A2-902).
 *
 *   settime <unix-seconds>
 *   settime YYYY-MM-DD[ HH:MM:SS]      UTC; a T may stand for the space
 *
 * Root only. The clock is the one the ProDOS-free kernel's file layer keeps
 * (pdos): from then new and changed files carry its time, and date, stat and
 * ls -l show it. It holds until the next boot; timesync -s sets it from the
 * network. Exit 0, 1 if it could not be set, 2 usage.
 */
#include <errno.h>
#include <maux.h>
#include <string.h>

#include <tinyfmt.h>

#include "lanfmt.h"

int main(int argc, char **argv)
{
    char text[40];
    unsigned long secs;
    int i, n = 0;

    for (i = 1; i < argc && n + 2 < (int)sizeof text; ++i) {
        size_t l = strlen(argv[i]);

        if (i > 1)
            text[n++] = ' ';
        if (n + (int)l >= (int)sizeof text)
            break;
        memcpy(text + n, argv[i], l);
        n += (int)l;
    }
    text[n] = 0;
    if (argc < 2 || i < argc || lan_parse_unix(text, &secs) != 0) {
        tf_puts(2, "usage: settime <unix-seconds> | YYYY-MM-DD [HH:MM:SS]\n");
        return 2;
    }
    if (maux_settime(secs) != 0) {
        tf_puts(2, errno == EACCES || errno == EPERM ? "settime: only root sets the clock\n"
                                                      : "settime: no clock to set\n");
        return 1;
    }
    return 0;
}
