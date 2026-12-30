/* maux SDK: the part of termios maux's console has (SYS_TTYMODE): canonical
 * input, echo and output newline translation. Everything else is accepted
 * and ignored; see sdk/maux/POSIX.md. */
#ifndef _MAUX_TERMIOS_H
#define _MAUX_TERMIOS_H
typedef unsigned tcflag_t;
typedef unsigned char cc_t;
#define NCCS 8
struct termios {
    tcflag_t c_iflag, c_oflag, c_cflag, c_lflag;
    cc_t c_cc[NCCS];
};
#define ICANON 0x0002
#define ECHO   0x0008
#define ISIG   0x0001
#define OPOST  0x0001
#define TCSANOW   0
#define TCSADRAIN 1
#define TCSAFLUSH 2
int tcgetattr(int fd, struct termios *t);
int tcsetattr(int fd, int when, const struct termios *t);
#endif
