/* crontab -- install, list, or remove /etc/crontab (A2-665).
 *
 *   crontab -l          print the current table (exit 1 when there is none)
 *   crontab -r          remove the table (exit 1 when there is none)
 *   crontab <file>      validate the file with cron_core.h and install it
 *                       as /etc/crontab; an invalid file is rejected with
 *                       the offending line number and the live table is
 *                       left untouched
 *
 * crond re-reads /etc/crontab every minute, so install takes effect
 * without restarting anything.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "cron_core.h"

#define CRON_PATH    "/etc/crontab"
#define CRON_FILEMAX 4095

static char text[CRON_FILEMAX + 2];

static int read_whole(const char *path, int *lenp)
{
    int fd = open(path, O_RDONLY), n;
    char extra;

    if (fd < 0)
        return -1;
    n = read(fd, text, sizeof text - 2);
    if (n >= 0 && n == (int)sizeof text - 2) {
        /* Might be truncated mid-line (a cut line could parse as a
         * different valid entry), so prove the file ends here. */
        if (read(fd, &extra, 1) != 0)
            n = -2;
    }
    close(fd);
    if (n < 0)
        return n == -2 ? -2 : -1;
    text[n] = '\0';
    *lenp = n;
    return 0;
}

/* Validate the staged file body; the rule lives in cron_core.h so the host
 * tests drive the exact code the target runs. */
static int cron_validate(void)
{
    return cron_validate_text(text);
}

static void usage(void)
{
    fputs("usage: crontab [-l | -r | <file>]\n", stderr);
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    int n, bad, fd, w;

    if (argc != 2) {
        usage();
        return 2;
    }
    if (strcmp(argv[1], "-l") == 0) {
        if (read_whole(CRON_PATH, &n) < 0) {
            fprintf(stderr, "crontab: no crontab\n");
            return 1;
        }
        if (n > 0 && fwrite(text, 1, (size_t)n, stdout) != (size_t)n) {
            fprintf(stderr, "crontab: cannot write stdout\n");
            return 1;
        }
        return 0;
    }
    if (strcmp(argv[1], "-r") == 0) {
        if (unlink(CRON_PATH) < 0) {
            fprintf(stderr, "crontab: no crontab\n");
            return 1;
        }
        return 0;
    }
    if (argv[1][0] == '-') {
        usage();
        return 2;
    }
    {
        int rr = read_whole(argv[1], &n);
        if (rr == -2) {
            fprintf(stderr, "crontab: %s: too long (max %d bytes)\n", argv[1], CRON_FILEMAX);
            return 1;
        }
        if (rr < 0) {
            fprintf(stderr, "crontab: cannot read %s: %s\n", argv[1], strerror(errno));
            return 1;
        }
    }
    bad = cron_validate();
    if (bad > 0) {
        fprintf(stderr, "crontab: %s:%d: invalid entry, not installed\n", argv[1], bad);
        return 1;
    }
    fd = open(CRON_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        fprintf(stderr, "crontab: cannot write %s: %s\n", CRON_PATH, strerror(errno));
        return 1;
    }
    w = write(fd, text, (unsigned)n);
    close(fd);
    if (w != n) {
        fprintf(stderr, "crontab: short write to %s\n", CRON_PATH);
        return 1;
    }
    printf("crontab: installed %s (%d bytes)\n", argv[1], n);
    return 0;
}
