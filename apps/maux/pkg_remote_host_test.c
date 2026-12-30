/* Host test for the A2-1076 remote/static-repo side of apps/maux/pkg.c:
 * /etc/pkg.repos config (pkg repo list/add/remove), `pkg update` into the
 * cache from a local dir AND a loopback HTTP server (forked child serving
 * this test's temp httprepo), cached list/info/install, corrupt-download
 * SHA-256 fail-closed over HTTP, upgrade via installed.txt tracking, and
 * lowercase + 0755 installs.
 *
 * Builds & runs (or see scripts/test-pkg-remote.sh):
 *   cc -std=c99 -Wall -Wextra -o /tmp/pkg_remote_host_test \
 *      apps/maux/pkg_remote_host_test.c && /tmp/pkg_remote_host_test
 */
#define _XOPEN_SOURCE 700
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define main pkg_main
#include "pkg.c"
#undef main

static int failures;

static void check(int cond, const char *what)
{
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void write_file(const char *path, const void *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f || (n && fwrite(data, 1, n, f) != n)) {
        printf("test setup failed: %s\n", path);
        exit(2);
    }
    fclose(f);
}

static int file_contains(const char *path, const char *needle)
{
    static char buf[8192];
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f)
        return 0;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

static void sha_hex(const unsigned char *data, size_t n, char out[65])
{
    static const char *h = "0123456789abcdef";
    PkgSha256 c;
    unsigned char raw[32];
    int i;
    sha_init(&c);
    sha_update(&c, data, n);
    sha_final(&c, raw);
    for (i = 0; i < 32; i++) {
        out[2 * i] = h[(raw[i] >> 4) & 0xF];
        out[2 * i + 1] = h[raw[i] & 0xF];
    }
    out[64] = '\0';
}

/* --- loopback HTTP server child: serves files under root by URL path --- */

static const char *srv_root;

static void srv_send_all(int fd, const void *buf, size_t n)
{
    const char *p = (const char *)buf;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w <= 0)
            return;
        p += w;
        n -= (size_t)w;
    }
}

static pid_t start_server(int *port_out)
{
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    socklen_t alen = sizeof(a);
    int pfd[2];
    pid_t pid;
    if (ls < 0)
        return -1;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000001UL);
    a.sin_port = 0;
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 8) != 0)
        return -1;
    if (getsockname(ls, (struct sockaddr *)&a, &alen) != 0)
        return -1;
    *port_out = ntohs(a.sin_port);
    if (pipe(pfd) != 0)
        return -1;
    pid = fork();
    if (pid == 0) {
        /* child: report readiness then serve until killed */
        close(pfd[0]);
        (void)!write(pfd[1], "r", 1);
        close(pfd[1]);
        signal(SIGPIPE, SIG_IGN);
        for (;;) {
            int c = accept(ls, NULL, NULL);
            char req[1024];
            size_t got = 0;
            ssize_t r;
            if (c < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            /* read request headers (until CRLFCRLF) */
            while (got < sizeof(req) - 1 &&
                   (r = read(c, req + got, 1)) == 1) {
                got += (size_t)r;
                if (got >= 4 && !memcmp(req + got - 4, "\r\n\r\n", 4))
                    break;
            }
            req[got] = '\0';
            /* inline serve with the request we just read */
            {
                char path[512], full[2048], hdr[256];
                if (sscanf(req, "%*s %511s", path) != 1)
                    path[0] = '\0';
                if (strstr(path, "corrupt.bin")) {
                    static const char body[] = "XXXXXcorrupt";
                    snprintf(hdr, sizeof(hdr),
                             "HTTP/1.0 200 OK\r\nContent-Length: %u\r\n\r\n",
                             (unsigned)(sizeof(body) - 1));
                    srv_send_all(c, hdr, strlen(hdr));
                    srv_send_all(c, body, sizeof(body) - 1);
                } else {
                    FILE *f;
                    snprintf(full, sizeof(full), "%s%s", srv_root, path);
                    f = fopen(full, "rb");
                    if (!f) {
                        static const char nf[] =
                            "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n";
                        srv_send_all(c, nf, sizeof(nf) - 1);
                    } else {
                        static unsigned char all[65536];
                        long total = 0;
                        size_t rr;
                        while ((rr = fread(all + total, 1,
                                           sizeof(all) - (size_t)total, f)) > 0)
                            total += (long)rr;
                        fclose(f);
                        snprintf(hdr, sizeof(hdr),
                                 "HTTP/1.0 200 OK\r\nContent-Length: %ld\r\n\r\n", total);
                        srv_send_all(c, hdr, strlen(hdr));
                        srv_send_all(c, all, (size_t)total);
                    }
                }
            }
            close(c);
        }
        _exit(0);
    }
    close(pfd[1]);
    {
        char ch;
        if (read(pfd[0], &ch, 1) != 1)
            return -1;
    }
    close(pfd[0]);
    close(ls);
    return pid;
}

int main(void)
{
    static char root[1024], localrepo[1200], httprepo[1200], bindir[1200];
    static char reposfile[1200], cachedir[1200], dbfile[1200];
    static char httpurl[256], idx[2048], line[768], p1[2048], p2[2048], p3[2048];
    char sha[65];
    int port = 0;
    pid_t srv;
    struct stat st;

    if (!mkdtemp(strcpy(root, "/tmp/pkgremote-XXXXXX"))) {
        printf("mkdtemp failed\n");
        return 2;
    }
    snprintf(localrepo, sizeof(localrepo), "%s/localrepo", root);
    snprintf(httprepo, sizeof(httprepo), "%s/httprepo", root);
    snprintf(bindir, sizeof(bindir), "%s/bin", root);
    snprintf(reposfile, sizeof(reposfile), "%s/pkg.repos", root);
    snprintf(cachedir, sizeof(cachedir), "%s/cache/pkg", root);
    snprintf(dbfile, sizeof(dbfile), "%s/db/pkg/installed.txt", root);
    pkg_repos_file = reposfile;
    pkg_cache_dir = cachedir;
    pkg_db_file = dbfile;
    if (mkdir(localrepo, 0755) || mkdir(httprepo, 0755) || mkdir(bindir, 0755)) {
        printf("mkdir failed\n");
        return 2;
    }

    /* local repo fixture: tool 0.1.0 */
    snprintf(p1, sizeof(p1), "%s/files", localrepo);
    mkdir(p1, 0755);
    snprintf(p2, sizeof(p2), "%s/files/tool.bin", localrepo);
    write_file(p2, "hello maux\n", 11);
    sha_hex((const unsigned char *)"hello maux\n", 11, sha);
    snprintf(line, sizeof(line),
             "tool|0.1.0|11|%s|files/tool.bin|local tool\n"
             "legacy|0.1.0|11|files/tool.bin|legacy five-field line\n", sha);
    snprintf(idx, sizeof(idx), "%s/index.txt", localrepo);
    write_file(idx, line, strlen(line));

    /* http repo fixture: webtool (good) + corrupt (served bytes flipped) */
    snprintf(p1, sizeof(p1), "%s/files", httprepo);
    mkdir(p1, 0755);
    snprintf(p2, sizeof(p2), "%s/files/webtool.bin", httprepo);
    write_file(p2, "webtool body\n", 13);
    snprintf(p3, sizeof(p3), "%s/files/corrupt.bin", httprepo);
    write_file(p3, "good!corrupt", 12);
    {
        char sha1[65], sha2[65];
        static char both[1024];
        sha_hex((const unsigned char *)"webtool body\n", 13, sha1);
        sha_hex((const unsigned char *)"good!corrupt", 12, sha2);
        snprintf(both, sizeof(both),
                 "%s|%s|webtool|1.0|13|%s|files/webtool.bin|web tool\n"
                 "%s|%s|corrupt|1.0|12|%s|files/corrupt.bin|corrupts in transit\n",
                 "", "", sha1, "", "", sha2);
        /* build lines in the real 6-field order: name|ver|size|sha|rel|sum */
        snprintf(both, sizeof(both),
                 "webtool|1.0|13|%s|files/webtool.bin|web tool\n"
                 "corrupt|1.0|12|%s|files/corrupt.bin|corrupts in transit\n",
                 sha1, sha2);
        snprintf(idx, sizeof(idx), "%s/index.txt", httprepo);
        write_file(idx, both, strlen(both));
    }

    srv_root = httprepo;
    srv = start_server(&port);
    if (srv < 0) {
        printf("server start failed\n");
        return 2;
    }
    snprintf(httpurl, sizeof(httpurl), "http://127.0.0.1:%d", port);

    /* repo add/list/remove */
    {
        char *a1[] = { "pkg", "repo", "add", localrepo, NULL };
        char *a2[] = { "pkg", "repo", "add", httpurl, NULL };
        char *a3[] = { "pkg", "repo", "add", httpurl, NULL };
        char *a4[] = { "pkg", "repo", "list", NULL };
        check(pkg_main(4, a1) == 0, "repo add local");
        check(pkg_main(4, a2) == 0, "repo add http");
        check(pkg_main(4, a3) == 0, "repo add duplicate is ok");
        check(pkg_main(3, a4) == 0, "repo list");
        check(file_contains(reposfile, localrepo) && file_contains(reposfile, httpurl),
              "repos file has both repos");
    }

    /* update: local copy + http fetch into cache with sidecars */
    {
        char *a[] = { "pkg", "update", NULL };
        static char c0[1400], c1[1400];
        check(pkg_main(2, a) == 0, "update exits 0");
        snprintf(c0, sizeof(c0), "%s/repo0.txt", cachedir);
        snprintf(c1, sizeof(c1), "%s/repo1.txt", cachedir);
        check(file_contains(c0, "#pkg-repo ") && file_contains(c0, "tool|0.1.0|"),
              "cache0 sidecar + local index");
        check(file_contains(c1, httpurl) && file_contains(c1, "webtool|1.0|"),
              "cache1 sidecar + http index");
    }

    /* cached list/info through main */
    {
        char *al[] = { "pkg", "list", NULL };
        char *ai[] = { "pkg", "info", "webtool", NULL };
        char *ax[] = { "pkg", "info", "nope", NULL };
        check(pkg_main(2, al) == 0, "cached list");
        check(pkg_main(3, ai) == 0, "cached info");
        check(pkg_main(3, ax) != 0, "cached info missing fails");
    }

    /* install from http origin: bytes exact, lowercase, 0755, tracked */
    check(cmd_install_cached(bindir, "webtool") == 0, "install webtool over http");
    snprintf(p1, sizeof(p1), "%s/webtool", bindir);
    {
        FILE *f = fopen(p1, "rb");
        char got[32] = {0};
        check(f != 0, "webtool installed file exists");
        if (f) {
            size_t r = fread(got, 1, sizeof(got) - 1, f);
            fclose(f);
            check(r == 13 && !memcmp(got, "webtool body\n", 13), "webtool bytes exact");
        }
    }
    check(stat(p1, &st) == 0 && (st.st_mode & 0777) == 0755, "installed mode 0755");
    check(file_contains(dbfile, "webtool|1.0|"), "installed.txt tracks webtool");

    /* install from local origin */
    check(cmd_install_cached(bindir, "tool") == 0, "install tool from local repo");
    check(file_contains(dbfile, "tool|0.1.0|"), "installed.txt tracks tool");
    check(cmd_install_cached(bindir, "legacy") == 0,
          "legacy 5-field index installs without a digest");

    /* corrupt download over http: SHA mismatch must fail closed */
    check(cmd_install_cached(bindir, "corrupt") != 0, "corrupt http install fails");
    snprintf(p1, sizeof(p1), "%s/corrupt", bindir);
    check(access(p1, F_OK) != 0, "corrupt install keeps no target");
    snprintf(p1, sizeof(p1), "%s/pkg.tmp", bindir);
    check(access(p1, F_OK) != 0, "corrupt install removes temp");
    check(!file_contains(dbfile, "corrupt|"), "corrupt install not tracked");

    /* 404 repo: update fails for it, keeps no cache file, others intact */
    {
        char badurl[300];
        char *aa[] = { "pkg", "repo", "add", badurl, NULL };
        char *au[] = { "pkg", "update", NULL };
        static char c2[1400];
        snprintf(badurl, sizeof(badurl), "%s/missing", httpurl);
        check(pkg_main(4, aa) == 0, "repo add 404 repo");
        check(pkg_main(2, au) != 0, "update with 404 repo fails");
        snprintf(c2, sizeof(c2), "%s/repo2.txt", cachedir);
        check(access(c2, F_OK) != 0, "404 update leaves no cache file");
        {
            char *ar[] = { "pkg", "repo", "remove", badurl, NULL };
            check(pkg_main(4, ar) == 0, "repo remove 404 repo");
        }
        check(pkg_main(2, au) == 0, "update clean again");
    }

    /* upgrade: bump local tool to 0.2.0, update, upgrade, bytes+db move */
    sha_hex((const unsigned char *)"hello maux v2\n", 14, sha);
    snprintf(p2, sizeof(p2), "%s/files/tool.bin", localrepo);
    write_file(p2, "hello maux v2\n", 14);
    snprintf(line, sizeof(line), "tool|0.2.0|14|%s|files/tool.bin|local tool\n", sha);
    snprintf(idx, sizeof(idx), "%s/index.txt", localrepo);
    write_file(idx, line, strlen(line));
    {
        char *au[] = { "pkg", "update", NULL };
        check(pkg_main(2, au) == 0, "update after bump");
    }
    check(cmd_upgrade(bindir) == 0, "upgrade exits 0");
    snprintf(p1, sizeof(p1), "%s/tool", bindir);
    {
        FILE *f = fopen(p1, "rb");
        char got[32] = {0};
        check(f != 0, "upgraded tool exists");
        if (f) {
            size_t r = fread(got, 1, sizeof(got) - 1, f);
            fclose(f);
            check(r == 14 && !memcmp(got, "hello maux v2\n", 14), "upgraded bytes exact");
        }
    }
    check(file_contains(dbfile, "tool|0.2.0|"), "installed.txt upgraded to 0.2.0");
    check(cmd_upgrade(bindir) == 0, "second upgrade is a no-op success");

    /* remove: file + tracking line gone */
    check(cmd_remove(bindir, "tool") == 0, "remove tool");
    snprintf(p1, sizeof(p1), "%s/tool", bindir);
    check(access(p1, F_OK) != 0, "removed file gone");
    check(!file_contains(dbfile, "\ntool|") && !file_contains(dbfile, "tool|0.2.0|"),
          "removed package untracked");
    check(cmd_remove(bindir, "tool") != 0, "second remove fails");

    /* repo remove: http repo drops out of the config */
    {
        char *ar[] = { "pkg", "repo", "remove", httpurl, NULL };
        check(pkg_main(4, ar) == 0, "repo remove http");
        check(!file_contains(reposfile, httpurl), "repos file no longer has http repo");
        check(pkg_main(4, ar) != 0, "repo remove missing fails");
    }

    kill(srv, SIGTERM);
    printf("pkg-remote-host-test: %s (%d failures)\n",
           failures ? "FAILURES" : "ALL PASS", failures);
    return failures ? 1 : 0;
}
