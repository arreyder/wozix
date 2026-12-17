/* cogsctl_core.h -- pure logic for /bin/cogsctl (A2CoGS), A2-1360.
 *
 * No maux SDK and no hardware access: the frame parsing, request building,
 * RSSI meter and secret-line reading compile unchanged under mos-maux-clang
 * and a host gcc, so cogsctl_host_test.c can check every new subcommand's
 * wire contract without a card or an emulator. The opcodes and reply layouts
 * are docs/hardware/a2cogs/techref.md.
 */
#ifndef COGSCTL_CORE_H
#define COGSCTL_CORE_H

#include <stddef.h>
#include <string.h>

/* Host-to-card opcodes (techref.md "Command summary"). The reply opcode is
 * the command opcode with bit 7 set. */
enum {
    COGS_OP_PING      = 0x00,
    COGS_OP_STATUS    = 0x01,
    COGS_OP_WIFI_SCAN = 0x02,
    COGS_OP_WIFI_JOIN = 0x03,
    COGS_OP_WIFI_SAVE = 0x04,
    COGS_OP_TIME      = 0x05,
    COGS_OP_NETINFO   = 0x08,
    COGS_OP_TLS_INFO  = 0x09,
    COGS_OP_CARD_INFO = 0x0A,
    COGS_OP_LOCALTIME = 0x0F,
    COGS_OP_HASH      = 0x30,
    COGS_OP_RANDOM    = 0x31
};

#define COGS_SSID_MAX   32
#define COGS_SCAN_MAX   64
#define COGS_PSK_MAX    63
#define COGS_HASH_MAX   2045           /* a whole host-to-card frame is 2048 */

/* The most payload a WIFI_SCAN reply can carry: count plus 64 records of
 * rssi+auth+ssid_len+32-byte ssid. A larger reply is refused, not truncated. */
#define COGS_SCAN_BUF   (1 + COGS_SCAN_MAX * (3 + COGS_SSID_MAX))

/* One scanned network, strongest first after cogs_scan_parse. */
struct cogs_scan_net {
    int rssi;                                   /* dBm, signed */
    unsigned char auth;                         /* 0 open, 1 secured */
    unsigned char ssid_len;
    char ssid[COGS_SSID_MAX + 1];               /* NUL terminated */
};

/* Parse a WIFI_SCAN reply payload (count byte, then records). Sorts by RSSI
 * descending (stable). Returns the number of networks stored, or -1 when the
 * payload is malformed (a record runs past the end, an ssid_len is 0 or > 32,
 * or count exceeds max). */
static inline int cogs_scan_parse(const unsigned char *p, unsigned len,
                                  struct cogs_scan_net *nets, unsigned max)
{
    unsigned count, i, pos = 1;

    if (len < 1)
        return -1;
    count = p[0];
    if (count > max)
        return -1;
    for (i = 0; i < count; i++) {
        unsigned sl;
        if (pos + 3 > len)
            return -1;
        sl = p[pos + 2];
        if (sl == 0 || sl > COGS_SSID_MAX || pos + 3 + sl > len)
            return -1;
        nets[i].rssi = (int)(signed char)p[pos];
        nets[i].auth = p[pos + 1];
        nets[i].ssid_len = (unsigned char)sl;
        memcpy(nets[i].ssid, p + pos + 3, sl);
        nets[i].ssid[sl] = '\0';
        pos += 3 + sl;
    }
    for (i = 1; i < count; i++) {               /* stable, strongest first */
        struct cogs_scan_net key = nets[i];
        unsigned j = i;
        while (j > 0 && nets[j - 1].rssi < key.rssi) {
            nets[j] = nets[j - 1];
            j--;
        }
        nets[j] = key;
    }
    return (int)count;
}

/* Signal-strength meter: 0 to 5 bars for a dBm reading. */
static inline unsigned cogs_rssi_bars(int rssi)
{
    if (rssi >= -50)
        return 5;
    if (rssi >= -60)
        return 4;
    if (rssi >= -70)
        return 3;
    if (rssi >= -80)
        return 2;
    if (rssi >= -90)
        return 1;
    return 0;
}

/* "open" or "WPA2" for the auth byte. */
static inline const char *cogs_auth_name(unsigned char auth)
{
    return auth ? "WPA2" : "open";
}

#define COGS_METER_LEN 6
/* Render bars as an ASCII meter ("###.."), NUL terminated. */
static inline void cogs_meter(unsigned bars, char *out)
{
    unsigned i;
    if (bars > 5)
        bars = 5;
    for (i = 0; i < 5; i++)
        out[i] = i < bars ? '#' : '.';
    out[5] = '\0';
}

/* Build a WIFI_JOIN/WIFI_SAVE request: ssid_len, ssid, psk_len, psk. The ssid
 * must be 1..32 bytes and the psk 0..63. Returns the payload length, or -1. */
static inline int cogs_join_build(const char *ssid, const char *psk,
                                  unsigned char *buf, unsigned cap)
{
    unsigned sl = (unsigned)strlen(ssid), pl = (unsigned)strlen(psk);

    if (sl < 1 || sl > COGS_SSID_MAX || pl > COGS_PSK_MAX)
        return -1;
    if (cap < 2 + sl + pl)
        return -1;
    buf[0] = (unsigned char)sl;
    memcpy(buf + 1, ssid, sl);
    buf[1 + sl] = (unsigned char)pl;
    if (pl)
        memcpy(buf + 2 + sl, psk, pl);
    return (int)(2 + sl + pl);
}

/* Build a HASH request for SHA-256: algo 0, data_len (LE16), data. Returns the
 * payload length, or -1 when the data or the buffer is too large. */
static inline int cogs_hash_build(const unsigned char *data, unsigned len,
                                  unsigned char *buf, unsigned cap)
{
    if (len > COGS_HASH_MAX || cap < 3 + len)
        return -1;
    buf[0] = 0;                                 /* 0: SHA-256 */
    buf[1] = (unsigned char)len;
    buf[2] = (unsigned char)(len >> 8);
    if (len)
        memcpy(buf + 3, data, len);
    return (int)(3 + len);
}

/* NETINFO reply (techref.md). The trailing link-layer fields are optional. */
struct cogs_netinfo {
    unsigned link_state;
    unsigned char ip[4], mask[4], gw[4], dns1[4], dns2[4], mac[6];
    int rssi;
    unsigned char ssid_len;
    char ssid[COGS_SSID_MAX + 1];
    unsigned ll_active, ll_mode;
    unsigned char gs_ip[4];
    int has_ll;
};
static inline int cogs_netinfo_parse(const unsigned char *p, unsigned len,
                                     struct cogs_netinfo *out)
{
    unsigned sl;

    if (len < 29)
        return -1;
    memset(out, 0, sizeof *out);
    out->link_state = p[0];
    memcpy(out->ip, p + 1, 4);
    memcpy(out->mask, p + 5, 4);
    memcpy(out->gw, p + 9, 4);
    memcpy(out->dns1, p + 13, 4);
    memcpy(out->dns2, p + 17, 4);
    memcpy(out->mac, p + 21, 6);
    out->rssi = (int)(signed char)p[27];
    sl = p[28];
    if (sl > COGS_SSID_MAX || 29 + sl > len)
        return -1;
    out->ssid_len = (unsigned char)sl;
    if (sl)
        memcpy(out->ssid, p + 29, sl);
    out->ssid[sl] = '\0';
    if (29 + sl + 6 <= len) {
        out->ll_active = p[29 + sl];
        out->ll_mode = p[30 + sl];
        memcpy(out->gs_ip, p + 31 + sl, 4);
        out->has_ll = 1;
    }
    return 0;
}

/* CARD_INFO reply: 8-byte serial, reset reason, clock Hz (LE32). */
struct cogs_cardinfo {
    unsigned char serial[8];
    unsigned reset_reason;
    unsigned long clock_hz;
};
static inline int cogs_cardinfo_parse(const unsigned char *p, unsigned len,
                                      struct cogs_cardinfo *out)
{
    if (len < 13)
        return -1;
    memcpy(out->serial, p, 8);
    out->reset_reason = p[8];
    out->clock_hz = (unsigned long)p[9] | (unsigned long)p[10] << 8 |
                    (unsigned long)p[11] << 16 | (unsigned long)p[12] << 24;
    return 0;
}

/* TLS_INFO reply: valid, verified, then three length-prefixed strings. */
struct cogs_tlsinfo {
    unsigned valid, verified;
    char version[24], cipher[64], cn[128];
};
/* Read one length-prefixed string at *pos into out. Returns 0 or -1. */
static inline int cogs_pfx(const unsigned char *p, unsigned len, unsigned *pos,
                           char *out, unsigned cap)
{
    unsigned n, start;

    if (*pos + 1 > len)
        return -1;
    n = p[*pos];
    (*pos)++;
    if (*pos + n > len)
        return -1;
    start = *pos;
    (*pos) += n;
    if (n > cap - 1)
        n = cap - 1;
    if (n)
        memcpy(out, p + start, n);
    out[n] = '\0';
    return 0;
}
static inline int cogs_tlsinfo_parse(const unsigned char *p, unsigned len,
                                     struct cogs_tlsinfo *out)
{
    unsigned pos = 2;

    if (len < 2)
        return -1;
    out->valid = p[0];
    out->verified = p[1];
    out->version[0] = out->cipher[0] = out->cn[0] = '\0';
    if (cogs_pfx(p, len, &pos, out->version, sizeof out->version))
        return -1;
    if (cogs_pfx(p, len, &pos, out->cipher, sizeof out->cipher))
        return -1;
    if (cogs_pfx(p, len, &pos, out->cn, sizeof out->cn))
        return -1;
    return 0;
}

/* TIME reply: 4 bytes, Unix epoch seconds, UTC (LE32). */
static inline int cogs_time_parse(const unsigned char *p, unsigned len,
                                  unsigned long *secs)
{
    if (len < 4)
        return -1;
    *secs = (unsigned long)p[0] | (unsigned long)p[1] << 8 |
            (unsigned long)p[2] << 16 | (unsigned long)p[3] << 24;
    return 0;
}

/* LOCALTIME reply: valid, auto, then local seconds since 1904-01-01 (LE32). */
struct cogs_localtime {
    unsigned valid, auto_sync;
    unsigned long secs1904;
};

/* Format seconds as "YYYY-MM-DD HH:MM:SS" without snprintf: the tool prints a
 * UTC and a local time and a 6502 wants no float or 64-bit here. from1904
 * subtracts the 1904-to-1970 epoch difference first (the LOCALTIME reply is
 * already local). The 1904 (ProDOS/Mac) epoch is 2082844800 seconds before
 * 1970, not the 1900/RFC-868 2208988800 (A2-1379). Returns 0, or -1 for a
 * pre-1970 1904 input. Needs 20 bytes. */
static inline void cogs_civil_from_days(long z, long *y, unsigned *m, unsigned *d)
{
    long era, yy;
    unsigned doe, yoe, doy, mp;

    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    yy = (long)yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = yy + (*m <= 2);
}
static inline int cogs_format_time(unsigned long secs, int from1904, char *out, unsigned cap)
{
    unsigned long u = secs;
    long days, rem, y;
    unsigned mo, d, hh, mi, ss, n = 0;

    if (from1904) {
        if (u < 2082844800UL)
            return -1;
        u -= 2082844800UL;
    }
    days = (long)(u / 86400UL);
    rem = (long)(u % 86400UL);
    hh = (unsigned)(rem / 3600);
    rem %= 3600;
    mi = (unsigned)(rem / 60);
    ss = (unsigned)(rem % 60);
    cogs_civil_from_days(days, &y, &mo, &d);
    if (cap < 20)
        return -1;
#define COGS_PUT(c) (out[n++] = (char)(c))
    COGS_PUT('0' + (y / 1000) % 10); COGS_PUT('0' + (y / 100) % 10);
    COGS_PUT('0' + (y / 10) % 10);   COGS_PUT('0' + y % 10);
    COGS_PUT('-');
    COGS_PUT('0' + mo / 10); COGS_PUT('0' + mo % 10);
    COGS_PUT('-');
    COGS_PUT('0' + d / 10);  COGS_PUT('0' + d % 10);
    COGS_PUT(' ');
    COGS_PUT('0' + hh / 10); COGS_PUT('0' + hh % 10);
    COGS_PUT(':');
    COGS_PUT('0' + mi / 10); COGS_PUT('0' + mi % 10);
    COGS_PUT(':');
    COGS_PUT('0' + ss / 10); COGS_PUT('0' + ss % 10);
    out[n] = '\0';
#undef COGS_PUT
    return 0;
}
static inline int cogs_localtime_parse(const unsigned char *p, unsigned len,
                                       struct cogs_localtime *out)
{
    if (len < 6)
        return -1;
    out->valid = p[0];
    out->auto_sync = p[1];
    out->secs1904 = (unsigned long)p[2] | (unsigned long)p[3] << 8 |
                    (unsigned long)p[4] << 16 | (unsigned long)p[5] << 24;
    return 0;
}

/* Read a secret line from a byte source without assuming a terminal: stops at
 * LF or CR, NUL terminates, stores at most cap-1 bytes and returns the length,
 * or -1 at EOF with nothing read. `next` returns 0..255, or -1 at end. */
static inline int cogs_secret_read(char *out, unsigned cap,
                                   int (*next)(void *), void *ctx)
{
    unsigned n = 0;
    int c;

    if (cap == 0)
        return -1;
    for (;;) {
        c = next(ctx);
        if (c < 0) {
            if (!n)
                return -1;
            break;
        }
        if (c == '\n' || c == '\r')
            break;
        if (n < cap - 1)
            out[n++] = (char)c;
    }
    out[n] = '\0';
    return (int)n;
}

#endif /* COGSCTL_CORE_H */
