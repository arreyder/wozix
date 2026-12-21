#!/bin/sh
# host-scripts gate stage (A2-455): fast, MAME-free HOST checks that run in
# both quick and full gate modes. Fails fast on the first failure.
#
# Runs, in order:
#   1. scripts/test-physical-slot-guards.sh .   (needs built *-s2.bin firmware;
#      A2_SERIAL_LOCK isolated to a mktemp path, cleaned up on exit)
#   2. scripts/test-llvm-compiler-stamp.sh      (self-contained, /tmp only)
#   3. python3 -m unittest ... test_check_bench_media.py
#   4. python3 -m unittest ... test_a2pxe*.py
#
# Usage: scripts/test-host-scripts.sh   (run from anywhere; resolves the
# repo root from its own path). Exit 0 iff every suite passes.
set -eu
ulimit -c 0  # RLIMIT_CORE=0 (A2-2222): no core dumps from mandatory gates
# A2-620: the go builds below run in a tree whose parent is an hg store, so
# `go build` finds two VCSs and refuses to stamp without this. The test-m7-*.sh
# scripts export it the same way (A2-599 observation).
export GOFLAGS="${GOFLAGS:--buildvcs=false}"
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)

# A2-640: several suites below build Go tools. The default Go build cache
# lives under $HOME, which is read-only in the lab sandbox, so default it
# (and the module cache) into the ignored build/ tree unless the caller
# already set them (explicit env still wins, as with GOFLAGS elsewhere).
export GOCACHE="${GOCACHE:-$REPO_ROOT/build/gocache}"
export GOPATH="${GOPATH:-$REPO_ROOT/build/gopath}"
export PATH="$REPO_ROOT/tools:/usr/sbin:/sbin:$PATH"
# A2-3084: resolve host tools from this checkout, not a developer path.
if [ -x "$REPO_ROOT/tools/a2emu65" ]; then
    export A2EMU65="${A2EMU65:-$REPO_ROOT/tools/a2emu65}"
fi
if [ -d "$REPO_ROOT/tools/vendor/vrEmu6502/src" ]; then
    export A2_VRCPU="${A2_VRCPU:-$REPO_ROOT/tools/vendor/vrEmu6502/src}"
fi
# Worktrees nested in the hg-managed repos root confuse Go's VCS stamping
# (go build fails with "multiple VCS detected"); the tools built here need
# no stamping, so default it off (explicit GOFLAGS still wins).
export GOFLAGS="${GOFLAGS:--buildvcs=false}"
A2_SERIAL_LOCK=$(mktemp "${TMPDIR:-/tmp}/a2-host-scripts-lock.XXXXXX")
export A2_SERIAL_LOCK
trap 'rm -f "$A2_SERIAL_LOCK"' EXIT INT TERM
cd "$REPO_ROOT"

# A2-2180: SKIP != PASS audit of the mandatory gates (HOST, 0 boots).
# Fails fast before the heavy suites if any gate can silently pass on SKIP.
python3 -I -B scripts/check-skip-not-pass.py --self-test
python3 -I -B scripts/check-skip-not-pass.py

# A2-459: the guard suite needs all 11 *-s2.bin, but the gate's `stage build`
# runs with the default SSC_SLOT=3. Build the owner-iie firmware here so this
# helper passes on a fresh checkout too (~0.2 s no-op when already built).
echo "== host-scripts: mame-target firmware =="
make MACHINE_PROFILE=mame-target firmware stream-firmware

echo "== host-scripts: slot guards =="
echo "SKIP: scripts/test-physical-slot-guards.sh (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: compiler stamp =="
bash scripts/test-llvm-compiler-stamp.sh
echo "== host-scripts: maux SDK header parity =="
bash scripts/test-maux-sdk-headers.sh
bash scripts/test-maux-slab.sh
bash scripts/test-maux-reentrancy.sh
sh scripts/test-maux-spawn.sh
echo "== host-scripts: maux errno mapping (A2-595) =="
bash scripts/test-maux-osmaperrno.sh
# A2-1930: pwd/grp single-slurp cache, ministdio 255 B stdout buffer, which single stat
bash scripts/test-a21930-sdk-io.sh
echo "== host-scripts: net.c reply offsets for ping/resolve (A2-678) =="
bash "$REPO_ROOT/scripts/test-net-window.sh"
bash scripts/test-maux-net-reply.sh
echo "== host-scripts: jq-lite + bc-lite unit tests (A2-649) =="
# A2-1785: jq.c is raw-I/O now (open/read/write + tinyfmt.h), so the host
# build needs the SDK's quoted-include root; -iquote keeps <unistd.h> the
# host's (the guest build gets the SDK's through -I sdk/maux/include).
gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -DJQ_TEST_MAIN \
    -iquote sdk/maux/include -I apps/maux \
    apps/maux/jq_host_test.c apps/maux/jq.c -o "$REPO_ROOT/build/jq_host_test"
"$REPO_ROOT/build/jq_host_test"
gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -DBC_TEST_MAIN \
    -iquote sdk/maux/include -I apps/maux \
    apps/maux/bc_host_test.c apps/maux/bc.c -o "$REPO_ROOT/build/bc_host_test"
"$REPO_ROOT/build/bc_host_test"
echo "== host-scripts: lsx core: entry cap + uid/gid cache (A2-894) =="
gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
    -I apps/maux apps/maux/lsx_host_test.c -o "$REPO_ROOT/build/lsx_host_test"
"$REPO_ROOT/build/lsx_host_test"
echo "== host-scripts: ls option x operand x TZ matrix, head vs base (A2-2085) =="
python3 "$REPO_ROOT/scripts/test-a22085-ls-matrix.py"
echo "== host-scripts: lsx multi-column differential (A2-1841) =="
python3 -I -B "$REPO_ROOT/scripts/test-a21841-lsx.py"
echo "== host-scripts: cut/paste/vmstat audit (A2-1851) =="
python3 -I -B "$REPO_ROOT/scripts/test-a21851-tools.py"
echo "== host-scripts: rgrep --color contract (A2-1470) =="
python3 "$REPO_ROOT/scripts/test-rgrep-color.py"
echo "== host-scripts: /bin help contract (A2-1546) =="
python3 -I -B "$REPO_ROOT/scripts/check-cli-help.py"
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$REPO_ROOT/apps/maux" \
    "$REPO_ROOT/apps/maux/cli_help_host_test.c" -o "$REPO_ROOT/build/cli_help_host_test"
"$REPO_ROOT/build/cli_help_host_test"
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$REPO_ROOT/apps/maux" \
    "$REPO_ROOT/apps/maux/netstat_core_host_test.c" -o "$REPO_ROOT/build/netstat_core_host_test"
"$REPO_ROOT/build/netstat_core_host_test"
echo "== host-scripts: lsslot core: CRC-16 + switch decode (A2-894) =="
gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
    -I apps/maux apps/maux/lsslot_host_test.c -o "$REPO_ROOT/build/lsslot_host_test"
"$REPO_ROOT/build/lsslot_host_test"
echo "== host-scripts: lsslot output: buffered one write per line (A2-1921) =="
gcc -std=gnu99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -DLSS_HOST -Dmain=lsslot_main \
    -I apps/maux -I sdk/maux/include apps/maux/lsslot_out_host_test.c \
    -o "$REPO_ROOT/build/lsslot_out_host_test"
"$REPO_ROOT/build/lsslot_out_host_test"
echo "== host-scripts: spflash core: a2flash framing + root guard (A2-1296) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 \
    -I apps/maux apps/maux/spflash_host_test.c -o "$REPO_ROOT/build/spflash_host_test"
"$REPO_ROOT/build/spflash_host_test"
echo "== host-scripts: cogsctl core: A2CoGS framing + introspection (A2-1360) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 \
    -I apps/maux apps/maux/cogsctl_host_test.c -o "$REPO_ROOT/build/cogsctl_host_test"
"$REPO_ROOT/build/cogsctl_host_test"
echo "== host-scripts: spflash chunked loopback: python sender <-> C core (A2-1298) =="
python3 "$REPO_ROOT/scripts/test-spflash-loopback.py"
echo "== host-scripts: cogsbench core + peer loopback (A2-1362) =="
python3 -I -B "$REPO_ROOT/scripts/test-cogsbench.py"
echo "== host-scripts: top -c coprocessor panel core + fixture (A2-1469) =="
python3 -I -B "$REPO_ROOT/scripts/test-top-coproc.py"
echo "== host-scripts: spflash default-LTO link guard (A2-1299) =="
# The default LTO link once silently deleted the whole receiver past the
# root guard (stat().st_dev is always 0 for a directory, so detection
# always refused and downstream code was legitimately dead). Build with
# the default flags (NO -fno-lto) and require the chunk symbol and the
# listening string in the linked ELF, so a silent drop fails loudly.
mkdir -p "$REPO_ROOT/build/bin/maux-llvm"
"$REPO_ROOT/sdk/maux/bin/mos-maux-clang" -Os -Wall -Wextra \
    -o "$REPO_ROOT/build/bin/maux-llvm/spflash.bin" "$REPO_ROOT/apps/maux/spflash.c"
LLVM_NM="$REPO_ROOT/toolchains/.install/llvm-mos-repaired/bin/llvm-nm"
"$LLVM_NM" "$REPO_ROOT/build/bin/maux-llvm/spflash.bin.elf" | grep -q 'spflash_data_chunk' || {
    echo "FAIL: spflash_data_chunk missing from default-LTO link" >&2; exit 1; }
grep -aq 'listening udp' "$REPO_ROOT/build/bin/maux-llvm/spflash.bin" || {
    echo "FAIL: receiver main path missing from default-LTO link" >&2; exit 1; }
echo "spflash LTO guard: PASS ($(stat -c %s "$REPO_ROOT/build/bin/maux-llvm/spflash.bin") B)"
echo "== host-scripts: A2PXE network boot loader and a2pxed (A2-935) =="
bash scripts/test-a2pxe.sh
echo "== host-scripts: a2nbd, blocks over the network (A2-938) =="
bash scripts/test-a2nbd.sh
echo "== host-scripts: a2bench, lights-out control (A2-944) =="
bash scripts/test-a2bench.sh
echo "== host-scripts: a2flash, a disk image to the SmartPort card over the network (A2-958) =="
bash scripts/test-a2flash.sh
echo "== host-scripts: a2flash/CoGS/W5500 host regressions (A2-2464) =="
python3 -I -B "$REPO_ROOT/tools/test-a2flash-w5500-regressions.py"
echo "== host-scripts: Native IP-over-Serial cores (A2-661) =="
bash scripts/test-ip-serial-core.sh --stage-only
echo "== host-scripts: IP-over-Serial tools (A2-663) =="
bash scripts/test-ip-serial-tools.sh --stage-only
echo "== host-scripts: shared resolver + route table (A2-1374) =="
bash scripts/test-maux-mount.sh --stage-only
bash scripts/test-maux-resolve-route.sh --stage-only
echo "== host-scripts: PPP core + linkmon (A2-677) =="
bash scripts/test-ppp.sh --stage-only
echo "== host-scripts: TCP core (A2-711) =="
bash scripts/test-tcp-core.sh --stage-only
echo "== host-scripts: libx11-lite remote display (A2-666) =="
bash scripts/test-x11.sh --stage-only
bash scripts/test-a2xterm.sh
bash scripts/test-x11-keyboard-bench.sh
bash scripts/test-x11-drawing-bench.sh
echo "== host-scripts: Fun & Demo tools (A2-670) =="
bash scripts/test-maux-demo.sh --stage-only
bash scripts/test-httpd-24x7.sh
echo "== host-scripts: a2sql host reference (A2-2153) =="
python3 -I -B "$REPO_ROOT/tools/test-a2sql.py"
echo "== host-scripts: a2lisp host reference (A2-2157) =="
python3 -I -B "$REPO_ROOT/tools/test-a2lisp.py"
echo "== host-scripts: a2zm Z-machine v3 host reference (A2-2163) =="
python3 -I -B "$REPO_ROOT/tools/test-a2zm.py"
echo "== host-scripts: Forth/Lisp/Zork CLI error regressions (A2-2486) =="
python3 -I -B "$REPO_ROOT/tools/test-a2forth-lisp-zork-regressions.py"
echo "== host-scripts: a2lsm LSM-tree KV host reference (A2-2177) =="
python3 -I -B "$REPO_ROOT/tools/test-a2lsm.py"
echo "== host-scripts: a2lsm Go differential oracle (A2-2419) =="
go test -count=1 ./internal/a2lsm ./cmd/a2lsm-oracle
echo "== host-scripts: Fun & Demo host edge regressions (A2-2475) =="
python3 -I -B "$REPO_ROOT/tools/test-fun-demo-host-regressions.py"
echo "== host-scripts: Go TNFS/FujiNet protocol/unit tests (A2-2453) =="
go test -count=1 ./internal/tnfs ./internal/fujinet
echo "== host-scripts: a2tail workstation concurrency tail-latency harness (A2-2185) =="
python3 -I -B "$REPO_ROOT/tools/test-a2tail.py"
echo "== host-scripts: a2tail canonical a2-perf-contracts-v1 projection (A2-2203) =="
python3 -I -B "$REPO_ROOT/scripts/test-a2tail-canonical-host.py"
echo "== host-scripts: a2tail-live concurrent workload p50/p95/p99 (A2-2267) =="
echo "SKIP: tools/test-a2tail-live.py (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: a2tail-live mock/schema/bounded-error suite (A2-2314) =="
echo "SKIP: scripts/test-tail-latency.py (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: a2tail-live 1..4-user matrix report + FS bound (A2-2340) =="
echo "SKIP: scripts/test-tail-latency-matrix.py (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: workstation tail-latency profile/raw-sample scoring (A2-2413/A2-2443) =="
echo "SKIP: scripts/test-workstation-tail-latency-host.py (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: workstation tail-latency concurrency regressions (A2-2470) =="
echo "SKIP: scripts/test-workstation-tail-concurrency-host.py (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: wozix Stage-1 SSH bridge (A2-1075) =="
python3 -I -B tests/wozix/ssh-bridge-test.py
echo "== host-scripts: wozix Stage-1 SSH bridge contract (A2-1471) =="
python3 -I -B scripts/test-wozix-ssh-bridge.py
echo "== host-scripts: wozix first-commit audit (A2-1075) =="
echo "SKIP: scripts/check-wozix-release-audit.py (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: 9P2000 host codec + loopback server (A2-2147) =="
python3 -I -B "$REPO_ROOT/tools/test-a2-9p2000.py"
echo "== host-scripts: mbplayd host reference (A2-2160) =="
python3 -I -B "$REPO_ROOT/tools/test-mbplayd.py"
echo "== host-scripts: a2hid CH9329 host reference (A2-2164) =="
python3 -I -B "$REPO_ROOT/tools/test-a2hid.py"
python3 -I -B "$REPO_ROOT/tools/test-a2hid-protocol.py"
python3 -I -B "$REPO_ROOT/tools/test-a2hid-hardening.py"
python3 -I -B "$REPO_ROOT/tools/test-a2hid-regressions.py"
echo "== host-scripts: bench-a SSHv2 Stage-1 gateway wire oracle (A2-2171) =="
python3 -I -B "$REPO_ROOT/tools/test-bench-a-ssh-gateway.py"
echo "== host-scripts: bench-a SSHv2 Stage-1 CLI/auth/PTY regressions (A2-2462) =="
python3 -I -B "$REPO_ROOT/tools/test-bench-a-gateway-regressions.py"
echo "== host-scripts: bench-a SSHv2 Stage-1 hardening regressions (A2-2488) =="
python3 -I -B "$REPO_ROOT/tools/test-bench-a-sshgw-hardening-regressions.py"
echo "== host-scripts: a2hdk device register schema host reference (A2-2173) =="
python3 -I -B "$REPO_ROOT/tools/test-a2hdk.py"
echo "== host-scripts: a2hdk conformance-case runner (A2-2421/A2-2477) =="
python3 -I -B "$REPO_ROOT/tools/test-a2hdk-runner.py"
echo "== host-scripts: Minix userland pack (A2-697) =="
bash scripts/test-maux-minix-userland.sh --stage-only
echo "== host-scripts: Unix QoL pack (A2-1070) =="
bash scripts/test-unix-qol.sh
echo "== host-scripts: text/archive tools (A2-1080) =="
bash scripts/test-tar-equivalence.sh
echo "== host-scripts: nfscp NFSv2 client (A2-1156) =="
python3 -I -B scripts/test-nfscp.py
echo "== host-scripts: a2trace symbol binding (A2-1068) =="
python3 -I -B scripts/test_a2trace_sym.py
echo "== host-scripts: remote static-repo pkg (A2-1076) =="
bash scripts/test-pkg-remote.sh
echo "== host-scripts: crtblank core: CLI, bounds, sequences (A2-1468) =="
gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -I apps/maux \
    apps/maux/crtblank_host_test.c -o "$REPO_ROOT/build/crtblank_host_test"
"$REPO_ROOT/build/crtblank_host_test"
echo "== host-scripts: crtblank modifier wake in a2emu65 (A2-2010) =="
python3 scripts/check-crtblank-modemu.py
echo "== host-scripts: crtidle core: config, console gate, deadline (A2-1494) =="
gcc -std=c99 -Wall -Wextra -Werror -I apps/maux \
    apps/maux/crtidle_host_test.c -o "$REPO_ROOT/build/crtidle_host_test"
"$REPO_ROOT/build/crtidle_host_test"
echo "== host-scripts: /bin/time core + WOZIX_NO_OFFLOAD switch (A2-1645) =="
bash "$REPO_ROOT/scripts/test-time.sh"
echo "== host-scripts: /bin/wpupred core + portable WPU client (A2-1670) =="
bash "$REPO_ROOT/scripts/test-wpupred.sh"
echo "== host-scripts: masked service-chain predictor + A2-1631 replay (A2-1828) =="
python3 -I -B "$REPO_ROOT/scripts/test-wpu-predictor-masked-replay.py"
echo "== host-scripts: C99 fixed-memory predictor differential (A2-1869) =="
python3 -I -B "$REPO_ROOT/scripts/test-a21869-parity.py"
echo "== host-scripts: TUI dirty-row cache (A2-1082) =="
gcc -O1 -fsanitize=address,undefined -I apps/maux -o build/tui-diff-host-test apps/maux/tui_diff_host_test.c
build/tui-diff-host-test
echo "== host-scripts: 24/7 daemons (A2-1083) =="
bash scripts/test-maux-inetd.sh --stage-only
echo "== host-scripts: inetd telnet bridge simulation (A2-1293) =="
bash scripts/test-maux-inetd-bridge-host.sh
echo "== host-scripts: PTY clients relay + allocation (A2-1383) =="
bash scripts/test-pty-clients-host.sh
echo "== host-scripts: SYS_KSTAT op 2 batched scan (A2-1103) =="
bash scripts/test-kstat-batch.sh
echo "== host-scripts: service-manager runlevels (P5.1, A2-1105) =="
bash scripts/test-maux-service.sh --stage-only
echo "== host-scripts: dirty-mount fsck hook (P6.8, A2-1211) =="
python3 -I -B scripts/test-dirty-mount-fsck.py
echo "== host-scripts: NUC-CI failure watcher + ci pipeline (A2-1111) =="
echo "SKIP: scripts/test_ci_failure_watcher.py (excluded from public repo: private lab infrastructure)"
echo "SKIP: scripts/test_woodpecker_pipeline.py (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: bench-media suites =="
python3 -I -B scripts/test_check_bench_media.py
echo "== host-scripts: a2pxe suites =="
python3 -W error -B -m unittest discover -s scripts -p 'test_a2pxe*.py'
echo "== host-scripts: emu-run /work guard =="
sh scripts/test-emu-run-guard.sh
echo "== host-scripts: kernel budget =="
python3 -W error -B -m unittest discover -s scripts -p 'test_check_kernel_budget.py'
echo "== host-scripts: spmask (A2-817) =="
python3 -I -B scripts/check-spmask.py
echo "== host-scripts: vfs trampolines + df routing (A2-843) =="
python3 -I -B scripts/check-vfs-tramp.py
python3 -I -B scripts/check-df-vfs.py
python3 -I -B scripts/check-vr-mnt.py
echo "== host-scripts: a2boot Direct Minix Boot (A2-878) =="
bash scripts/test-dos33cp.sh
bash scripts/test-prodoscp.sh
bash scripts/test-fatcp.sh
bash scripts/test-a2boot.sh

# A2-932: a2boot's Disk II floppy bootstrap and its GCR 6-and-2 decoder
echo "== a2boot Disk II floppy =="
bash scripts/test-a2boot-floppy.sh
echo "== host-scripts: ProDOS-free maux kernel (A2-879) =="
python3 -W error -B -m unittest discover -s scripts -p 'test_check_lc_map.py'
bash scripts/test-direct-minix.sh
echo "== host-scripts: .noinit dirty-memory + recycled-bank/isolation contracts (A2-2120/A2-2202) =="
bash scripts/test-noinit-dirty-mem.sh
echo "== host-scripts: SCH_WAKE1 bitmap real-binary gate (A2-1181) =="
python3 -I -B scripts/test-wakeup-bitmap.py
echo "== host-scripts: PRC_WAIT_CORE child-count gate (A2-1184) =="
python3 -I -B scripts/test-waitcore-childcount.py
echo "== host-scripts: per-pid FD bitmap gate (A2-1198) =="
python3 -I -B scripts/test-fd-bitmap.py
echo "== host-scripts: direct kernel static dead-code audit (A2-1154) =="
python3 -I -B scripts/check-dead-code.py --self-test
python3 -I -B scripts/check-dead-code.py
# A2-1601: poll-narrowing + feature-macro include-order guards (self-test + live)
python3 -I -B scripts/check-65c02-code.py --self-test --source-scan
echo "== host-scripts: RC1 doc-drift lint (A2-1170) =="
python3 -I -B scripts/check-rc1-doc-drift.py --self-test
python3 -I -B scripts/check-rc1-doc-drift.py
echo "== host-scripts: os-dogfood F1/F2/F9/F10 self-tests (A2-1945/A2-1959, 0 boots) =="
python3 -I -B scripts/os-dogfood-score.py --self-test
python3 -I -B scripts/os-dogfood-score.py --check-contracts --require-fresh-baselines
bash scripts/test-os-dogfood.sh --self-test
python3 -I -B scripts/check-a21944-slurp-heap.py
echo "== host-scripts: timeout nap poll-count regression (A2-1951, a2emu65) =="
python3 -I -B scripts/check-a21951-timeout-poll.py --self-test
python3 -I -B scripts/check-a21951-timeout-poll.py
# A2-2180: SKIP != PASS -- the memory-attribution check is required once
# the upstream release fixture exists (trunk/integration build it first);
# its absence is a failure, not a silent omission. A2_ALLOW_SKIP=1 only
# for local diagnostic runs.
if [ -f third_party/src/maux-patched/build/play.po ]; then
    echo "== host-scripts: direct memory attribution =="
    python3 -I -B scripts/report-memory-attribution.py --kernel-only
else
    echo "SKIP: direct memory attribution (no third_party/src/maux-patched/build/play.po)" >&2
    if [ "${A2_ALLOW_SKIP:-0}" != "1" ]; then
        echo "SKIP != PASS: required check skipped; set A2_ALLOW_SKIP=1 only for local diagnostics" >&2
        exit 1
    fi
fi
echo "== host-scripts: ProDOS-free workstation card (A2-882) =="
# A2-3084: independent card stages run in parallel workdirs (A2_WS_JOBS,
# default 4); the runner builds the image and harness once up front.
bash scripts/test-direct-workstation.sh --parallel "${A2_WS_JOBS:-4}"
echo "== host-scripts: msh TAB and size (A2-882) =="
bash scripts/test-msh.sh
echo "== host-scripts: msh scripting matrix (A2-1000) =="
python3 -I -B scripts/test-msh-scripts.py
echo "== host-scripts: msh child fdaction list (A2-1160) =="
bash scripts/test-msh-redir-host.sh
echo "== host-scripts: console UX write counts: msh edits (A2-1921) =="
python3 -I -B scripts/test-a21921-console-ux.py
echo "== host-scripts: msh long-line boundary sweep: N=126..254 (A2-1927) =="
python3 -I -B scripts/test-a21927-longline.py
echo "== host-scripts: msh find_cmd bounds (A2-1938) =="
python3 -I -B scripts/test-a21938-findcmd.py
echo "== host-scripts: ed line editor (A2-1000) =="
bash scripts/test-ed.sh
echo "== host-scripts: flat /tmp tmpfs mkdir contract (A2-1251) =="
bash scripts/test-tmpfs-flat.sh
echo "== host-scripts: Mockingboard boot chime (A2-1074) =="
python3 -I -B scripts/test-boot-chime.py
echo "== host-scripts: ZP allocation advisor (A2-1007) =="
python3 -B scripts/test_a2zp_advisor.py
echo "== host-scripts: wozix-sysupdate signed A/B OTA (A2-2039) =="
bash scripts/test-wozix-sysupdate.sh
echo "== host-scripts: wozix-sysupdate unit tests (A2-2071) =="
bash scripts/test-wozix-sysupdate-unit.sh
echo "== host-scripts: wozix A/B OTA guest design FSM + vectors (A2-2192) =="
python3 -I -B "$REPO_ROOT/tools/test-wozix-ota.py"
echo "== host-scripts: classic //e tools (A2-876) =="
sh scripts/test-classic-tools.sh
echo "== host-scripts: test-*.sh HOST-safe guard (A2-1409) =="
python3 -I -B scripts/check-test-scripts-host-safe.py
echo "== host-scripts: lab hygiene (A2-875) =="
sh scripts/test-lab-hygiene.sh
echo "== host-scripts: cutover scratch verify (A2-872) =="
python3 -I -B scripts/check-cseg-verify.py
echo "== host-scripts: M7 Phase 5 script/checker contract (A2-845) =="
python3 -B scripts/test_m7_phase5_contract.py
python3 -B scripts/test_check_m7_phase5_run.py
echo "== host-scripts: wozix-update signed manifest tool (A2-2021) =="
bash scripts/test-wozix-update.sh
echo "== host-scripts: wozix-update signed manifest unit tests (A2-2241) =="
python3 -I -B "$REPO_ROOT/tools/test-wozix-update.py"
echo "== host-scripts: wozix-ota-bridge manifest/1 -> A/B slot (A2-2212) =="
python3 -I -B "$REPO_ROOT/tools/test-wozix-ota-bridge.py"
echo "== host-scripts: generic signed A/B OTA host manifest (A2-2372) =="
python3 -I -B "$REPO_ROOT/tools/test-a2ota.py"
echo "== host-scripts: command option matrix (A2-2092/A2-2407) =="
python3 -I -B scripts/test-command-option-matrix-host.py
echo "== host-scripts: shipped 65C02 basename/dirname/touch/ln sim suite (A2-3003) =="
python3 -I -B scripts/test-a3003-cmd-sim.py
echo "== host-scripts: command option differential specs (A2-2315/A2-2407) =="
python3 -I -B scripts/test-cmd-options-diff-host.py
echo "== host-scripts: shipped 65C02 chmod/chown/ln/touch command options (A2-3058) =="
python3 -I -B scripts/test-a3058-cmd-sim.py
echo "== host-scripts: minimal strict TNFS host reference (A2-2170) =="
python3 -I -B "$REPO_ROOT/tools/test-a2_tnfs.py"
echo "== host-scripts: TNFS 1.3 UDP oracle + vectors (A2-2186) =="
python3 -I -B "$REPO_ROOT/tools/test-a2_tnfs_oracle.py"
echo "== host-scripts: FujiNet tnfsd host client + local tnfsd interop (A2-2210) =="
python3 -I -B "$REPO_ROOT/tools/test-a2_tnfs_client.py"
echo "== host-scripts: bounded TNFS protocol operations + LSEEK (A2-2334) =="
python3 -I -B "$REPO_ROOT/tools/test-tnfs-protocol-ops.py"
echo "== host-scripts: minimal strict 9P2000 host reference (A2-2166) =="
python3 -I -B "$REPO_ROOT/tools/test-a2_9p.py"
echo "== host-scripts: perf ratchet contracts + SKIP != PASS (A2-2179) =="
python3 -I -B "$REPO_ROOT/scripts/test-perf-ratchet-host.py"
echo "== host-scripts: perf ratchet audit + auto ceiling ratchet (A2-2195) =="
python3 -I -B "$REPO_ROOT/scripts/test-perf-ratchet-auto-host.py"
echo "== host-scripts: wraptime benchmark integrity + explicit ratchet (A2-2976) =="
python3 -I -B "$REPO_ROOT/scripts/test-wraptime-benchmark-host.py"
echo "== host-scripts: ci CI parity gate (A2-3194) =="
echo "SKIP: scripts/ci-parity-check.sh (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: shipped basename/dirname/pwd/id command contracts (A2-3061) =="
python3 -I -B scripts/test-a3061-cmd-sim.py
echo "== host-scripts: shipped 65C02 comm/join/expand/tr sim suite (A2-3095) =="
# Real /bin/{comm,join,expand,tr} binaries from the workstation card under
# the deterministic vrEmu6502 $FF00 shim; cardless checkouts run the tracked
# structural/wiring stage and report that the binary stage needs the card.
python3 -I -B "$REPO_ROOT/scripts/test-a2-3095-cmd-sim.py"
echo "host-scripts: ALL PASS"
