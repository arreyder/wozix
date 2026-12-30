/* logger -- append an RFC 3164-style syslog line to a disk log (maux).
 *
 *   logger [-t tag] [-p pri] [-f file] [-r maxbytes] [-s] [-H host[:port]]
 *          [message...]
 *
 * With no message arguments it reads stdin line by line. The default file is
 * /usr/log/messages (created with its parent dirs on first use) and the default
 * cap is 8192 bytes: before a write that would exceed it, the file is rotated
 * to <file>.1 so a ProDOS volume never fills. -s also echoes to stderr.
 *
 * -H host[:port] (default port 514) is REMOTE mode: each line is sent as one
 * RFC 3164 UDP datagram via net_send_udp to the collector instead of the local
 * file (docs/architecture/maux-remote-syslog.md); a send error exits 1. The
 * local-file behavior is unchanged when -H is absent.
 *
 * Shared, host-testable logic lives in logfmt.h (RFC 3164 PRI/format, mkdir,
 * rotate, tail). Build with mos-maux-clang (see scripts/test-maux-logging.sh).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tz.h"
#include "hostname_core.h"   /* A2-1818: /etc/hostname first-token read */
#include "logfmt.h"

/* A2-1637: the RFC 3164 local timestamp "Mmm dd HH:MM:SS " (16 bytes with
 * the NUL).  Returns 0, or -1 when there is no clock (a clockless IIe keeps
 * the timestamp-free format; the collector stamps receipt time anyway). */
static int lf_stamp(char out[16], const struct maux_tz *tz)
{
    static const char *mon[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    time_t now = time(0);
    int y, mo, d, h, mi, sec;

    if (now == (time_t)-1 || now == 0)
        return -1;
    maux_tz_localtime(tz, (long)now, &y, &mo, &d, &h, &mi, &sec, 0, 0);
    snprintf(out, 16, "%s %2d %02d:%02d:%02d ", mon[mo - 1], d, h, mi, sec);
    return 0;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: logger [-t tag] [-p pri] [-f file] [-r maxbytes] [-s] [-H host[:port]] [message...]\n");
}

int main(int argc, char *argv[])
{
    const char *tag = "user";
    const char *file = "/usr/log/messages";
    char remote[LF_LINE_MAX];     /* normalized host:port, empty = local */
    int pri = 13;                 /* user.notice */
    long max = LF_DEFAULT_MAX;
    int echo = 0, i;
    char msg[LF_LINE_MAX];
    char stamp[16];
    const char *sp = 0;
    struct maux_tz tz;

    remote[0] = '\0';
    {
        /* A2-1818: name the machine from /etc/hostname (first token); the
         * formatter keeps LF_HOST "apple2e" when the file is missing or
         * empty.  One read, before any line is built. */
        char hb[LF_HOST_MAX];

        if (hn_read(hb, sizeof hb) > 0)
            lf_set_host(hb);
    }
    maux_tz_load(&tz, 0, 0);
    if (lf_stamp(stamp, &tz) == 0)
        sp = stamp;

    for (i = 1; i < argc; ++i) {
        char *a = argv[i];
        if (a[0] != '-' || a[1] == '\0')
            break;                /* first non-option: the message follows */
        if (strcmp(a, "-t") == 0 && i + 1 < argc)
            tag = argv[++i];
        else if (strcmp(a, "-p") == 0 && i + 1 < argc) {
            if (lf_parse_pri(argv[++i], &pri) < 0) {
                fprintf(stderr, "logger: bad -p priority '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(a, "-f") == 0 && i + 1 < argc)
            file = argv[++i];
        else if (strcmp(a, "-r") == 0 && i + 1 < argc)
            max = strtol(argv[++i], 0, 10);
        else if (strcmp(a, "-H") == 0 && i + 1 < argc) {
            if (lf_normalize_hostport(argv[++i], remote, sizeof remote) != 0) {
                fprintf(stderr, "logger: bad -H host '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(a, "-s") == 0)
            echo = 1;
        else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage();
            return 0;
        } else {
            usage();
            return 2;
        }
    }

    if (i < argc) {
        unsigned len = 0;
        msg[0] = '\0';
        for (; i < argc; ++i) {
            unsigned al = (unsigned)strlen(argv[i]);
            if (len > 0 && len + 1 < sizeof msg) {
                msg[len++] = ' ';
                msg[len] = '\0';
            }
            if (len + al >= sizeof msg)
                al = (unsigned)(sizeof msg - 1 - len);
            memcpy(msg + len, argv[i], al);
            len += al;
            msg[len] = '\0';
        }
        if (remote[0]) {
            if (lf_send_udp_at(remote, pri, tag, msg, sp) < 0) {
                fprintf(stderr, "logger: send to %s failed\n", remote);
                return 1;
            }
        } else if (lf_log_line_at(file, max, pri, tag, msg, sp, echo ? stderr : 0) < 0) {
            fprintf(stderr, "logger: cannot append to %s\n", file);
            return 1;
        }
    } else if (remote[0]) {
        char buf[LF_LINE_MAX];
        while (fgets(buf, sizeof buf, stdin)) {
            size_t n = strlen(buf);
            while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
                buf[--n] = '\0';
            if (lf_send_udp_at(remote, pri, tag, buf, sp) < 0) {
                fprintf(stderr, "logger: send to %s failed\n", remote);
                return 1;
            }
        }
        if (ferror(stdin)) {
            fprintf(stderr, "logger: read error\n");
            return 1;
        }
    } else if (lf_log_stream_at(stdin, file, max, pri, tag, sp, echo ? stderr : 0) < 0) {
        fprintf(stderr, "logger: cannot append to %s\n", file);
        return 1;
    }
    return 0;
}
