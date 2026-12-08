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
#include "logfmt.h"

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

    remote[0] = '\0';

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
            if (lf_send_udp(remote, pri, tag, msg) < 0) {
                fprintf(stderr, "logger: send to %s failed\n", remote);
                return 1;
            }
        } else if (lf_log_line(file, max, pri, tag, msg, echo ? stderr : 0) < 0) {
            fprintf(stderr, "logger: cannot append to %s\n", file);
            return 1;
        }
    } else if (remote[0]) {
        char buf[LF_LINE_MAX];
        while (fgets(buf, sizeof buf, stdin)) {
            size_t n = strlen(buf);
            while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
                buf[--n] = '\0';
            if (lf_send_udp(remote, pri, tag, buf) < 0) {
                fprintf(stderr, "logger: send to %s failed\n", remote);
                return 1;
            }
        }
        if (ferror(stdin)) {
            fprintf(stderr, "logger: read error\n");
            return 1;
        }
    } else if (lf_log_stream(stdin, file, max, pri, tag, echo ? stderr : 0) < 0) {
        fprintf(stderr, "logger: cannot append to %s\n", file);
        return 1;
    }
    return 0;
}
