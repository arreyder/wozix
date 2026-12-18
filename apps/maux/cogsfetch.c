/* cogsfetch -- one HTTPS GET through the A2CoGS card (A2-1390 Phase C).
 *
 *   cogsfetch [--slot 1..7] https://host/path
 *   cogsfetch [--slot 1..7] --json <dotted.path> https://host/path
 *
 * The card terminates TLS 1.2: it resolves, connects, verifies the
 * certificate, follows up to three redirects and decodes the body. This
 * tool speaks to it only through the owned async FIFO service
 * (sdk/maux/include/cogs.h, A2-1384): submit the HTTP ($20) request once,
 * then poll without ever spinning -- DATA ($91) events stream the body,
 * HTTP_DONE ($95) ends the transaction with the status, ERROR ($93) fails
 * it with the card's own code. With --json the HTTP request instead sets
 * RETAIN, the body stays on the card, and one JSON_GET ($32) reads the
 * named value out of it chunk by $B2 chunk.
 *
 * Capability discovery is SYS_KSTAT op 3 (maux_kstat_hw): when the map
 * proves no resident cogs.drv there is no card to talk to and the tool
 * says so (ENODEV) instead of poking slots. An older kernel without op 3
 * (ENOSYS) falls back to the read-only presence test per slot, cogsctl's
 * idiom. A busy FIFO lease is EBUSY, reported as such. W5100 ksock and
 * /bin/httpget are untouched.
 *
 * Framing lives in cogsfetch_core.h and is host-tested by
 * cogsfetch_host_test.c; this file is the LLVM-MOS-only transport shell.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <offload.h>          /* A2-1768: WOZIX_NO_OFFLOAD */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cogs.h>
#include <cogs_port.h>

#include "cogsfetch_core.h"

static unsigned char fetch_slot;
static unsigned last_ev_len;  /* payload len of the last event poll read */

static void usage(void)
{
    fprintf(stderr,
            "usage: cogsfetch [--slot 1..7] [--json <path>] https://...\n");
}

/* Write all bytes to stdout with write(), the httpget lesson: stdio puts
 * one byte per syscall out on a 6502. Returns 0, or -1 with out_failed. */
static int out_failed;

static void put_out(const unsigned char *p, unsigned n)
{
    while (n && !out_failed) {
        int k = (int)write(1, p, n);
        if (k <= 0)
            out_failed = 1;
        else {
            p += (unsigned)k;
            n -= (unsigned)k;
        }
    }
}

/* One bounded wait between non-blocking polls: sleep until a 60 Hz tick
 * boundary a few ticks out, so the SSC/W5100 interrupt handlers and other
 * runnable processes get the CPU (the Phase B contract). */
static void tick_wait(void)
{
    struct maux_tickinfo tick;

    if (maux_tick(&tick) == 0)
        (void)maux_poll(0, tick.ticks + 6);
}

/* The --slot override wins outright; otherwise the op-3 map names the
 * slot. Returns 0 with fetch_slot set, or -1 with errno:
 * ENODEV when the map (or, on an ENOSYS kernel, every presence test)
 * finds no card. slot_hint is an explicit --slot or 0. */
static int resolve_slot(unsigned char slot_hint)
{
    struct maux_kstat_hw hw;
    static const unsigned char scan[7] = { 6, 3, 1, 2, 4, 5, 7 };
    unsigned i;

    if (slot_hint) {
        fetch_slot = slot_hint;
        return 0;
    }
    if (maux_kstat_hw(&hw) == 0) {
        int s;
        if (!maux_hw_has(&hw, MAUX_CAP_COGS)) {
            errno = ENODEV;
            return -1;
        }
        s = maux_hw_slot_of(&hw, MAUX_HW_SLOT_COGS);
        if (s <= 0 || s > 7) {
            errno = ENODEV;
            return -1;
        }
        fetch_slot = (unsigned char)s;
        return 0;
    }
    if (errno != ENOSYS)        /* a real failure other than "no op 3" */
        return -1;
    /* Older kernel: one read-only presence test per slot (port_bind
     * writes nothing to a slot that does not answer as a CoGS). */
    {
        struct cogs_port probe;
        for (i = 0; i < 7; i++) {
            if (cogs_port_bind(&probe, scan[i]) == 0) {
                fetch_slot = scan[i];
                return 0;
            }
        }
    }
    errno = ENODEV;
    return -1;
}

/* Drive one submitted transaction to its end. For HTTP, DATA bodies go to
 * stdout as they arrive. Returns 0 on the terminal event (status/total or
 * the JSON value filled), 1 when the card ended it in ERROR, -1 when the
 * local deadline hit or the transport failed. */
static int drive(struct cogs_aq *aq, struct cogsfetch_json_acc *acc,
                 unsigned *status, unsigned long *total, int is_json)
{
    struct cogs_aq_event ev;

    for (;;) {
        int r = cogs_aq_poll(aq, &ev);
        const unsigned char *p = cogs_aq_payload(aq);

        if (r > 0)
            last_ev_len = ev.len;

        if (r < 0)
            return -1;
        if (r == 0) {
            tick_wait();
            continue;
        }
        switch (ev.kind) {
        case COGS_AQ_DATA: {
            const unsigned char *body;
            unsigned blen;
            if (!is_json &&
                cogsfetch_data_parse(p, ev.len, NULL, &body, &blen) == 0)
                put_out(body, blen);
            break;
        }
        case COGS_AQ_HTTP_DONE:
            if (cogsfetch_httpdone_parse(p, ev.len, NULL, status, total) != 0)
                return -1;
            return 0;
        case COGS_AQ_ERROR:
            return 1;
        case COGS_AQ_TIMEOUT:
            return -1;
        default:
            if (is_json && ev.kind == COGSFETCH_REPLY_JSON) {
                int result;
                unsigned vlen, clen;
                const unsigned char *chunk;
                if (cogsfetch_json_chunk(p, ev.len, &result, &vlen,
                                         &chunk, &clen) != 0 ||
                    cogsfetch_json_acc_feed(acc, result, vlen, clen) != 0)
                    return -1;
                if (result == 0)
                    put_out(chunk, clen);
                if (cogsfetch_json_acc_done(acc))
                    return 0;
                if (result != 0)
                    return 1;   /* 13 NO_RETAINED / 14 JSON_NOPATH */
            }
            break;              /* some other event: counted, not ours */
        }
    }
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    /* A2-1768: cogsfetch IS the card; with the offload switch off it
     * refuses up front instead of touching slot I/O. */
    if (!maux_offload_enabled()) {
        fputs("cogsfetch: off (WOZIX_NO_OFFLOAD is set); the fetch runs on the A2CoGS card\n",
              stderr);
        return 1;
    }
    const char *url = 0;
    const char *json_path = 0;
    unsigned char slot_hint = 0;
    int use_json = 0, i, rc;
    static struct cogs_aq aq;
    static struct cogs_port port;
    const struct cogs_aq_xport *xport;
    static unsigned char req[512];
    struct cogsfetch_json_acc acc;
    unsigned status = 0;
    unsigned long total = 0;
    int rlen;

    for (i = 1; i < argc; i++) {
        char *a = argv[i];
        if (strcmp(a, "--json") == 0 && i + 1 < argc) {
            use_json = 1;
            json_path = argv[++i];
        } else if (strcmp(a, "--slot") == 0 && i + 1 < argc) {
            long s = atol(argv[++i]);
            if (s < 1 || s > 7) {
                usage();
                return 2;
            }
            slot_hint = (unsigned char)s;
        } else if (a[0] == '-' && a[1] != '\0') {
            usage();
            return 2;
        } else if (!url)
            url = a;
        else {
            usage();
            return 2;
        }
    }
    if (!url || !cogsfetch_url_ok(url)) {
        usage();
        return 2;
    }

    if (resolve_slot(slot_hint) != 0) {
        fprintf(stderr, "cogsfetch: no A2CoGS card (%s)\n", strerror(errno));
        return 1;
    }
    if (cogs_port_bind(&port, fetch_slot) != 0) {
        fprintf(stderr, "cogsfetch: no A2CoGS card in slot %u (%s)\n",
                fetch_slot, strerror(errno));
        return 1;
    }
    port.lease = 0;
    /* A2-1499: program-lifetime xport; cogs_aq_open() stores the pointer. */
    xport = cogs_port_xport_default();
    if (cogs_aq_open(&aq, xport, &port) != 0) {
        fprintf(stderr, "cogsfetch: CoGS FIFO %s (%s)\n",
                errno == EBUSY ? "busy" : "unavailable", strerror(errno));
        return 1;
    }

    rlen = cogsfetch_http_build(url,
                                (unsigned char)(use_json
                                                ? COGSFETCH_HTTP_RETAIN
                                                : COGSFETCH_HTTP_STREAM),
                                req, sizeof req);
    if (rlen < 0 ||
        cogs_aq_submit(&aq, COGSFETCH_OP_HTTP, COGS_AQ_HTTP_DONE,
                       req, (unsigned)rlen, 60000) != 0) {
        fprintf(stderr, "cogsfetch: cannot submit the request (%s)\n",
                strerror(errno));
        cogs_aq_close(&aq);
        return 1;
    }
    rc = drive(&aq, NULL, &status, &total, 0);
    if (rc != 0) {
        if (rc > 0) {
            unsigned char code = aq.card_err;
            const unsigned char *p = cogs_aq_payload(&aq);
            fprintf(stderr, "cogsfetch: card refused it (code %u)", code);
            if (aq.last_op == COGS_AQ_ERROR && last_ev_len > 3)
                fprintf(stderr, ": %.*s", (int)(last_ev_len - 3), p + 3);
            fputc('\n', stderr);
        } else
            fprintf(stderr, "cogsfetch: request timed out\n");
        cogs_aq_close(&aq);
        return 1;
    }
    if (status < 200 || status > 299) {
        fprintf(stderr, "cogsfetch: HTTP %u (%lu bytes)\n",
                status, total);
        cogs_aq_close(&aq);
        return 1;
    }

    if (use_json) {
        cogsfetch_json_acc_init(&acc);
        rlen = cogsfetch_jsonget_build(json_path, req, sizeof req);
        if (rlen < 0 ||
            cogs_aq_submit(&aq, COGSFETCH_OP_JSON_GET, COGSFETCH_REPLY_JSON,
                           req, (unsigned)rlen, 10000) != 0) {
            fprintf(stderr, "cogsfetch: cannot submit JSON_GET (%s)\n",
                    strerror(errno));
            cogs_aq_close(&aq);
            return 1;
        }
        rc = drive(&aq, &acc, &status, &total, 1);
        if (rc == 0 && acc.result == 0)
            put_out((const unsigned char *)"\n", 1);
        if (rc != 0 || acc.result != 0) {
            if (acc.result == 13)
                fprintf(stderr, "cogsfetch: no retained document\n");
            else if (acc.result == 14)
                fprintf(stderr, "cogsfetch: JSON path '%s' not found\n",
                        json_path);
            else if (rc > 0)
                fprintf(stderr, "cogsfetch: card refused JSON_GET"
                                " (code %u)\n", aq.card_err);
            else
                fprintf(stderr, "cogsfetch: JSON_GET timed out\n");
            cogs_aq_close(&aq);
            return 1;
        }
    }

    cogs_aq_close(&aq);
    if (out_failed) {
        fprintf(stderr, "cogsfetch: write failed\n");
        return 1;
    }
    return 0;
}
