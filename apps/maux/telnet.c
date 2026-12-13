/* telnet -- minimal RFC 854 outgoing Telnet client for maux.
 *
 *   telnet host [port]
 *   telnet host:port
 *
 * Opens a TCP stream through the maux gateway (net_open), negotiates the
 * minimum (WILL SGA/ECHO -> DO, everything else refused; see telnet_iac.h),
 * strips IAC from the byte stream, and duplicates the local console.
 *
 * Local escape (^]): q=quit, ^]=send a literal ^], b=send IAC BRK, ?/h=help.
 * Exit 0 on clean remote EOF or ^] q, 1 on usage/connect/network error.
 *
 * I/O model + maux caveat: the console fd (0) cannot be polled
 * (maux_poll(MAUX_POLL_FD(0),..) -> EINVAL) and maux's fcntl(F_SETFL) is a
 * no-op, so O_NONBLOCK is requested (harmless; honoured if the kernel ever
 * grows it) and a stock-maux read(0) still blocks. The loop therefore
 * services the socket with net_poll() before each console read, which keeps
 * the session responsive while typing; between keystrokes the gateway buffers
 * remote output. net_poll() needs the SYS_POLL patch (0010).
 */
#include <errno.h>
#include <fcntl.h>
#include <maux.h>
#include <net.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "telnet_iac.h"

#define RBUF 128

static struct termios orig_tty;
static int tty_saved;
static volatile sig_atomic_t got_sig;

static void restore(void)
{
    if (tty_saved)
        tcsetattr(STDIN_FILENO, TCSANOW, &orig_tty);
}

static void on_signal(int sig)
{
    got_sig = (sig_atomic_t)sig;
    restore();
}

/* net_write may accept fewer bytes than offered; retry the remainder. */
static int send_raw(const unsigned char *p, unsigned n)
{
    unsigned off = 0;
    while (off < n) {
        int w = net_write((const char *)p + off, n - off);
        if (w <= 0)
            return -1;
        off += (unsigned)w;
    }
    return 0;
}

static void help(void)
{
    printf("\r\n[escape] q=quit  ^]=send ^]  b=break  ?=help\r\n");
}

int main(int argc, char *argv[])
{
    char spec[160];
    struct tel_iac iac;
    const char *portarg = 0;
    unsigned char buf[RBUF];
    unsigned char esc = 0;
    int quit = 0, flags;

    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: telnet host [port]\n");
        return 1;
    }
    if (argc == 3)
        portarg = argv[2];
    if (telnet_parse_target(argv[1], portarg, spec, sizeof spec) != 0) {
        fprintf(stderr, "telnet: bad target '%s'\n", argv[1]);
        return 1;
    }
    printf("Trying %s...\n", spec + 8);          /* strip "N:TCP://" */

    net_prefer_ksock(1);
    if (net_open(spec) < 0) {
        fprintf(stderr, "telnet: connect failed (%u)\n", net_error());
        return 1;
    }
    printf("Connected. Escape character is '^]'.\n");
    tel_iac_init(&iac);

    if (tcgetattr(STDIN_FILENO, &orig_tty) == 0) {
        struct termios raw = orig_tty;
        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        tty_saved = 1;
    }
    fcntl(STDIN_FILENO, F_SETFL, O_NONBLOCK);    /* no-op on stock maux */
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    while (!quit && !got_sig) {
        flags = net_poll();
        if (flags < 0) {
            quit = 2;
            break;
        }
        if (flags & NET_POLL_NVAL) {
            fprintf(stderr, "telnet: connection invalid\n");
            quit = 2;
            break;
        }
        if (flags & (NET_POLL_IN | NET_POLL_ERR)) {
            int n = net_read(buf, sizeof buf);
            int i;
            if (n < 0) {
                quit = 2;
                break;
            }
            if (n == 0)
                break;                            /* clean remote EOF */
            for (i = 0; i < n; ++i) {
                unsigned char o[2], r[3];
                unsigned ol, rl;
                tel_iac_feed(&iac, buf[i], o, &ol, r, &rl);
                if (ol)
                    fwrite(o, 1, ol, stdout);
                if (rl && send_raw(r, rl) < 0) {
                    quit = 2;
                    break;
                }
            }
            fflush(stdout);
            if (quit)
                break;
        } else if (flags & (NET_POLL_HUP | NET_POLL_FIN)) {
            break;                                /* remote closed */
        }

        {
            int n = read(STDIN_FILENO, buf, 1);
            if (n == 1) {
                unsigned char send = 0;
                int act = tel_escape_key(esc, buf[0], &send);
                esc = 0;
                switch (act) {
                case TEL_KEY_ESC:
                    esc = 1;
                    break;
                case TEL_KEY_QUIT:
                    quit = 1;
                    break;
                case TEL_KEY_BRK: {
                    unsigned char brk[2];
                    brk[0] = TEL_IAC;
                    brk[1] = TEL_BRK;
                    if (send_raw(brk, 2) < 0)
                        quit = 2;
                    break;
                }
                case TEL_KEY_HELP:
                    help();
                    break;
                case TEL_KEY_RESUME:
                    break;
                case TEL_KEY_DATA: {
                    unsigned char e[2];
                    unsigned el = tel_iac_escape(send, e);
                    if (send_raw(e, el) < 0)
                        quit = 2;
                    break;
                }
                }
            } else if (n < 0 && errno != EAGAIN) {
                break;                        /* EAGAIN = no key (maux/would-block) */
            }
        }

        maux_poll(0, (unsigned long)clock() + 1UL);   /* short idle pacing */
    }

    restore();
    net_close();
    printf("\r\n[connection closed]\r\n");
    return (got_sig || quit == 2) ? 1 : 0;
}
