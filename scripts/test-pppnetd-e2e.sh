#!/bin/sh
# A2-715 live e2e: HOST_SIM pppnetd (C ppp_core/tcp_core/ipv4/vjhc daemon)
# against Go a2slipd -ppp over a loopback TCP socket, driven purely
# through the netd file IPC (netd.req -> netd.tcp.<tag> replies).
#
#   scripts/test-pppnetd-e2e.sh
#
# HOST-only: no serial device, no MAME, no root (loopback socket only).
# Cases: PPP negotiation + ICMP ping req, TCP echo (small and 580 B
# >512 B response), daytime, HTTP 200, RST refused, stat counters.
set -eu
# UP-2: a2slipd defaults to neutral RFC 5737 192.0.2.1 <-> 192.0.2.2;
# scrub ambient overrides so the peer addresses below are deterministic.
unset A2_GATEWAY_IP A2_APPLE_IP

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

LOG="$ROOT/build/reports/pppnetd-e2e.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build/tmp"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }

export GOCACHE="${GOCACHE:-$ROOT/build/gocache}"
export TMPDIR="$ROOT/build/tmp"
NETD="$ROOT/os/maux/netd"
STATE="$ROOT/build/pppnetd-e2e-state"

say "== build a2slipd (Go) =="
go build -buildvcs=false -o "$ROOT/build/a2slipd" ./cmd/a2slipd 2>&1 | tee -a "$LOG"

say "== build pppnetd HOST_SIM (gcc -Werror) =="
rm -rf "$STATE"
mkdir -p "$STATE"
# Slim defines MUST match the 65C02 pppnetd.bin rule (A2-720).
gcc -std=c99 -Wall -Wextra -Werror -O2 -DPPPNETD_HOST_SIM \
    -DTCP_MAX_CONNS=1 -DTCP_TX_FLIGHT=64 -DTCP_RX_RING=128 \
    -DPPPNETD_NO_VJHC -DTCP_CLIENT_ONLY -DPPP_SLIM \
    -DNETD_STATE_DIRS="\"$STATE\"" -I "$NETD" \
    -o "$ROOT/build/pppnetd_sim" \
    "$ROOT/apps/maux/pppnetd.c" "$NETD/ppp_core.c" "$NETD/tcp_core.c" \
    "$NETD/ipv4_core.c" "$NETD/vjhc.c" 2>&1 | tee -a "$LOG"

PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')
say "== using loopback port $PORT, state $STATE =="

SRVPID=""
SIMPID=""
stop_all() {
    if [ -n "$SIMPID" ]; then
        kill -- -"$SIMPID" 2>/dev/null || true
        SIMPID=""
    fi
    if [ -n "$SRVPID" ]; then
        kill -- -"$SRVPID" 2>/dev/null || true
        SRVPID=""
    fi
}
trap stop_all EXIT INT TERM

setsid -f sh -c "echo \$\$ > '$ROOT/build/pppnetd-e2e-slipd.pid'; exec '$ROOT/build/a2slipd' -ppp -listen 127.0.0.1:$PORT" \
    </dev/null >>"$ROOT/build/pppnetd-e2e-slipd.log" 2>&1
SRVPID=$(cat "$ROOT/build/pppnetd-e2e-slipd.pid")
sleep 1
setsid -f sh -c "echo \$\$ > '$ROOT/build/pppnetd-e2e-sim.pid'; exec env PPPNETD_SIM_PORT=$PORT '$ROOT/build/pppnetd_sim' -t" \
    </dev/null >>"$ROOT/build/pppnetd-e2e-sim.log" 2>&1
SIMPID=$(cat "$ROOT/build/pppnetd-e2e-sim.pid")

cat > "$ROOT/build/pppnetd_e2e_cases.py" <<'PYEOF'
import os, sys, time

STATE = sys.argv[1]
REQ = os.path.join(STATE, "netd.req")
STAT = os.path.join(STATE, "netd.stat")
fails = []

def say(*a):
    print(*a, flush=True)

def stat_map():
    out = {}
    try:
        with open(STAT) as f:
            for line in f:
                parts = line.split()
                if len(parts) == 2:
                    try:
                        out[parts[0]] = int(parts[1])
                    except ValueError:
                        pass
    except OSError:
        pass
    return out

def write_req(text):
    with open(REQ, "w") as f:
        f.write(text)

def wait_reply(tag, timeout=25.0):
    path = os.path.join(STATE, "netd.tcp." + tag)
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with open(path) as f:
                body = f.read()
            if body.strip():
                rep = {}
                for line in body.splitlines():
                    kv = line.split(None, 1)
                    if len(kv) == 2:
                        rep[kv[0]] = kv[1].strip()
                    elif len(kv) == 1:
                        rep[kv[0]] = ""
                rep["_data"] = bytes.fromhex(rep.get("data", "") or "")
                return rep
        except OSError:
            pass
        time.sleep(0.2)
    return None

def case(name, ok, detail=""):
    say(("PASS " if ok else "FAIL ") + name + (" " + detail if detail else ""))
    if not ok:
        fails.append(name)

def txn(tag, reqline, timeout=25.0):
    write_req(reqline)
    return wait_reply(tag, timeout)

# --- negotiation + ping: ICMP echo reply must move rx_packets ---
before = stat_map().get("rx_packets", 0)
up = False
for _ in range(12):
    write_req("ping 192.0.2.1 4660 3\n")
    deadline = time.time() + 3.0
    while time.time() < deadline:
        if stat_map().get("rx_packets", 0) > before:
            up = True
            break
        time.sleep(0.25)
    if up:
        break
case("ppp-negotiate+ping", up, "stat=%s" % stat_map())

# --- TCP echo small ---
rep = txn("t1", "tcp 192.0.2.1 7 t1 %s\n" % b"hello-715".hex())
case("tcp-echo-small", rep is not None and rep.get("status") == "0"
     and rep.get("_data") == b"hello-715", "rep=%s" % (rep and {k: rep[k] for k in rep if k != "_data"}))

# --- TCP echo >512B response (580 B) ---
pat = bytes((i * 37 + 11) & 0xFF for i in range(580))
rep = txn("t2", "tcp 192.0.2.1 7 t2 %s\n" % pat.hex(), timeout=40.0)
case("tcp-echo-580B", rep is not None and rep.get("status") == "0"
     and rep.get("_data") == pat,
     "rep=%s len=%s" % (rep and rep.get("status"), rep and len(rep.get("_data", b""))))

# --- daytime (no TX; peer holds then daemon idle-finishes) ---
rep = txn("t3", "tcp 192.0.2.1 13 t3\n")
case("tcp-daytime", rep is not None and rep.get("status") == "0"
     and rep.get("_data", b"").startswith(b"A2SLIPD DAYTIME"),
     "data=%r" % (rep and rep.get("_data", b"")[:40]))

# --- HTTP 200 ---
req = b"GET / HTTP/1.0\r\n\r\n"
rep = txn("t4", "tcp 192.0.2.1 80 t4 %s\n" % req.hex())
case("tcp-http", rep is not None and rep.get("status") == "0"
     and b"HTTP/1.0 200 OK" in rep.get("_data", b""))

# --- RST refused on closed port ---
rep = txn("t5", "tcp 192.0.2.1 9999 t5 00\n")
case("tcp-rst-refused", rep is not None and rep.get("status") == "1"
     and rep.get("bytes") == "0", "rep=%s" % rep)

# --- stat counters ---
st = stat_map()
case("stat-counters", st.get("crc_errors") == 0 and st.get("rx_packets", 0) > 0
     and st.get("tx_packets", 0) > 0,  # vj_* stay 0: slim build has no VJHC
     "stat=%s" % st)

say("pppnetd-e2e cases: %s" % ("ALL PASS" if not fails else "FAILURES %s" % fails))
sys.exit(1 if fails else 0)
PYEOF

rc=0
python3 "$ROOT/build/pppnetd_e2e_cases.py" "$STATE" > "$ROOT/build/pppnetd-e2e-cases.log" 2>&1 || rc=$?
cat "$ROOT/build/pppnetd-e2e-cases.log" | tee -a "$LOG"
if [ $rc -eq 0 ]; then
    say "test-pppnetd-e2e: PASS"
else
    say "test-pppnetd-e2e: FAIL"
    say "== sim log tail =="
    tail -20 "$ROOT/build/pppnetd-e2e-sim.log" 2>/dev/null | tee -a "$LOG" || true
    say "== slipd log tail =="
    tail -20 "$ROOT/build/pppnetd-e2e-slipd.log" 2>/dev/null | tee -a "$LOG" || true
    exit 1
fi
stop_all
trap - EXIT INT TERM
