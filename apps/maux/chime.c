/* chime -- the P4.2 Wozix Buddy Holly boot chime (A2-1074).
 *
 * Silent and immediate unless a Mockingboard answers slot 4 and the boot
 * command line does not say `nochime`; the card, the probe and the nine
 * notes are apps/maux/chime_core.h.  /etc/rc runs it with no arguments;
 * the owner can also run it by hand:
 *
 *   chime --check   probe only: print present/absent, exit 0/1
 *   chime -q        probe and return, whatever the card says
 *
 * The cards are the same ones the kernel's timer tier probes, so this
 * adds no kernel bytes and never touches the VIA's T1 (the kernel's clock
 * when this card is the timer); the AY's own ports are what it drives,
 * and it leaves the AY in reset.  No stdio: one write(2) for --check and
 * nothing else prints.
 */

#include "cli_help.h"
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "chime_core.h"

#define CHIME_CMDLINE_MAX 64

void chime_delay_ticks(uint16_t ticks)
{
    usleep((unsigned long)ticks * 16667UL);   /* the kernel's 60 Hz tick */
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        (void)write(2, "usage: chime [-q|--quiet] [--check]\n", 36);
        return 0;
    }
    static const char present_msg[] = "chime: mockingboard present\n";
    static const char absent_msg[] = "chime: mockingboard absent\n";
    char cmdline[CHIME_CMDLINE_MAX + 1];
    int quiet = 0, check = 0;
    int fd, i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quiet"))
            quiet = 1;
        else if (!strcmp(argv[i], "--check"))
            check = 1;
        else
            return 2;
    }

    if (check) {
        int present = chime_probe();

        (void)write(1, present ? present_msg : absent_msg,
                    present ? sizeof present_msg - 1 : sizeof absent_msg - 1);
        return present ? 0 : 1;
    }
    if (quiet)
        return 0;

    cmdline[0] = '\0';
    fd = open("/boot/cmdline", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, cmdline, CHIME_CMDLINE_MAX);

        if (n > 0)
            cmdline[n] = '\0';
        close(fd);
    }
    chime_boot(cmdline);
    return 0;
}
