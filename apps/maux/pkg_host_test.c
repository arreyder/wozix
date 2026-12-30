/* Host unit test for apps/maux/pkg.c (N16 native client).
 *
 * Compiles the *same* pkg.c used on the 6502 (main renamed, no changes)
 * plus a temp-dir repo dir and bindir. Covers: SHA-256 KATs, parser +
 * list/info, install with byte-exact verify, corrupt-hash fail-closed,
 * path-traversal rejection, ProDOS-name install gate (2A), reinstall
 * overwrite + corrupt-reinstall preservation (2D), malformed-index
 * rejection, install/remove lifecycle, and genuine I/O errors.
 *
 * Build & run from the repo root:
 *   cc -std=c99 -Wall -Wextra -o /tmp/pkg_host_test apps/maux/pkg_host_test.c && /tmp/pkg_host_test
 */
#define _XOPEN_SOURCE 700 /* mkdtemp prototype under -std=c99 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define main pkg_main
#include "pkg.c"
#include "host_tmpdir.h"           /* A2-1698 */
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
    if (!f) {
        printf("test setup failed: %s\n", path);
        exit(2);
    }
    if (n && fwrite(data, 1, n, f) != n) {
        printf("test setup write failed: %s\n", path);
        exit(2);
    }
    fclose(f);
}

/* Hex of sha256(data), via the pkg.c implementation under test. */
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

static int run_pkg(int argc, char **argv)
{
    /* pkg main() only returns; safe to call repeatedly. */
    return pkg_main(argc, argv);
}

int main(void)
{
    char repo[1024], bindir[1024], idx[2048], subd[2048];
    char sha[65], line[512];
    char *mk;
    FILE *f;

    snprintf(line, sizeof line, "%s/pkgtest-XXXXXX", host_tmpdir());
    mk = mkdtemp(line);
    if (!mk) {
        printf("no temp dir\n");
        return 2;
    }
    snprintf(repo, sizeof(repo), "%s/repo", line);
    snprintf(bindir, sizeof(bindir), "%s/bin", line);
    snprintf(subd, sizeof(subd), "%s/files", repo);
    if (mkdir(repo, 0755) || mkdir(bindir, 0755) || mkdir(subd, 0755)) {
        printf("mkdir failed\n");
        return 2;
    }

    /* Known-answer tests for the bundled SHA-256 (FIPS 180-4 vectors). */
    sha_hex((const unsigned char *)"", 0, sha);
    check(!strcmp(sha, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "sha256(\"\") KAT");
    sha_hex((const unsigned char *)"abc", 3, sha);
    check(!strcmp(sha, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "sha256(\"abc\") KAT");

    /* Fixture repo: one good package binary. */
    {
        char fb[2048];
        snprintf(fb, sizeof(fb), "%s/files/tool.bin", repo);
        write_file(fb, "hello maux\n", 11);
    }
    sha_hex((const unsigned char *)"hello maux\n", 11, sha);
    {
        char good[768];
        snprintf(good, sizeof(good), "tool|0.1.0|11|%s|files/tool.bin|A test tool\n", sha);
        snprintf(idx, sizeof(idx), "%s/index.txt", repo);
        write_file(idx, good, strlen(good));
    }

    /* list + info on the good index (through main arg routing). */
    {
        char *a1[] = { "pkg", "-d", repo, "list", NULL };
        check(run_pkg(4, a1) == 0, "main list exits 0");
    }
    {
        char *a1[] = { "pkg", "-d", repo, "info", "tool", NULL };
        check(run_pkg(5, a1) == 0, "main info existing exits 0");
    }
    {
        char *a1[] = { "pkg", "-d", repo, "info", "nope", NULL };
        check(run_pkg(5, a1) != 0, "main info missing fails");
    }
    {
        char *a1[] = { "pkg", NULL };
        char *a2[] = { "pkg", "frobnicate", NULL };
        check(run_pkg(1, a1) != 0, "main no-args fails usage");
        check(run_pkg(2, a2) != 0, "main unknown command fails");
    }

    /* install: byte-exact copy lands in bindir, temp file is gone. */
    {
        char dst[2048], tmpp[2048];
        snprintf(dst, sizeof(dst), "%s/tool", bindir);
        snprintf(tmpp, sizeof(tmpp), "%s/pkg.tmp", bindir);
        remove(dst);
        check(cmd_install(repo, bindir, "tool") == 0, "install exits 0");
        f = fopen(dst, "rb");
        check(f != 0, "installed file exists");
        if (f) {
            char got[16] = {0};
            check(fread(got, 1, 11, f) == 11 && !memcmp(got, "hello maux\n", 11), "installed bytes exact");
            fclose(f);
        }
        check(access(tmpp, F_OK) != 0, "no temp file left behind");
    }

    /* Corrupt the index hash: install must fail closed, no partial kept. */
    {
        char bad[768], dst[2048], tmpp[2048];
        snprintf(bad, sizeof(bad), "tool|0.1.0|11|%s|files/tool.bin|A test tool\n",
            "0000000000000000000000000000000000000000000000000000000000000000");
        write_file(idx, bad, strlen(bad));
        snprintf(dst, sizeof(dst), "%s/tool", bindir);
        snprintf(tmpp, sizeof(tmpp), "%s/pkg.tmp", bindir);
        remove(dst);
        check(cmd_install(repo, bindir, "tool") != 0, "corrupt hash fails install");
        check(access(dst, F_OK) != 0, "failed install keeps no target file");
        check(access(tmpp, F_OK) != 0, "failed install removes temp file");
    }

    /* Traversal attempts fail closed at parse/install time. */
    {
        char evil[768];
        snprintf(evil, sizeof(evil), "ok|0.1.0|11|%s|../evil|A test tool\n", sha);
        write_file(idx, evil, strlen(evil));
        check(cmd_install(repo, bindir, "ok") != 0, "relpath .. rejected");
        check(cmd_install(repo, bindir, "../evil") != 0, "name with / rejected");
    }

    /* ProDOS-illegal target names fail at install (2A gate); the parser
     * itself still accepts them, so the gate under test is cmd_install. */
    {
        char dst[2048];
        const char *illegal[] = { "bad-name", "9tool", "under_score",
                                  "abcdefghijklmnop" /* 16 chars */ };
        size_t k;
        snprintf(dst, sizeof(dst), "%s/tool", bindir);
        remove(dst);
        for (k = 0; k < sizeof(illegal) / sizeof(illegal[0]); k++) {
            char entry[768];
            snprintf(entry, sizeof(entry), "%s|1.0|11|%s|files/tool.bin|illegal\n",
                illegal[k], sha);
            write_file(idx, entry, strlen(entry));
            check(cmd_install(repo, bindir, illegal[k]) != 0, "illegal name rejected");
            check(access(dst, F_OK) != 0, "illegal install keeps no target");
        }
        /* 15-char boundary name is ProDOS-legal and installs fine. */
        {
            char ok[768], dst15[2048], fb15[2048];
            snprintf(fb15, sizeof(fb15), "%s/files/fifteen.bin", repo);
            write_file(fb15, "hello maux\n", 11);
            snprintf(ok, sizeof(ok), "abcdefghijklmno|1.0|11|%s|files/fifteen.bin|fifteen\n", sha);
            write_file(idx, ok, strlen(ok));
            check(cmd_install(repo, bindir, "abcdefghijklmno") == 0, "15-char name installs");
            snprintf(dst15, sizeof(dst15), "%s/abcdefghijklmno", bindir);
            check(access(dst15, F_OK) == 0, "15-char binary present");
            remove(dst15);
        }
    }

    /* Malformed index fails closed; empty index is valid but lists nothing. */
    {
        write_file(idx, "tool|0.1.0|oops\n", strlen("tool|0.1.0|oops\n"));
        check(cmd_list(repo) != 0, "malformed index fails list");
        write_file(idx, "", 0);
        check(cmd_list(repo) == 0, "empty index lists nothing, exit 0");
    }

    /* A2-1406: a legacy index may omit sha256 (5 fields) or leave the
     * field empty; install still checks the size and installs. */
    {
        char legacy[768], dst[2048];
        snprintf(legacy, sizeof(legacy), "tool|0.1.0|11|files/tool.bin|A legacy tool\n");
        write_file(idx, legacy, strlen(legacy));
        snprintf(dst, sizeof(dst), "%s/tool", bindir);
        remove(dst);
        check(cmd_list(repo) == 0, "legacy 5-field index lists");
        check(cmd_install(repo, bindir, "tool") == 0, "legacy index installs without a digest");
        check(access(dst, F_OK) == 0, "legacy install lands the file");
        snprintf(legacy, sizeof(legacy), "tool|0.1.0|11||files/tool.bin|no digest\n");
        write_file(idx, legacy, strlen(legacy));
        remove(dst);
        check(cmd_install(repo, bindir, "tool") == 0, "empty sha256 field installs");
        snprintf(legacy, sizeof(legacy), "tool|0.1.0|11|deadbeef|files/tool.bin|bad\n");
        write_file(idx, legacy, strlen(legacy));
        check(cmd_list(repo) != 0, "a malformed (short) sha256 still fails closed");
    }

    /* A2-1406: the HASH offer's cap policy (the card frame, not the FIFO). */
    check(!pkg_cogs_fits(0) && pkg_cogs_fits(1) && pkg_cogs_fits(1037) &&
          !pkg_cogs_fits(1038), "cogs hash offer caps at COGS_HASH_AQ_MAX");

    /* remove lifecycle against a fresh good index. */
    {
        char good[768], dst[2048];
        snprintf(good, sizeof(good), "tool|0.1.0|11|%s|files/tool.bin|A test tool\n", sha);
        write_file(idx, good, strlen(good));
        check(cmd_install(repo, bindir, "tool") == 0, "reinstall for remove test");
        check(cmd_remove(bindir, "tool") == 0, "remove existing exits 0");
        snprintf(dst, sizeof(dst), "%s/tool", bindir);
        check(access(dst, F_OK) != 0, "remove deletes the binary");
        check(cmd_remove(bindir, "tool") != 0, "remove missing fails");
        check(cmd_remove(bindir, "nope") != 0, "remove never-installed fails");
    }

    /* Reinstall overwrites (remove-then-rename); a corrupt reinstall fails
     * but preserves the previously installed binary. */
    {
        char good[768], dst[2048], tmpp[2048];
        snprintf(good, sizeof(good), "tool|0.1.0|11|%s|files/tool.bin|A test tool\n", sha);
        write_file(idx, good, strlen(good));
        snprintf(dst, sizeof(dst), "%s/tool", bindir);
        snprintf(tmpp, sizeof(tmpp), "%s/pkg.tmp", bindir);
        remove(dst);
        check(cmd_install(repo, bindir, "tool") == 0, "first install ok");
        check(cmd_install(repo, bindir, "tool") == 0, "reinstall overwrites");
        f = fopen(dst, "rb");
        check(f != 0, "reinstalled file present");
        if (f) {
            char got[16] = {0};
            check(fread(got, 1, 11, f) == 11 && !memcmp(got, "hello maux\n", 11), "reinstalled bytes exact");
            fclose(f);
        }
        check(access(tmpp, F_OK) != 0, "reinstall leaves no temp file");
        {
            char bad[768];
            snprintf(bad, sizeof(bad), "tool|0.1.0|11|%s|files/tool.bin|A test tool\n",
                "0000000000000000000000000000000000000000000000000000000000000000");
            write_file(idx, bad, strlen(bad));
            check(cmd_install(repo, bindir, "tool") != 0, "corrupt reinstall fails");
            f = fopen(dst, "rb");
            check(f != 0, "corrupt reinstall preserves binary");
            if (f) {
                char got[16] = {0};
                check(fread(got, 1, 11, f) == 11 && !memcmp(got, "hello maux\n", 11), "preserved bytes exact");
                fclose(f);
            }
            check(access(tmpp, F_OK) != 0, "corrupt reinstall leaves no temp file");
        }
    }
    if (failures)
        printf("pkg-host-test: %d FAILURES\n", failures);
    else
        printf("pkg-host-test: ALL PASS\n");
    return failures != 0;
}
