/* POSIX basename(3) and dirname(3). */
#include <libgen.h>
#include <string.h>

static char dot[] = ".";
static char slash[] = "/";

char *basename(char *path)
{
    size_t len;
    char *p;
    if (!path || !*path)
        return dot;
    len = strlen(path);
    while (len > 1 && path[len - 1] == '/')
        path[--len] = '\0';
    if (len == 1 && path[0] == '/')
        return slash;
    p = strrchr(path, '/');
    return p ? p + 1 : path;
}

char *dirname(char *path)
{
    size_t len;
    if (!path || !*path)
        return dot;
    len = strlen(path);
    while (len > 1 && path[len - 1] == '/')
        --len;
    if (len == 1 && path[0] == '/')
        return slash;
    while (len > 0 && path[len - 1] != '/')
        --len;
    while (len > 1 && path[len - 1] == '/')
        --len;
    if (len == 0)
        return dot;
    path[len] = '\0';
    return path;
}
