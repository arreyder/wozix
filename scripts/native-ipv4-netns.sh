#!/usr/bin/env bash
# Run inside a fresh, unnamed Linux network namespace. Nothing persists
# after the last process exits. The hardware owner always runs unprivileged.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
port=${1:?expected SSC serial device}
mode=${2:-serve}
if [[ ! $mode =~ ^(serve|verify|serve-tcp|verify-tcp|bench-tcp)$ ]]; then
  echo "expected serve, verify, serve-tcp, verify-tcp or bench-tcp" >&2
  exit 2
fi
if [[ $EUID != 0 || ${SUDO_UID:-0} == 0 || $(readlink /proc/self/ns/net) == "$(readlink /proc/1/ns/net)" ]] ||
  [[ $(ip -o link show | cut -d: -f2 | xargs) != lo ]]; then
  echo "Run with sudo unshare --net in a fresh private namespace." >&2
  exit 2
fi
sysctl -q -w net.ipv4.ip_forward=0
[[ $(cat /proc/sys/net/ipv4/ip_forward) == 0 ]]
device=$(readlink -e -- "$port")
if [[ ! -c $device || $device != /dev/ttyUSB[0-9]* ]]; then
  echo "Expected an FTDI ttyUSB serial device." >&2
  exit 2
fi
serial_group=$(stat -c %g "$device")
run_user=(setpriv --reuid "$SUDO_UID" --regid "$SUDO_GID" --groups "$serial_group")
"${run_user[@]}" mkdir -p build/reports
report=$("${run_user[@]}" mktemp -d build/reports/native-ipv4-tun.XXXXXX)
ip tuntap add name a2iie mode tun user "$SUDO_UID"
ip link set lo up
mtu=240
[[ $mode != *-tcp ]] || mtu=${A2_IP_MTU:-576}
ip link set a2iie mtu "$mtu" txqueuelen 4 up
ip address add 10.77.0.1 peer 10.77.0.2/32 dev a2iie
ip -4 route show > "$report/routes.txt"
printf 'Private network PID %s, reports in %s\n' "$$" "$report"
printf 'After TUN ready, run sudo nsenter -t %s -n -- ping -c 4 10.77.0.2\n' "$$"

action=ipv4-tun
active=0
if [[ $mode == *-tcp ]]; then
  variant=${A2_IP_VARIANT:-tcp}
  if [[ $mode == bench-tcp ]]; then
    variant=ssc-streams
  fi
  case $variant in
    tcp) action=tcp-tun ;;
    ssc-net) action=ssc-net-tun ;;
    ssc-streams) action=ssc-streams-tun ;;
    *) echo "invalid TCP firmware variant" >&2; exit 2 ;;
  esac
  printf 'After TUN ready, run sudo nsenter -t %s -n -- curl --noproxy "*" http://10.77.0.2/\n' "$$"
fi
startup_timeout=90
listener=
runner=
cleanup() {
  if [[ -n $listener ]]; then
    kill "$listener" 2>/dev/null || true
    wait "$listener" || true
  fi
  if [[ -n $runner ]]; then
    wait "$runner" || true
  fi
}
trap cleanup EXIT
if [[ $mode == verify-tcp ]]; then
  active=8021
  # The listener starts before the bridge backs up and uploads the firmware.
  python3 - "$((startup_timeout + 15))" <<'PY' > "$report/active.txt" 2>&1 &
import socket
import sys
with socket.socket() as listener:
    listener.bind(("10.77.0.1", 8021))
    listener.listen(1)
    listener.settimeout(int(sys.argv[1]))
    with listener.accept()[0] as peer:
        print("Accepted native active open from", peer.getpeername(), flush=True)
PY
  listener=$!
fi
bridge=("${run_user[@]}" env "A2_IP_REPORT=$report" A2_IP_IFACE=a2iie "A2_IP_DURATION=${A2_IP_DURATION:-2m}"
  "A2_ACTIVE_PORT=$active" "A2_IP_MTU=$mtu" "A2_IP_TOP=${A2_IP_TOP:-true}" "A2_IP_ENGINE=${A2_IP_ENGINE:-false}"
  "A2_IP_RATE=${A2_IP_RATE:-19200}"
  "A2_IP_FTDI=${A2_IP_FTDI:-keep}"
  "A2_SERIAL_LOCK=${A2_SERIAL_LOCK:-$ROOT/build/run/physical-ttyUSB0.lock}" "A2_TRACE=${A2_TRACE:-$ROOT/build/run/apple2-spectator.jsonl}"
  scripts/physical-observability.sh "$action" "$port")
if [[ $mode == serve* ]]; then
  exec "${bridge[@]}"
fi

"${bridge[@]}" > "$report/bridge.txt" 2>&1 &
runner=$!
# The bridge has a deadline and restores the backed-up RAM on errors.
deadline=$((SECONDS + startup_timeout))
until grep -q '^TUN ready:' "$report/bridge.txt"; do
  if ! kill -0 "$runner" 2>/dev/null || (( SECONDS >= deadline )); then
    cat "$report/bridge.txt" >&2
    exit 1
  fi
  sleep .25
done
ip -4 route show > "$report/routes.txt"

if [[ $mode == bench-tcp ]]; then
  "${run_user[@]}" python3 scripts/native-tcp-streams.py "$report" "$mtu"
  ip -s link show a2iie > "$report/link.txt"
  wait "$runner"
  runner=
  tcpdump -nn -r "$report/tun-ipv4.pcap" > "$report/capture.txt"
  exit 0
fi

if [[ $mode == verify-tcp ]]; then
  wait "$listener"
  listener=
  sleep 3
  ping -4 -n -q -c 4 -i .9 -W 2 -M do -s "$((mtu - 28))" 10.77.0.2 | tee "$report/ping-max.txt"
  for n in 1 2 3 4; do
    curl --noproxy '*' --max-time 8 -fsS -o "$report/http-$n.txt" \
      -w '%{time_connect} %{time_starttransfer} %{time_total} %{size_download}\n' http://10.77.0.2/ >> "$report/curl-timing.txt"
    grep -q 'Apple IIe NMOS 6502' "$report/http-$n.txt"
    sleep 3
  done
  curl --noproxy '*' --max-time 8 -fsS -o "$report/concurrent-1.txt" http://10.77.0.2/ &
  first=$!
  curl --noproxy '*' --max-time 8 -fsS -o "$report/concurrent-2.txt" http://10.77.0.2/ &
  second=$!
  wait "$first" "$second"
  grep -q 'Apple IIe NMOS 6502' "$report/concurrent-1.txt"
  grep -q 'Apple IIe NMOS 6502' "$report/concurrent-2.txt"
  wait "$runner"
  runner=
  tcpdump -nn -r "$report/tun-ipv4.pcap" > "$report/capture.txt"
  exit 0
fi

for size in 0 1 56 212; do
  ping -4 -n -q -c 8 -i .35 -W 2 -s "$size" 10.77.0.2 | tee "$report/ping-$size.txt"
done
python3 - <<'PY' | tee "$report/udp.txt"
import socket
import time
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
    client.bind(("10.77.0.1", 0))
    client.settimeout(2)
    for size in (0, 1, 56, 211, 212):
        payload = bytes((i * 37 + size) & 255 for i in range(size))
        start = time.monotonic()
        client.sendto(payload, ("10.77.0.2", 7))
        reply, peer = client.recvfrom(240)
        assert reply == payload and peer == ("10.77.0.2", 7), (reply, peer)
        print(f"UDP {size} bytes from {peer[0]}:{peer[1]} in {(time.monotonic()-start)*1000:.2f} ms")
PY
# Intentionally saturate the small kernel queue, then verify fresh pings.
ping -4 -n -q -c 40 -i .005 -W 2 -s 212 10.77.0.2 > "$report/burst.txt" || true
ip -s link show a2iie > "$report/link.txt"
sleep 2
ping -4 -n -q -c 4 -i .35 -W 2 10.77.0.2 | tee "$report/recovered.txt"
wait "$runner"
runner=
tcpdump -nn -r "$report/tun-ipv4.pcap" > "$report/capture.txt"
