/* test_wpu_workloads.c — host-reference differential tests for the
 * A2-1586 offload workloads: adler32, rle_compress, rle_decompress.
 *
 * Reads the wpuasm-assembled `wpu_mod_v1` images from a directory
 * (argv[1], default `build/workloads`), verifies each with wpu_verify(),
 * then runs edge-case vectors through wpu_vm_run() with a 4096-byte
 * arena and compares every result and output byte against an independent
 * host reference.  A deterministic mutation sweep asserts that corrupted
 * images either fail verification or return a known error code, never a
 * crash.  Zero dynamic allocation in the code under test.
 */
#include "wpu_mod.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

#define ARENA_SIZE 4096u

/* --- host references ------------------------------------------------------ */

static uint32_t ref_adler32(const uint8_t *p, size_t n)
{
    uint32_t a = 1u, b = 0u;
    size_t i;
    for (i = 0; i < n; i++) {
        a = (a + p[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

/* (count, byte) pairs, runs capped at 255; returns the output length. */
static size_t ref_rle_compress(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t rp = 0u, wp = 0u;
    while (rp < n) {
        uint8_t byte = in[rp];
        size_t run = 1u;
        while (rp + run < n && in[rp + run] == byte && run < 255u)
            run++;
        out[wp++] = (uint8_t)run;
        out[wp++] = byte;
        rp += run;
    }
    return wp;
}

/* Strict decode: even length, no zero counts, bounded output. */
static int ref_rle_decompress(const uint8_t *in, size_t n, uint8_t *out,
                              size_t cap, size_t *out_n)
{
    size_t rp = 0u, wp = 0u;
    if (n % 2u != 0u)
        return -1;
    while (rp < n) {
        uint8_t count = in[rp], byte = in[rp + 1u];
        uint8_t k;
        if (count == 0u || wp + count > cap)
            return -1;
        for (k = 0u; k < count; k++)
            out[wp++] = byte;
        rp += 2u;
    }
    *out_n = wp;
    return 0;
}

/* --- image loading -------------------------------------------------------- */

static int read_file(const char *path, uint8_t *buf, size_t cap, size_t *n)
{
    FILE *f = fopen(path, "rb");
    size_t got;
    if (!f)
        return -1;
    got = fread(buf, 1, cap, f);
    if (ferror(f) || !feof(f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    *n = got;
    return 0;
}

/* --- execution helper ----------------------------------------------------- */

static uint8_t arena[ARENA_SIZE];

/* Copy `in` to the arena, zero the rest, run the module.  On WPU_OK the
 * arena holds the module's output; *out_n receives `result` bytes. */
static int run_module(const uint8_t *img, size_t img_len, const uint8_t *in,
                      size_t in_len, uint32_t *result, uint8_t *out,
                      size_t *out_n)
{
    wpu_vm_t vm;
    uint32_t res = 0u;
    int rc;
    if (in_len > ARENA_SIZE)
        return -100;
    memset(arena, 0, sizeof arena);
    if (in_len != 0u)
        memcpy(arena, in, in_len);
    rc = wpu_vm_run(img, img_len, arena, sizeof arena, &vm, 0u, &res);
    if (rc != WPU_OK)
        return rc;
    if (result != NULL)
        *result = res;
    if (out != NULL && out_n != NULL) {
        if (res > ARENA_SIZE)
            return -101;
        memcpy(out, arena, res);
        *out_n = res;
    }
    return WPU_OK;
}

static void put32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* [u32 len][payload] request framing shared by all three workloads. */
static size_t build_input(uint8_t *buf, size_t cap, const uint8_t *payload,
                          size_t n)
{
    if (n + 4u > cap)
        return 0u;
    put32le(buf, (uint32_t)n);
    if (n != 0u)
        memcpy(buf + 4u, payload, n);
    return n + 4u;
}

/* --- deterministic vectors ------------------------------------------------ */

static uint32_t lcg_state = 0x1586C0DEu;
static uint32_t lcg(void)
{
    lcg_state = lcg_state * 1664525u + 1013904223u;
    return lcg_state;
}

#define VEC_MAX 300u
typedef struct {
    const char *name;
    uint8_t data[VEC_MAX];
    size_t n;
} vec_t;

static vec_t vecs[12];
static size_t nvecs;

static void fill_lcg(uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = (uint8_t)(lcg() >> 24);
}

static void build_vectors(void)
{
    size_t i;
    memset(vecs, 0, sizeof vecs);
    nvecs = 0;
    vecs[nvecs].name = "empty";
    vecs[nvecs].n = 0u;
    nvecs++;
    vecs[nvecs].name = "one-00";
    vecs[nvecs].data[0] = 0x00u;
    vecs[nvecs].n = 1u;
    nvecs++;
    vecs[nvecs].name = "one-ff";
    vecs[nvecs].data[0] = 0xFFu;
    vecs[nvecs].n = 1u;
    nvecs++;
    vecs[nvecs].name = "two-ab";
    vecs[nvecs].data[0] = 'A';
    vecs[nvecs].data[1] = 'B';
    vecs[nvecs].n = 2u;
    nvecs++;
    vecs[nvecs].name = "two-aa";
    vecs[nvecs].data[0] = 'A';
    vecs[nvecs].data[1] = 'A';
    vecs[nvecs].n = 2u;
    nvecs++;
    vecs[nvecs].name = "run-255";
    memset(vecs[nvecs].data, 'A', 255u);
    vecs[nvecs].n = 255u;
    nvecs++;
    vecs[nvecs].name = "run-256";
    memset(vecs[nvecs].data, 'A', 256u);
    vecs[nvecs].n = 256u;
    nvecs++;
    vecs[nvecs].name = "run-300";
    memset(vecs[nvecs].data, 0x5Au, 300u);
    vecs[nvecs].n = 300u;
    nvecs++;
    vecs[nvecs].name = "alt-64";
    for (i = 0; i < 64u; i++)
        vecs[nvecs].data[i] = (i & 1u) ? 'B' : 'A';
    vecs[nvecs].n = 64u;
    nvecs++;
    vecs[nvecs].name = "lcg-16";
    fill_lcg(vecs[nvecs].data, 16u);
    vecs[nvecs].n = 16u;
    nvecs++;
    vecs[nvecs].name = "lcg-126";
    fill_lcg(vecs[nvecs].data, 126u);
    vecs[nvecs].n = 126u;
    nvecs++;
    vecs[nvecs].name = "lcg-244";
    fill_lcg(vecs[nvecs].data, 244u);
    vecs[nvecs].n = 244u;
    nvecs++;
}

/* --- workload differential runners ---------------------------------------- */

static void check_headers(const uint8_t *img, size_t len, uint32_t ceiling,
                          uint32_t fuel, uint32_t caps)
{
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    CHECK(wpu_parse_header(img, len, &hdr, &code) == WPU_OK);
    CHECK(hdr.mem_ceiling == ceiling);
    CHECK(hdr.stack_ceiling == 8u);
    CHECK(hdr.fuel_budget == fuel);
    CHECK(hdr.caps == caps);
    CHECK(hdr.import_count == 0u);
    CHECK(code != NULL);
}

static void diff_adler(const uint8_t *img, size_t len)
{
    uint8_t in[4u + VEC_MAX];
    size_t i;
    for (i = 0; i < nvecs; i++) {
        uint32_t result = 0u;
        size_t in_len = build_input(in, sizeof in, vecs[i].data, vecs[i].n);
        CHECK(in_len == vecs[i].n + 4u);
        CHECK(run_module(img, len, in, in_len, &result, NULL, NULL) == WPU_OK);
        if (result != ref_adler32(vecs[i].data, vecs[i].n)) {
            failures++;
            printf("FAIL adler32 %s: got 0x%08x want 0x%08x\n", vecs[i].name,
                   result, ref_adler32(vecs[i].data, vecs[i].n));
        }
        checks++;
    }
}

static void diff_compress(const uint8_t *img, size_t len)
{
    uint8_t in[4u + VEC_MAX];
    uint8_t out[2u * VEC_MAX];
    uint8_t ref[2u * VEC_MAX];
    size_t i;
    for (i = 0; i < nvecs; i++) {
        uint32_t result = 0u;
        size_t out_n = 0u, ref_n;
        size_t in_len = build_input(in, sizeof in, vecs[i].data, vecs[i].n);
        ref_n = ref_rle_compress(vecs[i].data, vecs[i].n, ref);
        CHECK(run_module(img, len, in, in_len, &result, out, &out_n) == WPU_OK);
        CHECK(result == ref_n);
        CHECK(out_n == ref_n);
        CHECK(memcmp(out, ref, ref_n) == 0);
    }
}

static void diff_decompress(const uint8_t *img, size_t len)
{
    uint8_t comp[2u * VEC_MAX];
    uint8_t in[4u + 2u * VEC_MAX];
    uint8_t out[ARENA_SIZE];
    uint8_t ref[ARENA_SIZE];
    size_t i;
    for (i = 0; i < nvecs; i++) {
        uint32_t result = 0u;
        size_t clen, out_n = 0u, ref_n = 0u;
        size_t in_len;
        clen = ref_rle_compress(vecs[i].data, vecs[i].n, comp);
        in_len = build_input(in, sizeof in, comp, clen);
        CHECK(ref_rle_decompress(comp, clen, ref, sizeof ref, &ref_n) == 0);
        CHECK(ref_n == vecs[i].n);
        CHECK(run_module(img, len, in, in_len, &result, out, &out_n) == WPU_OK);
        CHECK(result == vecs[i].n);
        CHECK(out_n == vecs[i].n);
        CHECK(memcmp(out, vecs[i].data, vecs[i].n) == 0);
        CHECK(memcmp(out, ref, ref_n) == 0);
    }
}

/* --- fault isolation ------------------------------------------------------ */

static void check_faults(const uint8_t *adler, size_t alen,
                         const uint8_t *comp, size_t clen,
                         const uint8_t *dec, size_t dlen)
{
    uint8_t in[64];
    uint8_t img[4096];
    uint32_t result = 0u;

    /* malformed length prefix walks past the ceiling -> ERR_BOUNDS */
    memset(in, 0, sizeof in);
    put32le(in, 0xFFFFFFFFu);
    CHECK(run_module(adler, alen, in, 8u, &result, NULL, NULL) == WPU_ERR_BOUNDS);
    CHECK(run_module(comp, clen, in, 8u, &result, NULL, NULL) == WPU_ERR_BOUNDS);

    /* fuel starvation: patch the (CRC-exempt) header fuel field and run a
     * valid small request so the length gate passes and the VM runs dry */
    memcpy(img, adler, alen);
    put32le(img + 24, 10u);
    CHECK(wpu_verify(img, alen) == WPU_OK);
    put32le(in, 4u);
    in[4] = 'A';
    in[5] = 'B';
    in[6] = 'C';
    in[7] = 'D';
    CHECK(run_module(img, alen, in, 8u, &result, NULL, NULL) == WPU_ERR_FUEL);

    /* decompress output crossing the 3072 scratch base -> ERR_BOUNDS */
    memset(in, 0, sizeof in);
    put32le(in, 26u); /* 13 pairs */
    {
        size_t k;
        for (k = 0; k < 13u; k++) {
            in[4u + k * 2u] = 255u;
            in[4u + k * 2u + 1u] = 0x41u;
        }
    }
    CHECK(run_module(dec, dlen, in, 4u + 26u, &result, NULL, NULL) ==
          WPU_ERR_BOUNDS);

    /* the same 12 pairs (3060 bytes) stay inside the cap and decode */
    put32le(in, 24u);
    CHECK(run_module(dec, dlen, in, 4u + 24u, &result, NULL, NULL) == WPU_OK);
    CHECK(result == 3060u);

    /* structural rejects on the real images */
    memcpy(img, adler, alen);
    img[0] ^= 0xFFu;
    CHECK(wpu_verify(img, alen) == WPU_ERR_FORMAT);
    memcpy(img, adler, alen);
    img[48] ^= 0x01u; /* code byte: CRC mismatch */
    CHECK(wpu_verify(img, alen) == WPU_ERR_FORMAT);
    CHECK(wpu_verify(adler, alen - 1u) == WPU_ERR_FORMAT); /* truncated */
}

/* --- deterministic mutation sweep ----------------------------------------- */

static int known_rc(int rc)
{
    return rc == WPU_OK || rc == WPU_ERR_FORMAT || rc == WPU_ERR_VERIFY ||
           rc == WPU_ERR_FUEL || rc == WPU_ERR_BOUNDS || rc == WPU_ERR_TRAP ||
           rc == WPU_ERR_CAP;
}

static void sweep(const uint8_t *img, size_t len, const char *name)
{
    uint8_t mut[4096];
    uint8_t in[8];
    uint32_t result = 0u;
    int verified_ok = 0;
    int i;
    put32le(in, 4u);
    in[4] = 0x41u;
    in[5] = 0x42u;
    in[6] = 0x43u;
    in[7] = 0x44u;
    for (i = 0; i < 300; i++) {
        size_t pos = lcg() % len;
        uint8_t flip = (uint8_t)(lcg() & 0xFFu);
        int rc;
        memcpy(mut, img, len);
        mut[pos] ^= flip;
        rc = wpu_verify(mut, len);
        CHECK(known_rc(rc));
        if (rc == WPU_OK) {
            verified_ok++;
            rc = run_module(mut, len, in, sizeof in, &result, NULL, NULL);
            CHECK(known_rc(rc));
        }
    }
    printf("  sweep %s: 300 mutations, %d verified, 0 crashes\n", name,
           verified_ok);
}

/* --- main ----------------------------------------------------------------- */

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "build/workloads";
    static uint8_t adler[4096], comp[4096], dec[4096];
    size_t alen = 0u, clen = 0u, dlen = 0u;
    char path[512];

    snprintf(path, sizeof path, "%s/adler32.wpu", dir);
    if (read_file(path, adler, sizeof adler, &alen) != 0) {
        printf("test_wpu_workloads: cannot read %s\n", path);
        return 1;
    }
    snprintf(path, sizeof path, "%s/rle_compress.wpu", dir);
    if (read_file(path, comp, sizeof comp, &clen) != 0) {
        printf("test_wpu_workloads: cannot read %s\n", path);
        return 1;
    }
    snprintf(path, sizeof path, "%s/rle_decompress.wpu", dir);
    if (read_file(path, dec, sizeof dec, &dlen) != 0) {
        printf("test_wpu_workloads: cannot read %s\n", path);
        return 1;
    }

    CHECK(wpu_verify(adler, alen) == WPU_OK);
    CHECK(wpu_verify(comp, clen) == WPU_OK);
    CHECK(wpu_verify(dec, dlen) == WPU_OK);
    check_headers(adler, alen, 2048u, 100000u, 0u);
    check_headers(comp, clen, 4096u, 200000u, WPU_CAP_OUT_LEN);
    check_headers(dec, dlen, 4096u, 200000u, WPU_CAP_OUT_LEN);

    build_vectors();
    diff_adler(adler, alen);
    diff_compress(comp, clen);
    diff_decompress(dec, dlen);
    check_faults(adler, alen, comp, clen, dec, dlen);
    sweep(adler, alen, "adler32");
    sweep(comp, clen, "rle_compress");
    sweep(dec, dlen, "rle_decompress");

    printf("test_wpu_workloads: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
