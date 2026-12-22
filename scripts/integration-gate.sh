#!/usr/bin/env bash
# Integration regression gate (docs/integration/gate.md). Runs every
# repository-level and upstream-maux check that applies without hardware
# and writes one verdict per stage to build/reports/integration-gate.tsv.
# Exit status is nonzero if any required stage fails.
#
#   scripts/integration-gate.sh [quick|full]     (default full)
#     quick: build, unit/simulator tests, guards, upstream maux checks,
#            core emulator cases
#     full:  quick + every emulator case, difftests, Unix acceptance,
#            benchmark regression
set -uo pipefail
ulimit -c 0  # RLIMIT_CORE=0 (A2-2222): no core dumps from mandatory gates
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
mode=${1:-full}
out=build/reports/integration-gate
mkdir -p "$out"
tsv=build/reports/integration-gate.tsv
card="$ROOT/build/disks/maux-direct-workstation.hdv"
printf 'stage\tresult\tseconds\tlog\n' >"$tsv"
fails=0
stage() { # name required(1|0) command...
  local name=$1 req=$2; shift 2
  local log="$out/$name.log" t0=$SECONDS rc
  echo "== $name" >&2
  "$@" >"$log" 2>&1; rc=$?
  local res=PASS
  if ((rc != 0)); then
    if ((req)); then res=FAIL; fails=$((fails + 1));
    else
      # A2-2180: optional stages must not silently pass -- record an
      # explicit SKIP/WARN and, under A2_GATE_STRICT=1, count as a failure.
      res=SKIP; echo "   SKIP/WARN: optional stage $name failed (rc=$rc)" >&2
      if [[ "${A2_GATE_STRICT:-0}" == "1" ]]; then res=FAIL; fails=$((fails + 1)); fi
    fi
  fi
  printf '%s\t%s\t%d\t%s\n' "$name" "$res" $((SECONDS - t0)) "$log" >>"$tsv"
  echo "   $res ($((SECONDS - t0)) s)" >&2
}
# a2test exits 0 when a case is BLOCKED (missing image): treat BLOCKED,
# FAIL and any requested case absent from the output as a failure.
emu() { # comma-separated cases, or "all"
  local out rc
  if [[ $1 == all ]]; then
    local reg=build/reports/integration-gate/registered-cases.txt
    build/tools/a2test cases >"$reg"
    local only; only=$(awk -F'\t' '$2=="required"{print $1}' tests/integration/emu-cases.tsv | paste -sd,)
    out=$(build/tools/a2test emu -j 4 -only "$only" 2>&1); rc=$?
    echo "$out" >build/reports/integration-gate/emu-all-run.txt
    echo "$out"
    python3 -I -B scripts/check-emu-manifest.py build/reports/integration-gate/emu-all-run.txt "$reg" || return 1
    ((rc == 0)) || return 1
    return 0
  else out=$(build/tools/a2test emu -j 4 -only "$1" 2>&1); rc=$?; fi
  echo "$out"
  ((rc == 0)) || return 1
  if grep -qE '^(BLOCKED|FAIL)' <<<"$out"; then echo "gate: BLOCKED or FAIL cases above"; return 1; fi
  if [[ $1 != all ]]; then
    local c; for c in ${1//,/ }; do
      grep -qE "^PASS +$c( |$)" <<<"$out" || { echo "gate: case $c did not pass"; return 1; }
    done
  fi
}
emu_core=maux,maux-procs-patched,maux-sdk,maux-sdk-proc,maux-sdk-posix,maux-sdk-posix2,maux-sdk-poll-stock,maux-sdk-poll-patched,maux-msh,maux-sysadmin,maux-ports,maux-bsort,maux-net,maux-tcp,a2mon,a2mon-nmos,a2mon-top,a2mon-hs-115200,a2mon-hs-19200-engine

stage third-party    1 make third-party
stage maux-image     1 os/maux/build.sh patched
stage syscalls       1 python3 -I -B scripts/check-syscall-registry.py
stage kernel-budget  1 python3 -I -B scripts/check-kernel-budget.py
stage spmask         1 python3 -I -B scripts/check-spmask.py
stage rstst          1 python3 -I -B scripts/check-rstst.py
stage spawnfix       1 python3 -I -B scripts/check-spawnfix.py
stage mem-ledger-prov 1 bash scripts/test-mem-ledger-provenance.sh
stage build          1 make tools host firmware maux-unix ports maux-system iipix-demo maux-poll-images "$ROOT/build/bin/firmware/a2mon-ssc-streams-s3.bin" "$ROOT/build/disks/maux-netd.po"
stage host-scripts   1 scripts/test-host-scripts.sh
stage emitted-65c02  1 scripts/test-65c02-code.sh --built
stage llvm-stdio-eof 1 bash scripts/test-getline-eof.sh
stage go-test        1 go test -count=1 ./...
stage compiler       1 python3 -I -B tests/compiler/mos-comparisons/run.py --require-correct --llvm "$ROOT/toolchains/.install/llvm-mos-repaired/bin"
stage go-vet         1 go vet ./...
stage sim-test       1 make test
stage hs-guard       1 make hs-guard
stage maux-upstream  1 os/maux/build.sh check-patched
stage cold-spawn     1 scripts/test-cold-spawn-gate.sh
stage disks          1 make disks
# A2-3035: host-scripts above runs before the workstation card exists and
# only performs the explicit cardless structural/wiring check; stage the
# direct-workstation card and run the shipped 65C02 sim fail-closed here.
stage workstation-card 1 bash scripts/build-direct-workstation-image.sh --rebuild --out "$card"
stage cmd-sim       1 env A2_3035_HDV="$card" python3 -I -B scripts/test-a2-3035-cmd-sim.py
if [[ $mode == quick ]]; then
  stage emu-core     1 emu "$emu_core"
  stage emu-integ    1 emu integ-ipc,integ-demo,integ-files,integ-poll,integ-pollstress
  stage emu-dev      1 emu maux-dev-e2e
else
  stage net-layout   1 make ssc-net-layout
  stage lc-build-id  1 python3 -I -B scripts/test-lc-build-id.py
  stage pipe-leak    1 scripts/test-pipe-leak.sh
  stage tar-safety   1 scripts/test-tar-safety.sh
  stage sdk-trunc    1 scripts/test-sdk-truncation.sh
  stage emu-all      1 emu all
  stage difftest     1 make difftest
  stage unix-accept  1 make unix-accept
  stage benchmark    1 make benchmark-check
  stage netbench     0 make netbench-check
stage mem-budget   0 scripts/mem-budget-gate.sh
stage sort-latency 0 python3 -I -B benchmarks/integ/sort-latency.py build/reports/netbench.json
fi
column -t -s $'\t' "$tsv" >&2
echo "integration gate ($mode): $fails required stage(s) failed" >&2
((fails == 0))
