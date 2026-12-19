/* lattest -- how long a keystroke waits behind CPU-bound processes (A2-902).
 *
 *   lattest [N]     start N (default 6) processes that never block, print
 *                   READY, wait for a line, print GOT, stop them
 *
 * The harness types the line when READY shows and counts the cycles until GOT
 * does. A console wake that runs behind every runnable process costs a
 * quantum (about 66 ms) per CPU hog; one that runs first costs a tick or two.
 */
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <maux.h>
#include <tinyfmt.h>

int main(int argc, char **argv)
{
    int pid[16], n = 6, i, k = 0;
    char line[16];
    char *a[3];

    if (argc == 2 && !strcmp(argv[1], "hog"))
        for (;;)
            ;
    if (argc == 2 && (n = atoi(argv[1])) > 16)
        n = 16;
    a[0] = (char *)"/bin/lattest";
    a[1] = (char *)"hog";
    a[2] = 0;
    for (i = 0; i < n; i++)
        if ((pid[k] = maux_spawn(a[0], a, 0, maux_environ)) > 0)
            k++;
    sleep(1);                               /* let them all be running */
    tf_puts(1, "READY\n");
    read(0, line, sizeof line);
    tf_puts(1, "GOT\n");
    for (i = 0; i < k; i++)
        kill(pid[i], SIGKILL);
    return 0;
}
