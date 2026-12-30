/* getty_core.h -- getty's line discipline (A2-876), pure so it runs in
 * host tests.
 *
 * Programs read and write "maux text" on fds 0-2: ASCII with bit 7 set and
 * CR as newline. A serial terminal wants 7-bit ASCII with CR LF. getty sits
 * between them. */
#ifndef MAUX_GETTY_CORE_H
#define MAUX_GETTY_CORE_H

struct gt_state {
    unsigned char out_cr;       /* the last byte sent was a newline from CR */
    unsigned char in_cr;        /* the last byte received was CR */
};

/* Program -> terminal. out must hold 2*n. Returns bytes produced. A CR or
 * an LF becomes CR LF; the LF of a CR LF pair is absorbed. */
static unsigned gt_to_line(struct gt_state *s, const unsigned char *in,
                           unsigned n, unsigned char *out)
{
    unsigned i, m = 0;

    for (i = 0; i < n; i++) {
        unsigned char c = in[i] & 0x7F;

        if (c == '\n' && s->out_cr) {
            s->out_cr = 0;
            continue;
        }
        s->out_cr = (c == '\r');
        if (c == '\r' || c == '\n') {
            out[m++] = '\r';
            out[m++] = '\n';
        } else if (c) {
            out[m++] = c;
        }
    }
    return m;
}

/* Terminal -> program. out must hold n. Returns bytes produced. Enter
 * (CR, LF or CR LF) becomes one maux CR; DEL becomes backspace; NUL is
 * dropped. */
static unsigned gt_from_line(struct gt_state *s, const unsigned char *in,
                             unsigned n, unsigned char *out)
{
    unsigned i, m = 0;

    for (i = 0; i < n; i++) {
        unsigned char c = in[i] & 0x7F;

        if (c == '\n' && s->in_cr) {
            s->in_cr = 0;
            continue;
        }
        s->in_cr = (c == '\r');
        if (!c)
            continue;
        if (c == '\n')
            c = '\r';
        else if (c == 0x7F)
            c = 0x08;
        out[m++] = c | 0x80;
    }
    return m;
}

#endif
