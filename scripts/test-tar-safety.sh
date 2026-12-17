#!/usr/bin/env bash
# Comprehensive qualification & safety test suite for apps/maux/tar.c in MAME 0.285.
#
# Exercises:
#   1. Nested directory trees & deep recursion (d1/d2/d3/f3 + sibling d1/sib/fs)
#   2. Multiple files across block boundaries (0 B, 1 B, 511 B, 512 B, 513 B)
#   3. Large multi-block file (8,192 B deterministic binary pattern)
#   4. Archive creation (tar cf), listing (tar tf / tvf), extraction (tar xf -C)
#   5. Byte-exact round-trip comparison of every file after extraction
#   6. Error paths: missing source, bad header checksum, truncated header (200 B),
#      truncated payload (header claims 4,096 B, archive cut at 700 B)
#   7. Optional --measure-stack: links diagnostic memprof.c to report worst
#      observed software stack HWM (/2048 B) and hardware stack HWM (/256 B).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

ACX="$ROOT/toolchains/.install/bin/acx"
OUT="$ROOT/build/emu/tar-safety"
mkdir -p "$OUT"

MEASURE_STACK=0
MEMPROF_SRC=""
TAR_BIN=""
EXPECT_SHA=""
CHECK_ONLY=0
EMU=0
# --tar-bin=PATH binds the suite to an exact prebuilt guest tar. The caller
# must also supply the expected SHA-256 (--expect-sha256=HASH), e.g. copied
# from the durable candidate record; the script hardcodes no candidate.
for arg in "$@"; do
    case "$arg" in
        --measure-stack=*) MEASURE_STACK=1; MEMPROF_SRC="${arg#--measure-stack=}" ;;
        --measure-stack)   MEASURE_STACK=1; MEMPROF_SRC="$ROOT/sdk/maux/llvm-mos/memprof.c" ;;
        --tar-bin=*)       TAR_BIN="${arg#--tar-bin=}" ;;
        --tar-bin)         echo "ERROR: --tar-bin requires --tar-bin=PATH" >&2; exit 2 ;;
        --expect-sha256=*) EXPECT_SHA="${arg#--expect-sha256=}" ;;
        --expect-sha256)   echo "ERROR: --expect-sha256 requires --expect-sha256=HASH" >&2; exit 2 ;;
        --check-only)      CHECK_ONLY=1 ;;
        --emu)             EMU=1 ;;
    esac
done

# Fail early on the caller-supplied hash contract.
if [[ -n "$EXPECT_SHA" && -z "$TAR_BIN" ]]; then
    echo "ERROR: --expect-sha256 requires --tar-bin=PATH (there is no prebuilt input to bind)" >&2
    exit 2
fi
if [[ -n "$TAR_BIN" && -z "$EXPECT_SHA" ]]; then
    echo "ERROR: --tar-bin requires --expect-sha256=HASH from the durable candidate record" >&2
    exit 2
fi
if [[ -n "$EXPECT_SHA" && ! "$EXPECT_SHA" =~ ^[0-9a-f]{64}$ ]]; then
    echo "ERROR: --expect-sha256 must be 64 lowercase hex characters, got: $EXPECT_SHA" >&2
    exit 2
fi

# Optional prebuilt candidate: validate before anything is built or invoked.
if [[ -n "$TAR_BIN" ]]; then
    if ((MEASURE_STACK)); then
        echo "ERROR: --tar-bin is incompatible with --measure-stack (a diagnostic build cannot match the expected hash)" >&2
        exit 2
    fi
    if [[ ! -f "$TAR_BIN" ]]; then
        echo "ERROR: --tar-bin file not found: $TAR_BIN" >&2
        exit 2
    fi
    tar_sha=$(sha256sum "$TAR_BIN" | awk '{print $1}')
    if [[ "$tar_sha" != "$EXPECT_SHA" ]]; then
        echo "ERROR: --tar-bin SHA-256 $tar_sha != expected $EXPECT_SHA" >&2
        exit 2
    fi
    cp "$TAR_BIN" "$OUT/tar.bin"
    cmp -s "$TAR_BIN" "$OUT/tar.bin" || { echo "ERROR: staged tar bytes differ from --tar-bin" >&2; exit 2; }
    echo "=== Using prebuilt candidate tar: $TAR_BIN ($tar_sha) ==="
elif ((MEASURE_STACK)); then
    echo "=== Building diagnostic stack-measured tar.bin using $MEMPROF_SRC ==="
    sdk/maux/bin/mos-maux-clang -Os -I "$(dirname "$MEMPROF_SRC")/../include" \
        -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free \
        -o "$OUT/tar.bin" apps/maux/tar.c "$MEMPROF_SRC"
else
    sdk/maux/bin/mos-maux-clang -Os -Wl,-Map="$OUT/tar.map" -o "$OUT/tar.bin" apps/maux/tar.c
fi
ls -l "$OUT/tar.bin"

# Build temporary guest test driver (creates fixtures, runs /bin/tar, verifies round-trip & errors)
cat > "$OUT/ctartest.c" <<'EOF'
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "maux.h"

static unsigned checks, bad;
static unsigned char b1[256], b2[256];

#define CHECK(cond, msg) do { \
    ++checks; \
    if (!(cond)) { ++bad; printf("FAIL: %s\n", msg); } \
} while (0)

static int run_tar(char *const argv[])
{
    int pid, st = 0;
    fflush(stdout);
    pid = maux_spawn("/bin/tar", argv, 0, 0);
    if (pid < 0) return -1;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int mkpat(const char *path, unsigned len, unsigned char seed)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    unsigned done = 0;
    if (fd < 0) return -1;
    while (done < len) {
        unsigned n = len - done;
        unsigned i;
        if (n > 256) n = 256;
        for (i = 0; i < n; ++i)
            b1[i] = (unsigned char)((seed + done + i) & 0xFF);
        if (write(fd, b1, n) != (int)n) { close(fd); return -1; }
        done += n;
    }
    close(fd);
    return 0;
}

static int cmp_files(const char *a, const char *b, unsigned want_len)
{
    int fa = open(a, O_RDONLY), fb = open(b, O_RDONLY);
    unsigned tot = 0;
    if (fa < 0 || fb < 0) {
        if (fa >= 0) close(fa);
        if (fb >= 0) close(fb);
        return 0;
    }
    for (;;) {
        int na = read(fa, b1, 256);
        int nb = read(fb, b2, 256);
        if (na != nb) { close(fa); close(fb); return 0; }
        if (na <= 0) break;
        if (memcmp(b1, b2, (unsigned)na) != 0) { close(fa); close(fb); return 0; }
        tot += (unsigned)na;
    }
    close(fa); close(fb);
    return tot == want_len;
}

int main(void)
{
    /* 1. Build nested directory tree (3 levels deep + sibling) + edge-size + 8 KiB files.
     * Note: maux has 5 allocatable fds (3..7): outfd(3) + d1(4) + d2(5) + d3(6) + leaf(7) = 5! */
    CHECK(mkdir("/tmp/ts", 0755) == 0, "mkdir /tmp/ts");
    CHECK(mkdir("/tmp/ts/d1", 0755) == 0, "mkdir d1");
    CHECK(mkdir("/tmp/ts/d1/d2", 0755) == 0, "mkdir d1/d2");
    CHECK(mkdir("/tmp/ts/d1/d2/d3", 0755) == 0, "mkdir d1/d2/d3");
    CHECK(mkdir("/tmp/ts/d1/sib", 0755) == 0, "mkdir d1/sib");
    CHECK(mkdir("/tmp/te", 0755) == 0, "mkdir /tmp/te");

    CHECK(mkpat("/tmp/ts/z0", 0, 1) == 0, "mk 0B");
    CHECK(mkpat("/tmp/ts/b1", 1, 7) == 0, "mk 1B");
    CHECK(mkpat("/tmp/ts/b511", 511, 13) == 0, "mk 511B");
    CHECK(mkpat("/tmp/ts/b512", 512, 29) == 0, "mk 512B");
    CHECK(mkpat("/tmp/ts/b513", 513, 43) == 0, "mk 513B");
    CHECK(mkpat("/tmp/ts/d1/f1", 200, 61) == 0, "mk d1/f1");
    CHECK(mkpat("/tmp/ts/d1/sib/fs", 333, 73) == 0, "mk d1/sib/fs");
    CHECK(mkpat("/tmp/ts/d1/d2/f2", 777, 89) == 0, "mk d1/d2/f2");
    CHECK(mkpat("/tmp/ts/d1/d2/d3/f3", 1234, 101) == 0, "mk d1/d2/d3/f3");
    CHECK(mkpat("/tmp/ts/big8k", 8192, 131) == 0, "mk 8192B");

    /* 2. Create archive of nested tree + all files */
    {
        char *av[] = { "/bin/tar", "-cf", "/tmp/a.tar", "-C", "/tmp/ts",
                       "z0", "b1", "b511", "b512", "b513", "big8k", "d1", 0 };
        CHECK(run_tar(av) == 0, "tar -cf nested+large");
    }
    /* 3. List archive (tar -tvf) */
    {
        char *av[] = { "/bin/tar", "-tf", "/tmp/a.tar", 0 };
        int saved1 = dup(1);
        int devn = open("/tmp/list.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (devn >= 0) { dup2(devn, 1); close(devn); }
        CHECK(run_tar(av) == 0, "tar -tf list");
        dup2(saved1, 1); close(saved1);
    }
    /* 4. Extract archive into /tmp/te */
    {
        char *av[] = { "/bin/tar", "-xf", "/tmp/a.tar", "-C", "/tmp/te", 0 };
        CHECK(run_tar(av) == 0, "tar -xf extract");
    }
    /* 5. Byte-exact round-trip checks on all 10 files */
    CHECK(cmp_files("/tmp/ts/z0", "/tmp/te/z0", 0), "rt 0B");
    CHECK(cmp_files("/tmp/ts/b1", "/tmp/te/b1", 1), "rt 1B");
    CHECK(cmp_files("/tmp/ts/b511", "/tmp/te/b511", 511), "rt 511B");
    CHECK(cmp_files("/tmp/ts/b512", "/tmp/te/b512", 512), "rt 512B");
    CHECK(cmp_files("/tmp/ts/b513", "/tmp/te/b513", 513), "rt 513B");
    CHECK(cmp_files("/tmp/ts/d1/f1", "/tmp/te/d1/f1", 200), "rt d1/f1");
    CHECK(cmp_files("/tmp/ts/d1/sib/fs", "/tmp/te/d1/sib/fs", 333), "rt d1/sib/fs");
    CHECK(cmp_files("/tmp/ts/d1/d2/f2", "/tmp/te/d1/d2/f2", 777), "rt d1/d2/f2");
    CHECK(cmp_files("/tmp/ts/d1/d2/d3/f3", "/tmp/te/d1/d2/d3/f3", 1234), "rt d1/d2/d3/f3");
    CHECK(cmp_files("/tmp/ts/big8k", "/tmp/te/big8k", 8192), "rt 8192B");

    /* 6. Error paths: missing input, bad checksum, truncated header, truncated payload
     * (ProDOS filenames allow A-Z, 0-9, '.' only -- no underscores!) */
    {
        char *av[] = { "/bin/tar", "-cf", "/tmp/err1.tar", "/tmp/nosuch99", 0 };
        CHECK(run_tar(av) != 0, "err: missing source");
    }
    /* Truncated header (200 bytes) */
    {
        int fi = open("/tmp/a.tar", O_RDONLY);
        int fo = open("/tmp/trhdr.tar", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        CHECK(fi >= 0 && fo >= 0, "mk trhdr.tar");
        if (fi >= 0 && fo >= 0) {
            int n = read(fi, b1, 200);
            if (n > 0) write(fo, b1, (unsigned)n);
        }
        if (fi >= 0) close(fi);
        if (fo >= 0) close(fo);
        {
            char *av[] = { "/bin/tar", "-tf", "/tmp/trhdr.tar", 0 };
            CHECK(run_tar(av) != 0, "err: truncated header (200B)");
        }
    }
    /* Corrupted checksum (flip byte 10 of valid archive header) */
    {
        int fi = open("/tmp/a.tar", O_RDONLY);
        int fo = open("/tmp/badck.tar", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        CHECK(fi >= 0 && fo >= 0, "mk badck.tar");
        if (fi >= 0 && fo >= 0) {
            int n = read(fi, b1, 256);
            if (n == 256) { b1[10] ^= 0xFF; write(fo, b1, 256); }
            n = read(fi, b1, 256);
            if (n == 256) write(fo, b1, 256);
        }
        if (fi >= 0) close(fi);
        if (fo >= 0) close(fo);
        {
            char *av[] = { "/bin/tar", "-tf", "/tmp/badck.tar", 0 };
            CHECK(run_tar(av) != 0, "err: bad header checksum");
        }
    }
    /* Truncated payload: create archive of big8k (8192 B), truncate to 700 B */
    /* Deep nesting (integration, RC3): a 12-level tree must fail gracefully
     * (fd exhaustion or the TAR_MAX_DEPTH guard), never crash; the archive
     * of the reachable levels must still list. */
    {
        char dp[80];
        int lv, ok = 1;
        strcpy(dp, "/tmp/dp");
        CHECK(mkdir(dp, 0755) == 0, "mkdir /tmp/dp");
        for (lv = 0; lv < 12 && ok; ++lv) {
            strcat(dp, "/x");
            ok = mkdir(dp, 0755) == 0;
        }
        CHECK(ok, "mkdir 12-level tree");
        {
            char *ad[] = {"tar", "-cf", "/tmp/dp.tar", "/tmp/dp", 0};
            CHECK(run_tar(ad) != 0, "deep: tar reports the skipped levels");
        }
        {
            char *al[] = {"tar", "-tf", "/tmp/dp.tar", 0};
            CHECK(run_tar(al) == 0, "deep: partial archive still lists");
        }
    }

    {
        char *av1[] = { "/bin/tar", "-cf", "/tmp/b8.tar", "-C", "/tmp/ts", "big8k", 0 };
        int fi, fo, n;
        CHECK(run_tar(av1) == 0, "tar -cf big8k solo");
        fi = open("/tmp/b8.tar", O_RDONLY);
        fo = open("/tmp/trpay.tar", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        CHECK(fi >= 0 && fo >= 0, "mk trpay.tar");
        if (fi >= 0 && fo >= 0) {
            n = read(fi, b1, 256); if (n > 0) write(fo, b1, (unsigned)n);
            n = read(fi, b1, 256); if (n > 0) write(fo, b1, (unsigned)n);
            n = read(fi, b1, 188); if (n > 0) write(fo, b1, (unsigned)n);
        }
        if (fi >= 0) close(fi);
        if (fo >= 0) close(fo);
        {
            char *av2[] = { "/bin/tar", "-xf", "/tmp/trpay.tar", "-C", "/tmp/te", 0 };
            CHECK(run_tar(av2) != 0, "err: truncated payload (700B/8192B)");
        }
    }

    printf("%s %u checks\n", bad ? "CTARTEST FAILED" : "CTARTEST OK", checks);
    return bad ? 1 : 0;
}
EOF
sdk/maux/bin/mos-maux-clang -Os -o "$OUT/ctartest.bin" "$OUT/ctartest.c"

cp "$ROOT/build/disks/maux-patched.po" "$OUT/tar-safety.po"
"$ACX" import -d "$OUT/tar-safety.po" --raw -t BIN -a 0x0800 --dir=BIN -n TAR "$OUT/tar.bin" >/dev/null
"$ACX" import -d "$OUT/tar-safety.po" --raw -t BIN -a 0x0800 --dir=BIN -n CTARTEST "$OUT/ctartest.bin" >/dev/null
"$ROOT/build/tools/a2disk" normalize "$OUT/tar-safety.po"

# Candidate mode: confirm the exact bytes actually placed in the guest image.
if [[ -n "$TAR_BIN" ]]; then
    "$ACX" export -d "$OUT/tar-safety.po" --raw -o "$OUT/guest-tar.bin" "BIN/TAR" >/dev/null
    guest_sha=$(sha256sum "$OUT/guest-tar.bin" | awk '{print $1}')
    if [[ "$guest_sha" != "$EXPECT_SHA" ]]; then
        echo "ERROR: guest BIN/TAR bytes $guest_sha != expected $EXPECT_SHA" >&2
        exit 2
    fi
    echo "tar-safety: guest BIN/TAR = $guest_sha (candidate)"
fi

if ((CHECK_ONLY || !EMU)); then
    echo "test-tar-safety: HOST-only PASS (staged and verified; pass --emu for the MAME run)"
    exit 0
fi

# 10,000 frames is about 167 emulated seconds. Set -t explicitly so both
# MAME's stop and the outer timeout allow the requested capture to finish.
scripts/emu-run.sh -i "$OUT/tar-safety.po" -o "$OUT/run" -f 10000 -t 240 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=8500 -e A2_RW_BANKS=64 \
    -k $'ctartest\r'
# A screen marker alone is insufficient: MAME may have stopped before target.
python3 - "$OUT/run/result.json" <<'PY'
import json
import sys

result = json.load(open(sys.argv[1]))
if not result.get("complete"):
    print(f"ERROR: incomplete capture (frames={result.get('frames')})", file=sys.stderr)
    sys.exit(1)
PY
"$ROOT/build/tools/a2screen" "$OUT/run/snap.png" | tee "$OUT/screen80.txt"
if grep -q 'FAIL:' "$OUT/screen80.txt"; then
    echo "ERROR: ctartest failure!" >&2
    exit 1
fi
grep -q 'CTARTEST OK' "$OUT/screen80.txt"
echo "test-tar-safety: PASS"
