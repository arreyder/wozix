/* mount_core.h -- the Bank-59 VFS mount table (A2-1391). Freestanding C99,
 * no libc: compiled into the VFS bank (pdos.c), the /bin tools and the host
 * tests. The table is three unit bytes at fixed mount points -- slot 0 is
 * the root "/", slot 1 "/mnt", slot 2 "/home" (DOC-A2-1391 in the report:
 * fixed points keep the bank inside its 324-byte budget; a variable-point
 * table is the documented extension hook). 0 = not mounted; the root byte
 * is always set from the boot unit.
 *
 * Errors are the ProDOS/maux bytes the bank and the SDK pass around:
 * 0x46 ENOENT, 0x50 EBUSY, 0x53 EINVAL (osmaperrno). */
#ifndef MAUX_MOUNT_CORE_H
#define MAUX_MOUNT_CORE_H

#include <stdint.h>

#define MXM_SLOTS 3           /* root + /mnt + /home (the brief's 2-4) */
#define MXM_RW    1u          /* every Minix mount is read-write today */

#define MXM_OK     0x00u
#define MXM_ENOENT 0x46u
#define MXM_EBUSY  0x50u
#define MXM_EINVAL 0x53u

/* The fixed point names, as full strings ("/", "/mnt", "/home"). */
static inline const char *mxm_point(unsigned slot)
{
    if (slot == 1)
        return "/mnt";
    if (slot == 2)
        return "/home";
    return "/";
}

/* Slot for an absolute path, longest fixed point first; *skip = the bytes
 * to drop for the fs-relative path (0 for the root). -1 = not absolute. */
static inline __attribute__((always_inline)) int mxm_find(const char *p, unsigned *skip)
{
    if (p[0] != '/')
        return -1;
    if (p[1] == 'm' && p[2] == 'n' && p[3] == 't' && (!p[4] || p[4] == '/')) {
        *skip = 4;
        return 1;
    }
    if (p[1] == 'h' && p[2] == 'o' && p[3] == 'm' && p[4] == 'e' &&
        (!p[5] || p[5] == '/')) {
        *skip = 5;
        return 2;
    }
    *skip = 0;
    return 0;
}

/* Exact fixed point for a mount/umount argument. -1 = not one of them
 * ("/mntx", "/mnt/x", "/home/" and "/var" are all not points; only
 * "/" is the root point). */
static inline int mxm_point_slot(const char *p)
{
    unsigned skip;
    int slot = mxm_find(p, &skip);
    if (slot < 0)
        return -1;
    if (slot == 0)
        return p[1] ? -1 : 0;
    return p[skip] ? -1 : slot;
}

/* The slot that mounts `unit`, or -1 when it is free. */
static inline int mxm_unit_slot(const uint8_t *units, unsigned unit)
{
    int i;
    for (i = 1; i < (int)MXM_SLOTS; i++)
        if (units[i] == (uint8_t)unit)
            return i;
    return -1;
}

/* "/dev/s<slot>d<unit>" (unit 1-2) or "/dev/s<slot>u<unit>" (1-8). */
static inline int mxm_parse_dev(const char *s, unsigned *slot, unsigned *unit)
{
    unsigned sl, u;
    if (s[0] != '/' || s[1] != 'd' || s[2] != 'e' || s[3] != 'v' ||
        s[4] != '/' || s[5] != 's' || s[6] < '1' || s[6] > '7')
        return MXM_EINVAL;
    sl = (unsigned)(s[6] - '0');
    if (s[7] == 'd') {
        if (s[8] < '1' || s[8] > '2' || s[9])
            return MXM_EINVAL;
        u = (unsigned)(s[8] - '0');
    } else if (s[7] == 'u') {
        if (s[8] < '1' || s[8] > '8' || s[9])
            return MXM_EINVAL;
        u = (unsigned)(s[8] - '0');
    } else {
        return MXM_EINVAL;
    }
    if (slot)
        *slot = sl;
    if (unit)
        *unit = u;
    return MXM_OK;
}

/* "/dev/s7d1" for units 1-2 (the /dev naming), "/dev/s7uN" above.
 * Returns the length written (without the NUL). */
static inline unsigned mxm_devname(char *out, unsigned slot, unsigned unit)
{
    unsigned n = 0;
    out[n++] = '/';
    out[n++] = 'd';
    out[n++] = 'e';
    out[n++] = 'v';
    out[n++] = '/';
    out[n++] = 's';
    out[n++] = (char)('0' + (slot % 10));
    if (unit <= 2) {
        out[n++] = 'd';
        out[n++] = (char)('0' + unit);
    } else {
        out[n++] = 'u';
        out[n++] = (char)('0' + (unit % 10));
    }
    out[n] = 0;
    return n;
}

#endif /* MAUX_MOUNT_CORE_H */
