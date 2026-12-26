/* gdlenprobe -- A2-3837 guest probe for the kernel PRC_GETDENTS length
 * cap (KERN-01). Issues real MLI $DC calls with request lengths 256, 0
 * and 512 against a canary-filled 512-byte buffer and prints the error,
 * transferred count and canary verdict for each. The kernel must cap
 * only requests over 512: 256 must stay 256 (canary intact past byte
 * 256) and 0 must transfer nothing and write nothing. */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>

unsigned char maux_syscall(unsigned char call, void *parm);

static unsigned char buf[512];
static unsigned char parm[16];

static int canary_from(unsigned n)
{
    unsigned i;
    for (i = n; i < 512; i++)
        if (buf[i] != 0xAA)
            return 0;
    return 1;
}

static unsigned probe(int fd, unsigned len, const char *tag)
{
    unsigned e, trans;
    memset(buf, 0xAA, sizeof buf);
    memset(parm, 0, sizeof parm);
    parm[0] = 9;
    parm[1] = (unsigned char)fd;
    parm[2] = (unsigned char)(unsigned)buf;
    parm[3] = (unsigned char)((unsigned)buf >> 8);
    parm[4] = (unsigned char)len;
    parm[5] = (unsigned char)(len >> 8);
    parm[6] = 0;
    parm[7] = 0xFF;
    parm[8] = 0xFF;
    e = maux_syscall(0xDC, parm);
    trans = parm[7] | ((unsigned)parm[8] << 8);
    printf("%s err=%u trans=%u canary=%d\n", tag, e, trans,
           canary_from(trans <= 512 ? trans : 512));
    printf("%sFULL err=%u trans=%u aa=%d\n", tag, e, trans,
           canary_from(0));
    return trans;
}

int main(int argc, char **argv)
{
    int fd;
    unsigned t256, t0, t512;
    if (argc < 2)
        return 2;
    fd = open(argv[1], O_RDONLY);
    if (fd < 0) {
        printf("OPENFAIL\n");
        return 1;
    }
    t256 = probe(fd, 256, "LEN256");
    t0 = probe(fd, 0, "LEN0");
    t512 = probe(fd, 512, "LEN512");
    printf("DONE t256=%u t0=%u t512=%u\n", t256, t0, t512);
    return !(t256 <= 256 && t0 == 0);
}
