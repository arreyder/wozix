/* umount -- detach a Minix v2 volume (A2-1391).
 *
 *   umount <dir|dev>
 *
 * The kernel table owns "/", "/mnt" and "/home" (SYS_VROOT ops 1/2/6); the
 * root never goes and a mount with an open file is EBUSY. The device form
 * is resolved through the table. /etc/mtab is rewritten. Exit: 0 ok,
 * 1 failed, 2 usage.
 */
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

int main(int argc, char **argv)
{
    unsigned i, slot = MAUX_MNT_SLOTS, unit = 0;

    boot_slot();
    if (argc != 2) {
        tf_puts(2, "usage: umount <dir|dev>\n");
        return 2;
    }
    if (maux_mount_list(units) != 0) {
        tf_puts(2, "umount: cannot list mounts (");
        tf_u32(2, (unsigned long)errno);
        tf_puts(2, ")\n");
        return 1;
    }
    if (!strncmp(argv[1], "/dev/", 5)) {
        unsigned s;
        if (mxm_parse_dev(argv[1], &s, &unit) != MXM_OK || s != bootslot) {
            errno = EINVAL;
            slot = MAUX_MNT_SLOTS;
        } else {
            for (i = 0; i < MAUX_MNT_SLOTS; i++)
                if (units[i] == unit)
                    slot = i;
        }
    } else {
        for (i = 0; i < MAUX_MNT_SLOTS; i++)
            if (!strcmp(argv[1], maux_mount_point(i)))
                slot = i;
    }
    if (slot == MAUX_MNT_SLOTS || !units[slot]) {
        tf_puts(2, "umount: not mounted: ");
        tf_puts(2, argv[1]);
        tf_puts(2, "\n");
        return 1;
    }
    if (!slot) {
        tf_puts(2, "umount: the root volume cannot be unmounted\n");
        return 1;
    }
    if (maux_umount(maux_mount_point(slot)) != 0) {
        tf_puts(2, "umount: ");
        tf_puts(2, argv[1]);
        tf_puts(2, ": busy (");
        tf_u32(2, (unsigned long)errno);
        tf_puts(2, ")\n");
        return 1;
    }
    mtab_write();
    return 0;
}
