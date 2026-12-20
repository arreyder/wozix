#!/usr/bin/env bash
# A2-2117 -- Stage-1 SSH gateway composed against the mock Wozix console over a
# PTY (the SSH-session stand-in).  Reuses tools/a2sshgw.py (A2-2034, the
# OpenSSH ForceCommand byte pump) and scripts/a2sshgw-mock-telnetd.py.
#
# Mock only: loopback TCP (127.0.0.1), no serial device, no network beyond the
# loopback mock, no /dev/ttyUSB*, no /dev/ttyACM*.  The only tty involved is the
# util-linux script(1) pty that stands in for sshd's session pty, so the
# gateway's os.isatty() raw-tty save/restore path runs as in production.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
GW="$ROOT/tools/a2sshgw.py"
MOCK="$ROOT/scripts/a2sshgw-mock-telnetd.py"
S=$(mktemp -d "${TMPDIR:-/tmp}/a2sshgw-pty.XXXXXX")
PIDS=()
cleanup() {
  for p in "${PIDS[@]:-}"; do [ -n "$p" ] && kill "$p" 2>/dev/null; done
  wait 2>/dev/null; rm -rf "$S"
}
trap cleanup EXIT

python3 "$MOCK" "$S" & PIDS+=($!)
for _ in $(seq 50); do [ -f "$S/port" ] && break; sleep 0.1; done
PORT=$(cat "$S/port" 2>/dev/null) || { echo "FAIL mock console did not start"; exit 1; }

# Drive the gateway on a pty: wait for startup (its tty raw-mode flip uses
# TCSAFLUSH and would discard early input), then "hello" then the guest "exit"
# command.  The trailing sleep keeps script(1)'s stdin open until the session
# ends.
# strace proves checks 08/09 (no serial opens; pty actually used).  Some
# sandboxes deny ptrace (A2-2260): there strace cannot attach at all, so run
# without it and let the checker SKIP 08/09 instead of failing every check.
STRACE=1
if ! strace -f -e trace=openat -o "$S/strace-probe.log" true 2>/dev/null; then
  STRACE=0
  echo "SKIP strace unavailable/ptrace denied; checks 08-09 will SKIP"
fi
GW_CMD="timeout --foreground -k 5 20 python3 '$GW' --host 127.0.0.1 --port $PORT \
    --lock-file '$S/lock' --exit-wait 1"
if [ "$STRACE" = 1 ]; then
  ( sleep 3; printf 'hello\r'; sleep 0.7; printf 'exit\r'; sleep 3 ) | \
    strace -f -e trace=openat -o "$S/strace.log" \
    script -qec "$GW_CMD" /dev/null \
    > "$S/out" 2> "$S/err"
else
  ( sleep 3; printf 'hello\r'; sleep 0.7; printf 'exit\r'; sleep 3 ) | \
    script -qec "$GW_CMD" /dev/null \
    > "$S/out" 2> "$S/err"
fi
rc=$?

python3 - "$S" "$rc" "$STRACE" <<'PY' > "$S/checks" 2>&1
import os, sys
S, rc = sys.argv[1], int(sys.argv[2])
have_strace = len(sys.argv) > 3 and sys.argv[3] == "1"
def rb(name):
    p = os.path.join(S, name)
    return open(p, "rb").read() if os.path.exists(p) else b""
out = rb("out")
rx = rb("conn-1.rx")
ev = rb("events.log")
st = rb("strace.log")
serial = (b"/dev/ttyUSB", b"/dev/ttyACM", b"/dev/ttyS", b"/dev/cu.")
tests = [
    ("01 gateway exits 0 (pty session teardown)", rc == 0),
    ("02 mock console banner relayed to pty", b"Wozix" in out and b"login: " in out),
    ("03 client line reaches mock as NVT CRLF", b"hello\r\n" in rx),
    ("04 mock echo relayed back to pty", b"echo:hello" in out),
    ("05 IAC WILL ECHO/SGA answered", b"\xff\xfd\x01" in rx and b"\xff\xfd\x03" in rx),
    ("06 IAC stripped from pty except data 0xFF", out.count(b"\xff") == 1),
    ("07 session opened then exited at mock", b"1 open" in ev and b"1 exit" in ev),
    ("08 zero serial-device opens", not any(p in st for p in serial)),
    ("09 pty stand-in actually used", b"/dev/ptmx" in st or b"/dev/pts/" in st),
]
for name, cond in tests:
    if not have_strace and name[:2] in ("08", "09"):
        print("SKIP " + name + " (strace/ptrace unavailable)")
        continue
    print(("PASS " if cond else "FAIL ") + name)
sys.exit(1 if any(not c for n, c in tests
                  if have_strace or n[:2] not in ("08", "09")) else 0)
PY
crc=$?
cat "$S/checks"
pass=$(grep -c '^PASS ' "$S/checks" || true)
fail=$(grep -c '^FAIL ' "$S/checks" || true)
if [ "$crc" -eq 0 ] && [ "$fail" -eq 0 ]; then
  echo "test-a2-ssh-gateway-pty-mock: PASS ($pass checks)"
  exit 0
fi
echo "test-a2-ssh-gateway-pty-mock: FAIL ($fail of $((pass + fail)) checks)"; echo "--- stderr tail ---"; tail -5 "$S/err"
exit 1
