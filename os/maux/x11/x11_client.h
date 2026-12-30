/* x11_client.h -- the libx11-lite transport and connection state (A2-666).
 *
 * One connection, one socket, no allocation. On the Apple the transport is the
 * maux gateway (net_open("tcp://host:port") and net_read/net_write/net_poll);
 * the host build (-DX11_HOST) uses a plain POSIX socket instead, which is what
 * lets the test suite speak the real protocol bytes to a loopback mock server.
 */
#ifndef MAUX_X11_CLIENT_H
#define MAUX_X11_CLIENT_H

#include "x11_proto.h"

struct x11_conn {
    int fd;                     /* net handle (target) or socket (host) */
    struct x11_setup setup;
    uint32_t next_id;           /* 32-bit: Xwayland's id_base is 0x00400000 (A2-678) */
    unsigned screen_w, screen_h;
    int connected;
};

/* Connect, do the setup handshake and fill c->setup. Returns 0 on success, -1
 * with a message in err (when given). authname/auth may be NULL/empty for the
 * no-auth case. */
int x11_connect(struct x11_conn *c, const char *display, const char *authname,
                const unsigned char *auth, int authlen, char *err, int errcap);

/* Write a whole request (built by the x11_req_* helpers). Returns the bytes
 * written or -1. */
int x11_write(struct x11_conn *c, const unsigned char *req, int len);

/* Wait up to timeout_ms for one event. Returns 1 and fills ev, 0 on timeout,
 * -1 when the connection closed or failed. */
int x11_read_event(struct x11_conn *c, struct x11_event *ev, int timeout_ms);

/* Query before mapping a window, while no asynchronous events are pending. */
int x11_keyboard_map(struct x11_conn *c, uint16_t map[256][2]);

/* A2-1256: the name a font is opened under is limited by the OpenFont
 * request buffer (12 fixed bytes + the name padded to a 4-byte unit).
 * "fixed" is the default; a longer, more readable font can be named
 * without growing the any-function stack frame. */
#define X11_FONT_NAME_MAX 64
int x11_fixed_font(struct x11_conn *c, uint32_t font, const char *name,
                   unsigned char namelen, unsigned *width,
                   unsigned *height, unsigned *ascent);
/* A2-1470: AllocColor on the default colormap (16-bit RGB). Returns the
 * pixel, or (uint32_t)-1. Call before mapping a window (no events yet). */
uint32_t x11_alloc_color(struct x11_conn *c, unsigned red, unsigned green, unsigned blue);
void x11_close(struct x11_conn *c);

/* The next free resource id, from the server's base/mask. 32-bit: a server
 * resource id (and id_base) does not fit a 16-bit unsigned on the 6502. */
uint32_t x11_new_id(struct x11_conn *c);

/* A convenience: build+send one request in one call. */
int x11_send_buf(struct x11_conn *c, const unsigned char *req, int len);

/* ---- batched frames (A2-894) ----
 * A dashboard frame is several requests (a rectangle, some text lines, a
 * sparkline). Building each one into its own buffer and sending it on its own
 * costs one gateway round-trip per request; appending them to one contiguous
 * buffer and sending that once costs one round-trip per frame. */
struct x11_batch {
    unsigned char *buf;
    int cap;
    int len;
    int count;                  /* requests packed so far */
};

void x11_batch_init(struct x11_batch *b, unsigned char *buf, int cap);
/* Append one built request. Returns 0, or -1 when it would not fit. */
int x11_batch_add(struct x11_batch *b, const unsigned char *req, int len);
/* Send the whole frame with a single transport write. Returns the bytes sent. */
int x11_batch_send(struct x11_conn *c, struct x11_batch *b);

#ifdef X11_HOST
/* The host suite counts transport writes to prove batching (A2-894). */
extern int x11_write_calls;
#endif

#endif /* MAUX_X11_CLIENT_H */
