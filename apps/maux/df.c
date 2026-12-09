/* df -- report Minix v2 zone and inode usage (A2-697, M7+ Minix userland).
 *
 *   df [-h] [-i] [image]
 *
 * Reads the Minix v2 superblock (zone 1, byte offset 1024) and the inode /
 * zone bitmaps straight from an image file (the df_core.h counter), the
 * same bytes fsck.minix validates. Default path is /mnt/MINIX. A mounted
 * directory is not a readable image through POSIX, so df prints a clean
 * diagnostic for it until the VFS exposes superblock data; point df at the
 * image file instead. Default output has a block (zone) line and an inode
 * line; -i prints only the inode line; -h humanises the block counts.
 * Exit: 0 ok, 1 report failed, 2 usage.
 */
#include <fcntl.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "df_core.h"

#define DF_MAX_MAP_BYTES 4096

static unsigned char sb_buf[1024];
static unsigned char imap_buf[DF_MAX_MAP_BYTES];
static unsigned char zmap_buf[DF_MAX_MAP_BYTES];

static int read_at(int fd, unsigned long off, unsigned char *buf, unsigned n)
{
    unsigned got = 0;
    if (lseek(fd, (long)off, SEEK_SET) < 0)
        return -1;
    while (got < n) {
        int r = read(fd, buf + got, n - got);
        if (r <= 0)
            return -1;
        got += (unsigned)r;
    }
    return 0;
}

static void num(unsigned long v, int human)
{
    if (human) {
        char b[16];
        df_human(v, b, (int)sizeof b);
        tf_puts(1, b);
    } else {
        tf_u32(1, v);
    }
}

static void pad_num(unsigned long v, int human)
{
    /* Columns are short on the 80-col console; one space separator. */
    num(v, human);
    tf_putc(1, ' ');
}

int main(int argc, char **argv)
{
    struct df_opts o;
    struct df_sb sb;
    struct df_usage zones_u, inodes_u;
    const char *path;
    unsigned long data_zones;
    int fd, nops = 0;

    if (df_parse(argc, argv, &o, &nops) != 0 || nops > 1) {
        tf_puts(2, "usage: df [-h] [-i] [image]\n");
        return 2;
    }
    path = o.path ? o.path : "/mnt/MINIX";
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        tf_puts(2, "df: cannot open '");
        tf_puts(2, path);
        tf_puts(2, "'\n");
        return 1;
    }
    if (read_at(fd, 1024UL, sb_buf, (unsigned)sizeof sb_buf) != 0 ||
        df_parse_sb(sb_buf, (unsigned)sizeof sb_buf, &sb) != 0 ||
        df_sb_validate(&sb) != 0) {
        tf_puts(2, "df: '");
        tf_puts(2, path);
        tf_puts(2, "' is not a readable Minix v2 image");
        tf_puts(2, " (mounted paths need VFS superblock support)\n");
        close(fd);
        return 1;
    }
    if ((unsigned long)sb.imap_blocks * 1024UL > DF_MAX_MAP_BYTES ||
        (unsigned long)sb.zmap_blocks * 1024UL > DF_MAX_MAP_BYTES) {
        tf_puts(2, "df: bitmaps too large for this build\n");
        close(fd);
        return 1;
    }
    if (read_at(fd, 2UL * 1024UL, imap_buf, sb.imap_blocks * 1024u) != 0 ||
        read_at(fd, (2UL + sb.imap_blocks) * 1024UL, zmap_buf,
                sb.zmap_blocks * 1024u) != 0) {
        tf_puts(2, "df: cannot read bitmaps of '");
        tf_puts(2, path);
        tf_puts(2, "'\n");
        close(fd);
        return 1;
    }
    close(fd);

    data_zones = sb.zones - sb.firstdatazone;
    df_make_usage(data_zones, df_free_zones(&sb, zmap_buf), &zones_u);
    df_make_usage(sb.ninodes, df_free_inodes(&sb, imap_buf), &inodes_u);

    if (!o.inodes_only) {
        tf_puts(1, "Filesystem 1K-blocks Used Available Use% Mounted-on\n");
        tf_puts(1, path);
        tf_putc(1, ' ');
        pad_num(zones_u.total, o.human);
        pad_num(zones_u.used, o.human);
        pad_num(zones_u.free_n, o.human);
        tf_u32(1, zones_u.pct);
        tf_puts(1, "% ");
        tf_puts(1, path);
        tf_nl(1);
    }
    if (o.inodes_only || !o.human) {
        tf_puts(1, "MINIX2-inodes Inodes IUsed IFree IUse%\n");
        tf_puts(1, path);
        tf_putc(1, ' ');
        pad_num(inodes_u.total, 0);
        pad_num(inodes_u.used, 0);
        pad_num(inodes_u.free_n, 0);
        tf_u32(1, inodes_u.pct);
        tf_puts(1, "%\n");
    }
    return 0;
}
