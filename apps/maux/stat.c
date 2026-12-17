/* stat -- display file and ProDOS metadata
 *   stat [-c FORMAT] file...
 * Format specifiers:
 *   %n  file name
 *   %s  size in bytes
 *   %b  blocks allocated (512-byte ProDOS blocks)
 *   %F  file type description
 *   %a  access permissions in octal
 *   %u  uid (0 on maux)
 *   %g  gid (0 on maux)
 *   %f  raw mode in hex
 */

#include "cli_help.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *type_name(mode_t m)
{
    if (S_ISDIR(m)) return "directory";
    if (S_ISCHR(m)) return "character special file";
    if (S_ISFIFO(m)) return "fifo";
    return "regular file";
}

static void print_fmt(const char *fmt, const char *name, const struct stat *st)
{
    const char *p;
    for (p = fmt; *p; ++p) {
        if (*p != '%' || !p[1]) {
            putchar(*p);
            continue;
        }
        ++p;
        switch (*p) {
        case '%': putchar('%'); break;
        case 'n': fputs(name, stdout); break;
        case 's': printf("%lu", (unsigned long)st->st_size); break;
        case 'b': printf("%lu", (unsigned long)((st->st_size + 511UL) / 512UL)); break;
        case 'F': fputs(type_name(st->st_mode), stdout); break;
        case 'a': printf("%o", (unsigned)(st->st_mode & 0777)); break;
        case 'f': printf("%x", (unsigned)st->st_mode); break;
        case 'u': printf("%u", (unsigned)st->st_uid); break;
        case 'g': printf("%u", (unsigned)st->st_gid); break;
        default:
            putchar('%');
            putchar(*p);
            break;
        }
    }
    putchar('\n');
}

static void print_default(const char *name, const struct stat *st)
{
    unsigned m = (unsigned)(st->st_mode & 0777);
    printf("  File: %s\n", name);
    printf("  Size: %-10lu Blocks: %-6lu %s\n",
           (unsigned long)st->st_size,
           (unsigned long)((st->st_size + 511UL) / 512UL),
           type_name(st->st_mode));
    printf("Access: (0%03o/%c%c%c%c%c%c%c%c%c%c)  Uid: %u  Gid: %u\n",
           m,
           S_ISDIR(st->st_mode) ? 'd' : S_ISCHR(st->st_mode) ? 'c' : '-',
           (m & 0400) ? 'r' : '-', (m & 0200) ? 'w' : '-', (m & 0100) ? 'x' : '-',
           (m & 0040) ? 'r' : '-', (m & 0020) ? 'w' : '-', (m & 0010) ? 'x' : '-',
           (m & 0004) ? 'r' : '-', (m & 0002) ? 'w' : '-', (m & 0001) ? 'x' : '-',
           (unsigned)st->st_uid, (unsigned)st->st_gid);
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: stat [-c format] file...\n");
        return 0;
    }
    int c, i, ret = 0;
    const char *fmt = NULL;
    struct stat st;

    while ((c = getopt(argc, argv, "c:")) != -1) {
        switch (c) {
        case 'c': fmt = optarg; break;
        default:
            fprintf(stderr, "usage: stat [-c format] file...\n");
            return 1;
        }
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: stat [-c format] file...\n");
        return 1;
    }
    for (i = optind; i < argc; ++i) {
        if (stat(argv[i], &st) < 0) {
            fprintf(stderr, "stat: cannot stat '%s': %s\n", argv[i], strerror(errno));
            ret = 1;
            continue;
        }
        if (fmt)
            print_fmt(fmt, argv[i], &st);
        else
            print_default(argv[i], &st);
    }
    return ret;
}
