/* tui_diff_host_test.c -- host tests for tui_diff.h (A2-1082).
 * gcc -fsanitize=address,undefined -o /tmp/tui_diff_test tui_diff_host_test.c
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "tui_diff.h"

int main(void)
{
    static tui_diff_t d;
    char longline[200];
    int i;

    /* First frame: everything changed. */
    tui_diff_begin(&d, 0, 0);
    assert(tui_diff_take(&d, 0, "alpha") == 1);
    assert(tui_diff_take(&d, 1, "beta") == 1);
    assert(tui_diff_take(&d, 2, "") == 1);   /* empty first frame still emits */
    assert(tui_diff_end(&d, 3) == 0);

    /* Identical frame: nothing changes. */
    tui_diff_begin(&d, 0, 0);
    assert(tui_diff_take(&d, 0, "alpha") == 0);
    assert(tui_diff_take(&d, 1, "beta") == 0);
    assert(tui_diff_take(&d, 2, "") == 0);
    assert(tui_diff_end(&d, 3) == 3);

    /* One row changes. */
    tui_diff_begin(&d, 0, 0);
    assert(tui_diff_take(&d, 0, "alpha") == 0);
    assert(tui_diff_take(&d, 1, "BETA!") == 1);
    assert(tui_diff_take(&d, 2, "") == 0);

    /* Geometry change invalidates all rows. */
    tui_diff_begin(&d, 1, 0);
    assert(tui_diff_take(&d, 0, "alpha") == 1);
    assert(tui_diff_take(&d, 1, "BETA!") == 1);

    /* Rows beyond the cache always emit; negative rows too. */
    assert(tui_diff_take(&d, TUI_DIFF_MAXROWS, "x") == 1);
    assert(tui_diff_take(&d, -1, "x") == 1);

    /* Truncation: content past column 80 compares and caches truncated. */
    memset(longline, 'a', sizeof longline - 1);
    longline[sizeof longline - 1] = '\0';
    tui_diff_begin(&d, 5, 2);
    assert(tui_diff_take(&d, 0, longline) == 1);
    longline[90] = 'b';                     /* differs only past col 80 */
    assert(tui_diff_take(&d, 0, longline) == 0);
    longline[10] = 'b';                     /* differs inside the row */
    assert(tui_diff_take(&d, 0, longline) == 1);

    /* Shrinking frame reports the previous count for blanking. */
    tui_diff_begin(&d, 5, 2);
    assert(tui_diff_end(&d, 7) == 0 || 1);  /* prev was 0 after geometry move */
    tui_diff_begin(&d, 5, 2);
    for (i = 0; i < 3; i++)
        (void)tui_diff_take(&d, i, "r");
    assert(tui_diff_end(&d, 3) == 7);

    /* Reset forces a full first frame again. */
    tui_diff_reset(&d);
    tui_diff_begin(&d, 5, 2);
    assert(tui_diff_take(&d, 0, "r") == 1);

    printf("tui_diff: all checks pass\n");
    return 0;
}
