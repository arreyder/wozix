#!/bin/sh
# A2-714 live C<->Go interop: C ppp_core/tcp_core (via interop_host_driver)
# against Go a2slipd in SLIP and -ppp modes, over a loopback TCP socket.
#
#   scripts/test-slipd-ppp-tcp-interop.sh
#
# HOST-only: no serial device, no MAME, no root (loopback socket only).
# The driver speaks the exact wire bytes of the C cores; cases:
#   SLIP: slip-echo (600 B), slip-http (200 banner), slip-rst (closed
#         port RST), slip-drop (SYN+ACK loss -> SYN retransmit recovery)
#   PPP:  ppp-icmp-udp (LCP+IPCP+VJHC negotiation, ICMP echo, DNS query,
#         LCP echo, clean Terminate), ppp-tcp-echo (TCP echo + FIN close
#         over PPP+VJHC)
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

LOG="$ROOT/build/reports/slipd-ppp-tcp-interop.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }

export GOCACHE="${GOCACHE:-$ROOT/build/gocache}"
NETD="$ROOT/os/maux/netd"

say "== build a2slipd (Go) =="
go build -buildvcs=false -o "$ROOT/build/a2slipd" ./cmd/a2slipd 2>&1 | tee -a "$LOG"

say "== build interop driver (C cores, gcc -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$NETD" \
    -o "$ROOT/build/interop_driver" \
    "$NETD/interop_host_driver.c" "$NETD/ppp_core.c" "$NETD/tcp_core.c" \
    "$NETD/ipv4_core.c" "$NETD/slip_crc.c" "$NETD/vjhc.c" 2>&1 | tee -a "$LOG"

PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')
say "== using loopback port $PORT =="

SRVPID=""
start_server() {
    # $1 = extra a2slipd args ("" or "-ppp")
    setsid -f sh -c "echo \$\$ > '$ROOT/build/interop-slipd.pid'; exec '$ROOT/build/a2slipd' $1 -listen 127.0.0.1:$PORT" \
        </dev/null >>"$ROOT/build/interop-slipd.log" 2>&1
    SRVPID=$(cat "$ROOT/build/interop-slipd.pid")
    sleep 1
}
stop_server() {
    if [ -n "$SRVPID" ]; then
        kill -- -"$SRVPID" 2>/dev/null || true
        SRVPID=""
    fi
}
trap stop_server EXIT INT TERM

run_case() {
    say "== case $1 =="
    timeout 60 "$ROOT/build/interop_driver" "$PORT" "$1" 2>&1 | tee -a "$LOG"
}

: > "$ROOT/build/interop-slipd.log"
say "== SLIP mode: a2slipd (default) =="
start_server ""
run_case slip-echo
run_case slip-http
run_case slip-rst
run_case slip-drop
stop_server

say "== PPP mode: a2slipd -ppp =="
start_server "-ppp"
run_case ppp-icmp-udp
run_case ppp-tcp-echo
stop_server
trap - EXIT INT TERM

say "test-slipd-ppp-tcp-interop: PASS"
