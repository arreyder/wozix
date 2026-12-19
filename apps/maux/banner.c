/* banner -- print a large ASCII banner (A2-670).
 *
 *   banner [-w cols] <text...>
 *
 * The 5x7 font covers A-Z, 0-9 and a little punctuation (banner_core.h); -w
 * refuses text that would not fit the given width (default 80).
 */

#include "cli_help.h"
#include <stdlib.h>
#include <string.h>

#include "banner_core.h"
#include "tinyfmt.h"

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: banner [-w cols] <text>\n");
        return 0;
    }
    static char line[256];
    int i, cols = 80, r, n = 0;
    char text[BN_MAX_GLYPHS + 1];

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-w") == 0 && i + 1 < argc) {
            cols = atoi(argv[++i]);
            if (cols < 8 || cols > 255) {
                tf_puts(2, "banner: -w must be 8..255\n");
                return 2;
            }
        } else if (argv[i][0] == '-' && argv[i][1]) {
            tf_puts(2, "usage: banner [-w cols] <text>\n");
            return 2;
        } else {
            int j = 0;
            if (n > 0 && n < BN_MAX_GLYPHS)
                text[n++] = ' ';
            for (; argv[i][j] && n < BN_MAX_GLYPHS; j++)
                text[n++] = argv[i][j];
        }
    }
    if (n == 0) {
        tf_puts(2, "usage: banner [-w cols] <text>\n");
        return 2;
    }
    text[n] = '\0';
    if (bn_width(text, cols) < 0) {
        tf_puts(2, "banner: \"");
        tf_puts(2, text);
        tf_puts(2, "\" needs ");
        tf_u32(2, (unsigned)(bn_count(text) * (BN_GLYPH_W + BN_SPACING) - BN_SPACING));
        tf_puts(2, " columns (limit ");
        tf_u32(2, (unsigned)cols);
        tf_puts(2, ")\n");
        return 1;
    }
    for (r = 0; r < BN_GLYPH_H; r++) {
        if (bn_line(text, r, line, sizeof line) < 0)
            return 1;
        tf_puts(1, line);
        tf_nl(1);
    }
    return 0;
}
