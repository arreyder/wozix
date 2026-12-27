/* A2-3774: host unit test for pkg.c's Slot-1 WPU streaming SHA-256
 * integration.  Includes the shipped pkg.c with PKG_WPU_HOST_TEST and
 * links the real SDK wpu_slot1_stream.c + offload.c against a fake Slot-1
 * fast-plane device (register semantics of firmware/wpu-rp2350 ops 3-5,
 * digests computed with pkg.c's own software SHA-256 so HW and SW routes
 * are compared bit-for-bit).
 *
 * Covers: local install on the hardware route (one read pass, 2048 B
 * UPDATEs, exact bytes/digest, lease released), absent card SW fallback,
 * WOZIX_NO_OFFLOAD=1 SW fallback, live-lease contention SW fallback,
 * mid-stream ERR_NO_STREAM update fault restart in SW (RESET + lease
 * release + exact installed bytes), final-op fault restart in SW,
 * checksum mismatch fail-closed preserving the previous target, and an
 * empty payload hardware digest.  No card, no emulator, no kernel bytes.
 */
#define _XOPEN_SOURCE 700
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define main pkg_main
#include "pkg.c"
#include "host_tmpdir.h"
#undef main

static int failures;

static void check(int cond, const char *what)
{
    if (cond)
        printf("ok: %s\n", what);
    else {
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

static int read_file(const char *path, unsigned char *buf, size_t cap,
                     size_t *n_out)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f)
        return -1;
    n = fread(buf, 1, cap, f);
    fclose(f);
    *n_out = n;
    return 0;
}

/* Hex SHA-256 via pkg.c's bundled implementation. */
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

/* --- fake Slot-1 fast-plane device (ops 3-5; CRC ops unused) --- */
static uint8_t fake_caps = 0x1F;
static uint8_t fake_status, fake_op, fake_lenlo, fake_lenhi;
static uint8_t fake_stage[4096];
static unsigned fake_stage_len;
static uint8_t fake_out[32];
static unsigned fake_out_len, fake_out_pos;
static PkgSha256 fake_sha;
static int fake_sha_active;
static int fake_fault_update;
static int fake_fault_final;
static int fake_init_n, fake_update_n, fake_final_n, fake_reset_n;

static void fake_reset_device(void)
{
    fake_caps = 0x1F;
    fake_status = fake_op = fake_lenlo = fake_lenhi = 0;
    fake_stage_len = fake_out_len = fake_out_pos = 0;
    fake_sha_active = 0;
    fake_fault_update = fake_fault_final = 0;
    fake_init_n = fake_update_n = fake_final_n = fake_reset_n = 0;
}

uint8_t wpu_s1s_reg_read(unsigned reg)
{
    switch (reg) {
    case WPU_S1_REG_ID0: return (uint8_t)'W';
    case WPU_S1_REG_ID1: return (uint8_t)'P';
    case WPU_S1_REG_SLOT: return 1;
    case WPU_S1_REG_CAPS: return fake_caps;
    case WPU_S1_REG_STATUS: return fake_status;
    case WPU_S1_REG_OP: return fake_op;
    case WPU_S1_REG_LENLO: return fake_lenlo;
    case WPU_S1_REG_LENHI: return fake_lenhi;
    case WPU_S1_REG_OUTLEN: return (uint8_t)fake_out_len;
    case WPU_S1_REG_OUTLEN + 1u: return (uint8_t)(fake_out_len >> 8);
    case WPU_S1_REG_FIFO:
        return fake_out_pos < fake_out_len ? fake_out[fake_out_pos++] : 0;
    default:
        return 0;
    }
}

static void fake_exec(void)
{
    unsigned len = (unsigned)fake_lenlo | ((unsigned)fake_lenhi << 8);
    fake_out_len = fake_out_pos = 0;
    fake_status = WPU_S1_STATUS_DONE;
    switch (fake_op) {
    case WPU_S1_OP_SHA256_INIT:
        fake_init_n++;
        sha_init(&fake_sha);
        if (len)
            sha_update(&fake_sha, fake_stage, len);
        fake_sha_active = 1;
        break;
    case WPU_S1_OP_SHA256_UPDATE:
        fake_update_n++;
        if (!fake_sha_active || fake_fault_update) {
            if (fake_fault_update)
                fake_fault_update = 0;
            fake_status = WPU_S1_STATUS_ERR | WPU_S1_ERR_NO_STREAM;
            break;
        }
        sha_update(&fake_sha, fake_stage, len);
        break;
    case WPU_S1_OP_SHA256_FINAL:
        fake_final_n++;
        if (!fake_sha_active || fake_fault_final) {
            if (fake_fault_final)
                fake_fault_final = 0;
            fake_status = WPU_S1_STATUS_ERR | WPU_S1_ERR_NO_STREAM;
            break;
        }
        if (len)
            sha_update(&fake_sha, fake_stage, len);
        sha_final(&fake_sha, fake_out);
        fake_out_len = 32;
        fake_sha_active = 0;
        break;
    default:
        fake_status = WPU_S1_STATUS_ERR | 1u;
        break;
    }
    fake_stage_len = 0;
}

void wpu_s1s_reg_write(unsigned reg, uint8_t val)
{
    switch (reg) {
    case WPU_S1_REG_FIFO:
        if (fake_stage_len < sizeof fake_stage)
            fake_stage[fake_stage_len++] = val;
        break;
    case WPU_S1_REG_OP: fake_op = val; break;
    case WPU_S1_REG_LENLO: fake_lenlo = val; break;
    case WPU_S1_REG_LENHI: fake_lenhi = val; break;
    case WPU_S1_REG_CTRL:
        if (val & WPU_S1_CTRL_RESET) {
            fake_reset_n++;
            fake_status = 0;
            fake_sha_active = 0;
            fake_stage_len = fake_out_len = fake_out_pos = 0;
        } else if (val & WPU_S1_CTRL_START) {
            fake_exec();
        }
        break;
    default:
        break;
    }
}

/* --- trace capture --- */
static FILE *trace_file;
static int trace_saved = -1;

static void trace_begin(void)
{
    fflush(stderr);
    trace_file = tmpfile();
    if (!trace_file) {
        printf("no trace tmpfile\n");
        exit(2);
    }
    trace_saved = dup(STDERR_FILENO);
    if (trace_saved < 0 || dup2(fileno(trace_file), STDERR_FILENO) < 0) {
        printf("trace redirect failed\n");
        exit(2);
    }
}

static void trace_end(char *buf, size_t cap)
{
    size_t n = 0;
    fflush(stderr);
    if (trace_saved >= 0) {
        dup2(trace_saved, STDERR_FILENO);
        close(trace_saved);
        trace_saved = -1;
    }
    rewind(trace_file);
    if (cap > 0) {
        n = fread(buf, 1, cap - 1, trace_file);
        buf[n] = '\0';
    }
    fclose(trace_file);
    trace_file = NULL;
}

static int fake_live42(int pid)
{
    return pid == 42;
}

/* --- fixture helpers --- */
static char g_repo[1200], g_bindir[1200], g_lease[1200], g_db[1200];
static unsigned char g_payload[4096];
static size_t g_payload_len = sizeof g_payload;

static void build_fixture(const char *sha_override, size_t size_field)
{
    char idx[2048], src[1400], line[1024];
    const char *use_sha = sha_override;
    char computed[65];

    snprintf(src, sizeof src, "%s/files/tool.bin", g_repo);
    write_file(src, g_payload, g_payload_len);
    if (!use_sha) {
        sha_hex(g_payload, g_payload_len, computed);
        use_sha = computed;
    }
    snprintf(line, sizeof line, "tool|1.0|%lu|%s|files/tool.bin|slot1 test\n",
             (unsigned long)size_field, use_sha);
    snprintf(idx, sizeof idx, "%s/index.txt", g_repo);
    write_file(idx, line, strlen(line));
}

static int run_install(void)
{
    return cmd_install(g_repo, g_bindir, "tool");
}

static int installed_matches(void)
{
    char dst[1400];
    unsigned char got[sizeof g_payload];
    size_t n = 0;
    snprintf(dst, sizeof dst, "%s/tool", g_bindir);
    if (read_file(dst, got, sizeof got, &n) != 0)
        return 0;
    return n == g_payload_len && memcmp(got, g_payload, n) == 0;
}

static int tmp_absent(void)
{
    char tmpp[1400];
    snprintf(tmpp, sizeof tmpp, "%s/pkg.tmp", g_bindir);
    return access(tmpp, F_OK) != 0;
}

static void remove_target(void)
{
    char dst[1400], tmpp[1400];
    snprintf(dst, sizeof dst, "%s/tool", g_bindir);
    snprintf(tmpp, sizeof tmpp, "%s/pkg.tmp", g_bindir);
    (void)remove(dst);
    (void)remove(tmpp);
    (void)unlink(g_lease);
}

int main(void)
{
    char root[1100], *mk, repo_dir[1400], files_dir[1400];
    char trace[1100];
    size_t i;

    snprintf(root, sizeof root, "%s/pkg-slot1-XXXXXX", host_tmpdir());
    mk = mkdtemp(root);
    if (!mk) {
        printf("no temp dir\n");
        return 2;
    }
    snprintf(g_repo, sizeof g_repo, "%s/repo", root);
    snprintf(g_bindir, sizeof g_bindir, "%s/bin", root);
    snprintf(repo_dir, sizeof repo_dir, "%s/repo", root);
    snprintf(files_dir, sizeof files_dir, "%s/files", g_repo);
    /* Deliberately >60 chars so the .rlk reclaim suffix cannot be truncated
     * into a silent software fallback (A2-3824: long CI TMPDIR regression). */
    snprintf(g_lease, sizeof g_lease,
             "%s/wpu-stream-lease-long-path-regression-A2-3824-padding.lck",
             root);
    snprintf(g_db, sizeof g_db, "%s/installed.txt", root);
    if (mkdir(g_repo, 0755) || mkdir(files_dir, 0755) ||
        mkdir(g_bindir, 0755)) {
        printf("mkdir failed\n");
        return 2;
    }
    pkg_db_file = g_db;
    wpu_s1_stream_set_lease_path(g_lease);
    for (i = 0; i < sizeof g_payload; i++)
        g_payload[i] = (unsigned char)((i * 37u + 11u) & 0xFFu);

    /* 1) Hardware route: single read pass, 2048 B WPU updates, exact bytes. */
    remove_target();
    fake_reset_device();
    build_fixture(NULL, g_payload_len);
    setenv("WOZIX_OFFLOAD_TRACE", "1", 1);
    trace_begin();
    check(run_install() == 0, "slot1 install exits 0");
    trace_end(trace, sizeof trace);
    unsetenv("WOZIX_OFFLOAD_TRACE");
    check(installed_matches(), "slot1 installed bytes exact");
    check(tmp_absent(), "slot1 leaves no pkg.tmp");
    check(access(g_lease, F_OK) != 0, "slot1 lease released");
    check(fake_init_n == 1 && fake_final_n == 1,
          "slot1 one INIT and one FINAL op");
    check(fake_update_n == (int)(g_payload_len / 2048u),
          "slot1 2048 B UPDATE op per chunk");
    check(fake_reset_n == 0, "slot1 fresh lease needs no RESET");
    check(strcmp(trace, "pkg: tool: backend=slot1-wpu-stream\n") == 0,
          "slot1 WOZIX_OFFLOAD_TRACE line");

    /* 2) No card: same bytes/digest through SW, no lease/no WPU ops. */
    remove_target();
    fake_reset_device();
    fake_caps = 0;
    setenv("WOZIX_OFFLOAD_TRACE", "1", 1);
    trace_begin();
    check(run_install() == 0, "no-card install exits 0");
    trace_end(trace, sizeof trace);
    unsetenv("WOZIX_OFFLOAD_TRACE");
    check(installed_matches(), "no-card installed bytes exact (SW)");
    check(tmp_absent(), "no-card leaves no pkg.tmp");
    check(fake_init_n == 0 && fake_update_n == 0 && fake_final_n == 0,
          "no-card makes no WPU ops");
    check(access(g_lease, F_OK) != 0, "no-card creates no lease");
    check(strcmp(trace, "pkg: tool: backend=sw\n") == 0,
          "no-card trace names SW backend");

    /* 3) WOZIX_NO_OFFLOAD=1 forces SW even with the card present. */
    remove_target();
    fake_reset_device();
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    check(run_install() == 0, "no-offload install exits 0");
    unsetenv("WOZIX_NO_OFFLOAD");
    check(installed_matches(), "no-offload installed bytes exact");
    check(fake_init_n == 0 && fake_update_n == 0 && fake_final_n == 0,
          "no-offload makes no WPU ops");
    check(access(g_lease, F_OK) != 0, "no-offload creates no lease");

    /* 4) Live lease contention: SW fallback, live lease preserved. */
    remove_target();
    fake_reset_device();
    write_file(g_lease, "42\n", 3);
    wpu_s1_stream_set_pid_live(fake_live42);
    check(run_install() == 0, "contention install exits 0 (SW)");
    check(installed_matches(), "contention installed bytes exact (SW)");
    check(fake_init_n == 0 && fake_update_n == 0,
          "contention makes no WPU ops");
    {
        char lbuf[16];
        size_t ln = 0;
        check(read_file(g_lease, (unsigned char *)lbuf, sizeof lbuf, &ln) == 0 &&
              ln == 3 && memcmp(lbuf, "42\n", 3) == 0,
              "contention preserves the live lease");
    }
    wpu_s1_stream_set_pid_live(NULL);
    (void)unlink(g_lease);

    /* 5) Mid-stream ERR_NO_STREAM: RESET+release, lazily restart in SW. */
    remove_target();
    fake_reset_device();
    fake_fault_update = 1;
    setenv("WOZIX_OFFLOAD_TRACE", "1", 1);
    trace_begin();
    check(run_install() == 0, "mid-stream fault install exits 0");
    trace_end(trace, sizeof trace);
    unsetenv("WOZIX_OFFLOAD_TRACE");
    check(installed_matches(), "mid-stream fault installed bytes exact");
    check(tmp_absent(), "mid-stream fault removes tmp");
    check(fake_init_n == 1 && fake_update_n == 1 && fake_final_n == 0,
          "mid-stream fault stops HW and does not reinvoke init");
    check(fake_reset_n >= 1, "mid-stream fault asserts CTRL.RESET");
    check(access(g_lease, F_OK) != 0, "mid-stream fault releases lease");
    check(strcmp(trace, "pkg: tool: backend=sw\n") == 0,
          "mid-stream fault trace names SW backend");

    /* 6) FINAL op fault: RESET+release, restart in SW, exact bytes. */
    remove_target();
    fake_reset_device();
    fake_fault_final = 1;
    check(run_install() == 0, "final fault install exits 0");
    check(installed_matches(), "final fault installed bytes exact");
    check(tmp_absent(), "final fault removes tmp");
    check(fake_init_n == 1 && fake_final_n == 1,
          "final fault tried FINAL once and restarted SW without init");
    check(fake_reset_n >= 1, "final fault asserts CTRL.RESET");
    check(access(g_lease, F_OK) != 0, "final fault releases lease");

    /* 7) Checksum mismatch fails closed and preserves the old target. */
    remove_target();
    fake_reset_device();
    {
        char dst[1400];
        snprintf(dst, sizeof dst, "%s/tool", g_bindir);
        write_file(dst, "old-target\n", 11);
    }
    build_fixture("0000000000000000000000000000000000000000000000000000000000000000",
                  g_payload_len);
    check(run_install() != 0, "bad digest fails install");
    check(tmp_absent(), "bad digest removes pkg.tmp");
    check(fake_init_n == 1 && fake_update_n == (int)(g_payload_len / 2048u),
          "bad digest hashes once on Slot-1 before rejecting");
    check(access(g_lease, F_OK) != 0, "bad digest releases lease");
    {
        char dst[1400], got[32];
        size_t n = 0;
        snprintf(dst, sizeof dst, "%s/tool", g_bindir);
        check(read_file(dst, (unsigned char *)got, sizeof got, &n) == 0 &&
              n == 11 && memcmp(got, "old-target\n", 11) == 0,
              "bad digest keeps previously installed target untouched");
    }

    /* 8) Empty payload takes INIT/FINAL with zero UPDATEs, exact digest. */
    remove_target();
    fake_reset_device();
    g_payload_len = 0;
    build_fixture(NULL, 0);
    check(run_install() == 0, "empty payload install exits 0");
    check(installed_matches(), "empty payload installed bytes exact");
    check(fake_init_n == 1 && fake_update_n == 0 && fake_final_n == 1,
          "empty payload uses INIT/FINAL without UPDATE");
    check(access(g_lease, F_OK) != 0, "empty payload releases lease");

    if (failures == 0) {
        printf("pkg-slot1-host-test: ALL PASS (0 failures)\n");
        return 0;
    }
    printf("pkg-slot1-host-test: %d FAILURE(S)\n", failures);
    return 1;
}
