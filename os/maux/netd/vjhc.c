/* vjhc.c -- RFC 1144 Van Jacobson header compression (A2-661).
 *
 * Ported from internal/vjhc/vjhc.go so the two are byte-exact. Everything is
 * fixed-size and stack-light: the only buffers are the caller's packets and
 * the slot array in the caller's structures.
 */
#include "vjhc.h"

#ifdef A2_CHECKSUM_ASM
#define ip_checksum ip_checksum_ref
#endif
uint16_t ip_checksum(const unsigned char *p, int len)
{
    uint32_t s = 0;
    int i;

    for (i = 0; i + 1 < len; i += 2)
        s += ((uint32_t)p[i] << 8) | (uint32_t)p[i + 1];
    if (i < len)
        s += (uint32_t)p[i] << 8;
    while (s >> 16)
        s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)~s;
}
#ifdef A2_CHECKSUM_ASM
#undef ip_checksum
#endif

static uint16_t be16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void put16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)v;
}

static uint32_t be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static void add32(unsigned char *p, uint32_t v)
{
    put32(p, be32(p) + v);
}

static int ihl(const unsigned char *p) { return (int)(p[0] & 0x0F) * 4; }
static int thl(const unsigned char *t) { return (int)(t[12] >> 4) * 4; }

static int same_conn(const unsigned char *a, const unsigned char *b)
{
    int ia = ihl(a), ib = ihl(b), i;

    for (i = 12; i < 20; i++)
        if (a[i] != b[i])
            return 0;
    for (i = 0; i < 4; i++)
        if (a[ia + i] != b[ib + i])
            return 0;
    return 1;
}

void vjhc_comp_init(vjhc_comp *c)
{
    int i;
    for (i = 0; i < VJHC_SLOTS; i++) {
        c->slots[i].valid = 0;
        c->slots[i].hdrlen = 0;
    }
    c->last_sent = 0;
    c->slot_ids = 0;
}

void vjhc_decomp_init(vjhc_decomp *d)
{
    int i;
    for (i = 0; i < VJHC_SLOTS; i++) {
        d->slots[i].valid = 0;
        d->slots[i].hdrlen = 0;
    }
    d->last = 0;
    d->toss = 0;
}

static int victim(const vjhc_comp *c)
{
    int i;

    for (i = 0; i < VJHC_SLOTS; i++)
        if (!c->slots[i].valid)
            return i;
    return (c->last_sent + 1) % VJHC_SLOTS;
}

static int uncompressed(vjhc_comp *c, int s, const unsigned char *p, int hdrlen,
                        unsigned char type[1], int cap)
{
    if (hdrlen > VJHC_HDR_MAX)
        hdrlen = VJHC_HDR_MAX;
    for (int i = 0; i < hdrlen; i++)
        c->slots[s].hdr[i] = p[i];
    c->slots[s].hdrlen = (unsigned char)hdrlen;
    c->slots[s].valid = 1;
    c->last_sent = s;
    if (cap < hdrlen)
        return -1;
    type[0] = VJHC_TYPE_UNCOMPRESSED_TCP;
    return 0;   /* the caller copies and patches the protocol byte */
}

int vjhc_compress(vjhc_comp *c, const unsigned char *p, int len,
                  unsigned char *type, unsigned char *out, int cap)
{
    int ip, th, s, i, hdrlen, olddata;
    int nout = 0;
    unsigned char changes = 0;
    unsigned char head[16];
    int headlen = 0;
    uint32_t ds, da, dw;
    uint16_t did;
    unsigned char flags;
    const unsigned char *tcp, *otcp, *o;
    int oip, oth;
    int pure_ack_new_data = 0;

    if (len < 40 || (p[0] >> 4) != 4 || p[9] != 6) {
        if (cap < len)
            return -1;
        for (i = 0; i < len; i++)
            out[i] = p[i];
        *type = VJHC_TYPE_IP;
        return len;
    }
    ip = ihl(p);
    if (ip < 20 || len < ip + 20) {
        if (cap < len)
            return -1;
        for (i = 0; i < len; i++)
            out[i] = p[i];
        *type = VJHC_TYPE_IP;
        return len;
    }
    tcp = p + ip;
    th = thl(tcp);
    flags = tcp[13];
    if ((be16(p + 6) & 0x3FFF) != 0 || (flags & 0x07) != 0 ||
        (flags & 0x10) == 0 || len < ip + th) {
        if (cap < len)
            return -1;
        for (i = 0; i < len; i++)
            out[i] = p[i];
        *type = VJHC_TYPE_IP;
        return len;
    }
    hdrlen = ip + th;
    s = -1;
    for (i = 0; i < VJHC_SLOTS; i++) {
        if (c->slots[i].valid && c->slots[i].hdrlen &&
            same_conn(c->slots[i].hdr, p)) {
            s = i;
            break;
        }
    }
    if (s < 0) {
        s = victim(c);
        if (uncompressed(c, s, p, hdrlen, type, cap) < 0)
            return -1;
        if (cap < len)
            return -1;
        for (i = 0; i < len; i++)
            out[i] = p[i];
        out[9] = (unsigned char)s;
        return len;
    }
    o = c->slots[s].hdr;
    oip = ihl(o);
    otcp = o + oip;
    oth = thl(otcp);
    /* Anything unusual changed: send uncompressed (RFC 1144 3.2.3). */
    if (ip != oip || th != oth ||
        p[0] != o[0] || p[1] != o[1] ||
        p[6] != o[6] || p[7] != o[7] || p[8] != o[8] ||
        cap < 0) {
        goto send_uncompressed;
    }
    for (i = 20; i < ip; i++)
        if (p[i] != o[i])
            goto send_uncompressed;
    for (i = 20; i < th; i++)
        if (tcp[i] != otcp[i])
            goto send_uncompressed;

    if (flags & 0x20) {              /* URG */
        changes |= VJHC_NEW_U;
        head[headlen++] = tcp[18];
        head[headlen++] = tcp[19];
    } else if (tcp[18] != otcp[18] || tcp[19] != otcp[19]) {
        goto send_uncompressed;
    }
    {
        uint16_t d16 = (uint16_t)(be16(tcp + 14) - be16(otcp + 14));
        dw = (uint32_t)d16;
        if (dw != 0) {
            if (dw > 0xFFFFu)
                goto send_uncompressed;
            changes |= VJHC_NEW_W;
            goto put_w;
        }
        goto after_w;
put_w:
        if (dw >= 1 && dw <= 255)
            head[headlen++] = (unsigned char)dw;
        else {
            head[headlen++] = 0;
            head[headlen++] = (unsigned char)(dw >> 8);
            head[headlen++] = (unsigned char)dw;
        }
    }
after_w:
    da = be32(tcp + 8) - be32(otcp + 8);
    if (da != 0) {
        if (da > 0xFFFFu)
            goto send_uncompressed;
        changes |= VJHC_NEW_A;
        if (da >= 1 && da <= 255)
            head[headlen++] = (unsigned char)da;
        else {
            head[headlen++] = 0;
            head[headlen++] = (unsigned char)(da >> 8);
            head[headlen++] = (unsigned char)da;
        }
    }
    ds = be32(tcp + 4) - be32(otcp + 4);
    if (ds != 0) {
        if (ds > 0xFFFFu)
            goto send_uncompressed;
        changes |= VJHC_NEW_S;
        if (ds >= 1 && ds <= 255)
            head[headlen++] = (unsigned char)ds;
        else {
            head[headlen++] = 0;
            head[headlen++] = (unsigned char)(ds >> 8);
            head[headlen++] = (unsigned char)ds;
        }
    }
    olddata = (int)be16(o + 2) - (oip + oth);
    switch (changes) {
    case 0:
        /* Nothing changed: a duplicate ACK or a retransmission. RFC sends
         * these uncompressed so the receiver resynchronises -- unless this is
         * new data after a pure ACK, which stays compressed. */
        if (be16(p + 2) != be16(o + 2) && olddata == 0)
            pure_ack_new_data = 1;
        else
            goto send_uncompressed;
        break;
    case VJHC_SPECIAL_I:
    case VJHC_SPECIAL_D:
        goto send_uncompressed;
    case (VJHC_NEW_S | VJHC_NEW_A):
        if (ds == da && (int)ds == olddata) {
            changes = VJHC_SPECIAL_I;
            headlen = 0;
        }
        break;
    case VJHC_NEW_S:
        if ((int)ds == olddata) {
            changes = VJHC_SPECIAL_D;
            headlen = 0;
        }
        break;
    default:
        break;
    }
    (void)pure_ack_new_data;
    did = (uint16_t)(be16(p + 4) - be16(o + 4));
    if (did != 1) {
        uint32_t dv = (uint32_t)did;
        changes |= VJHC_NEW_I;
        if (dv >= 1 && dv <= 255)
            head[headlen++] = (unsigned char)dv;
        else {
            head[headlen++] = 0;
            head[headlen++] = (unsigned char)(dv >> 8);
            head[headlen++] = (unsigned char)dv;
        }
    }
    if (flags & 0x08)              /* PSH */
        changes |= VJHC_NEW_P;
    for (i = 0; i < hdrlen; i++)
        c->slots[s].hdr[i] = p[i];
    c->slots[s].hdrlen = (unsigned char)hdrlen;
    c->slots[s].valid = 1;

    if (cap < 1)
        return -1;
    out[nout++] = changes;
    if (s != c->last_sent || c->slot_ids) {
        out[0] |= VJHC_NEW_C;
        if (cap < nout + 1)
            return -1;
        out[nout++] = (unsigned char)s;
        c->last_sent = s;
    }
    if (cap < nout + 2)
        return -1;
    out[nout++] = tcp[16];
    out[nout++] = tcp[17];
    for (i = 0; i < headlen; i++) {
        if (cap < nout + 1)
            return -1;
        /* the delta bytes were written into head[] in wire order already */
        out[nout++] = head[i];
    }
    if (cap < nout + (len - hdrlen))
        return -1;
    for (i = hdrlen; i < len; i++)
        out[nout++] = p[i];
    *type = VJHC_TYPE_COMPRESSED_TCP;
    return nout;

send_uncompressed:
    if (uncompressed(c, s, p, hdrlen, type, cap) < 0)
        return -1;
    if (cap < len)
        return -1;
    for (i = 0; i < len; i++)
        out[i] = p[i];
    out[9] = (unsigned char)s;
    return len;
}

void vjhc_link_error(vjhc_decomp *d) { d->toss = 1; }

int vjhc_decompress(vjhc_decomp *d, unsigned char type, const unsigned char *b,
                    int len, unsigned char *out, int cap)
{
    int i = 1, s, ip, th, j;
    unsigned char ch;
    vjhc_slot *st;
    unsigned char *h;
    uint32_t olddata;
    uint32_t v;
    uint16_t id;
    int outlen;

    if (type == VJHC_TYPE_IP) {
        if (cap < len)
            return -3;
        for (j = 0; j < len; j++)
            out[j] = b[j];
        return len;
    }
    if (type == VJHC_TYPE_UNCOMPRESSED_TCP) {
        if (len < 40 || (int)b[9] >= VJHC_SLOTS) {
            d->toss = 1;
            return VJHC_ERR_BAD;
        }
        s = (int)b[9];
        if (cap < len)
            return -3;
        for (j = 0; j < len; j++)
            out[j] = b[j];
        out[9] = 6;
        {
            /* A2-667: a hostile peer can lie about IHL/THL. Reading the TCP
             * data-offset field past the packet end is an OOB read (and the
             * Go oracle panics on the same bytes), so validate first. */
            int ip = ihl(out), th, hl;
            if (ip < 20 || len < ip + 14) {
                d->toss = 1;
                return VJHC_ERR_BAD;
            }
            th = thl(out + ip);
            if (th < 20 || len < ip + th) {
                d->toss = 1;
                return VJHC_ERR_BAD;
            }
            hl = ip + th;
            if (hl > VJHC_HDR_MAX)
                hl = VJHC_HDR_MAX;
            for (j = 0; j < hl; j++)
                d->slots[s].hdr[j] = out[j];
            d->slots[s].hdrlen = (unsigned char)hl;
            d->slots[s].valid = 1;
        }
        d->last = s;
        d->toss = 0;
        return len;
    }
    if (type != VJHC_TYPE_COMPRESSED_TCP) {
        d->toss = 1;
        return VJHC_ERR_BAD;
    }
    if (len < 3) {
        d->toss = 1;
        return VJHC_ERR_BAD;
    }
    ch = b[0];
    if (ch & VJHC_NEW_C) {
        if ((int)b[1] >= VJHC_SLOTS) {
            d->toss = 1;
            return VJHC_ERR_BAD;
        }
        d->last = (int)b[1];
        d->toss = 0;
        i = 2;
    }
    if (d->toss)
        return VJHC_ERR_TOSS;
    st = &d->slots[d->last];
    if (!st->valid) {
        d->toss = 1;
        return VJHC_ERR_BAD;
    }
    h = st->hdr;
    ip = ihl(h);
    th = thl(h + ip);
    if (len < i + 2) {
        d->toss = 1;
        return VJHC_ERR_BAD;
    }
    h[ip + 16] = b[i];
    h[ip + 17] = b[i + 1];
    i += 2;

/* get(): one byte when non-zero, else three (0, hi, lo) */
#define GET_U32(dst)                                                          \
    do {                                                                      \
        if (i >= len) { d->toss = 1; return VJHC_ERR_BAD; }                   \
        if (b[i] != 0) { (dst) = (uint32_t)b[i]; i++; }                       \
        else {                                                                \
            if (i + 2 >= len) { d->toss = 1; return VJHC_ERR_BAD; }           \
            (dst) = ((uint32_t)b[i + 1] << 8) | (uint32_t)b[i + 2];           \
            i += 3;                                                           \
        }                                                                     \
    } while (0)

    olddata = (uint32_t)((int)be16(h + 2) - (ip + th));
    if (ch & VJHC_NEW_P)
        h[ip + 13] |= 0x08;
    else
        h[ip + 13] &= (unsigned char)~0x08;
    switch (ch & VJHC_SPECIAL_MASK) {
    case VJHC_SPECIAL_I:
        add32(h + ip + 4, olddata);
        add32(h + ip + 8, olddata);
        break;
    case VJHC_SPECIAL_D:
        add32(h + ip + 4, olddata);
        break;
    default:
        if (ch & VJHC_NEW_U) {
            if (i + 1 >= len)
                return VJHC_ERR_BAD;
            h[ip + 18] = b[i];
            h[ip + 19] = b[i + 1];
            i += 2;
            h[ip + 13] |= 0x20;
        } else {
            h[ip + 13] &= (unsigned char)~0x20;
        }
        if (ch & VJHC_NEW_W) {
            GET_U32(v);
            put16(h + ip + 14, (uint16_t)(be16(h + ip + 14) + (uint16_t)v));
        }
        if (ch & VJHC_NEW_A) {
            GET_U32(v);
            add32(h + ip + 8, v);
        }
        if (ch & VJHC_NEW_S) {
            GET_U32(v);
            add32(h + ip + 4, v);
        }
        break;
    }
    id = 1;
    if (ch & VJHC_NEW_I) {
        GET_U32(v);
        id = (uint16_t)v;
    }
    put16(h + 4, (uint16_t)(be16(h + 4) + id));
    if (len < i)
        i = len;
    outlen = ip + th + (len - i);
    if (cap < outlen)
        return -3;
    for (j = 0; j < ip + th; j++)
        out[j] = h[j];
    for (j = i; j < len; j++)
        out[ip + th + (j - i)] = b[j];
    put16(out + 2, (uint16_t)outlen);
    out[10] = 0;
    out[11] = 0;
    put16(out + 10, ip_checksum(out, ip));
    return outlen;
}
