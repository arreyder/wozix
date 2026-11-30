#!/usr/bin/env bash
# Container-side probes for emu-run.sh -U (runs as root inside the
# container while MAME runs; see emu-run.sh). Writes into OUTDIR:
#   ping.txt  ICMP to the guest
#   tap.txt   TAP interface counters every 2 s
#   tcp.txt   TCP connect to guest port 80, retried until it succeeds
#   tap.pcap  every frame on the TAP (build/tools/a2pcap, when built)
#   http.txt  once connected: "GET / HTTP/1.0" and whatever comes back
#             within HTTP_WAIT seconds (default 60)
#
#   net-probe.sh OUTDIR TAPDEV SECONDS
set -u
out=$1 tap=$2 secs=$3 guest=203.0.113.2
wait_s=${HTTP_WAIT:-60}

[[ -x /work/build/tools/a2pcap ]] && { /work/build/tools/a2pcap "$tap" "$out/tap.pcap" "$secs" >>"$out/pcap.log" 2>&1 & }
( stdbuf -oL ping -c 3 -w "$secs" "$guest" >>"$out/ping.txt" 2>&1 ) &
( while sleep 2; do ip -s link show "$tap"; done >>"$out/tap.txt" 2>&1 ) &
# One connection only: httpd serves one client at a time, so a bare
# connect-and-close probe would leave it waiting on that dead client.
exchange='
  exec 3<>"/dev/tcp/$1/80" || exit 1
  echo "tcp $1:80 connected" >>"$2/tcp.txt"
  printf "GET / HTTP/1.0\r\nHost: %s\r\n\r\n" "$1" >&3
  echo "$(date +%T) sent GET / HTTP/1.0" >>"$2/http.txt"
  timeout "$3" cat <&3 >>"$2/http.txt"
  echo "$(date +%T) closed (cat rc=$?)" >>"$2/http.txt"'
(
  for _ in $(seq 1 "$secs"); do
    # the connect itself can hang on a silent guest: bound the attempt
    timeout $((wait_s + 15)) bash -c "$exchange" _ "$guest" "$out" "$wait_s" && break
    grep -q connected "$out/tcp.txt" 2>/dev/null && break
    sleep 1
  done 2>/dev/null
) &
