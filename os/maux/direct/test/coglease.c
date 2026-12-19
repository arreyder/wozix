/* coglease -- guest probe for the A2CoGS FIFO lease (A2-1492).
 *
 * Opens a leased session with cogs_open_default, proves a second
 * opener in the same process is EBUSY while the lease is held, then
 * closes and reopens. Prints LEASE-OK only if every step passes.
 * Usage: coglease [slot]   (slot 0 = discovery, the default scan card)
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include <cogs.h>
#include <cogs_port.h>

int main(int argc, char **argv)
{
    static struct cogs_aq aq, aq2;
    static struct cogs_port port, port2;
    unsigned char slot = argc > 1 ? (unsigned char)atoi(argv[1]) : 0;
    int fails = 0;

    if (cogs_open_default(&aq, &port, slot) != 0) {
        printf("LEASE-FAIL open1 errno=%d\n", errno);
        return 1;
    }
    printf("LEASE-OPEN1\n");
    if (cogs_open_default(&aq2, &port2, slot) == 0) {
        printf("LEASE-FAIL second open succeeded\n");
        fails = 1;
        cogs_aq_close(&aq2);
    } else if (errno != EBUSY) {
        printf("LEASE-FAIL second open errno=%d want EBUSY(%d)\n", errno, EBUSY);
        fails = 1;
    } else {
        printf("LEASE-BUSY-OK\n");
    }
    cogs_aq_close(&aq);
    if (cogs_open_default(&aq2, &port2, slot) != 0) {
        printf("LEASE-FAIL reopen errno=%d\n", errno);
        fails = 1;
    } else {
        printf("LEASE-REOPEN-OK\n");
        cogs_aq_close(&aq2);
    }
    printf(fails ? "LEASE-FAIL\n" : "LEASE-OK\n");
    return fails;
}
