#!/usr/bin/env bash
# HOST loopback tests for tools/a2sshgw.py (A2-2034).  No network beyond
# 127.0.0.1, no MAME, no hardware.  Scratch lives under $TMPDIR (default
# <repo>/.tmp) and is removed on EXIT.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
GW="$ROOT/tools/a2sshgw.py"
MOCK="$ROOT/scripts/a2sshgw-mock-telnetd.py"
mkdir -p "${TMPDIR:=$ROOT/.tmp}"
S=$(mktemp -d "$TMPDIR/a2sshgw-test.XXXXXX")
PIDS=()
cleanup() {
  for p in "${PIDS[@]:-}"; do [ -n "$p" ] && kill "$p" 2>/dev/null || true; done
  wait 2>/dev/null || true
  rm -rf "$S"
}
trap cleanup EXIT

pass=0; fail=0
ok()  { echo "PASS $1"; pass=$((pass+1)); }
bad() { echo "FAIL $1"; fail=$((fail+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

python3 "$MOCK" "$S" & PIDS+=($!)
for _ in $(seq 50); do [ -f "$S/port" ] && break; sleep 0.1; done
PORT=$(cat "$S/port")
LOCK="$S/physical-telnet.lock"
AUDIT="$S/audit.jsonl"
gw() { exec python3 "$GW" --host 127.0.0.1 --port "$PORT" --lock-file "$LOCK" \
         --audit-log "$AUDIT" --exit-wait 1 "$@"; }
events() { cat "$S/events.log" 2>/dev/null || true; }

# (a) busy lock refusal: hold the flock, the gateway must refuse without dialing
python3 -c 'import fcntl,os,sys,time
fd=os.open(sys.argv[1],os.O_RDWR|os.O_CREAT); fcntl.flock(fd,fcntl.LOCK_EX)
open(sys.argv[2],"w").close(); time.sleep(30)' "$LOCK" "$S/held" & HOLDER=$!; PIDS+=($HOLDER)
for _ in $(seq 50); do [ -f "$S/held" ] && break; sleep 0.1; done
set +e; (gw </dev/null >"$S/a.out" 2>&1); rc=$?; set -e
check "a1 busy exit code 3 (got $rc)" '[ $rc -eq 3 ]'
check "a2 busy message" 'grep -q "busy" "$S/a.out"'
check "a3 no TCP dial while busy" '! grep -q open "$S/events.log" 2>/dev/null'
check "a4 audit refused/busy" 'grep -q "\"reason\": \"busy\"" "$AUDIT"'
kill "$HOLDER"; wait "$HOLDER" 2>/dev/null || true

# (b) IAC negotiation + CRLF relay (stdin: "hello\r", "a\xffb\n", then EOF)
set +e
( printf 'hello\r'; sleep 0.3; printf 'a\377b\n'; sleep 0.5 ) | \
  gw --read-only-banner "PRIVATE lab terminal" >"$S/b.out" 2>&1; rc=$?; set -e
python3 - "$S/conn-1.rx" "$S/b.out" >"$S/b.py" <<'EOF'
import sys
rx = open(sys.argv[1], "rb").read(); out = open(sys.argv[2], "rb").read()
def t(name, cond): print(("PASS " if cond else "FAIL ") + name)
t("b1 DO ECHO reply", b"\xff\xfd\x01" in rx)
t("b2 DO SGA reply", b"\xff\xfd\x03" in rx)
t("b3 WONT TTYPE reply", b"\xff\xfc\x18" in rx)
t("b4 CR -> CR LF", b"hello\r\n" in rx)
t("b5 LF -> CR LF, 0xFF escaped as IAC IAC", b"a\xff\xffb\r\n" in rx)
t("b6 no IAC bytes on tty except data 0xFF", out.count(b"\xff") == 1 and b"Wozix\xffmock" in out)
t("b7 guest lone LF -> CR LF", b"mock\r\nlogin: " in out and b"echo:hello\r\n" in out)
t("b8 banner shown", b"PRIVATE lab terminal" in out)
t("b9 SSH EOF -> exit sent", rx.endswith(b"exit\r\n"))
EOF
while read -r v name; do
  if [ "$v" = PASS ]; then ok "$name"; else bad "$name"; fi
done <"$S/b.py"
check "b10 exit code 0 on SSH EOF (got $rc)" '[ $rc -eq 0 ]'
check "b11 guest saw exit before close" 'events | grep -q "^1 exit"'

# (c) SIGTERM -> graceful exit\r\n before socket close
mkfifo "$S/c.fifo"
gw <"$S/c.fifo" >"$S/c.out" 2>&1 & GWP=$!
exec 7>"$S/c.fifo"
for _ in $(seq 50); do events | grep -q "^2 open" && break; sleep 0.1; done
sleep 0.3
kill -TERM "$GWP"; set +e; wait "$GWP"; rc=$?; set -e
exec 7>&-
check "c1 SIGTERM exit code 5 (got $rc)" '[ $rc -eq 5 ]'
check "c2 exit sent then guest closed (no bare FIN first)" \
  'events | grep "^2 " | tr "\n" " " | grep -q "2 open 2 exit 2 close"'
check "c3 audit signal_15" 'grep -q signal_15 "$AUDIT"'
check "c4 lock released after SIGTERM" \
  'python3 -c "import fcntl,os,sys; fcntl.flock(os.open(sys.argv[1],os.O_RDWR),fcntl.LOCK_EX|fcntl.LOCK_NB)" "$LOCK"'

# (d) idle timeout -> graceful exit
mkfifo "$S/d.fifo"
t0=$(date +%s.%N)
gw --idle-timeout 1 <"$S/d.fifo" >"$S/d.out" 2>&1 & GWP=$!
exec 8>"$S/d.fifo"
set +e; wait "$GWP"; rc=$?; set -e
exec 8>&-
el=$(python3 -c "import sys,time; print(time.time()-float(sys.argv[1]))" "$t0")
check "d1 idle exit code 2 (got $rc)" '[ $rc -eq 2 ]'
check "d2 idle elapsed 1..4s (${el}s)" 'python3 -c "import sys; sys.exit(not 1<=float(sys.argv[1])<4)" "$el"'
check "d3 guest got exit on idle" 'events | grep -q "^3 exit"'
check "d4 idle notice on tty" 'grep -q "idle timeout" "$S/d.out"'

# (e) policy: public target refused without dialing
set +e; python3 "$GW" --host 8.8.8.8 --lock-file "$LOCK" </dev/null >"$S/e.out" 2>&1; rc=$?; set -e
check "e1 public target refused exit 4 (got $rc)" '[ $rc -eq 4 ]'

echo "a2sshgw tests: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
