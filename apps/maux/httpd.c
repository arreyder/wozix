/* httpd -- a tiny HTTP/1.0 server for maux (A2-670).
 *
 *   httpd              inetd-style handler: serve the connection the gateway
 *                      has selected for this process (net_get_conn)
 *   httpd -p <port>    standalone: net_listen(port) then one request per accept
 *
 * GET /        the live status page ("Served by a 1983 Apple IIe (maux)")
 * GET /metrics Prometheus text exposition format
 * Anything else 403 (a ".." path), 404 (unknown route), 405 (a method that is
 * not GET/HEAD) or 400 (malformed). 0 kernel bytes: net.h and SYS_KSTAT only.
 */
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "httpd_core.h"

#define HTTPD_REQ_MAX 2048
#define HTTPD_OUT_MAX 4096

static const char *host_name(void)
{
    static char buf[64];
    int n, i;

    if (buf[0])
        return buf;
    strcpy(buf, "apple2e");
    {
        int fd = open("/etc/hostname", O_RDONLY);
        if (fd >= 0) {
            n = read(fd, buf, sizeof buf - 1);
            close(fd);
            if (n > 0) {
                buf[n] = '\0';
                for (i = 0; i < n; i++)
                    if (buf[i] == '\n' || buf[i] == '\r' || buf[i] == ' ' || buf[i] == '\t') {
                        buf[i] = '\0';
                        break;
                    }
                if (buf[0] == '\0')
                    strcpy(buf, "apple2e");
            } else {
                strcpy(buf, "apple2e");
            }
        }
    }
    return buf;
}

static void snapshot(struct httpd_snap *s)
{
    struct maux_kstat_sys k;
    struct maux_kstat_proc p;
    unsigned char slot;
    unsigned irqs = 0, over = 0, drops = 0;

    memset(s, 0, sizeof *s);
    s->hostname = host_name();
    if (maux_kstat_sys(&k) == 0) {
        s->ticks = k.ticks;
        s->banks_total = k.banks_total;
        s->banks_free = k.banks_free;
        s->syscalls = k.syscalls;
        s->switches = k.switches;
        s->mli_reads = k.mli_reads;
        s->mli_writes = k.mli_writes;
        s->pipe_reads = k.pipe_reads;
        s->pipe_writes = k.pipe_writes;
    }
    for (slot = 0; slot < MAUX_PCB_MAX; slot++) {
        if (maux_kstat_proc(slot, &p) != 0)
            break;
        if (p.state != MAUX_PCB_UNUSED)
            s->procs++;
    }
    if (net_serial_stats(&irqs, &over, &drops) == 0)
        s->serial_overruns = over;
}

static int serve_conn(void)
{
    static char req[HTTPD_REQ_MAX];
    static char body[HTTPD_OUT_MAX];
    struct httpd_req r;
    struct httpd_snap s;
    int n, code, blen, hlen, sent = 0;

    n = net_read(req, sizeof req - 1);
    if (n <= 0)
        return -1;
    req[n] = '\0';
    code = httpd_parse(req, n, &r);
    if (code == 0)
        code = httpd_route(r.path);
    if (code != HTTPD_OK) {
        blen = httpd_error(code, body, sizeof body);
    } else if (strcmp(r.path, "/metrics") == 0) {
        snapshot(&s);
        blen = httpd_metrics(&s, body + 128, (int)sizeof body - 128);
        if (blen > 0) {
            hlen = httpd_head(HTTPD_OK, "text/plain; version=0.0.4", blen, body, 128);
            memmove(body + hlen, body + 128, (size_t)blen);
            blen += hlen;
        }
    } else {
        snapshot(&s);
        blen = httpd_index(&s, body + 128, (int)sizeof body - 128);
        if (blen > 0) {
            hlen = httpd_head(HTTPD_OK, "text/html", blen, body, 128);
            memmove(body + hlen, body + 128, (size_t)blen);
            blen += hlen;
        }
    }
    if (blen <= 0)
        return -1;
    while (sent < blen) {
        int w = net_write(body + sent, (unsigned)(blen - sent));
        if (w <= 0)
            break;
        sent += w;
    }
    net_shutdown_write();
    return 0;
}

int main(int argc, char **argv)
{
    int i, port = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            port = atoi(argv[++i]);
        else {
            fputs("usage: httpd [-p <port>]\n", stderr);
            return 2;
        }
    }
    if (port > 0) {
        unsigned actual = 0;
        int lid = net_listen((unsigned)port, &actual);
        if (lid < 0) {
            fprintf(stderr, "httpd: cannot listen on %d\n", port);
            return 1;
        }
        printf("httpd listening on %u\n", actual);
        for (;;) {
            int conn = net_accept((unsigned)lid);
            if (conn > 0) {
                net_set_conn((unsigned)conn);
                (void)serve_conn();
                net_close();
            }
            net_set_conn((unsigned)lid);
        }
    }
    if (net_get_conn() == 0) {
        fputs("httpd: no connection (run under inetd, or use -p <port>)\n", stderr);
        return 1;
    }
    (void)serve_conn();
    return 0;
}
