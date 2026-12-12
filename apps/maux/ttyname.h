/* ttyname.h -- which terminal a descriptor is (A2-896). SYS_FDSTAT says
 * $80 + the console number for a console; the consoles are /dev/tty1-tty4
 * as a person counts them (chvt 1-4). */
#ifndef MAUX_TTYNAME_H
#define MAUX_TTYNAME_H

extern int maux_fdstat(int fd);          /* sdk/maux/common/fdstat.c */

/* "tty1".."tty4" into buf (6 bytes) for a console descriptor, else "?" */
static void tty_of_fd(int fd, char *buf)
{
    int s = maux_fdstat(fd);

    if (s >= 0x80 && s < 0x84) {
        buf[0] = 't';
        buf[1] = 't';
        buf[2] = 'y';
        buf[3] = (char)('1' + (s - 0x80));
        buf[4] = 0;
    } else {
        buf[0] = '?';
        buf[1] = 0;
    }
}

#endif
