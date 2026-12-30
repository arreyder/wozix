/* gopher -- an 80-column RFC 1436 Gopher client for maux (A2-674).
 *
 *   gopher [-1] <host> [selector] [port]     (default port 70)
 *
 * Interactive: fetch the menu, print each selectable item as
 *   (n) [TYP] display
 * and read a line from stdin. A number follows that item (a directory becomes
 * the new menu, anything else is printed), `b` returns to the previous menu
 * and `q` quits. -1 is the non-interactive mode: print the response verbatim.
 *
 * 0 kernel bytes: net.h (tcp://) and the console only. Output goes through
 * tinyfmt.h, so no <stdio.h> is linked.
 */

#include "cli_help.h"
#include <net.h>
#include <resolve.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gopher_core.h"
#include "tinyfmt.h"

#define GP_BUF 8192

static char g_buf[GP_BUF];              /* the last response */
static char g_sel[GOPHER_SEL_MAX];      /* the selector we are fetching now */
static char g_host[GOPHER_HOST_MAX];    /* the host we are fetching from */

/* "tcp://<host>:<port>" without snprintf (which would link mini-stdio). The
 * host goes through the shared chip resolver first (A2-1614): a literal is
 * unchanged, a name resolves via /etc/hosts and the W5100, and a name it
 * cannot place keeps the old gateway-only path -- with a notice, so the
 * fallback is never silent. net_prefer_ksock(1) in main() lets the chip
 * carry a resolved host; gopher does not refuse the gateway, so nothing
 * here can strand a session. */
static int gp_connect(unsigned port)
{
    static char spec[GOPHER_HOST_MAX + 24];
    int r = gopher_spec(g_host, port, maux_resolve_literal, spec, sizeof spec);

    if (r == -2) {
        tf_puts(2, "gopher: cannot resolve ");
        tf_puts(2, g_host);
        tf_puts(2, " over the chip, trying the gateway\n");
    }
    if (r < 0 && r != -2)
        return -1;
    return net_open(spec);
}

/* Fetch one selector (or the bare menu when it is empty) into out. Returns the
 * byte count, or -1 when the connection could not be opened. */
static int gp_fetch(unsigned port, const char *sel, char *out, int cap)
{
    int total = 0;

    if (gp_connect(port) < 0)
        return -1;
    if (sel && sel[0]) {
        const char *p = sel;
        unsigned n = (unsigned)strlen(sel);
        while (n > 0) {
            int w = net_write(p, n);
            if (w <= 0)
                break;
            p += w;
            n -= (unsigned)w;
        }
    }
    (void)net_write("\r\n", 2);         /* the RFC 1436 request terminator */
    net_shutdown_write();
    while (total < cap - 1) {
        int r = net_read(out + total, (unsigned)(cap - 1 - total));
        if (r <= 0)
            break;
        total += r;
    }
    out[total] = '\0';
    /* A2-728: one probe byte past the cap distinguishes a reply that
     * merely ended exactly at the buffer from one silently truncated
     * there; menu/text parses of the partial body then stay honest. */
    if (total >= cap - 1) {
        char extra;
        if (net_read(&extra, 1) > 0) {
            tf_puts(2, "gopher: note: reply truncated, buffer full at ");
            tf_u32(2, (unsigned long)total);
            tf_puts(2, " bytes\n");
        }
    }
    net_close();
    return total;
}

/* Print the text bytes line by line with the ASCII-safe fallback. */
static void gp_dump_text(const char *buf, int len)
{
    int i = 0;
    char line[GOPHER_DISPLAY_MAX];

    while (i < len) {
        int e = i;
        while (e < len && buf[e] != '\n')
            e++;
        /* A2-728: a line longer than the display buffer used to be
         * dropped whole (gopher_ascii_line -1). Print it in cap-sized
         * converted chunks instead; short lines are unchanged. */
        {
            int off = i;

            while (off < e) {
                int chunk = e - off;
                int clen;

                if (chunk > (int)sizeof line - 1)
                    chunk = (int)sizeof line - 1;
                clen = gopher_ascii_line(buf + off, chunk, line,
                                         (int)sizeof line);
                if (clen < 0)
                    break;      /* unreachable: the slice fits by construction */
                tf_puts(1, line);
                off += chunk;
                if (off < e)
                    tf_nl(1);   /* continuation of the same long line */
            }
            tf_nl(1);
        }
        i = e + 1;
    }
}

/* Print the numbered menu. Returns the number of selectable items (info `i`
 * lines are shown but are not selectable). */
static int gp_show_menu(const char *buf, int len)
{
    static struct gopher_item it;
    char line[GOPHER_DISPLAY_MAX];
    int pos = 0, n = 0, r;

    while ((r = gopher_parse_line(buf, len, &pos, &it)) != 0) {
        if (r < 0)
            continue;
        if (gopher_ascii_line(it.display, (int)strlen(it.display), line, (int)sizeof line) < 0)
            continue;
        if (it.type == 'i') {
            tf_puts(1, "      ");
            tf_puts(1, line);
            tf_nl(1);
            continue;
        }
        ++n;
        tf_putc(1, '(');
        tf_u32(1, (unsigned long)n);
        tf_puts(1, ") ");
        tf_puts(1, gopher_badge(it.type));
        tf_putc(1, ' ');
        tf_puts(1, line);
        tf_nl(1);
    }
    return n;
}

/* Copy the `want`-th selectable item out of buf. Returns 0, or -1. */
static int gp_pick(const char *buf, int len, int want, struct gopher_item *out)
{
    static struct gopher_item it;
    int pos = 0, n = 0, r;

    while ((r = gopher_parse_line(buf, len, &pos, &it)) != 0) {
        if (r < 0 || it.type == 'i')
            continue;
        if (++n == want) {
            *out = it;
            return 0;
        }
    }
    return -1;
}

/* Read one line from the console (fd 0). Returns the length, or -1 at EOF. */
static int gp_read_line(char *out, int cap)
{
    int n = 0;

    for (;;) {
        char c;
        if (read(0, &c, 1) <= 0)
            return n > 0 ? n : -1;
        if (c == '\n')
            break;
        if (c != '\r' && n + 1 < cap)
            out[n++] = c;
    }
    out[n] = '\0';
    return n;
}

static void gp_usage(void)
{
    tf_puts(2, "usage: gopher [-1] <host> [selector] [port]\n");
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        gp_usage();
        return 0;
    }
    const char *host = 0, *selarg = 0;
    unsigned port = GOPHER_PORT_DEF;
    int dump = 0, i;
    char back_sel[GOPHER_SEL_MAX];
    char back_host[GOPHER_HOST_MAX];
    unsigned back_port = GOPHER_PORT_DEF;
    int have_back = 0;

    for (i = 1; i < argc; i++) {
        if (!dump && strcmp(argv[i], "-1") == 0) {
            dump = 1;
        } else if (!host) {
            host = argv[i];
        } else if (!selarg) {
            selarg = argv[i];
        } else {
            long p = atol(argv[i]);     /* int is 16 bits: 40000 read as the default */
            port = p > 0 && p <= 65535L ? (unsigned)p : GOPHER_PORT_DEF;
        }
    }
    if (!host) {
        gp_usage();
        return 2;
    }
    net_prefer_ksock(1);             /* A2-1614: a resolved host may use the chip */
    g_sel[0] = '\0';
    if (selarg)
        for (i = 0; i < GOPHER_SEL_MAX - 1 && selarg[i]; i++)
            g_sel[i] = selarg[i], g_sel[i + 1] = '\0';
    for (i = 0; i < GOPHER_HOST_MAX - 1 && host[i]; i++)
        g_host[i] = host[i], g_host[i + 1] = '\0';

    for (;;) {
        int n = gp_fetch(port, g_sel, g_buf, (int)sizeof g_buf);
        int items;
        char cmd[32];

        if (n < 0) {
            tf_puts(2, "gopher: cannot reach ");
            tf_puts(2, g_host);
            tf_nl(2);
            return 1;
        }
        if (dump) {
            (void)write(1, g_buf, (unsigned)n);
            return 0;
        }
        items = gp_show_menu(g_buf, n);
        if (items == 0) {               /* a text document, not a menu */
            gp_dump_text(g_buf, n);
            return 0;
        }
        tf_puts(1, "gopher> ");
        if (gp_read_line(cmd, (int)sizeof cmd) < 0) {
            tf_nl(1);
            return 0;                   /* EOF quits */
        }
        if (cmd[0] == 'q')
            break;
        if (cmd[0] == 'b') {
            if (have_back) {
                for (i = 0; i < GOPHER_SEL_MAX - 1 && back_sel[i]; i++)
                    g_sel[i] = back_sel[i], g_sel[i + 1] = '\0';
                for (i = 0; i < GOPHER_HOST_MAX - 1 && back_host[i]; i++)
                    g_host[i] = back_host[i], g_host[i + 1] = '\0';
                port = back_port;
                have_back = 0;
            }
            continue;
        }
        {
            static struct gopher_item it;
            int idx = atoi(cmd), n2;
            if (idx < 1 || idx > items || gp_pick(g_buf, n, idx, &it) < 0) {
                tf_puts(1, "?\n");
                continue;
            }
            /* remember where we were, for `b` */
            for (i = 0; i < GOPHER_SEL_MAX - 1 && g_sel[i]; i++)
                back_sel[i] = g_sel[i], back_sel[i + 1] = '\0';
            for (i = 0; i < GOPHER_HOST_MAX - 1 && g_host[i]; i++)
                back_host[i] = g_host[i], back_host[i + 1] = '\0';
            back_port = port;
            have_back = 1;
            if (it.host[0])
                for (i = 0; i < GOPHER_HOST_MAX - 1 && it.host[i]; i++)
                    g_host[i] = it.host[i], g_host[i + 1] = '\0';
            port = it.port;
            if (it.type == '1') {       /* a directory: its selector is a menu */
                for (i = 0; i < GOPHER_SEL_MAX - 1 && it.selector[i]; i++)
                    g_sel[i] = it.selector[i], g_sel[i + 1] = '\0';
                continue;
            }
            n2 = gp_fetch(port, it.selector, g_buf, (int)sizeof g_buf);
            if (n2 > 0)
                gp_dump_text(g_buf, n2);
            return 0;
        }
    }
    return 0;
}
