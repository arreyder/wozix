#!/bin/sh
# A2-1100: bounded discovery campaign wrapper. Defaults: 150 cases/seed,
# 2 fixed seeds. Use --smoke for a fast CI tier, --out PATH to place the
# manifest (default: temp dir; never a tracked repo file).
set -eu
# A2-1307: /tmp hygiene guard. Slice drivers build host helpers in
# per-process /tmp/wozix-ephyra-* dirs and never clean them; at scale
# they filled the host /tmp (228G, A2-1306). Prune dirs older than
# 60 minutes (live runs keep theirs fresh), then fail fast below
# 2 GiB free instead of dying mid-campaign.
find /tmp -maxdepth 1 -name "a2-ephyra-*" -mmin +60 -exec rm -rf {} + 2>/dev/null || true
tmp_avail_kb=$(df -Pk /tmp | awk 'NR==2 {print $4}')
if [ "$tmp_avail_kb" -lt 2097152 ]; then
    echo "run-campaign: /tmp has only ${tmp_avail_kb} KiB free (<2 GiB); freeing stale /tmp/wozix-ephyra-* (older than 60m) did not recover enough space" >&2
    exit 1
fi
ulimit -v 4194304
export PATH="$HOME/.cargo/bin:$PATH"
export CARGO_BUILD_JOBS="${CARGO_BUILD_JOBS:-6}"
# A2-1307: slice drivers shell out to gcc, which may be a ccache
# wrapper; ccache fails hard on a read-only cache dir and every
# gcc-built slice then fails in campaign mode only (dmf observed).
export CCACHE_DISABLE="${CCACHE_DISABLE:-1}"
if [ -d /tmp/wozix-cargo-home ]; then export CARGO_HOME="${CARGO_HOME:-/tmp/wozix-cargo-home}"; fi
cd "$(dirname "$0")/.."
exec cargo run --offline --quiet -- campaign "$@"
