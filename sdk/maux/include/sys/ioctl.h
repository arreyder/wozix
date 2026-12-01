/* maux SDK: <sys/ioctl.h> -- TIOCGWINSZ over maux's SYS_TTYGEO. */
#ifndef _MAUX_SYS_IOCTL_H
#define _MAUX_SYS_IOCTL_H
#ifndef _SYS_IOCTL_H
#define _SYS_IOCTL_H
#endif

struct winsize {
    unsigned short ws_row;
    unsigned short ws_col;
    unsigned short ws_xpixel;
    unsigned short ws_ypixel;
};

#define TIOCGWINSZ 0x5413

int ioctl(int fd, unsigned long req, ...);
#endif
