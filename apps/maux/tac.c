/* tac -- concatenate and print files in reverse line order
 *   tac [file...]
 * Reads each file (or stdin if none / "-") into memory and prints lines
 * from last to first, matching GNU tac semantics (including files whose
 * final line lacks a trailing newline). Handles maux/ProDOS high-bit text. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int tac_fd(int fd, const char *name)
{
    char *buf = NULL;
    size_t cap = 0, len = 0;
    char tmp[512];
    int n, i;
    size_t end, start;

    for (;;) {
        n = read(fd, tmp, sizeof tmp);
        if (n < 0) {
            fprintf(stderr, "tac: %s: %s\n", name, strerror(errno));
            free(buf);
            return 1;
        }
        if (n == 0)
            break;
        if (len + (size_t)n > cap) {
            size_t ncap = cap ? cap * 2 : 1024;
            char *nb;
            while (ncap < len + (size_t)n)
                ncap *= 2;
            nb = realloc(buf, ncap);
            if (!nb) {
                fprintf(stderr, "tac: out of memory\n");
                free(buf);
                return 1;
            }
            buf = nb;
            cap = ncap;
        }
        for (i = 0; i < n; ++i) {
            char c = tmp[i] & 0x7F;
            if (c == '\r')
                c = '\n';
            buf[len++] = c;
        }
    }

    if (len == 0) {
        free(buf);
        return 0;
    }

    end = len;
    /* Find lines separated by '\n' from end backwards */
    while (end > 0) {
        size_t p = end - 1;
        /* If current chunk ends with '\n', step before it to find previous '\n' */
        if (buf[p] == '\n') {
            if (p == 0) {
                start = 0;
            } else {
                --p;
                while (p > 0 && buf[p] != '\n')
                    --p;
                start = (buf[p] == '\n') ? p + 1 : 0;
            }
        } else {
            while (p > 0 && buf[p] != '\n')
                --p;
            start = (buf[p] == '\n') ? p + 1 : 0;
        }
        if (fwrite(buf + start, 1, end - start, stdout) != end - start) {
            fprintf(stderr, "tac: write error\n");
            free(buf);
            return 1;
        }
        end = start;
    }

    free(buf);
    return 0;
}

int main(int argc, char *argv[])
{
    int i, ret = 0, fd;

    if (argc <= 1)
        return tac_fd(0, "-");

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-") == 0) {
            ret |= tac_fd(0, "-");
        } else {
            fd = open(argv[i], O_RDONLY);
            if (fd < 0) {
                fprintf(stderr, "tac: %s: %s\n", argv[i], strerror(errno));
                ret = 1;
                continue;
            }
            ret |= tac_fd(fd, argv[i]);
            close(fd);
        }
    }
    return ret;
}
