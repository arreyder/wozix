/*
 * wpu-pack — reference wpu_mod_v1 (.wmod) packer, inspector and
 * rejection-fixture generator (A2-1596).
 *
 * Builds the built-in host-call reference modules (sum/xor/crc32), lets
 * a host inspect + verify any .wmod, and emits deliberately malformed
 * fixtures for the loader/verifier rejection tests. Every file it packs
 * is passed through wpu_verify() and executed once with a zeroed arena
 * as a self-test, so a packed .wmod is known-good before it leaves the
 * tool.
 *
 * Zero dynamic allocation: one static image buffer, bounded I/O.
 * Exit codes: 0 ok, 2 usage, 3 I/O, 4 invalid/failed verification.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wpu_mod.h"

#define PACK_MAX (WPU_HEADER_LEN + WPU_IMPORT_LEN * WPU_IMPORT_MAX + \
                  WPU_CODE_MAX) /* 4208 */

static uint8_t g_img[PACK_MAX + 1u];
static uint8_t g_arena[WPU_MEM_MAX];

typedef struct {
    const char *name;
    uint32_t module_id;
    uint32_t host_id;
    uint32_t cap_bit;
} pack_ref_t;

static const pack_ref_t g_refs[] = {
    {"sum", 0xA250u, WPU_HOST_REDUCE_SUM, WPU_CAP_REDUCE},
    {"xor", 0xA251u, WPU_HOST_XOR_FOLD, WPU_CAP_XOR_FOLD},
    {"crc32", 0xA252u, WPU_HOST_CRC32, WPU_CAP_CRC32}
};

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static const char *err_name(int code)
{
    switch (code) {
    case WPU_OK: return "ok";
    case WPU_ERR_FORMAT: return "format";
    case WPU_ERR_VERIFY: return "verify";
    case WPU_ERR_FUEL: return "fuel";
    case WPU_ERR_BOUNDS: return "bounds";
    case WPU_ERR_TRAP: return "trap";
    case WPU_ERR_CAP: return "cap";
    default: return "?";
    }
}

/* Reference module body: result = host_call(mem[0..256)). */
static uint16_t pack_code(uint8_t *code, uint32_t host_id)
{
    uint16_t n = 0u;
    code[n++] = WPU_OP_PUSH;
    put32(&code[n], 0u);
    n = (uint16_t)(n + 4u);
    code[n++] = WPU_OP_PUSH;
    put32(&code[n], 256u);
    n = (uint16_t)(n + 4u);
    code[n++] = WPU_OP_CALL_HOST;
    put32(&code[n], host_id);
    n = (uint16_t)(n + 4u);
    code[n++] = WPU_OP_RET;
    return n;
}

/* Build the named reference module into g_img; returns its length or 0. */
static uint16_t pack_build(const char *name)
{
    uint8_t code[32];
    const pack_ref_t *ref = NULL;
    uint16_t clen, i;
    size_t k;

    for (k = 0u; k < sizeof(g_refs) / sizeof(g_refs[0]); k++) {
        if (strcmp(name, g_refs[k].name) == 0) {
            ref = &g_refs[k];
            break;
        }
    }
    if (ref == NULL) {
        return 0u;
    }
    clen = pack_code(code, ref->host_id);
    memset(g_img, 0, PACK_MAX);
    put32(&g_img[0], WPU_MAGIC);
    put16(&g_img[4], (uint16_t)WPU_VERSION);
    put16(&g_img[6], (uint16_t)WPU_HEADER_LEN);
    put32(&g_img[8], ref->module_id);
    put16(&g_img[12], clen);
    put16(&g_img[14], 0u);
    put32(&g_img[16], 256u);  /* mem_ceiling */
    put32(&g_img[20], 8u);    /* stack_ceiling */
    put32(&g_img[24], 1000u); /* fuel_budget */
    put32(&g_img[28], ref->cap_bit);
    put32(&g_img[32], 0u);    /* entrypoint */
    put32(&g_img[36], wpu_crc32(code, clen));
    put32(&g_img[40], 1u);    /* import_count */
    put32(&g_img[48], ref->host_id);
    put32(&g_img[52], ref->cap_bit);
    for (i = 0u; i < clen; i++) {
        g_img[56u + i] = code[i];
    }
    return (uint16_t)(56u + clen);
}

static int write_bytes(const char *path, const uint8_t *buf, size_t len)
{
    FILE *f = fopen(path, "wb");
    size_t w;
    if (f == NULL) {
        return -1;
    }
    w = fwrite(buf, 1, len, f);
    if (fclose(f) != 0) {
        return -1;
    }
    return w == len ? 0 : -1;
}

static int read_file(const char *path, uint8_t *buf, size_t cap, size_t *len)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (f == NULL) {
        return -1;
    }
    n = fread(buf, 1, cap, f);
    if (ferror(f)) {
        fclose(f);
        return -1;
    }
    if (n == cap && fgetc(f) != EOF) {
        fclose(f);
        return -2; /* larger than cap */
    }
    fclose(f);
    *len = n;
    return 0;
}

static int cmd_build(const char *name, const char *out)
{
    uint16_t len = pack_build(name);
    wpu_vm_t vm;
    uint32_t result = 0u;
    int rc;

    if (len == 0u) {
        fprintf(stderr, "wpu-pack: unknown module '%s' (try: wpu-pack list)\n",
                name);
        return 2;
    }
    rc = wpu_verify(g_img, len);
    if (rc != WPU_OK) {
        fprintf(stderr, "wpu-pack: internal: built module failed verify (%s)\n",
                err_name(rc));
        return 4;
    }
    memset(g_arena, 0, sizeof(g_arena));
    rc = wpu_vm_run(g_img, len, g_arena, sizeof(g_arena), &vm, &result);
    if (rc != WPU_OK) {
        fprintf(stderr, "wpu-pack: internal: selftest failed (%s)\n",
                err_name(rc));
        return 4;
    }
    if (write_bytes(out, g_img, len) != 0) {
        fprintf(stderr, "wpu-pack: cannot write %s\n", out);
        return 3;
    }
    printf("pack name=%s module_id=0x%08lx bytes=%u code_len=%u "
           "code_crc=0x%08lx verify=ok selftest=%lu file=%s\n",
           name, (unsigned long)rd32(&g_img[8]), (unsigned)len,
           (unsigned)rd16(&g_img[12]), (unsigned long)rd32(&g_img[36]),
           (unsigned long)result, out);
    return 0;
}

static int cmd_inspect(const char *path)
{
    size_t len = 0u;
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    int rr, rc;
    size_t i;

    rr = read_file(path, g_img, PACK_MAX, &len);
    if (rr == -2) {
        printf("file=%s verify=fail:too-large max=%u\n", path,
               (unsigned)PACK_MAX);
        return 4;
    }
    if (rr != 0) {
        fprintf(stderr, "wpu-pack: cannot read %s\n", path);
        return 3;
    }
    rc = wpu_parse_header(g_img, len, &hdr, &code);
    if (rc == WPU_OK) {
        rc = wpu_verify(g_img, len);
    }
    if (rc != WPU_OK) {
        printf("file=%s bytes=%zu verify=fail:%s\n", path, len,
               err_name(rc));
        return 4;
    }
    printf("file=%s bytes=%zu magic=0x%08lx version=%u header_len=%u "
           "module_id=0x%08lx code_len=%lu mem_ceiling=%lu "
           "stack_ceiling=%lu fuel=%lu caps=0x%08lx entry=%lu "
           "imports=%lu code_crc=0x%08lx verify=ok\n",
           path, len, (unsigned long)rd32(&g_img[0]),
           (unsigned)rd16(&g_img[4]), (unsigned)rd16(&g_img[6]),
           (unsigned long)hdr.module_id, (unsigned long)hdr.code_len,
           (unsigned long)hdr.mem_ceiling, (unsigned long)hdr.stack_ceiling,
           (unsigned long)hdr.fuel_budget, (unsigned long)hdr.caps,
           (unsigned long)hdr.entrypoint, (unsigned long)hdr.import_count,
           (unsigned long)hdr.code_crc32);
    for (i = 0u; i < hdr.import_count && i < WPU_IMPORT_MAX; i++) {
        const uint8_t *e = &g_img[WPU_HEADER_LEN + i * WPU_IMPORT_LEN];
        printf("import %zu host_id=%lu required_cap=0x%08lx\n", i,
               (unsigned long)rd32(e), (unsigned long)rd32(e + 4));
    }
    (void)code;
    return 0;
}

static int cmd_bad(const char *kind, const char *out)
{
    uint16_t len = pack_build("sum");

    if (len == 0u || strcmp(kind, "magic") == 0) {
        if (len == 0u)
            return 2;
    }
    if (strcmp(kind, "magic") == 0) {
        g_img[0] ^= 0x01u;
    } else if (strcmp(kind, "crc") == 0) {
        g_img[36] ^= 0x01u; /* code_crc32 field disagrees with the code */
    } else if (strcmp(kind, "truncated") == 0) {
        if (write_bytes(out, g_img, 40u) != 0) {
            fprintf(stderr, "wpu-pack: cannot write %s\n", out);
            return 3;
        }
        printf("bad kind=truncated bytes=40 file=%s\n", out);
        return 0;
    } else if (strcmp(kind, "oversize") == 0) {
        /* One byte past the loader's bounded read (4208). */
        FILE *f = fopen(out, "wb");
        static const uint8_t zeros[64] = {0};
        size_t want = (size_t)PACK_MAX + 1u, written = 0u;
        if (f == NULL) {
            fprintf(stderr, "wpu-pack: cannot write %s\n", out);
            return 3;
        }
        while (written < want) {
            size_t chunk = want - written;
            if (chunk > sizeof(zeros)) {
                chunk = sizeof(zeros);
            }
            if (fwrite(zeros, 1, chunk, f) != chunk) {
                fclose(f);
                fprintf(stderr, "wpu-pack: cannot write %s\n", out);
                return 3;
            }
            written += chunk;
        }
        if (fclose(f) != 0) {
            fprintf(stderr, "wpu-pack: cannot write %s\n", out);
            return 3;
        }
        printf("bad kind=oversize bytes=%u file=%s\n", (unsigned)want, out);
        return 0;
    } else {
        fprintf(stderr,
                "wpu-pack: bad kind must be magic|crc|truncated|oversize\n");
        return 2;
    }
    if (write_bytes(out, g_img, len) != 0) {
        fprintf(stderr, "wpu-pack: cannot write %s\n", out);
        return 3;
    }
    printf("bad kind=%s bytes=%u file=%s\n", kind, (unsigned)len, out);
    return 0;
}

static void usage(void)
{
    printf("usage: wpu-pack <command>\n");
    printf("  list                       list built-in module names\n");
    printf("  build <name> <out.wmod>    write a verified wpu_mod_v1 image\n");
    printf("  inspect <file.wmod>        header/imports + verifier verdict\n");
    printf("  bad <kind> <out.wmod>      rejection fixture: magic|crc|"
           "truncated|oversize\n");
    printf("  -h | --help\n");
    printf("exit codes: 0 ok, 2 usage, 3 I/O, 4 invalid/failed verification\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 2;
    }
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        usage();
        return 0;
    }
    if (strcmp(argv[1], "list") == 0) {
        size_t i;
        for (i = 0u; i < sizeof(g_refs) / sizeof(g_refs[0]); i++) {
            printf("%s id=0x%08lx host_id=%lu cap=0x%08lx\n", g_refs[i].name,
                   (unsigned long)g_refs[i].module_id,
                   (unsigned long)g_refs[i].host_id,
                   (unsigned long)g_refs[i].cap_bit);
        }
        return 0;
    }
    if (strcmp(argv[1], "build") == 0 && argc == 4) {
        return cmd_build(argv[2], argv[3]);
    }
    if (strcmp(argv[1], "inspect") == 0 && argc == 3) {
        return cmd_inspect(argv[2]);
    }
    if (strcmp(argv[1], "bad") == 0 && argc == 4) {
        return cmd_bad(argv[2], argv[3]);
    }
    usage();
    return 2;
}
