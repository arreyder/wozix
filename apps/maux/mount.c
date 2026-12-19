/* mount -- list or attach Minix v2 volumes (A2-1391).
 *
 *   mount                      the mounted rows, one per line:
 *                              /dev/s7d1 on / type minix2 (rw)
 *   mount -a                   mount every /etc/fstab entry (noauto skipped)
 *   mount <dev> <dir>          mount a SmartPort unit at /mnt or /home
 *   mount -t minix2 <dev> <dir>
 *
 * The table lives in the Bank-59 VFS (SYS_VROOT op 1/2/6, A2-1391); this
 * tool only speaks the wire and formats. The root is always mounted and
 * never unmounted. Exit: 0 ok, 1 failed, 2 usage.
 */

#include "cli_help.h"
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include "tinyfmt.h"
#include "maux.h"
#include "mount.h"
#include "mount_tool.h"

static unsigned char units[MAUX_MNT_SLOTS];
static unsigned bootslot = 7;           /* the lab card; vstatfs refines it */

static void boot_slot(void)
{
    struct maux_vstatfs st;

    if (maux_vstatfs("/", &st) == 0 && (st.reserved >> 16) == 0x5053UL &&
        (st.reserved & 0xFF) >= 1 && (st.reserved & 0xFF) <= 7)
        bootslot = (unsigned)(st.reserved & 0xFF);
}

static void fail(const char *what, const char *arg)
{
    tf_puts(2, "mount: ");
    tf_puts(2, what);
    if (arg) {
        tf_puts(2, " ");
        tf_puts(2, arg);
    }
    tf_puts(2, " (");
    tf_u32(2, (unsigned long)errno);
    tf_puts(2, ")\n");
}

/* Rewrite /etc/mtab from the kernel table; best effort. */
static int mtab_write(void)
{
    static char buf[3 * 44];
    unsigned i, n = 0;
    int fd;

    if (maux_mount_list(units) != 0)
        return -1;
    for (i = 0; i < MAUX_MNT_SLOTS; i++)
        if (units[i])
            n += mnt_row(buf + n, bootslot, units[i], i, 1);
    fd = open("/etc/mtab", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    for (i = 0; i < n; ) {
        int w = write(fd, buf + i, n - i);
        if (w <= 0) {
            close(fd);
            return -1;
        }
        i += (unsigned)w;
    }
    close(fd);
    return 0;
}

static int do_mount(const char *dev, const char *dir)
{
    unsigned slot, unit;

    if (mxm_parse_dev(dev, &slot, &unit) != MXM_OK || slot != bootslot) {
        errno = EINVAL;
        fail("not a unit of this card:", dev);
        return 1;
    }
    if (maux_mount(unit, dir) != 0) {
        fail("cannot mount", dir);
        return 1;
    }
    mtab_write();
    return 0;
}

static int mount_all(void)
{
    static char buf[512];
    struct mnt_fstab e;
    unsigned char have[MAUX_MNT_SLOTS];
    int fd, n = 0, i, r, rc = 0, changed = 0;

    fd = open("/etc/fstab", O_RDONLY);
    if (fd < 0) {
        fail("cannot read", "/etc/fstab");
        return 1;
    }
    while (n < (int)sizeof buf) {
        r = read(fd, buf + n, sizeof buf - (unsigned)n);
        if (r <= 0)
            break;
        n += r;
    }
    close(fd);
    if (r < 0) {
        fail("cannot read", "/etc/fstab");
        return 1;
    }
    if (maux_mount_list(have) != 0)
        return rc;
    for (i = 0; i < n; ) {
        int j = i, slot, point, k;
        while (j < n && buf[j] != '\n')
            j++;
        if (mnt_fstab_line(buf + i, (unsigned)(j - i), &e) == 0 && !e.noauto) {
            unsigned unit;
            slot = mxm_parse_dev(e.dev, NULL, &unit) == MXM_OK ? 1 : -1;
            point = -1;
            for (k = 0; k < MAUX_MNT_SLOTS; k++)
                if (!strcmp(e.point, maux_mount_point(k)))
                    point = k;
            if (slot < 0 || point < 0) {
                rc = 1;                     /* a row this kernel cannot serve */
            } else if (point == 0 || have[point]) {
                /* "/" is up and an occupied point is already mounted */
            } else if (maux_mount(unit, e.point) != 0) {
                errno = ENODEV;
                fail("cannot mount", e.point);
                rc = 1;
            } else {
                changed = 1;
            }
        }
        i = j + 1;
    }
    if (changed && maux_mount_list(units) == 0)
        mtab_write();               /* a boot with nothing new writes nothing */
    return rc;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: mount [-a] [-t minix2] <dev> <dir>\n");
        return 0;
    }
    boot_slot();
    if (argc == 1) {
        unsigned i;
        char row[64];
        if (maux_mount_list(units) != 0) {
            fail("cannot list mounts", NULL);
            return 1;
        }
        for (i = 0; i < MAUX_MNT_SLOTS; i++)
            if (units[i])
                tf_write(1, row, mnt_row(row, bootslot, units[i], i, 1));
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "-a"))
        return mount_all();
    if (argc == 3)
        return do_mount(argv[1], argv[2]);
    if (argc == 5 && !strcmp(argv[1], "-t") && !strcmp(argv[2], "minix2"))
        return do_mount(argv[3], argv[4]);
    tf_puts(2, "usage: mount [-a] [-t minix2] <dev> <dir>\n");
    return 2;
}
