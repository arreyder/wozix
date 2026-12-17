/* stty -- console modes and Super Serial Card line settings (A2-876).
 *
 *   stty                            report both
 *   stty raw|cooked|echo|-echo|...  console mode (the verbs of maux's stty)
 *   stty [-f /dev/ttya0] [BAUD] [FRAMING]       e.g. stty 19200 7e1
 *
 *   -s slot   the card's slot (default: found by its ROM)
 *   -F        reprogram a line that netd or pppnetd is receiving on
 *
 * The serial settings are the 6551's command and control registers, read
 * and written directly; the data and status registers are never touched. */

#include "cli_help.h"
#include <termios.h>
#include <unistd.h>

#include <tinyfmt.h>

#include "ssc_slot.h"
#include "stty_core.h"

static int fail(const char *what)
{
    tf_puts(2, "stty: ");
    tf_puts(2, what);
    tf_nl(2);
    return 1;
}

/* the console on stdout, as maux's own stty */
static int console_mode(unsigned char set, unsigned char clr, int report)
{
    struct termios t;
    unsigned char m;

    if (tcgetattr(1, &t))
        return -1;
    if (set || clr) {
        if (set & ST_ICANON)
            t.c_lflag |= ICANON;
        if (clr & ST_ICANON)
            t.c_lflag &= (tcflag_t)~ICANON;
        if (set & ST_ECHO)
            t.c_lflag |= ECHO;
        if (clr & ST_ECHO)
            t.c_lflag &= (tcflag_t)~ECHO;
        if (set & ST_OPOST)
            t.c_oflag |= OPOST;
        if (clr & ST_OPOST)
            t.c_oflag &= (tcflag_t)~OPOST;
        if (tcsetattr(1, TCSANOW, &t))
            return -1;
    }
    if (report) {
        m = (unsigned char)((t.c_lflag & ICANON ? ST_ICANON : 0) |
                            (t.c_lflag & ECHO ? ST_ECHO : 0) |
                            (t.c_oflag & OPOST ? ST_OPOST : 0));
        tf_puts(1, m & ST_ICANON ? "ICANON " : "-ICANON ");
        tf_puts(1, m & ST_ECHO ? "ECHO " : "-ECHO ");
        tf_puts(1, m & ST_OPOST ? "OPOST\n" : "-OPOST\n");
    }
    return 0;
}

static void show_line(int slot, unsigned char command, unsigned char control)
{
    struct ssc_line l;
    char frame[4];

    ssc_decode(command, control, &l);
    frame[0] = (char)('0' + l.bits);
    frame[1] = l.parity;
    frame[2] = (char)('0' + l.stop);
    frame[3] = 0;
    tf_puts(1, "ttya0: slot ");
    tf_u32(1, (unsigned long)slot);
    tf_puts(1, ", ");
    if (l.baud)
        tf_u32(1, l.baud);
    else
        tf_puts(1, "external clock");
    tf_puts(1, " baud, ");
    tf_puts(1, frame);
    tf_puts(1, command & SSC_CMD_DTR ? ", DTR on" : ", DTR off");
    /* A2-1252: held means a live netd/pppnetd process, not the
     * RX-IRQ bit (which the kernel ttyS0 driver sets on a free line). */
    tf_puts(1, ssc_net_holder() ? ", held by netd/pppnetd\n" : "\n");
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: stty [-f /dev/ttya0] [-s slot] [-F] [BAUD] "
                   "[FRAMING] [raw|cooked|[-]echo|[-]opost|sane]\n");
        return 0;
    }
    struct stty_req r;
    volatile unsigned char *reg = 0;
    unsigned char command, control, nc, nt;
    const char *bad = stty_parse(argc, argv, &r);
    int slot, line_change;

    if (bad) {
        fail(bad);
        tf_puts(2, "usage: stty [-f /dev/ttya0] [-s slot] [-F] [BAUD] "
                   "[FRAMING] [raw|cooked|[-]echo|[-]opost|sane]\n");
        return 2;
    }
    line_change = r.have_code || r.have_frame;
    slot = r.slot ? (ssc_present(r.slot) ? r.slot : 0) : ssc_find();
    if (slot)
        reg = ssc_registers(slot);

    if (line_change) {
        if (!reg)
            return fail("no Super Serial Card");
        command = reg[SSC_REG_COMMAND];
        control = reg[SSC_REG_CONTROL];
        if (!r.force && ssc_net_holder())
            return fail("netd or pppnetd holds the line (-F changes it)");
        stty_registers(&r, command, control, &nc, &nt);
        ssc_write(slot, nt, nc);
    }
    if ((r.set || r.clr) && console_mode(r.set, r.clr, 0))
        return fail("stdout is not a console");

    if (argc == 1 || (r.serial && !line_change && !r.set && !r.clr)) {
        if (reg)
            show_line(slot, reg[SSC_REG_COMMAND], reg[SSC_REG_CONTROL]);
        else
            tf_puts(1, "ttya0: no Super Serial Card\n");
        if (!r.serial)
            console_mode(0, 0, 1);
    }
    return 0;
}
