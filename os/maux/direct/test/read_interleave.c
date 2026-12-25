/* read_interleave -- A2-3680 guest control for the shared lookup/open-inode
 * cache (pdos.c node/ref_ino).  Open /tmp/li/a, read it in chunks across
 * 1024-byte block boundaries, and between chunks run stat, open/read,
 * maux_vstatfs, rename, and directory reads on other files, then compare
 * every byte of the open file with the expected pattern.  A HOST test
 * program staged on a disposable card copy; not installed on a shipped card. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <maux.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SZ 4096u
#define CH 512u

static unsigned checks, bad;
static unsigned char rbuf[CH];

static unsigned char pat(unsigned i)
{
    return (unsigned char)(i * 29u + (i >> 8) * 7u + 0xA5u);
}

static void ck(int ok, const char *what)
{
    checks++;
    if (!ok) {
        bad++;
        printf("FAIL %s errno=%d\n", what, errno);
    }
}

static int write_file(const char *path, unsigned n, unsigned char fill)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    unsigned done = 0;

    if (fd < 0)
        return -1;
    while (done < n) {
        unsigned k = n - done;
        unsigned j;
        if (k > CH)
            k = CH;
        for (j = 0; j < k; j++)
            rbuf[j] = fill;
        if (write(fd, rbuf, (int)k) != (int)k) {
            close(fd);
            return -1;
        }
        done += k;
    }
    return close(fd);
}

static int write_a(void)
{
    int fd = open("/tmp/li/a", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    unsigned done = 0;

    if (fd < 0)
        return -1;
    while (done < SZ) {
        unsigned k = SZ - done;
        unsigned j;
        if (k > CH)
            k = CH;
        for (j = 0; j < k; j++)
            rbuf[j] = pat(done + j);
        if (write(fd, rbuf, (int)k) != (int)k) {
            close(fd);
            return -1;
        }
        done += k;
    }
    return close(fd);
}

static int read_verify(int fd, unsigned *pos, unsigned n)
{
    unsigned done = 0;

    while (done < n) {
        unsigned want = n - done;
        int r, j;
        if (want > CH)
            want = CH;
        r = read(fd, rbuf, (int)want);
        if (r <= 0)
            return -1;
        for (j = 0; j < r; j++)
            if (rbuf[j] != pat((*pos)++))
                return -1;
        done += (unsigned)r;
    }
    return 0;
}

static int count_dir(const char *path)
{
    DIR *d = opendir(path);
    struct dirent *de;
    int names = 0;

    if (!d)
        return -1;
    while ((de = readdir(d)) != 0) {
        if (strcmp(de->d_name, ".") && strcmp(de->d_name, ".."))
            names++;
    }
    closedir(d);
    return names;
}

static void other_ops(int variant)
{
    struct stat st;
    struct maux_vstatfs vf;
    int fd;

    ck(stat(variant ? "/tmp/li/b2" : "/tmp/li/b", &st) == 0,
       variant ? "stat b2" : "stat b");
    fd = open("/tmp/li/c", O_RDONLY);
    if (fd >= 0) {
        char c = 0;
        ck(read(fd, &c, 1) == 1 && c == 'C', "open/read c");
        close(fd);
    } else {
        ck(0, "open c");
    }
    /* /etc is on the Minix root in both plain and --tmpfs cards. */
    ck(maux_vstatfs("/etc", &vf) == 0, "statfs /etc");
    if (!variant) {
        ck(rename("/tmp/li/b", "/tmp/li/b2") == 0, "rename b -> b2");
        ck(count_dir("/tmp/li") == 3, "readdir /tmp/li");
    } else {
        ck(count_dir("/tmp") >= 1, "readdir /tmp");
        ck(stat("/tmp/li/a", &st) == 0 && st.st_size == (off_t)SZ, "stat a size");
    }
}

int main(void)
{
    unsigned pos = 0;
    int afd;

    if (mkdir("/tmp/li", 0755) != 0 && errno != EEXIST) {
        printf("INTERLEAVE_FAIL mkdir errno=%d\n", errno);
        return 1;
    }
    ck(write_a() == 0, "write a");
    ck(write_file("/tmp/li/b", 1, 'B') == 0, "write b");
    ck(write_file("/tmp/li/c", 1, 'C') == 0, "write c");

    afd = open("/tmp/li/a", O_RDONLY);
    ck(afd >= 0, "open a");
    if (afd < 0) {
        printf("INTERLEAVE_FAIL open errno=%d\n", errno);
        return 1;
    }
    ck(read_verify(afd, &pos, 700) == 0, "read 0..699");
    other_ops(0);
    ck(read_verify(afd, &pos, 1500) == 0, "read 700..2199");
    other_ops(1);
    ck(read_verify(afd, &pos, SZ - 2200) == 0, "read 2200..4095");
    ck(pos == SZ, "all bytes");
    close(afd);

    afd = open("/tmp/li/a", O_RDONLY);
    ck(afd >= 0, "reopen a");
    if (afd >= 0) {
        unsigned all = 0;
        ck(read_verify(afd, &all, SZ) == 0 && all == SZ, "reopen full read");
        close(afd);
    }

    printf("INTERLEAVE_%s checks=%u bad=%u\n", bad ? "FAIL" : "OK", checks, bad);
    return bad != 0;
}
