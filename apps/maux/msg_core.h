/* msg_core.h -- what write and wall say, and to whom (A2-896). Pure, so a
 * host test holds it to the same answers. */
#ifndef MAUX_MSG_CORE_H
#define MAUX_MSG_CORE_H

#include <string.h>

/* The header of a message: CR LF, "Message from NAME@LINE" and the time of day
 * (UTC, when there is a clock), then CR LF. Returns its length, 0 if it does
 * not fit in cap. */
static int msg_header(char *out, int cap, const char *from, const char *line,
                      unsigned long when)
{
    int n = 0;
    const char *s;

    if (cap < 64)
        return 0;
    out[n++] = '\r';
    out[n++] = '\n';
    for (s = "Message from "; *s; s++)
        out[n++] = *s;
    for (s = from; *s && n < 40; s++)
        out[n++] = *s;
    out[n++] = '@';
    for (s = line; *s && n < 52; s++)
        out[n++] = *s;
    if (when) {
        unsigned long m = when / 60 % 1440;

        out[n++] = ' ';
        out[n++] = 'a';
        out[n++] = 't';
        out[n++] = ' ';
        out[n++] = (char)('0' + m / 600);
        out[n++] = (char)('0' + m / 60 % 10);
        out[n++] = ':';
        out[n++] = (char)('0' + m % 60 / 10);
        out[n++] = (char)('0' + m % 10);
    }
    out[n++] = '\r';
    out[n++] = '\n';
    return n;
}

/* One line of text to a terminal: its characters (7-bit, no control
 * characters but TAB), then CR LF. A line is cut at max-3 characters. Returns
 * the length. */
static int msg_line(char *out, int max, const char *text, int len)
{
    int n = 0, i;

    for (i = 0; i < len && n < max - 3; i++) {
        unsigned char c = (unsigned char)text[i] & 0x7F;

        if (c == '\n' || c == '\r')
            break;
        out[n++] = c == '\t' || (c >= ' ' && c != 0x7F) ? (char)c : '?';
    }
    out[n++] = '\r';
    out[n++] = '\n';
    return n;
}

/* A terminal name that is one of ours: "tty" and 1-5 letters or digits. It is
 * made into /dev/NAME, so nothing else may get through. */
static int msg_line_ok(const char *line)
{
    int i;

    if (strncmp(line, "tty", 3) || !line[3])
        return 0;
    for (i = 3; line[i]; i++)
        if (!((line[i] >= '0' && line[i] <= '9') ||
              (line[i] >= 'a' && line[i] <= 'z')) || i > 8)
            return 0;
    return 1;
}

/* May the sender write to a terminal whose owner said mesg n (nomsg)? Root
 * may. */
static int msg_allowed(int nomsg, int sender_is_root)
{
    return sender_is_root || !nomsg;
}

#endif
