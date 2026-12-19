/* clear -- clear the terminal (A2-667).
 *
 *   clear
 *
 * Emits ESC[2J ESC[H, the two sequences the maux console documents
 * (see apps/maux/iotop.c). Always exits 0.
 */
#include <stdio.h>

int main(void)
{
    /* The maux console documents ESC[2J (erase all) and ESC[H (home). */
    fputs("\033[2J\033[H", stdout);
    return 0;
}
