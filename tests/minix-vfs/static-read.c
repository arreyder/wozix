/* Repeat the VFS calls of a static-file server on a deterministic fixture. */
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *path = argc == 2 ? argv[1] : "/index.html";
    unsigned int length = argc == 2 ? 4096 : 3072;
    struct stat st;
    unsigned char buf[128];

    for (unsigned int request = 0; request < 8; ++request) {
        if (stat(path, &st) || st.st_size != length)
            return 1;
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            return 2;
        for (unsigned int offset = 0; offset < length; offset += sizeof(buf)) {
            if (read(fd, buf, sizeof(buf)) != sizeof(buf))
                return 3;
            unsigned char first = offset / sizeof(buf);
            for (unsigned int i = 0; i < sizeof(buf); ++i)
                if (buf[i] != (unsigned char)(first + i))
                    return 4;
        }
        if (read(fd, buf, sizeof(buf)) != 0 || close(fd))
            return 5;
    }
    puts("STATIC-OK");
    return 0;
}
