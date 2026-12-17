/* fortune -- print a cookie (A2-670).
 *
 *   fortune             one from /etc/fortunes, or the built-in table
 *   fortune -l          print the built-in table
 *
 * The choice is seeded from maux_random_seed(): the CoGS RANDOM ($31)
 * hardware TRNG when the capability map proves a card (A2-1397), the
 * SYS_TICK/pid software mixer otherwise. Cookies are separated by a line
 * that is exactly "%".
 */

#include "cli_help.h"
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include "tinyfmt.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fortune_core.h"

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: fortune [-l]\n");
        return 0;
    }
    static char text[4096], out[FORTUNE_MAX];
    int i, n = 0, count, pick, fd, list = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-l") == 0)
            list = 1;
        else {
            tf_puts(2, "usage: fortune [-l]\n");
            return 2;
        }
    }
    if (list) {
        for (i = 0; i < FORTUNE_BUILTIN_N; i++)
            tf_puts(1, fortune_builtin[i]);
            tf_nl(1);
            tf_nl(1);
        return 0;
    }
    fd = open("/etc/fortunes", O_RDONLY);
    if (fd >= 0) {
        n = read(fd, text, sizeof text - 1);
        close(fd);
        if (n < 0)
            n = 0;
        text[n] = '\0';
    }
    count = fortune_count(text, n);
    if (count <= 0) {
        count = FORTUNE_BUILTIN_N;
        pick = fortune_pick(maux_random_seed(), count);
        tf_puts(1, fortune_builtin[pick]);
        tf_nl(1);
        return 0;
    }
    pick = fortune_pick(maux_random_seed(), count);
    if (fortune_get(text, n, pick, out, sizeof out) < 0) {
        tf_puts(2, "fortune: cannot read a cookie from /etc/fortunes\n");
        return 1;
    }
    tf_puts(1, out);
    tf_nl(1);
    return 0;
}
