#!/bin/sh
# A2-1987: host lstat-count regression for the du dirent fast path.
# Builds apps/maux/du.c twice against a shim dirent/stat ABI that mirrors
# the guest (dirent carries d_type + d_blocks + d_size, as sdk dir.c
# fills them from the directory block):
#   fallback (-D__mos__ absent): lstat per entry, as pre-A2-1987 du did
#   fast     (-D__mos__):         du trusts dirent blocks, lstat only for
#                                 the operand arg (and the symlink)
# A harness linked into both counts the lstat() calls du itself issues
# (its own provider stats, simulating dir.c's free BLOCKS(e) reads, are
# counted separately). Asserts the fast variant issues exactly arg +
# symlink lstats, the fallback issues one per entry, and both print
# identical totals. HOST only: no MAME. Exit 0 iff all checks pass.
set -eu
export CCACHE_DISABLE=1
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TMP=$(mktemp -d "${TMPDIR:-/tmp}/a2-1987-du.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM
mkdir -p "$TMP/shim/sys" "$TMP/real" "$TMP/work/bin/sub"
cp "$ROOT/sdk/maux/include/tinyfmt.h" "$ROOT/apps/maux/cli_help.h" \
   "$ROOT/apps/maux/du_core.h" "$TMP/real/"

cat > "$TMP/shim/dirent.h" <<'EOF'
#ifndef DU_SHIM_DIRENT_H
#define DU_SHIM_DIRENT_H
#define DT_UNKNOWN 0
#define DT_FIFO 1
#define DT_CHR 2
#define DT_DIR 4
#define DT_BLK 6
#define DT_REG 8
#define DT_LNK 10
struct dirent {
    unsigned d_ino;
    unsigned char d_type;
    char d_name[31];
    unsigned d_blocks;
    unsigned long d_size;
};
typedef struct du_shim_dir DIR;
DIR *opendir(const char *path);
struct dirent *readdir(DIR *dir);
int closedir(DIR *dir);
#endif
EOF

cat > "$TMP/shim/sys/stat.h" <<'EOF'
#ifndef DU_SHIM_STAT_H
#define DU_SHIM_STAT_H
struct stat {
    unsigned long st_blocks;
    unsigned st_mode;
    unsigned long st_size;
};
#define S_IFMT 0xF000
#define S_IFDIR 0x4000
#define S_IFREG 0x8000
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
int lstat(const char *path, struct stat *st);
#endif
EOF

# Harness: compiled against glibc headers; symbol signatures match the
# shim ABI at link level (C symbols carry no types). Real libc entry
# points are reached via RTLD_NEXT. Its lstat() counts du-issued calls;
# the stats it performs to fill dirent blocks mimic dir.c BLOCKS(e).
cat > "$TMP/harness.c" <<'EOF'
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct shim_stat { unsigned long st_blocks; unsigned st_mode; unsigned long st_size; };
struct shim_dirent {
    unsigned d_ino;
    unsigned char d_type;
    char d_name[31];
    unsigned d_blocks;
    unsigned long d_size;
};
struct wrap { DIR *host; char path[512]; struct shim_dirent ent; };

static int du_lstats;
static int provider_stats;
static DIR *(*real_opendir)(const char *);
static struct dirent *(*real_readdir)(DIR *);
static int (*real_closedir)(DIR *);
static int (*real_lstat)(const char *, struct stat *);

static void load_reals(void)
{
    if (real_opendir) return;
    real_opendir = (DIR *(*)(const char *))dlsym(RTLD_NEXT, "opendir");
    real_readdir = (struct dirent *(*)(DIR *))dlsym(RTLD_NEXT, "readdir");
    real_closedir = (int (*)(DIR *))dlsym(RTLD_NEXT, "closedir");
    real_lstat = (int (*)(const char *, struct stat *))dlsym(RTLD_NEXT, "lstat");
}

DIR *opendir(const char *path)
{
    struct wrap *w;
    load_reals();
    w = malloc(sizeof *w);
    if (!w) return 0;
    w->host = real_opendir(path);
    if (!w->host) { free(w); return 0; }
    snprintf(w->path, sizeof w->path, "%s", path);
    return (DIR *)w;
}

struct dirent *readdir(DIR *d)
{
    struct wrap *w = (struct wrap *)d;
    struct dirent *e;
    struct stat st;
    char child[600];
    load_reals();
    e = real_readdir(w->host);
    if (!e) return 0;
    memset(&w->ent, 0, sizeof w->ent);
    w->ent.d_ino = (unsigned)e->d_ino;
    w->ent.d_type = e->d_type;
    snprintf(w->ent.d_name, sizeof w->ent.d_name, "%s", e->d_name);
    if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
        snprintf(child, sizeof child, "%s/%s", w->path, e->d_name);
        if (real_lstat(child, &st) == 0) {
            provider_stats++;
            w->ent.d_blocks = (unsigned)st.st_blocks;
            w->ent.d_size = (unsigned long)st.st_size;
        }
    }
    return (struct dirent *)&w->ent;
}

int closedir(DIR *d)
{
    struct wrap *w = (struct wrap *)d;
    load_reals();
    int r = real_closedir(w->host);
    free(w);
    return r;
}

int lstat(const char *path, struct stat *st)
{
    struct shim_stat *ss = (struct shim_stat *)st;
    struct stat hostst;
    load_reals();
    du_lstats++;
    if (real_lstat(path, &hostst) != 0) return -1;
    ss->st_blocks = (unsigned long)hostst.st_blocks;
    ss->st_mode = (unsigned)hostst.st_mode;
    ss->st_size = (unsigned long)hostst.st_size;
    return 0;
}

__attribute__((destructor)) static void report(void)
{
    fprintf(stderr, "DU_LSTAT_CALLS=%d DU_PROVIDER_STATS=%d\n",
            du_lstats, provider_stats);
}
EOF

# Fixture: bin/ with a subdir, sized files, an empty file, one symlink.
python3 - "$TMP/work" <<'PY'
import os, sys
w = sys.argv[1]
for i in range(24):
    with open(f"{w}/bin/f{i:02d}.bin", "wb") as f:
        f.write(b"x" * (600 + i * 137))
with open(f"{w}/bin/sub/g.bin", "wb") as f:
    f.write(b"y" * 3000)
open(f"{w}/bin/empty", "wb").close()
os.symlink("f00.bin", f"{w}/bin/link")
PY

# du.c sees the shim ABI; harness.c must NOT (it needs glibc stat/dirents
# to reach the real calls -- shim headers there would shrink its buffers).
gcc -std=gnu99 -Wall -Wextra -O0 -I "$TMP/shim" -I "$TMP/real" -D__mos__ \
    -c -o "$TMP/du-fast.o" "$ROOT/apps/maux/du.c"
gcc -std=gnu99 -Wall -Wextra -O0 -I "$TMP/shim" -I "$TMP/real" \
    -c -o "$TMP/du-fallback.o" "$ROOT/apps/maux/du.c"
gcc -std=gnu99 -Wall -Wextra -O0 -Wno-format-truncation -c -o "$TMP/harness.o" "$TMP/harness.c"
gcc -o "$TMP/du-fast" "$TMP/du-fast.o" "$TMP/harness.o" -ldl
gcc -o "$TMP/du-fallback" "$TMP/du-fallback.o" "$TMP/harness.o" -ldl

fails=0
check() { if [ "$2" -eq 0 ]; then echo "ok: $1"; else echo "FAIL: $1"; fails=1; fi; }

cd "$TMP/work"
out_fast=$("$TMP/du-fast" bin 2>"$TMP/err-fast"); rc=$?
cout_fast=$(sed -n 's/.*DU_LSTAT_CALLS=\([0-9]*\).*/\1/p' "$TMP/err-fast")
out_fb=$("$TMP/du-fallback" bin 2>"$TMP/err-fb"); rc=$?
cout_fb=$(sed -n 's/.*DU_LSTAT_CALLS=\([0-9]*\).*/\1/p' "$TMP/err-fb")

entries=$(find bin \( -type f -o -type d -o -type l \) ! -path bin | wc -l)
expected_fb=$((entries + 1))          # one lstat per entry + operand arg
expected_fast=2                        # operand arg + the one symlink

echo "entries=$entries fallback_lstats=$cout_fb fast_lstats=$cout_fast"
echo "$out_fast"
[ "$out_fast" = "$out_fb" ]; check "fast output identical to fallback output" $?
[ "$cout_fb" -eq "$expected_fb" ]; check "fallback lstat per entry ($expected_fb)" $?
[ "$cout_fast" -eq "$expected_fast" ]; check "fast lstat only arg+symlink ($expected_fast)" $?
case "$out_fast" in *bin/sub*) ok=0;; *) ok=1;; esac
check "fast prints bin/sub total" $ok
last=$(printf '%s\n' "$out_fast" | tail -n 1)
case "$last" in *"bin") ok=0;; *) ok=1;; esac
check "fast prints bin total (last line)" $ok

if [ "$fails" -eq 0 ]; then echo "test-a21987-du-fast: PASS"; else echo "test-a21987-du-fast: FAIL"; exit 1; fi
