/* tar -- POSIX ustar tape archiver for maux
 *   tar -c [-v] [-f archive] [-C dir] file...
 *   tar -x [-v] [-f archive] [-C dir] [member...]
 *   tar -t [-v] [-f archive] [member...]
 * Also accepts historical leading-dashless option cluster (e.g. "tar cf a.tar f").
 * Uses maux_set_binary() when reading/writing archives via stdin/stdout. */

#include "cli_help.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __mos__
#include <maux.h>
#elif defined(__CC65__)
#include <maux.h>
#else
static int maux_set_binary(int fd, int on) { (void)fd; (void)on; return 0; }
#endif

static int opt_verbose = 0;

static int write_full(int fd, const void *buf, size_t n)
{
    const unsigned char *p = (const unsigned char *)buf;
    while (n > 0) {
        unsigned chunk = (unsigned)n;
        int w = write(fd, p, chunk);
        if (w <= 0)
            return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int read_full(int fd, void *buf, size_t n)
{
    unsigned char *p = (unsigned char *)buf;
    size_t got = 0;
    /* A2-1809: no artificial 512-byte cap -- callers bound n by their
     * buffer (headers 512, data chunks 4096 into tar_blk). */
    while (got < n) {
        unsigned chunk = (unsigned)(n - got);
        int r = read(fd, p + got, chunk);
        if (r < 0)
            return -1;
        if (r == 0)
            return (int)got;
        got += (size_t)r;
    }
    return (int)got;
}

static void put_oct(char *dst, int width, unsigned long val)
{
    int i;
    dst[width - 1] = '\0';
    for (i = width - 2; i >= 0; --i) {
        dst[i] = (char)('0' + (val & 7));
        val >>= 3;
    }
}

static unsigned long parse_oct(const char *src, int width)
{
    unsigned long v = 0;
    int i = 0;
    while (i < width && (src[i] == ' ' || src[i] == '\0'))
        ++i;
    while (i < width && src[i] >= '0' && src[i] <= '7') {
        v = (v << 3) | (unsigned long)(src[i] - '0');
        ++i;
    }
    return v;
}

static int is_zero_block(const unsigned char *blk)
{
    /* Four bytes an OR at a time: one branch per 4 bytes instead of one
     * per byte, and the early exit still catches non-zero blocks fast. */
    int i;
    for (i = 0; i < 512; i += 4)
        if (blk[i] | blk[i + 1] | blk[i + 2] | blk[i + 3])
            return 0;
    return 1;
}

/* Zero the padding of the final partial 512-byte block and return the
 * padded length to write.  Full blocks are written as read, so this is a
 * no-op for them (A2-1080: the old loop zeroed every 512-byte block before
 * every read).  A2-3997: return ceil512(got) so the 4096 B create chunks
 * write only the blocks that actually contain data, never a full 4096 B
 * block for a short tail or EOF short read. */
static unsigned zero_tail(unsigned char *blk, unsigned got)
{
    unsigned pad = (got + 511U) & ~511U;
    if (got < pad)
        memset(blk + got, 0, pad - got);
    return pad;
}

static unsigned long header_checksum(const unsigned char *hdr)
{
    /* Two 16-bit partial sums (even/odd bytes) keep the inner loop off the
     * 32-bit add path; the width-8 checksum field counts as spaces, so
     * subtract its content and add back its 8 spaces once at the end.
     * Max partial sum is 256*255 = 65280, which fits 16 bits. */
    unsigned lo = 0, hi = 0, skip = 0;
    int i;
    for (i = 0; i < 512; i += 2) {
        lo += hdr[i];
        hi += hdr[i + 1];
    }
    for (i = 148; i < 156; ++i)
        skip += hdr[i];
    return (unsigned long)lo + (unsigned long)hi - (unsigned long)skip + 8UL * (unsigned long)' ';
}

static int fill_header(unsigned char *hdr, const char *name, int isdir,
                       unsigned long size, unsigned mode)
{
    unsigned long sum;
    size_t nlen = strlen(name);
    memset(hdr, 0, 512);
    if (nlen >= 100) {
        fprintf(stderr, "tar: path too long: %s\n", name);
        return -1;
    }
    memcpy(hdr, name, nlen);
    put_oct((char *)hdr + 100, 8, mode & 0777);
    put_oct((char *)hdr + 108, 8, 0);
    put_oct((char *)hdr + 116, 8, 0);
    put_oct((char *)hdr + 124, 12, isdir ? 0UL : size);
    put_oct((char *)hdr + 136, 12, 0);
    memset(hdr + 148, ' ', 8);
    hdr[156] = isdir ? '5' : '0';
    memcpy(hdr + 257, "ustar", 6);
    hdr[263] = '0';
    hdr[264] = '0';
    memcpy(hdr + 265, "root", 4);
    memcpy(hdr + 297, "root", 4);
    sum = header_checksum(hdr);
    put_oct((char *)hdr + 148, 7, sum);
    hdr[155] = ' ';
    return 0;
}

/* Shared non-overlapping I/O buffers in BSS (keeps software stack HWM well
 * below maux's 2,048 B stack reserve, even during recursive directory archiving). */
static unsigned char tar_blk[4096];
static unsigned char tar_hdr[512];
static char tar_name[256];

/* Recursion depth guard. Each archive_path level costs 187 B of LLVM-MOS
 * software stack (child[128], struct stat, spills) and ~7 B of hardware
 * stack; the base below the first level is ~175 B. 8 levels = ~1,671 B of
 * the 2,048 B reserve. Today opendir() runs out of fds first (8 per process:
 * stdio + archive + one per open directory), so this is the stated bound,
 * not the incidental one. Deeper subtrees are skipped with an error. */
#define TAR_MAX_DEPTH 8

static int archive_path(int outfd, const char *path, unsigned char depth)
{
    struct stat st;
    char *clean = (char *)tar_hdr;
    size_t nlen;
    const char *p = path;

    while (*p == '/')
        ++p;
    if (!*p)
        return 0;
    nlen = strlen(p);
    if (nlen >= 98) {
        fprintf(stderr, "tar: path too long: %s\n", path);
        return 1;
    }
    memcpy(clean, p, nlen + 1);
    while (nlen > 1 && clean[nlen - 1] == '/')
        clean[--nlen] = '\0';

    if (stat(path, &st) < 0) {
        fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
        return 1;
    }

    if (S_ISDIR(st.st_mode)) {
        DIR *d;
        struct dirent *de;
        int ret = 0;
        if (nlen + 1 >= 100)
            return 1;
        clean[nlen] = '/';
        clean[nlen + 1] = '\0';
        if (fill_header(tar_blk, clean, 1, 0, (unsigned)st.st_mode) < 0)
            return 1;
        if (write_full(outfd, tar_blk, 512) < 0) {
            fprintf(stderr, "tar: write error\n");
            return 1;
        }
        if (opt_verbose)
            fprintf(stderr, "%s\n", clean);
        d = opendir(path);
        if (!d) {
            fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
            return 1;
        }
        while ((de = readdir(d)) != NULL) {
            char child[128];
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                continue;
            if (strlen(path) + 1 + strlen(de->d_name) >= sizeof child)
                continue;
            strcpy(child, path);
            if (child[strlen(child) - 1] != '/')
                strcat(child, "/");
            strcat(child, de->d_name);
            if (depth >= TAR_MAX_DEPTH) {
                fprintf(stderr, "tar: %s: nested deeper than %u levels, skipped\n",
                        child, (unsigned)TAR_MAX_DEPTH);
                ret = 1;
                continue;
            }
            ret |= archive_path(outfd, child, (unsigned char)(depth + 1));
        }
        closedir(d);
        return ret;
    } else {
        int fd;
        unsigned long rem = (unsigned long)st.st_size;
        if (fill_header(tar_blk, clean, 0, rem, (unsigned)st.st_mode) < 0)
            return 1;
        if (write_full(outfd, tar_blk, 512) < 0) {
            fprintf(stderr, "tar: write error\n");
            return 1;
        }
        if (opt_verbose)
            fprintf(stderr, "%s\n", clean);
        fd = open(path, O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
            return 1;
        }
        while (rem > 0) {
            unsigned want = rem > 4096 ? 4096U : (unsigned)rem;
            unsigned outlen;
            int got;
            got = read_full(fd, tar_blk, want);
            if (got < 0) {
                fprintf(stderr, "tar: read %s: %s\n", path, strerror(errno));
                close(fd);
                return 1;
            }
            outlen = zero_tail(tar_blk, (unsigned)got);
            if (write_full(outfd, tar_blk, outlen) < 0) {
                fprintf(stderr, "tar: write error\n");
                close(fd);
                return 1;
            }
            if ((unsigned)got < want)
                break;
            rem -= want;
        }
        close(fd);
        return 0;
    }
}

static void mkdir_parents(const char *path)
{
    char tmp[128];
    char *p;
    if (strlen(path) >= sizeof tmp)
        return;
    strcpy(tmp, path);
    for (p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
}

static int member_wanted(const char *name, char **want, int nwant)
{
    int i;
    if (nwant == 0)
        return 1;
    for (i = 0; i < nwant; ++i) {
        size_t l = strlen(want[i]);
        if (strcmp(name, want[i]) == 0)
            return 1;
        if (strncmp(name, want[i], l) == 0 && name[l] == '/')
            return 1;
    }
    return 0;
}

static int read_archive(int infd, int extract, char **want, int nwant)
{
    unsigned char *hdr = tar_hdr;
    unsigned char *blk = tar_blk;
    int ret = 0;

    for (;;) {
        char *name = tar_name;
        unsigned long size, want_sum, got_sum, rem;
        unsigned mode;
        char type;
        int n, ok, outfd = -1;

        n = read_full(infd, hdr, 512);
        if (n < 0) {
            fprintf(stderr, "tar: read error: %s\n", strerror(errno));
            return 1;
        }
        if (n == 0)
            break;
        if (n < 512) {
            fprintf(stderr, "tar: short read\n");
            return 1;
        }
        if (is_zero_block(hdr))
            break;

        want_sum = parse_oct((const char *)hdr + 148, 8);
        got_sum = header_checksum(hdr);
        if (want_sum != got_sum) {
            fprintf(stderr, "tar: bad header checksum\n");
            return 1;
        }

        if (hdr[345] != '\0') {
            int plen = 0, nlen = 0;
            while (plen < 155 && hdr[345 + plen]) ++plen;
            while (nlen < 100 && hdr[nlen]) ++nlen;
            memcpy(name, hdr + 345, (size_t)plen);
            name[plen] = '/';
            memcpy(name + plen + 1, hdr, (size_t)nlen);
            name[plen + 1 + nlen] = '\0';
        } else {
            int nlen = 0;
            while (nlen < 100 && hdr[nlen]) ++nlen;
            memcpy(name, hdr, (size_t)nlen);
            name[nlen] = '\0';
        }

        size = parse_oct((const char *)hdr + 124, 12);
        mode = (unsigned)parse_oct((const char *)hdr + 100, 8);
        type = (char)hdr[156];
        if (type == '\0')
            type = '0';

        ok = member_wanted(name, want, nwant);
        if (!extract) {
            if (ok) {
                if (opt_verbose)
                    printf("%c%04o %8lu %s\n",
                           type == '5' ? 'd' : '-', mode & 0777, size, name);
                else
                    puts(name);
            }
        } else if (ok) {
            const char *dest = name;
            while (*dest == '/')
                ++dest;
            if (opt_verbose)
                fprintf(stderr, "%s\n", dest);
            if (type == '5' || (dest[0] && dest[strlen(dest) - 1] == '/')) {
                char dtmp[128];
                size_t dl = strlen(dest);
                if (dl < sizeof dtmp) {
                    memcpy(dtmp, dest, dl + 1);
                    while (dl > 1 && dtmp[dl - 1] == '/')
                        dtmp[--dl] = '\0';
                    mkdir_parents(dtmp);
                    mkdir(dtmp, 0755);
                }
            } else if (type == '0') {
                mkdir_parents(dest);
                outfd = open(dest, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (outfd < 0) {
                    fprintf(stderr, "tar: %s: %s\n", dest, strerror(errno));
                    ret = 1;
                }
            }
        }

        rem = size;
        {
            /* A2-1809: move data in 4 KiB chunks over the padded member
             * size instead of one 512-byte block per read/write call.
             * The padded tail (in `left` only) is read and discarded,
             * never written. */
            unsigned long left = size + ((512UL - (size & 511UL)) & 511UL);
            while (left > 0) {
                unsigned chunk = left > 4096UL ? 4096U : (unsigned)left;
                unsigned take = rem > chunk ? chunk : (unsigned)rem;
                n = read_full(infd, blk, chunk);
                if (n < (int)chunk) {
                    fprintf(stderr, "tar: unexpected EOF\n");
                    if (outfd >= 0) close(outfd);
                    return 1;
                }
                if (outfd >= 0 && take > 0) {
                    if (write_full(outfd, blk, take) < 0) {
                        fprintf(stderr, "tar: write %s: %s\n", name, strerror(errno));
                        ret = 1;
                        close(outfd);
                        outfd = -1;
                    }
                }
                rem -= take;
                left -= chunk;
            }
        }
        if (outfd >= 0)
            close(outfd);
    }
    return ret;
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: tar -c|-x|-t [-v] [-f file] [-C dir] [path...]\n");
        return 0;
    }
    char op = 0;
    const char *arch = NULL;
    const char *chdir_to = NULL;
    int i = 1, fd, ret = 0;
    unsigned char *zeros = tar_blk;

    if (argc < 2) {
        fprintf(stderr, "usage: tar -c|-x|-t [-v] [-f file] [-C dir] [path...]\n");
        return 1;
    }

    /* Support traditional dashless first arg like "tar cf out.tar a b" */
    if (argv[1][0] != '-') {
        const char *p = argv[1];
        i = 2;
        while (*p) {
            switch (*p++) {
            case 'c': case 'x': case 't': op = p[-1]; break;
            case 'v': opt_verbose = 1; break;
            case 'f':
                if (*p) { arch = p; p += strlen(p); }
                else if (i < argc) { arch = argv[i++]; }
                else { fprintf(stderr, "tar: -f requires argument\n"); return 1; }
                break;
            case 'C':
                if (*p) { chdir_to = p; p += strlen(p); }
                else if (i < argc) { chdir_to = argv[i++]; }
                else { fprintf(stderr, "tar: -C requires argument\n"); return 1; }
                break;
            default:
                fprintf(stderr, "tar: unknown option -%c\n", p[-1]);
                return 1;
            }
        }
    }

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        const char *p;
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        p = argv[i++] + 1;
        while (*p) {
            switch (*p++) {
            case 'c': case 'x': case 't': op = p[-1]; break;
            case 'v': opt_verbose = 1; break;
            case 'f':
                if (*p) { arch = p; p += strlen(p); }
                else if (i < argc) { arch = argv[i++]; }
                else { fprintf(stderr, "tar: -f requires argument\n"); return 1; }
                break;
            case 'C':
                if (*p) { chdir_to = p; p += strlen(p); }
                else if (i < argc) { chdir_to = argv[i++]; }
                else { fprintf(stderr, "tar: -C requires argument\n"); return 1; }
                break;
            default:
                fprintf(stderr, "tar: unknown option -%c\n", p[-1]);
                return 1;
            }
        }
    }

    if (!op) {
        fprintf(stderr, "tar: must specify one of -c, -x, -t\n");
        return 1;
    }

    if (op == 'c') {
        if (!arch || strcmp(arch, "-") == 0) {
            maux_set_binary(1, 1);
            fd = 1;
        } else {
            fd = open(arch, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) {
                fprintf(stderr, "tar: %s: %s\n", arch, strerror(errno));
                return 1;
            }
        }
        if (chdir_to && chdir(chdir_to) < 0) {
            fprintf(stderr, "tar: %s: %s\n", chdir_to, strerror(errno));
            if (fd != 1) close(fd);
            return 1;
        }
        if (i >= argc) {
            fprintf(stderr, "tar: refusing to create empty archive\n");
            if (fd != 1) close(fd);
            return 1;
        }
        for (; i < argc; ++i)
            ret |= archive_path(fd, argv[i], 1);
        memset(zeros, 0, 512);
        write_full(fd, zeros, 512);
        write_full(fd, zeros, 512);
        if (fd != 1)
            close(fd);
        return ret;
    } else {
        if (!arch || strcmp(arch, "-") == 0) {
            maux_set_binary(0, 1);
            fd = 0;
        } else {
            fd = open(arch, O_RDONLY);
            if (fd < 0) {
                fprintf(stderr, "tar: %s: %s\n", arch, strerror(errno));
                return 1;
            }
        }
        if (chdir_to && chdir(chdir_to) < 0) {
            fprintf(stderr, "tar: %s: %s\n", chdir_to, strerror(errno));
            if (fd != 0) close(fd);
            return 1;
        }
        ret = read_archive(fd, op == 'x', argv + i, argc - i);
        if (fd != 0)
            close(fd);
        return ret;
    }
}
