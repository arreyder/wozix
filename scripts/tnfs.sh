#!/usr/bin/env bash
# Local TNFS server for FujiNet-style deployment of published images.
#
#   tnfs.sh start | stop | status | test
#
# Defaults are deliberately conservative: bind 127.0.0.1, read-only, root =
# build/tnfs-root (the immutable publish tree). To serve a real FujiNet on
# the LAN you must opt in explicitly, e.g.
#   TNFS_BIND=203.0.113.10 make tnfs-start
# TNFS has no authentication or encryption: never expose it beyond a
# trusted LAN segment (see docs/architecture/storage.md).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TNFSD="$ROOT/toolchains/.install/bin/tnfsd"
BIND="${TNFS_BIND:-127.0.0.1}"
PORT="${TNFS_PORT:-16384}"
DATA="${TNFS_ROOT:-$ROOT/build/tnfs-root}"
RUN="$ROOT/build/run"
PID="$RUN/tnfsd.pid"
LOG="$RUN/tnfsd.log"
mkdir -p "$RUN" "$DATA"

running() { [[ -f $PID ]] && kill -0 "$(cat "$PID")" 2>/dev/null; }

start() {
  [[ -x $TNFSD ]] || { echo "tnfs: tnfsd not built (make bootstrap)" >&2; exit 1; }
  if running; then echo "tnfs: already running (pid $(cat "$PID"))"; return; fi
  if [[ $BIND == 0.0.0.0 ]]; then
    echo "tnfs: refusing to bind 0.0.0.0; name a specific LAN address" >&2; exit 2
  fi
  "$TNFSD" -b "$BIND" -p "$PORT" -r "$DATA" >>"$LOG" 2>&1 &
  echo $! >"$PID"
  sleep 0.3
  running || { echo "tnfs: failed to start, see $LOG" >&2; exit 1; }
  echo "tnfs: serving $DATA read-only on udp/tcp $BIND:$PORT (pid $(cat "$PID"))"
}

stop() {
  if running; then kill "$(cat "$PID")"; echo "tnfs: stopped"; else echo "tnfs: not running"; fi
  rm -f "$PID"
}

case "${1:-}" in
  start) start ;;
  stop) stop ;;
  status) if running; then echo "running pid $(cat "$PID") $BIND:$PORT"; else echo "stopped"; exit 1; fi ;;
  test)
    # Publish, serve on an ephemeral loopback port, fetch every latest image
    # back over TNFS and compare SHA-256 with the publish manifest.
    PORT=$((20000 + RANDOM % 20000)) BIND=127.0.0.1
    "$ROOT/build/tools/a2test" publish -root "$DATA" "$ROOT"/build/disks/*.po >/dev/null
    PID="$RUN/tnfsd-test.pid" start
    trap 'PID="$RUN/tnfsd-test.pid" stop >/dev/null' EXIT
    "$ROOT/build/tools/a2test" tnfs-check -addr "127.0.0.1:$PORT" -root "$DATA"
    ;;
  *) echo "usage: $0 start|stop|status|test" >&2; exit 2 ;;
esac
