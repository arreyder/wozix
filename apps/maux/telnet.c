/* telnet -- minimal RFC 854 outgoing Telnet client for maux.
 *
 *   telnet [-s|--serial] [-h|--help] host [port]
 *   telnet [-s|--serial] host:port
 *
 * Opens a TCP stream through the network chip (Slot 3 Uthernet II W5100,
 * ksock) when the target is a dotted IPv4 address and the chip answers.
 * Everything the chip cannot carry -- a hostname, a loopback address, a
 * machine with no chip -- would otherwise go through the a2netgw gateway, and
 * that gateway is the Slot 2 SSC. On the bench that same line runs getty, so
 * an unguarded fallback prints HDLC frames ("~1 H ... ~") over a live login
 * session (A2-1253). The gateway is therefore OPT-IN: without --serial,
 * net_refuse_gateway(1) makes net_open fail with ENODEV instead of putting a
 * single frame on the wire, and telnet exits 3 (TEL_EXIT_NO_SERIAL).
 * MAUX_NET_BACKEND=netd is refused too, unless --serial: it turns the chip opt-in
 * off inside the SDK, which would skip the guard with it.
 * -h/--help prints usage and opens nothing at all.
 *
 * Negotiates the minimum (WILL SGA/ECHO -> DO, everything else refused; see
 * telnet_iac.h), strips IAC from the byte stream, and duplicates the local
 * console.
 *
 * Local escape (^]): q=quit, ^]=send a literal ^], b=send IAC BRK, ?/h=help.
 * Exit 0 on clean remote EOF or ^] q, 1 on connect/network error, 2 on a usage
 * error, 3 when the target needs the serial gateway and --serial was not given.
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
#include <resolve.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "telnet_cli.h"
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

static void usage(FILE *to)
{
    fprintf(to,
        "usage: telnet [-s|--serial] [-h|--help] host [port]\n"
        "  host          dotted IPv4 address, or a name\n"
        "  port          TCP port 1-65535 (default 23)\n"
        "  -s, --serial  allow the a2netgw gateway on the Slot 2 SSC\n"
        "  -h, --help    this text\n"
        "A dotted IPv4 host goes over the Slot 3 Uthernet II (W5100); a\n"
        "name is resolved first (/etc/hosts, then a W5100 DNS query). A\n"
        "name the chip cannot resolve, or MAUX_NET_BACKEND=netd, needs the\n"
        "serial gateway, which is off unless --serial is given: a getty\n"
        "may share that SSC.\n"
        "Exit: 0 session, 1 network, 2 usage, 3 needs --serial.\n");
}

/* Short reasons for the errnos a connect can end with. Deliberately not
 * strerror(): linking that pulled in its whole table plus __udivhi3/
 * __mulhi3/fputc, +1.1 KB on this tool (A2-1253). */
static const char *why(int e)
{
    if (e == ETIMEDOUT)
        return "timed out";
    if (e == ECONNREFUSED)
        return "connection refused";
    if (e == ECONNRESET)
        return "connection reset";
    if (e == ENODEV)
        return "no such device";
    if (e == ENOSYS)
        return "no socket driver";
    return "connect failed";
}

int main(int argc, char *argv[])
{
    struct tel_args a;
    struct tel_transport tx;
    char spec[160];
    struct tel_iac iac;
    unsigned char buf[RBUF];
    unsigned char esc = 0;
    int quit = 0, flags;

    tel_args_parse(argv, argc, &a);
    if (a.help) {
        usage(stdout);
        return TEL_EXIT_OK;              /* no transport, no target parse */
    }
    if (a.error == TEL_ERR_OPTION) {
        fprintf(stderr, "telnet: unknown option '%s'\n", a.bad);
        usage(stderr);
        return TEL_EXIT_USAGE;
    }
    if (a.error == TEL_ERR_EXTRA) {
        fprintf(stderr, "telnet: unexpected argument '%s'\n", a.bad);
        usage(stderr);
        return TEL_EXIT_USAGE;
    }
    if (!a.host) {
        usage(stderr);
        return TEL_EXIT_USAGE;
    }
    /* A2-1614: resolve the target host over the chip before opening anything.
     * maux_resolve_literal copies a dotted IPv4 literal unchanged (no I/O, the
     * fast path) and resolves a name through /etc/hosts and a W5100 DNS query;
     * it never touches the SSC, so a name it cannot place is refused here,
     * before the gateway decision -- not after a frame has gone out. */
    {
        int tr = telnet_parse_target_res(a.host, a.port, maux_resolve_literal,
                                         spec, sizeof spec);

        if (tr < 0 && tr != -2) {
            fprintf(stderr, "telnet: bad target '%s'\n", a.host);
            return TEL_EXIT_USAGE;
        }
        if (tr == -2 && !a.serial) {
            fprintf(stderr,
                    "telnet: cannot resolve '%s' over the chip\n"
                    "        (no /etc/hosts entry and no W5100 DNS answer).\n"
                    "        A dotted IPv4 address goes over the Slot 3\n"
                    "        Uthernet II; a2netgw on the Slot 2 SSC can\n"
                    "        resolve names too, with --serial.\n", a.host);
            return TEL_EXIT_NO_SERIAL;
        }
    }

    /* A2-1253: prefer the chip and, unless --serial asked for it, refuse the
     * serial gateway outright -- the SSC may be someone's login terminal. */
    tel_transport_pick(&a, &tx);
    if (tx.refuse_gateway && tel_env_forces_gateway(getenv("MAUX_NET_BACKEND"))) {
        /* netd would make net_prefer_ksock a no-op and skip net_refuse_gateway
         * with it, so catch it here, before anything is opened. */
        fprintf(stderr,
                "telnet: MAUX_NET_BACKEND=netd forces the a2netgw gateway on\n"
                "        the Slot 2 SSC, which a getty may share. Pass\n"
                "        --serial to allow it.\n");
        return TEL_EXIT_NO_SERIAL;
    }
    net_prefer_ksock(tx.prefer_ksock);
    net_refuse_gateway(tx.refuse_gateway);

    printf("Trying %s...\n", spec + 8);          /* strip "N:TCP://" */
    if (net_open(spec) < 0) {
        int e = errno;
        if (tx.refuse_gateway && e == ENODEV) {
            /* Nothing was written to the SSC: net_refuse_gateway stopped the
             * open before the first frame. Say what would have happened and
             * how to ask for it. */
            fprintf(stderr,
                    "telnet: no chip route to %s\n"
                    "        The a2netgw gateway on the Slot 2 SSC is off: a\n"
                    "        getty may share it. Pass --serial to allow it, or\n"
                    "        use a dotted IPv4 address, which goes over the\n"
                    "        Slot 3 Uthernet II (W5100).\n", spec + 8);
            return TEL_EXIT_NO_SERIAL;
        }
        fprintf(stderr, "telnet: %s", why(e));
        if (net_error())
            fprintf(stderr, " (gateway status %u)", net_error());
        fputc('\n', stderr);
        return TEL_EXIT_NET;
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
    return (got_sig || quit == 2) ? TEL_EXIT_NET : TEL_EXIT_OK;
}
