/* fsck -- Minix v2 filesystem check, and safe preen repair (A2-710).
 *
 *   fsck [image]        strictly read-only check (default; never writes)
 *   fsck -p [image]     preen: fail-closed safe auto-repair
 *   fsck -y [image]     same safe repairs, auto-yes (identical here:
 *                       the repair set is fixed and fail-closed)
 *
 * Default path is /mnt/MINIX (the mounted Minix root in the M7
 * playground); when that is not a readable image, pass the image file
 * explicitly. Repair fixes only the crash-oracle cleanable classes —
 * unclean s_state, orphan allocated inodes, imap/zmap mismatches and
 * i_nlinks skew — and refuses (exit 4, zero writes) on bad magic/
 * geometry, duplicate zone claims, or a corrupt directory tree.
 * MINIX VALID (s_state=1) is written only after a full re-check of the
 * repaired image passes.
 *
 * Exit codes (standard fsck): 0 clean, 1 errors corrected, 4 errors
 * left uncorrected (unrepaired findings / fail-closed), 8 operational
 * error (cannot open/read/write, usage).
 */

#include "cli_help.h"
#include <fcntl.h>
#include <unistd.h>
#include "tinyfmt.h"

/* A2-924: fc_walk() recurses once per directory level with a 244-byte frame on
 * the soft stack, and everything between __heap_start and $BF00 is that stack.
 * 17 levels (the root and 16 below it) is 4,148 bytes of the 5,536 the link
 * leaves; the default 32 would be 8,052 and run down over .bss. A deeper chain
 * is reported (FSCK_F_DEPTH, never repaired) rather than walked into the data.
 * scripts/check-tool-stack.py reads this number and checks it against the
 * frames and the room of the built ELF, so raising it fails the gate. */
#define FSCK_MAX_DEPTH 16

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

static int write_zone(void *v, unsigned long zone, const unsigned char *buf)
{
    struct img_io *io = (struct img_io *)v;
    unsigned done = 0;
    if (lseek(io->fd, (long)(zone * 1024UL), SEEK_SET) < 0)
        return -1;
    while (done < 1024u) {
        int r = write(io->fd, buf + done, 1024u - done);
        if (r <= 0)
            return -1;
        done += (unsigned)r;
    }
    return 0;
}

static void report_class(const char *name, unsigned long mask_bit,
                         unsigned long mask, int fd)
{
    if (mask & mask_bit) {
        tf_puts(fd, "fsck: ");
        tf_puts(fd, name);
        tf_nl(fd);
    }
}

static void report_all(unsigned long mask, int fd)
{
    report_class("bad superblock magic", FSCK_F_MAGIC, mask, fd);
    report_class("superblock geometry inconsistent", FSCK_F_GEOMETRY, mask, fd);
    report_class("reserved bitmap bit clear", FSCK_F_RESERVED, mask, fd);
    report_class("inode out of range or repeated", FSCK_F_INODE, mask, fd);
    report_class("inode size exceeds volume", FSCK_F_SIZE, mask, fd);
    report_class("zone pointer out of range", FSCK_F_ZONE, mask, fd);
    report_class("zone allocated more than once", FSCK_F_ZONEDUP, mask, fd);
    report_class("directory size malformed", FSCK_F_DIRSIZE, mask, fd);
    report_class("'.' entry wrong", FSCK_F_DOT, mask, fd);
    report_class("root '..' entry wrong", FSCK_F_DOTDOT, mask, fd);
    report_class("bad directory entry", FSCK_F_DIRENT, mask, fd);
    report_class("unsupported inode mode", FSCK_F_MODE, mask, fd);
    report_class("link count mismatch", FSCK_F_NLINKS, mask, fd);
    report_class("inode bitmap mismatch", FSCK_F_IMAP, mask, fd);
    report_class("zone bitmap mismatch", FSCK_F_ZMAP, mask, fd);
    report_class("s_state not clean", FSCK_F_STATE, mask, fd);
    report_class("volume too large for this fsck build", FSCK_F_TOO_LARGE, mask, fd);
    report_class("image read failed", FSCK_F_IO, mask, fd);
    report_class("directory chain too deep for this fsck", FSCK_F_DEPTH, mask, fd);
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: fsck [-p|-y] [image]\n");
        return 0;
    }
    const char *path = "/mnt/MINIX";
    struct img_io io;
    struct fsck_result res;
    unsigned repaired = 0;
    int repair = 0, i, rc;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] && a[1] != '-') {
            int j;
            for (j = 1; a[j]; j++) {
                if (a[j] == 'p' || a[j] == 'y')
                    repair = 1;
                else {
                    tf_puts(2, "usage: fsck [-p|-y] [image]\n");
                    return 8;
                }
            }
        } else if (a[0] == '-' && a[1]) {
            tf_puts(2, "usage: fsck [-p|-y] [image]\n");
            return 8;
        } else {
            path = a;
            if (i + 1 != argc) {
                tf_puts(2, "usage: fsck [-p|-y] [image]\n");
                return 8;
            }
        }
    }
    io.fd = open(path, repair ? (O_RDWR) : (O_RDONLY));
    if (io.fd < 0) {
        tf_puts(2, "fsck: cannot open '");
        tf_puts(2, path);
        tf_puts(2, "'\n");
        return 8;
    }
    if (lseek(io.fd, 1024L, SEEK_SET) < 0 ||
        read(io.fd, sb_bytes, 1024) != 1024) {
        tf_puts(2, "fsck: '");
        tf_puts(2, path);
        tf_puts(2, "' is not a readable Minix v2 image\n");
        close(io.fd);
        return 8;
    }

    if (!repair) {
        if (fsck_run(&ctx, read_zone, &io, sb_bytes, &res) != 0) {
            tf_puts(2, "fsck: internal error\n");
            close(io.fd);
            return 8;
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
        report_all(res.mask, 2);
        tf_puts(2, "fsck: ");
        tf_puts(2, path);
        tf_puts(2, ": ");
        tf_u32(2, res.faults);
        tf_puts(2, " problem(s) found\n");
        return 4;
    }

    rc = fsck_repair(&ctx, read_zone, &io, write_zone, &io, sb_bytes,
                     &res, &repaired);
    close(io.fd);
    if (rc == FSCK_RC_OPER) {
        tf_puts(2, "fsck: operational error on '");
        tf_puts(2, path);
        tf_puts(2, "'\n");
        return 8;
    }
    if (rc == FSCK_RC_CLEAN) {
        tf_puts(1, path);
        tf_puts(1, ": clean\n");
        return 0;
    }
    if (rc == FSCK_RC_UNFIX) {
        report_all(res.mask, 2);
        tf_puts(2, "fsck: ");
        tf_puts(2, path);
        tf_puts(2, ": unrepairable (no changes marked clean)\n");
        return 4;
    }
    /* repaired */
    if (repaired & FSCK_R_NLINKS)
        tf_puts(1, "fsck: fixed link counts\n");
    if (repaired & FSCK_R_ORPHAN)
        tf_puts(1, "fsck: released orphan inodes\n");
    if (repaired & FSCK_R_IMAP)
        tf_puts(1, "fsck: fixed inode bitmap\n");
    if (repaired & FSCK_R_ZMAP)
        tf_puts(1, "fsck: fixed zone bitmap\n");
    if (repaired & FSCK_R_STATE)
        tf_puts(1, "fsck: marked s_state clean\n");
    tf_puts(1, path);
    tf_puts(1, ": repaired\n");
    return 1;
}
