#!/usr/bin/env bash
# A2-2008: HOST gate for the MAME<->RP2350 HIL bridge (cmd/a2wpuhil,
# internal/wpuhil). Builds the host_cdc_daemon PTY twin and drives the
# emulated WPU register file through the tap RPC: PING, CAPS, ECHO 256,
# bad-CRC FAULT + resync, allowlist refusal, crc32.wpu upload+exec
# (0xCBF43926), soft reset, and tty/lock exclusivity. No device is touched.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
export TMPDIR="${TMPDIR:-$ROOT/.tmp}" GOTMPDIR="${GOTMPDIR:-$ROOT/.tmp}"
export GOFLAGS="${GOFLAGS:--buildvcs=false}"   # parent dir is an hg repo (A2-2020)
mkdir -p "$TMPDIR"
go vet ./internal/wpuhil ./cmd/a2wpuhil
test -z "$(gofmt -l internal/wpuhil cmd/a2wpuhil)"
go test -count=1 -race ./internal/wpuhil
go build -o /dev/null ./cmd/a2wpuhil
echo "test-wpuhil-host: PASS"
