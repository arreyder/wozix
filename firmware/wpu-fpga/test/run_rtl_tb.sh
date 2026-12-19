#!/bin/sh
# run_rtl_tb.sh — run a testbench and reject a hidden FAIL.
#
# vvp exits 0 after $stop/$finish, so `vvp tb.vvp && ...` cannot see a
# testbench that printed FAIL (A2-1887). This wrapper captures the log,
# prints it, and hands it to check_rtl_log.py, which rejects any FAIL
# line and requires the expected PASS banner.
#
# usage: run_rtl_tb.sh <log> <required-pass-banner> -- <command...>
#        run_rtl_tb.sh --selftest
set -eu
DIR=$(cd "$(dirname "$0")" && pwd)
if [ "${1:-}" = "--selftest" ]; then
  python3 -I -B "$DIR/check_rtl_log.py" --selftest || exit 1
  if sh "$0" build/rtl-vectors/selftest-fail.log 'x: PASS' -- \
       sh -c 'echo "FAIL injected"; echo "x: FAIL (1)"' >/dev/null 2>&1; then
    echo "run_rtl_tb: SELFTEST FAIL (injected FAIL accepted)"
    exit 1
  fi
  if ! sh "$0" build/rtl-vectors/selftest-pass.log 'x: PASS' -- \
       sh -c 'echo ok; echo "x: PASS"' >/dev/null 2>&1; then
    echo "run_rtl_tb: SELFTEST FAIL (clean log rejected)"
    exit 1
  fi
  echo "run_rtl_tb: SELFTEST PASS (injected FAIL rejected, clean log accepted)"
  exit 0
fi
if [ $# -lt 4 ] || [ "${3:-}" != "--" ]; then
  echo "usage: run_rtl_tb.sh <log> <pass-banner> -- <command...>" >&2
  exit 2
fi
log=$1
banner=$2
shift 3
mkdir -p "$(dirname "$log")"
"$@" >"$log" 2>&1 || true
cat "$log"
python3 -I -B "$DIR/check_rtl_log.py" "$log" --require "$banner"
