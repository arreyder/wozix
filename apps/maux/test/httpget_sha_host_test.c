/* A2-4076/A2-4160/A2-4172: host ASan/UBSan test of httpget_sha.h -- FIPS
 * 180-4 vectors at every chunking, the strict 64-hex parser, the HTTP_DONE
 * total_len truncation check (F6), the temp-file rename fail-closed
 * contract httpget applies to -o with --sha256 (the dst only appears on an
 * exact digest match of a complete body), and the shared httpget_fmt.h
 * formatter (all supported conversions, width/padding, truncation). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../cogsfetch_core.h"
#include "../httpget_sha.h"
#include "../httpget_fmt.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void hexmd(const unsigned char md[32], char out[65])
{
    static const char h[] = "0123456789abcdef";
    int i;
    for (i = 0; i < 32; i++) {
        out[2 * i] = h[md[i] >> 4];
        out[2 * i + 1] = h[md[i] & 15];
    }
    out[64] = 0;
}

static void digest(const unsigned char *d, unsigned n, unsigned step, char out[65])
{
    hg_sha256 s;
    unsigned char md[32];
    unsigned o = 0;
    hg_sha_init(&s);
    while (o < n) {
        unsigned k = n - o < step ? n - o : step;
        hg_sha_update(&s, d + o, k);
        o += k;
    }
    hg_sha_final(&s, md);
    hexmd(md, out);
}

/* Mirror of httpget's -o sequence: write temp, verdict, rename or remove. */
static int fetch_to(const char *dst, const unsigned char *body, unsigned n,
                    int complete, const char *want_hex)
{
    char tmp[256];
    unsigned char want[32], md[32];
    hg_sha256 s;
    FILE *f;
    int bad;

    if (hg_hex_digest(want_hex, want) != 0)
        return 2;
    snprintf(tmp, sizeof tmp, "%s.tmp", dst);
    f = fopen(tmp, "wb");
    if (!f)
        return 1;
    hg_sha_init(&s);
    fwrite(body, 1, n, f);
    hg_sha_update(&s, body, n);
    fclose(f);
    bad = 1;
    if (complete) {
        hg_sha_final(&s, md);
        bad = memcmp(md, want, 32) != 0;
    }
    if (!bad) {
        (void)remove(dst);
        rename(tmp, dst);
    } else {
        (void)remove(tmp);
    }
    return bad;
}

int main(void)
{
    static unsigned char big[4096];
    unsigned char md[32];
    char hx[65], dir[] = "/tmp/wozix-4076-hostXXXXXX", dst[300], tmp[310];
    const char *E = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    const char *ABC = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    const char *L56 = "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1";
    const char *m56 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    unsigned i, st;

    digest((const unsigned char *)"", 0, 1, hx); CHECK(strcmp(hx, E) == 0);
    for (st = 1; st <= 64; st++) {
        digest((const unsigned char *)"abc", 3, st, hx); CHECK(strcmp(hx, ABC) == 0);
        digest((const unsigned char *)m56, 56, st, hx); CHECK(strcmp(hx, L56) == 0);
    }
    for (i = 0; i < sizeof big; i++)
        big[i] = (unsigned char)(i * 7 + 3);
    {
        char ref[65];
        digest(big, sizeof big, 4096, ref);
        for (st = 1; st <= 600; st += 37) {
            digest(big, sizeof big, st, hx);
            CHECK(strcmp(hx, ref) == 0);
        }
        printf("big4096 %s\n", ref);
    }
    /* A2-4160 F6: HTTP_DONE total_len exact-length pass + mismatch reject */
    {
        unsigned char done[7];
        unsigned st = 0;
        unsigned long tot = 0;

        done[0] = 0; done[1] = 200; done[2] = 0;
        done[3] = 11; done[4] = 0; done[5] = 0; done[6] = 0;
        CHECK(cogsfetch_httpdone_parse(done, sizeof done, NULL, &st, &tot) == 0);
        CHECK(st == 200 && tot == 11);
        CHECK(hg_total_ok(11, tot) == 1);     /* exact length passes */
        CHECK(hg_total_ok(10, tot) == 0);     /* truncated stream fails */
        CHECK(hg_total_ok(12, tot) == 0);     /* overlong stream fails */
        /* LE32 total_len > 16 bits (65536) and mismatch */
        done[3] = 0; done[4] = 0; done[5] = 1; done[6] = 0;
        CHECK(cogsfetch_httpdone_parse(done, sizeof done, NULL, &st, &tot) == 0 &&
              tot == 65536UL);
        CHECK(hg_total_ok(65536UL, tot) == 1);
        CHECK(hg_total_ok(65535UL, tot) == 0);
        /* total_len 0 (not reported) imposes no constraint */
        done[3] = 0; done[4] = 0; done[5] = 0; done[6] = 0;
        CHECK(cogsfetch_httpdone_parse(done, sizeof done, NULL, &st, &tot) == 0 &&
              tot == 0);
        CHECK(hg_total_ok(0, tot) == 1 && hg_total_ok(7, tot) == 1);
        /* a pre-total_len 3-byte HTTP_DONE has no total_len to compare */
        CHECK(cogsfetch_httpdone_parse(done, 3, NULL, &st, &tot) == -1);
        printf("httpdone total_len check: PASS (exact pass, short/long mismatch fail, absent tolerated)\n");
    }
    /* A2-4172 USER-01/02: shared hg_snprintf formatter patterns; no %l or
     * %.N used by reachable httpget/netd_ipc sites (verified by source scan). */
    {
        char b[64];
        int n;

        n = hg_snprintf(b, sizeof b, "%s:%c:%u:%d", "hi", 'Z', 42u, -123);
        CHECK(n == (int)strlen(b) && strcmp(b, "hi:Z:42:-123") == 0);
        n = hg_snprintf(b, sizeof b, "%02x/%X/%05u", 0xAu, 0xABCu, 7u);
        CHECK(n == 12 && strcmp(b, "0a/ABC/00007") == 0);
        n = hg_snprintf(b, sizeof b, "v=%u/%u", 12345u, 42u);
        CHECK(n == (int)strlen(b) && strcmp(b, "v=12345/42") == 0);
        n = hg_snprintf(b, sizeof b, "%5u/%s", 7u, "xy");
        CHECK(n == 8 && strcmp(b, "    7/xy") == 0);
        n = hg_snprintf(b, sizeof b, "%u.%u.%u.%u", 1u, 2u, 3u, 4u);
        CHECK(n == 7 && strcmp(b, "1.2.3.4") == 0);
        memset(b, 'X', sizeof b);
        n = hg_snprintf(b, 5, "abcdef");
        CHECK(n == 6 && strcmp(b, "abcd") == 0);
        n = hg_snprintf(b, sizeof b, "100%%");
        CHECK(n == 4 && strcmp(b, "100%") == 0);
        printf("hg_snprintf format check: PASS (conversions, width, truncation)\n");
    }
    /* parser */
    CHECK(hg_hex_digest(ABC, md) == 0);
    hexmd(md, hx); CHECK(strcmp(hx, ABC) == 0);
    CHECK(hg_hex_digest("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD", md) == 0);
    CHECK(hg_hex_digest(NULL, md) == -1);
    CHECK(hg_hex_digest("", md) == -1);
    CHECK(hg_hex_digest("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015a", md) == -1);
    CHECK(hg_hex_digest("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad0", md) == -1);
    CHECK(hg_hex_digest("@a7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", md) == -1);
    CHECK(hg_hex_digest("`a7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", md) == -1);
    CHECK(hg_hex_digest("ga7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", md) == -1);
    /* rename contract */
    CHECK(mkdtemp(dir) != NULL);
    snprintf(dst, sizeof dst, "%s/out", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", dst);
    CHECK(fetch_to(dst, (const unsigned char *)"abc", 3, 1, E) == 1);
    CHECK(access(dst, F_OK) != 0 && access(tmp, F_OK) != 0);
    CHECK(fetch_to(dst, (const unsigned char *)"abc", 3, 0, ABC) == 1);   /* truncated */
    CHECK(access(dst, F_OK) != 0 && access(tmp, F_OK) != 0);
    CHECK(fetch_to(dst, (const unsigned char *)"abc", 3, 1, ABC) == 0);
    CHECK(access(dst, F_OK) == 0 && access(tmp, F_OK) != 0);
    CHECK(fetch_to(dst, (const unsigned char *)"abd", 3, 1, ABC) == 1);   /* existing dst kept */
    {
        FILE *f = fopen(dst, "rb"); char b[4] = {0};
        CHECK(f && fread(b, 1, 3, f) == 3 && memcmp(b, "abc", 3) == 0);
        if (f) fclose(f);
    }
    remove(dst); rmdir(dir);
    printf("httpget_sha_host_test: %s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
