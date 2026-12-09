/* fsck -- read-only Minix v2 filesystem check (A2-699).
 *
 *   fsck [image]
 *
 * Opens the image O_RDONLY and never writes. Default image path is
 * /mnt/MINIX (the mounted Minix root in the M7 playground); when that is
 * not a readable image, pass the image file explicitly. Prints one line
 * per fault class found plus a summary; exits 1 when any fault is found,
 * 0 when clean, 2 on usage. Checks and limits live in fsck_core.h.
 */
#include <fcntl.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "fsck_core.h"

static struct fsck_ctx ctx;
static unsigned char sb_bytes[1024];

struct img_io {
    int fd;
};

static int read_zone(void *v, unsigned long zone, unsigned char *buf)
{
    struct img_io *io = (struct img_io *)v;
    unsigned got = 0;
    if (lseek(io->fd, (long)(zone * 1024UL), SEEK_SET) < 0)
        return -1;
    while (got < 1024u) {
        int r = read(io->fd, buf + got, 1024u - got);
        if (r <= 0)
            return -1;
        got += (unsigned)r;
    }
    return 0;
}

static void report_class(const char *name, unsigned long mask_bit, unsigned long mask)
{
    if (mask & mask_bit) {
        tf_puts(2, "fsck: ");
        tf_puts(2, name);
        tf_nl(2);
    }
}

int main(int argc, char **argv)
{
    const char *path = "/mnt/MINIX";
    struct img_io io;
    struct fsck_result res;
    int i;

    for (i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            tf_puts(2, "usage: fsck [image]\n");
            return 2;
        }
        path = argv[i];
        if (i + 1 != argc) {
            tf_puts(2, "usage: fsck [image]\n");
            return 2;
        }
    }
    io.fd = open(path, O_RDONLY);
    if (io.fd < 0) {
        tf_puts(2, "fsck: cannot open '");
        tf_puts(2, path);
        tf_puts(2, "'\n");
        return 1;
    }
    if (lseek(io.fd, 1024L, SEEK_SET) < 0 ||
        read(io.fd, sb_bytes, 1024) != 1024) {
        tf_puts(2, "fsck: '");
        tf_puts(2, path);
        tf_puts(2, "' is not a readable Minix v2 image\n");
        close(io.fd);
        return 1;
    }
    if (fsck_run(&ctx, read_zone, &io, sb_bytes, &res) != 0) {
        tf_puts(2, "fsck: internal error\n");
        close(io.fd);
        return 1;
    }
    close(io.fd);

    if (res.mask == 0) {
        tf_puts(1, path);
        tf_puts(1, ": clean, ");
        tf_u32(1, res.inodes_seen);
        tf_puts(1, " inodes, ");
        tf_u32(1, res.zones_used);
        tf_puts(1, " zones used, s_state=");
        tf_u32(1, res.state);
        tf_nl(1);
        return 0;
    }
    report_class("bad superblock magic", FSCK_F_MAGIC, res.mask);
    report_class("superblock geometry inconsistent", FSCK_F_GEOMETRY, res.mask);
    report_class("reserved bitmap bit clear", FSCK_F_RESERVED, res.mask);
    report_class("inode out of range or repeated", FSCK_F_INODE, res.mask);
    report_class("inode size exceeds volume", FSCK_F_SIZE, res.mask);
    report_class("zone pointer out of range", FSCK_F_ZONE, res.mask);
    report_class("zone allocated more than once", FSCK_F_ZONEDUP, res.mask);
    report_class("directory size malformed", FSCK_F_DIRSIZE, res.mask);
    report_class("'.' entry wrong", FSCK_F_DOT, res.mask);
    report_class("root '..' entry wrong", FSCK_F_DOTDOT, res.mask);
    report_class("bad directory entry", FSCK_F_DIRENT, res.mask);
    report_class("unsupported inode mode", FSCK_F_MODE, res.mask);
    report_class("link count mismatch", FSCK_F_NLINKS, res.mask);
    report_class("inode bitmap mismatch", FSCK_F_IMAP, res.mask);
    report_class("zone bitmap mismatch", FSCK_F_ZMAP, res.mask);
    report_class("s_state not clean", FSCK_F_STATE, res.mask);
    report_class("volume too large for this fsck build", FSCK_F_TOO_LARGE, res.mask);
    report_class("image read failed", FSCK_F_IO, res.mask);
    tf_puts(2, "fsck: ");
    tf_puts(2, path);
    tf_puts(2, ": ");
    tf_u32(2, res.faults);
    tf_puts(2, " problem(s) found\n");
    return 1;
}
