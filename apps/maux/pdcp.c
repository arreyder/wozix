/* pdcp -- read-only ProDOS .po volume reader/copier (M7+ Phase 5a, A2-548).
 *
 *   pdcp ls  <po_image_or_dev> [path]
 *   pdcp cat <po_image_or_dev> <path>
 *   pdcp cp  <po_image_or_dev> <src_path> <dst_host_or_maux_file>
 *
 * Uses only POSIX open/read/write/lseek/close plus the freestanding prodos_ro
 * core -- zero direct ProDOS MLI calls (works after MLI eviction). Write
 * support is intentionally absent (spec section 3.4).
 */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "prodos_ro.h"

typedef struct { int fd; } pdctx_t;

static int pd_file_read_blk(void *vctx, uint32_t blk, uint8_t *buf)
{
    pdctx_t *c = (pdctx_t *)vctx;
    ssize_t n;
    if (lseek(c->fd, (long)blk * (long)PD_BLOCK_SIZE, SEEK_SET) < 0)
        return -1;
    n = read(c->fd, buf, PD_BLOCK_SIZE);
    return n == (ssize_t)PD_BLOCK_SIZE ? 0 : -1;
}

static void entry_type(const pd_entry_t *e, char *out)
{
    if (pd_is_dir(e)) {
        out[0] = 'D'; out[1] = 'I'; out[2] = 'R'; out[3] = '\0';
        return;
    }
    switch (e->file_type) {
    case PD_FT_TXT: out[0] = 'T'; out[1] = 'X'; out[2] = 'T'; out[3] = '\0'; break;
    case PD_FT_BIN: out[0] = 'B'; out[1] = 'I'; out[2] = 'N'; out[3] = '\0'; break;
    case PD_FT_SYS: out[0] = 'S'; out[1] = 'Y'; out[2] = 'S'; out[3] = '\0'; break;
    case 0xFC:      out[0] = 'B'; out[1] = 'A'; out[2] = 'S'; out[3] = '\0'; break;
    default: {
        static const char hex[] = "0123456789ABCDEF";
        out[0] = '$';
        out[1] = hex[(e->file_type >> 4) & 0xF];
        out[2] = hex[e->file_type & 0xF];
        out[3] = '\0';
        break;
    }
    }
}

/* A2-1797: ls lines assembled in a 512 B buffer (one write per flush)
 * instead of a printf per entry; byte-identical to
 * "%-3s %7lu  $%04X  %s%s\n".  cmd_ls flushes before every return. */
static char pbuf[512];
static unsigned plen;

static void pflush(void)
{
    if (plen) {
        (void)!write(1, pbuf, plen);
        plen = 0;
    }
}

static void print_entry(const pd_entry_t *e)
{
    char t[5];
    char dig[11];
    unsigned nd = 0, tn = 0, v;
    uint32_t sz;

    entry_type(e, t);
    if (plen > sizeof pbuf - 48)
        pflush();
    while (t[tn]) {
        pbuf[plen++] = t[tn++];
    }
    while (tn < 3) {
        pbuf[plen++] = ' ';
        ++tn;
    }
    pbuf[plen++] = ' ';
    sz = e->eof;
    do {
        dig[nd++] = (char)('0' + (int)(sz % 10u));
        sz /= 10u;
    } while (sz);
    for (v = nd; v < 7; ++v)   /* %7lu: space-pad to width 7 */
        pbuf[plen++] = ' ';
    while (nd > 0)
        pbuf[plen++] = dig[--nd];
    pbuf[plen++] = ' ';
    pbuf[plen++] = ' ';
    pbuf[plen++] = '$';
    v = e->aux_type;
    pbuf[plen++] = "0123456789ABCDEF"[(v >> 12) & 0xFu];
    pbuf[plen++] = "0123456789ABCDEF"[(v >> 8) & 0xFu];
    pbuf[plen++] = "0123456789ABCDEF"[(v >> 4) & 0xFu];
    pbuf[plen++] = "0123456789ABCDEF"[v & 0xFu];
    pbuf[plen++] = ' ';
    pbuf[plen++] = ' ';
    tn = 0;
    while (e->name[tn]) {
        pbuf[plen++] = e->name[tn++];
    }
    if (pd_is_dir(e))
        pbuf[plen++] = '/';
    pbuf[plen++] = '\n';
}

static int cmd_ls(pd_fs_t *fs, const char *path)
{
    pd_entry_t dir, c;
    uint32_t pos = 0;

    if (path && path[0] && strcmp(path, "/") != 0) {
        if (pd_lookup(fs, path, &dir) != PD_OK) {
            fprintf(stderr, "pdcp: %s: not found\n", path);
            return 1;
        }
        if (!pd_is_dir(&dir)) {
            print_entry(&dir);
            pflush();
            return 0;
        }
    } else if (pd_root(fs, &dir) != PD_OK) {
        return 1;
    }
    while (pd_readdir(fs, &dir, &pos, &c) == 1)
        print_entry(&c);
    pflush();
    return 0;
}

static int lookup_file(pd_fs_t *fs, const char *path, pd_entry_t *e)
{
    if (pd_lookup(fs, path, e) != PD_OK) {
        fprintf(stderr, "pdcp: %s: not found\n", path);
        return -1;
    }
    if (pd_is_dir(e)) {
        fprintf(stderr, "pdcp: %s: is a directory\n", path);
        return -1;
    }
    return 0;
}

static int cmd_cat(pd_fs_t *fs, const char *path)
{
    pd_entry_t e;
    uint8_t buf[PD_BLOCK_SIZE];
    uint32_t off = 0;

    if (lookup_file(fs, path, &e) != 0)
        return 1;
    while (off < e.eof) {
        int32_t n = pd_read(fs, &e, off, buf, PD_BLOCK_SIZE);
        if (n <= 0)
            return 1;
        if (write(1, buf, (size_t)n) != (ssize_t)n)
            return 1;
        off += (uint32_t)n;
    }
    return 0;
}

static int cmd_cp(pd_fs_t *fs, const char *src, const char *dst)
{
    pd_entry_t e;
    uint8_t buf[PD_BLOCK_SIZE];
    uint32_t off = 0;
    int fd;

    if (lookup_file(fs, src, &e) != 0)
        return 1;
    fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        fprintf(stderr, "pdcp: cannot create %s\n", dst);
        return 1;
    }
    while (off < e.eof) {
        int32_t n = pd_read(fs, &e, off, buf, PD_BLOCK_SIZE);
        if (n <= 0) {
            close(fd);
            return 1;
        }
        if (write(fd, buf, (size_t)n) != (ssize_t)n) {
            close(fd);
            return 1;
        }
        off += (uint32_t)n;
    }
    close(fd);
    return 0;
}

static void usage(const char *p)
{
    fprintf(stderr,
            "usage:\n"
            "  %s ls  <po_image_or_dev> [path]\n"
            "  %s cat <po_image_or_dev> <path>\n"
            "  %s cp  <po_image_or_dev> <src_path> <dst_file>\n", p, p, p);
}

int main(int argc, char **argv)
{
    pdctx_t ctx;
    pd_fs_t fs;
    int rc;

    if (argc < 3) {
        usage(argv[0]);
        return 2;
    }
    ctx.fd = open(argv[2], O_RDONLY);
    if (ctx.fd < 0) {
        fprintf(stderr, "pdcp: cannot open %s\n", argv[2]);
        return 1;
    }
    if (pd_mount(&fs, pd_file_read_blk, &ctx, 0) != PD_OK) { /* device size unknown */
        fprintf(stderr, "pdcp: %s: not a ProDOS volume\n", argv[2]);
        close(ctx.fd);
        return 1;
    }
    if (strcmp(argv[1], "ls") == 0) {
        rc = cmd_ls(&fs, argc > 3 ? argv[3] : "/");
    } else if (strcmp(argv[1], "cat") == 0) {
        if (argc < 4) {
            usage(argv[0]);
            rc = 2;
        } else {
            rc = cmd_cat(&fs, argv[3]);
        }
    } else if (strcmp(argv[1], "cp") == 0) {
        if (argc < 5) {
            usage(argv[0]);
            rc = 2;
        } else {
            rc = cmd_cp(&fs, argv[3], argv[4]);
        }
    } else {
        usage(argv[0]);
        rc = 2;
    }
    close(ctx.fd);
    return rc;
}
