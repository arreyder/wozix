#!/usr/bin/env bash
# Run inside a fresh, unnamed Linux network namespace. Nothing persists
# after the last process exits. The hardware owner always runs unprivileged.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
port=${1:?expected SSC serial device}
mode=${2:-serve}
if [[ $mode != serve && $mode != verify ]]; then
  echo "expected serve or verify" >&2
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
ip link set a2iie mtu 240 txqueuelen 4 up
ip address add 10.77.0.1 peer 10.77.0.2/32 dev a2iie
ip -4 route show > "$report/routes.txt"
printf 'Private network PID %s, reports in %s\n' "$$" "$report"
printf 'After TUN ready, run sudo nsenter -t %s -n -- ping -c 4 10.77.0.2\n' "$$"

bridge=("${run_user[@]}" env "A2_IP_REPORT=$report" A2_IP_IFACE=a2iie "A2_IP_DURATION=${A2_IP_DURATION:-2m}"
  scripts/physical-observability.sh ipv4-tun "$port")
if [[ $mode == serve ]]; then
  exec "${bridge[@]}"
fi

"${bridge[@]}" > "$report/bridge.txt" 2>&1 &
runner=$!
# The bridge has a deadline and restores the backed-up RAM on errors.
deadline=$((SECONDS + 90))
until grep -q '^TUN ready:' "$report/bridge.txt"; do
  if ! kill -0 "$runner" 2>/dev/null || (( SECONDS >= deadline )); then
    cat "$report/bridge.txt" >&2
    exit 1
  fi
  sleep .25
done
ip -4 route show > "$report/routes.txt"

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
tcpdump -nn -r "$report/tun-ipv4.pcap" > "$report/capture.txt"
