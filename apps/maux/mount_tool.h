/* mount_core.h -- `/bin/mount` and `/bin/umount` pure logic (A2-1391):
 * /etc/fstab line parsing and the `mount` output row. Freestanding C99 with
 * no libc (the tools use tinyfmt); the host test drives it directly. The
 * device-name grammar and the fixed points come from the Bank-59 core
 * (os/maux/direct/mount_core.h), so the tool and the kernel cannot drift. */
#ifndef MAUX_MOUNT_TOOL_CORE_H
#define MAUX_MOUNT_TOOL_CORE_H

#include "mount.h"
#include "mount_core.h"     /* MXM_*, mxm_devname, mxm_parse_dev */

struct mnt_fstab {
    char dev[20];
    char point[10];         /* "/mnt" / "/home" / longer is malformed */
    char type[8];
    unsigned noauto;
};

/* One /etc/fstab line: 1 = skip (blank or comment), 0 = a parsed entry,
 * -1 = malformed. CR/LF and trailing spaces are ignored; options are the
 * comma list in field 4 ("noauto" is recognised token-wise). */
static inline int mnt_fstab_line(const char *s, unsigned len, struct mnt_fstab *out)
{
    unsigned f = 0, n = 0, k;
    const char *fs[4];
    unsigned fl[4];

    out->noauto = 0;
    for (k = 0; k < len; k++) {
        char c = s[k];
        if (c == '\r' || c == '\n')
            break;
        if (c == '#')
            break;
        if (c == ' ' || c == '\t') {
            if (n) {
                if (f == 4)
                    return -1;
                fl[f] = n;
                f++;
                n = 0;
            }
            continue;
        }
        if (!n)
            fs[f] = s + k;
        n++;
    }
    if (n) {
        if (f == 4)
            return -1;
        fl[f] = n;
        f++;
    }
    if (!f)
        return 1;                               /* blank or comment */
    if (f < 2 || f > 4)
        return -1;
    if (fl[0] >= sizeof out->dev || fl[1] >= sizeof out->point)
        return -1;
    for (k = 0; k < fl[0]; k++)
        out->dev[k] = fs[0][k];
    out->dev[fl[0]] = 0;
    for (k = 0; k < fl[1]; k++)
        out->point[k] = fs[1][k];
    out->point[fl[1]] = 0;
    if (f > 2 && fl[2] < sizeof out->type) {
        for (k = 0; k < fl[2]; k++)
            out->type[k] = fs[2][k];
        out->type[fl[2]] = 0;
    } else {
        out->type[0] = 0;
    }
    if (f == 4) {
        const char *o = fs[3];
        for (k = 0; k < fl[3]; k++) {
            if ((k == 0 || o[k - 1] == ',') && k + 6 <= fl[3] &&
                o[k] == 'n' && o[k + 1] == 'o' && o[k + 2] == 'a' &&
                o[k + 3] == 'u' && o[k + 4] == 't' && o[k + 5] == 'o' &&
                (k + 6 == fl[3] || o[k + 6] == ','))
                out->noauto = 1;
        }
    }
    return 0;
}

/* The `mount` row: "/dev/s7d1 on /mnt type minix2 (rw)\n". Returns its
 * length (<= 64); the caller prints exactly that many bytes. */
static inline unsigned mnt_row(char *out, unsigned boots, unsigned unit,
                               unsigned slot, unsigned rw)
{
    const char *pt = mxm_point(slot);
    unsigned n, i;

    n = mxm_devname(out, boots, unit);
    out[n++] = ' ';
    out[n++] = 'o';
    out[n++] = 'n';
    out[n++] = ' ';
    for (i = 0; pt[i]; i++)
        out[n++] = pt[i];
    for (i = 0; i < 12; i++)
        out[n++] = " type minix2"[i];
    out[n++] = ' ';
    out[n++] = '(';
    out[n++] = 'r';
    out[n++] = rw ? 'w' : 'o';
    out[n++] = ')';
    out[n++] = '\n';
    out[n] = 0;
    return n;
}

#endif /* MAUX_MOUNT_TOOL_CORE_H */
