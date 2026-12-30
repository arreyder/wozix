/* Repeat the VFS calls of a static-file server on a deterministic fixture. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const int stream = argc == 2 && !strcmp(argv[1], "/stream.bin");
    const char *path = argc == 2 ? argv[1] : "/index.html";
    uint32_t length = stream ? 128UL * 1024 : argc == 2 ? 4096 : 3072;
    unsigned int chunk = stream ? 1024 : 128;
    unsigned int requests = stream ? 1 : 8;
    struct stat st;
    static unsigned char buf[1024];

    for (unsigned int request = 0; request < requests; ++request) {
        if (stat(path, &st) || st.st_size != length)
            return 1;
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            return 2;
        for (uint32_t offset = 0; offset < length; offset += chunk) {
            if (read(fd, buf, chunk) != (int)chunk)
                return 3;
            for (unsigned int base = 0; base < chunk; base += 128) {
                unsigned char first = (offset >> 7) + (base >> 7);
                for (unsigned int i = 0; i < 128; ++i)
                    if (buf[base + i] != (unsigned char)(first + i))
                        return 4;
            }
        }
        if (read(fd, buf, chunk) != 0 || close(fd))
            return 5;
    }
    puts("STATIC-OK");
    return 0;
}
