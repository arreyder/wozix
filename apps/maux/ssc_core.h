/* ssc_core.h -- Super Serial Card (6551 ACIA) line settings, shared by stty
 * and getty (A2-876). No I/O of its own: registers are reached through the
 * caller's accessor, so all of it runs in host tests.
 *
 * Registers from base $C088 + slot*16:  +0 data, +1 status, +2 command,
 * +3 control. Reading +0 consumes a received byte, reading +1 clears the
 * interrupt flag and writing +1 resets the chip, so only +2 and +3 are ever
 * read or written here. */
#ifndef MAUX_SSC_CORE_H
#define MAUX_SSC_CORE_H

#define SSC_REG_COMMAND 2
#define SSC_REG_CONTROL 3
#define SSC_CTL_BRG     0x10    /* receiver clock from the baud generator */
#define SSC_CMD_DTR     0x01
#define SSC_CMD_IRD     0x02    /* receive interrupt DISABLED */
/* DTR on, receive interrupt ON, transmit interrupt off, no echo: bits
 * 0-4 of the command register. This is the kernel ttyS0 driver's own
 * SER_CMD_ON value: userland programs the line in the kernel's
 * interrupt mode and never takes the ACIA polled, so kernel RX keeps
 * working underneath (A2-1252). */
#define SSC_CMD_IRQ_ON  0x09

struct ssc_line {
    unsigned long baud;         /* 50..19200 or 115200; 0 = external clock */
    unsigned char bits;         /* 5..8 */
    char parity;                /* 'n' 'o' 'e' 'm' 's' */
    unsigned char stop;         /* 1 or 2 */
};

/* control bits 3-0, by code. Code 0 is 16x the external clock, which on the
 * SSC's 1.8432 MHz crystal gives 115200. */
static const unsigned long ssc_bauds[16] = {
    115200UL, 50, 75, 109, 134, 150, 300, 600,
    1200, 1800, 2400, 3600, 4800, 7200, 9600, 19200
};

/* "9600" -> the control code 0..15, or -1. 110 and 135 name 109.92, 134.58 */
static int ssc_baud_code(const char *s)
{
    unsigned long v = 0;
    unsigned char i;

    if (!*s)
        return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > 100000UL)
            return -1;
        v = v * 10 + (unsigned long)(*s - '0');
    }
    if (v == 110)
        v = 109;
    if (v == 135)
        v = 134;
    for (i = 0; i < 16; i++)
        if (ssc_bauds[i] == v)
            return i;
    return -1;
}

/* "8n1", "7E1", "8n2" -> *l's bits/parity/stop. 0 on success, -1 if bad. */
static int ssc_framing(const char *s, struct ssc_line *l)
{
    char p;

    if (!s[0] || !s[1] || !s[2] || s[3])
        return -1;
    if (s[0] < '5' || s[0] > '8')
        return -1;
    p = s[1] | 0x20;
    if (p != 'n' && p != 'o' && p != 'e' && p != 'm' && p != 's')
        return -1;
    if (s[2] != '1' && s[2] != '2')
        return -1;
    l->bits = (unsigned char)(s[0] - '0');
    l->parity = p;
    l->stop = (unsigned char)(s[2] - '0');
    return 0;
}

/* Control register for a framing and a baud code. */
static unsigned char ssc_control(const struct ssc_line *l, unsigned char code)
{
    unsigned char c = (unsigned char)(SSC_CTL_BRG | (code & 0x0F));

    c |= (unsigned char)((8 - l->bits) << 5);
    if (l->stop == 2)
        c |= 0x80;
    return c;
}

/* Command bits 7-5 (parity) over the low five bits of `low`. */
static unsigned char ssc_command(const struct ssc_line *l, unsigned char low)
{
    unsigned char mode;

    switch (l->parity) {
    case 'o': mode = 0x20; break;
    case 'e': mode = 0x60; break;
    case 'm': mode = 0xA0; break;
    case 's': mode = 0xE0; break;
    default:  mode = 0x00; break;
    }
    return (unsigned char)(mode | (low & 0x1F));
}

/* Register values -> line settings. */
static void ssc_decode(unsigned char command, unsigned char control,
                       struct ssc_line *l)
{
    l->baud = (control & SSC_CTL_BRG) ? ssc_bauds[control & 0x0F] : 0;
    l->bits = (unsigned char)(8 - ((control >> 5) & 3));
    l->stop = (control & 0x80) ? 2 : 1;
    if (!(command & 0x20))
        l->parity = 'n';
    else
        l->parity = "oems"[command >> 6];
}

/* The kernel's own test for a Super Serial Card, over its slot ROM. */
static int ssc_rom_matches(unsigned char c05, unsigned char c07,
                           unsigned char c0b, unsigned char c0c)
{
    return c05 == 0x38 && c07 == 0x18 && c0b == 0x01 && c0c == 0x31;
}

/* Ownership of the line is NOT readable from the 6551 command
 * register (A2-1252): the kernel's interrupt-mode ttyS0 driver runs
 * with the RX-IRQ bit enabled ($09/$01) whether or not netd or
 * pppnetd is running, so the old DTR-and-IRQ-on heuristic refused
 * getty on a free line. The owner is a live process: ssc_net_holder()
 * in ssc_slot.h scans the process table for netd/pppnetd. */

#endif
