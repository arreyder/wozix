#!/bin/sh
# A2-1100: bounded discovery campaign wrapper. Defaults: 150 cases/seed,
# 2 fixed seeds. Use --smoke for a fast CI tier, --out PATH to place the
# manifest (default: temp dir; never a tracked repo file).
set -eu
ulimit -v 4194304
export PATH="$HOME/.cargo/bin:$PATH"
export CARGO_BUILD_JOBS="${CARGO_BUILD_JOBS:-6}"
if [ -d /tmp/wozix-cargo-home ]; then export CARGO_HOME="${CARGO_HOME:-/tmp/wozix-cargo-home}"; fi
cd "$(dirname "$0")/.."
exec cargo run --offline --quiet -- campaign "$@"
