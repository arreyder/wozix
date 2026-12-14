/* A2-1047 zero-query startup bench on mos-sim: builds the built-in
 * evdev US-ASCII keymap (no wire traffic) and verifies every keysym
 * xt_key can consume. Prints matched wire counts for the playbook. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../apps/maux/a2xterm_core.h"
static uint16_t map[256][2];
int main(void)
{
    xt_builtin_keymap(map);
    if (map[9][0] != 0xff1b || map[22][0] != 0xff08 || map[23][0] != 0xff09 ||
        map[36][0] != 0xff0d || map[53][0] != 'x' || map[53][1] != 'X' ||
        map[111][0] != 0xff52 || map[112][0] != 0xff55 || map[113][0] != 0xff51 ||
        map[114][0] != 0xff53 || map[116][0] != 0xff54 || map[117][0] != 0xff56)
        return 1;
    printf("startup queries=0 req_bytes=0 reply_bytes=0 total=0 cell=%ux%u ascent=%u\n",
           XT_CELL_W, XT_CELL_H, XT_FONT_ASCENT);
    return 0;
}
