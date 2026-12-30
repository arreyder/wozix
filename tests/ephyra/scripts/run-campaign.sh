#!/bin/sh
# A2-1100: bounded discovery campaign wrapper. Defaults: 150 cases/seed,
# 2 fixed seeds. Use --smoke for a fast CI tier, --out PATH to place the
# manifest (default: ignored worktree build/campaign-manifests; never a
# tracked repo file).
set -eu
ulimit -c 0
# A2-1307/A2-1999: /tmp hygiene guard. Slice drivers/harnesses now clean
# their own scratch on PASS and FAIL; keep the emergency stale-scratch
# prune only when free space is actually below the 2 GiB safety floor
# so a normal run does not modify unrelated /tmp entries.
tmp_avail_kb=$(df -Pk /tmp | awk 'NR==2 {print $4}')
if [ "$tmp_avail_kb" -lt 2097152 ]; then
    find /tmp -maxdepth 1 \( -name "a2-ephyra-*" -o -name "a2ephyra*" -o -name "a2-*-build*" -o -name "wsb-*" \) -mmin +60 -exec rm -rf {} + 2>/dev/null || true
    tmp_avail_kb=$(df -Pk /tmp | awk 'NR==2 {print $4}')
fi
if [ "$tmp_avail_kb" -lt 2097152 ]; then
    echo "run-campaign: /tmp has only ${tmp_avail_kb} KiB free (<2 GiB); freeing stale ROCK harness scratch (older than 60m) did not recover enough space" >&2
    exit 1
fi
export PATH="$HOME/.cargo/bin:$PATH"
export CARGO_BUILD_JOBS="${CARGO_BUILD_JOBS:-6}"
# A2-1830: per-slice test builds bloated /tmp with incremental artifacts;
# default them off unless the caller explicitly overrides.
export CARGO_INCREMENTAL="${CARGO_INCREMENTAL:-0}"
# A2-1307: slice drivers shell out to gcc, which may be a ccache
# wrapper; ccache fails hard on a read-only cache dir and every
# gcc-built slice then fails in campaign mode only (dmf observed).
export CCACHE_DISABLE="${CCACHE_DISABLE:-1}"
if [ -d /tmp/wozix-cargo-home ]; then export CARGO_HOME="${CARGO_HOME:-/tmp/wozix-cargo-home}"; fi
cd "$(dirname "$0")/.."
# A2-1655: prebuild the *dev* profile uncapped. `cargo run` below
# rebuilds it inside the 4 GiB cap and dies with rustc SIGABRT on a
# fresh worktree (A2-1453); the documented `cargo test --no-run`
# prebuild only builds the *test* profile. Set A2_SKIP_PREBUILD=1 to
# bypass (e.g. when the caller already built).
if [ "${A2_SKIP_PREBUILD:-0}" != 1 ]; then
    cargo build --offline --quiet
fi
ulimit -v 4194304
# A2-1311: resolve and report the manifest path so callers (and
# check-campaign-manifest.py with no argument) can find it. A2-1999:
# give default runs a worktree-local ignored --out instead of leaving an
# a2ephyra-campaign-* dir under /tmp; explicit --out stays untouched.
manifest_out=""
prev=""
for a in "$@"; do
    if [ "$prev" = "--out" ]; then manifest_out="$a"; fi
    case "$a" in --out=*) manifest_out="${a#--out=}" ;; esac
    prev="$a"
done
if [ -z "$manifest_out" ]; then
    root=$(cd ../.. && pwd)
    out_dir="$root/build/campaign-manifests"
    mkdir -p "$out_dir"
    manifest_out="$out_dir/campaign-$$.json"
    set -- "$@" --out "$manifest_out"
fi
set +e
cargo run --offline --quiet -- campaign "$@"
status=$?
set -e
if [ -n "$manifest_out" ]; then
    printf '%s\n' "$manifest_out" > "${TMPDIR:-/tmp}/a2-campaign-manifest.latest" 2>/dev/null || true
    echo "run-campaign: manifest: $manifest_out"
fi
exit $status
