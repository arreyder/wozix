/* ask -- a tiny Ollama chat client for maux (A2-674).
 *
 *   ask [-H host:port] [-m model] <prompt...>
 *
 * The server is OLLAMA_HOST or -H (default 192.0.2.250:11434, a documentation
 * address; set OLLAMA_HOST for a real server) and the model
 * is -m (default llama3.2). ask sends POST /api/generate with "stream":false
 * over a raw tcp:// connection, extracts the "response" string and prints it
 * wrapped to 80 columns. The JSON and the wrap live in ask_core.h (host-tested);
 * 0 kernel bytes: net.h and the console only. No <stdio.h>.
 */
#include <net.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ask_core.h"
#include "tinyfmt.h"

#define ASK_BODY_MAX  1024
#define ASK_REQ_MAX   1280
#define ASK_RESP_MAX  8192
#define ASK_OUT_MAX   8192
#define ASK_COLS      80
#define ASK_DEF_HOST  "192.0.2.250:11434"
#define ASK_DEF_MODEL "llama3.2"

static char body[ASK_BODY_MAX];
static char req[ASK_REQ_MAX];
static char resp[ASK_RESP_MAX];
static char text[ASK_OUT_MAX];
static char wrapped[ASK_OUT_MAX];

static void usage(void)
{
    tf_puts(2, "usage: ask [-H host:port] [-m model] <prompt...>\n");
}

/* Decimal into out (no stdio). Returns the length or -1. */
static int u2s(char *out, int cap, unsigned v)
{
    char d[12];
    int n = 0, k;

    if (v == 0) {
        if (cap < 2)
            return -1;
        out[0] = '0';
        out[1] = '\0';
        return 1;
    }
    while (v > 0) {
        d[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    }
    if (n >= cap)
        return -1;
    for (k = 0; k < n; k++)
        out[k] = d[n - 1 - k];
    out[n] = '\0';
    return n;
}

/* "tcp://<hostport>" for net_open. */
static int ask_connect(const char *hostport)
{
    static char spec[128];
    int o = 0;
    const char *p;

    for (p = "tcp://"; *p && o < (int)sizeof spec - 1; p++)
        spec[o++] = *p;
    for (p = hostport; *p && o < (int)sizeof spec - 1; p++)
        spec[o++] = *p;
    spec[o] = '\0';
    return net_open(spec);
}

/* Build the whole HTTP/1.0 request (headers + the JSON body) in req. */
static int build_request(const char *hostport, const char *jsonbody, int blen)
{
    int o = 0;
    char num[12];
    int nl;

    if (blen <= 0)
        return -1;
#define ASK_AP(s) do { const char *p_ = (s); while (*p_) { if (o + 1 >= ASK_REQ_MAX) return -1; req[o++] = *p_++; } } while (0)
    ASK_AP("POST /api/generate HTTP/1.0\r\nHost: ");
    ASK_AP(hostport);
    ASK_AP("\r\nUser-Agent: maux-ask/1.0\r\nContent-Type: application/json\r\nContent-Length: ");
    nl = u2s(num, (int)sizeof num, (unsigned)blen);
    if (nl < 0)
        return -1;
    ASK_AP(num);
    ASK_AP("\r\nConnection: close\r\n\r\n");
#undef ASK_AP
    if (o + blen + 1 > ASK_REQ_MAX)
        return -1;
    memcpy(req + o, jsonbody, (unsigned)blen);
    o += blen;
    req[o] = '\0';
    return o;
}

/* The first byte after the response headers, or -1. */
static int body_start(const char *r, int n)
{
    int i;

    for (i = 0; i + 4 <= n; i++)
        if (r[i] == '\r' && r[i + 1] == '\n' && r[i + 2] == '\r' && r[i + 3] == '\n')
            return i + 4;
    for (i = 0; i + 2 <= n; i++)
        if (r[i] == '\n' && r[i + 1] == '\n')
            return i + 2;
    return -1;
}

int main(int argc, char **argv)
{
    const char *env = getenv("OLLAMA_HOST");
    const char *hostport = (env && env[0]) ? env : ASK_DEF_HOST;
    const char *model = ASK_DEF_MODEL;
    char prompt[512];
    int i, plen = 0, blen, reqlen, total = 0, sent = 0, bstart, rlen, wlen;

    prompt[0] = '\0';
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-H") == 0 && i + 1 < argc) {
            hostport = argv[++i];
        } else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            model = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else {
            int k;
            if (plen > 0 && plen < (int)sizeof prompt - 1)
                prompt[plen++] = ' ';
            for (k = 0; argv[i][k] && plen < (int)sizeof prompt - 1; k++)
                prompt[plen++] = argv[i][k];
        }
    }
    prompt[plen] = '\0';
    if (plen == 0) {
        usage();
        return 2;
    }

    blen = ask_request(model, prompt, body, (int)sizeof body);
    if (blen < 0) {
        tf_puts(2, "ask: prompt too long\n");
        return 2;
    }
    reqlen = build_request(hostport, body, blen);
    if (reqlen < 0) {
        tf_puts(2, "ask: request too long\n");
        return 2;
    }

    if (ask_connect(hostport) < 0) {
        tf_puts(2, "ask: cannot reach ");
        tf_puts(2, hostport);
        tf_nl(2);
        return 1;
    }
    while (sent < reqlen) {
        int w = net_write(req + sent, (unsigned)(reqlen - sent));
        if (w <= 0)
            break;
        sent += w;
    }
    net_shutdown_write();
    while (total < ASK_RESP_MAX - 1) {
        int r = net_read(resp + total, (unsigned)(ASK_RESP_MAX - 1 - total));
        if (r <= 0)
            break;
        total += r;
    }
    resp[total] = '\0';
    /* A2-728: a reply that exactly fills resp is indistinguishable from
     * one that merely ended there. One probe byte past the cap tells
     * which: without it an oversized reply (or oversized headers pushing
     * the body out) silently truncated mid-JSON. */
    if (total >= ASK_RESP_MAX - 1) {
        char extra;
        if (net_read(&extra, 1) > 0) {
            tf_puts(2, "ask: note: reply truncated, buffer full at ");
            tf_u32(2, (unsigned long)total);
            tf_puts(2, " bytes\n");
        }
    }
    net_close();

    bstart = body_start(resp, total);
    if (bstart < 0) {
        tf_puts(2, "ask: malformed HTTP reply\n");
        return 1;
    }
    rlen = ask_response(resp + bstart, total - bstart, text, (int)sizeof text);
    if (rlen < 0) {
        tf_puts(2, "ask: no response in reply\n");
        return 1;
    }
    wlen = ask_wrap(text, rlen, ASK_COLS, wrapped, (int)sizeof wrapped);
    if (wlen < 0) {
        wlen = rlen;
        memcpy(wrapped, text, (unsigned)rlen + 1u);
    }
    if (wlen > 0)
        (void)write(1, wrapped, (unsigned)wlen);
    tf_nl(1);
    return 0;
}
