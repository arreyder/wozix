/* pty_relay_core.h -- wire <-> kernel-PTY-master byte discipline
 * (A2-1383, Step 2 of P1-FIRSTCLASS-REMOTE-TERMINALS-PTYS), pure so
 * it runs in host tests.
 *
 * The kernel master-write discipline (A2-1381, bank1_pty.inc) is
 * not plain pass-through:
 *   - a line commits on byte $8D (maux CR) or on LF ($0A);
 *   - ^C (03), ^D (04) and erase (08/7F) are recognised ONLY as the
 *     plain control bytes -- $83/$84 would be ordinary data;
 *   - in canonical mode slave reads only see committed bytes.
 * Wire input (telnet socket, X11 keysym output, serial line) is
 * 7-bit ASCII where Enter arrives as CR, LF or CR LF. pr_to_master
 * folds every line ending to the single commit byte $8D, keeps the
 * control bytes plain so the kernel can signal/EOF/erase, drops
 * NULs, and passes everything else (printables, TAB, ESC sequences
 * for raw-mode apps) through untouched. Echo is the kernel's job
 * (canonical ECHO paints accepted bytes back to the master); this
 * transform never invents echo bytes, so a raw-mode child that
 * echoes itself (msh's editor) does not double-echo.
 *
 * Slave output comes back as maux text (bit 7 set, CR = $8D as the
 * newline). pr_to_wire folds it to 7-bit text with '\n' ends --
 * the same fold inetd's untext() always did for pipe children --
 * so callers add their own framing (telnet CRLF escape, serial
 * CR LF via getty_core, or the a2xterm grid's & 0x7F). */
#ifndef MAUX_PTY_RELAY_CORE_H
#define MAUX_PTY_RELAY_CORE_H

struct pr_state {
    unsigned char in_cr;    /* wire side: last byte was CR (swallow its LF) */
    unsigned char out_cr;   /* slave side: last byte was CR (swallow its LF) */
};

/* Wire -> PTY master. out must hold n bytes. Returns bytes produced.
 * CR, LF and CR LF each become one $8D commit byte; the LF of a
 * CR LF pair is absorbed even across chunk boundaries. */
static __attribute__((unused)) unsigned pr_to_master(struct pr_state *s, const unsigned char *in,
                             unsigned n, unsigned char *out)
{
    unsigned i, m = 0;

    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)(in[i] & 0x7F);

        if (c == '\n' && s->in_cr) {
            s->in_cr = 0;
            continue;
        }
        s->in_cr = (c == '\r');
        if (!c)
            continue;
        if (c == '\r' || c == '\n')
            out[m++] = 0x8D;            /* the kernel's commit byte */
        else
            out[m++] = c;               /* ^C/^D/erase stay plain */
    }
    return m;
}

/* PTY slave (maux text) -> 7-bit wire text. out must hold n bytes.
 * CR and LF both become '\n'; a CR LF pair is one line end and
 * consecutive LFs stay separate blank lines (only the LF after a CR is
 * folded, matching getty_core/inetd untext); NULs drop. High bits are
 * masked, as getty_core/inetd untext always did. */
static __attribute__((unused)) unsigned pr_to_wire(struct pr_state *s, const unsigned char *in,
                           unsigned n, unsigned char *out)
{
    unsigned i, m = 0;

    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)(in[i] & 0x7F);

        if (c == '\n' && s->out_cr) {
            s->out_cr = 0;
            continue;
        }
        s->out_cr = (c == '\r');
        if (c == '\r' || c == '\n')
            out[m++] = '\n';
        else if (c)
            out[m++] = c;
    }
    return m;
}

#endif
