#!/usr/bin/env bash
# host-scripts gate stage (A2-455): fast, MAME-free HOST checks that run in
# both quick and full gate modes.
#
# A2-3167: the independent suites run in a bounded job pool (`-P [N]`,
# default A2_MAKE_JOBS or nproc-4 clamped to 1..12).  Suites that share
# build artifacts are ordered together in one lane so parallel runs never
# race each other; the pool fails the gate if any job fails.
#
# Usage: scripts/test-host-scripts.sh [-P [N]] [--keep-going]
#   (run from anywhere; resolves the repo root from its own path).
# Exit 0 iff every suite passes. --keep-going launches all jobs after a
# failure (default: stop launching, drain running jobs).
set -euo pipefail
ulimit -c 0  # RLIMIT_CORE=0 (A2-2222): no core dumps from mandatory gates
# A2-620: the go builds below run in a tree whose parent is an hg store, so
# `go build` finds two VCSs and refuses to stamp without this. The test-m7-*.sh
# scripts export it the same way (A2-599 observation).
export GOFLAGS="${GOFLAGS:--buildvcs=false}"
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
export REPO_ROOT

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
export PYTHONDONTWRITEBYTECODE=1
# Worktrees nested in the hg-managed repos root confuse Go's VCS stamping
# (go build fails with "multiple VCS detected"); the tools built here need
# no stamping, so default it off (explicit GOFLAGS still wins).
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

# A2-3167: -P job pool width.  A2_MAKE_JOBS wins; otherwise nproc-4,
# clamped to 1..12 (matching scripts/lib/stage-preflight.sh stage_jobs).
default_pool() {
    if [ -n "${A2_MAKE_JOBS:-}" ]; then
        printf '%s\n' "$A2_MAKE_JOBS"
        return
    fi
    local n j
    n=$(nproc 2>/dev/null || echo 1)
    j=$((n - 4))
    [ "$j" -ge 1 ] || j=1
    [ "$j" -le 12 ] || j=12
    printf '%s\n' "$j"
}
POOL=$(default_pool)
ONLY_JOBS=""
NO_FIRMWARE_PREAMBLE=0
# A2-3758: --keep-going (or A2_HOST_SCRIPTS_KEEP_GOING=1) launches every job
# even after a failure, so one red suite does not hide the rest (workers
# previously re-ran the gate once per failure: A2-3692/A2-3695/A2-3738).
# Default preserves the historical stop-launching behavior; the gate still
# exits nonzero if any job (or the fail-fast preamble) fails.
KEEP_GOING="${A2_HOST_SCRIPTS_KEEP_GOING:-0}"
while [ $# -gt 0 ]; do
    case "$1" in
        -P)
            if [ $# -ge 2 ] && [[ $2 =~ ^[0-9]+$ ]]; then
                POOL=$2
                shift
            else
                POOL=$(default_pool)
            fi
            ;;
        -P[0-9]*) POOL=${1#-P} ;;
        --only-jobs)
            if [ $# -lt 2 ] || [ -z "$2" ]; then
                echo "test-host-scripts: --only-jobs requires a comma-separated job list" >&2
                exit 2
            fi
            ONLY_JOBS=$2
            shift
            ;;
        --no-firmware-preamble)
            NO_FIRMWARE_PREAMBLE=1
            ;;
        --keep-going)
            KEEP_GOING=1
            ;;
        -h|--help)
            echo "usage: $0 [-P [N]] [--only-jobs job1,job2,...] [--no-firmware-preamble] [--keep-going]" >&2
            exit 0
            ;;
        *)
            echo "test-host-scripts: unknown argument '$1'" >&2
            echo "usage: $0 [-P [N]] [--only-jobs job1,job2,...] [--no-firmware-preamble] [--keep-going]" >&2
            exit 2
            ;;
    esac
    shift
done
case "$POOL" in
    ''|*[!0-9]*|0)
        echo "test-host-scripts: -P must be a positive integer (got '$POOL')" >&2
        exit 2
        ;;
esac
case "$KEEP_GOING" in
    0|1) ;;
    *)
        echo "test-host-scripts: A2_HOST_SCRIPTS_KEEP_GOING must be 0 or 1 (got '$KEEP_GOING')" >&2
        exit 2
        ;;
esac
if [ "$KEEP_GOING" -eq 1 ]; then
    export A2_FAIL_FAST=0
fi

A2_SERIAL_LOCK=$(mktemp "${TMPDIR:-/tmp}/a2-host-scripts-lock.XXXXXX")
export A2_SERIAL_LOCK
POOL_DIR="$REPO_ROOT/build/host-scripts-pool.$$"
mkdir -p "$POOL_DIR"
declare -A PID_TO_NAME=()
declare -A JOB_START=()
cleanup() {
    local pid group
    local -a groups=()
    if (( ${#PID_TO_NAME[@]} > 0 )); then
        # timeout(1) and some test tools start their own process groups.
        # Snapshot all groups descended from our tracked job groups before
        # sending TERM, while their parent links still identify ownership.
        mapfile -t groups < <(
            ps -eo pid=,ppid=,pgid= | awk -v roots="${!PID_TO_NAME[*]}" '
                BEGIN { n=split(roots, ids, " "); for (i=1;i<=n;i++) owned[ids[i]]=1 }
                { parent[$1]=$2; grp[$1]=$3 }
                END {
                    do {
                        changed=0
                        for (p in parent)
                            if (!owned[p] && (owned[parent[p]] || owned[grp[p]])) {
                                owned[p]=1; changed=1
                            }
                    } while (changed)
                    for (p in owned) if (owned[p] && grp[p] && !seen[grp[p]]++) print grp[p]
                }'
        )
        for group in "${groups[@]}"; do
            kill -TERM -- "-$group" 2>/dev/null || true
        done
        sleep 0.5
        for group in "${groups[@]}"; do
            kill -KILL -- "-$group" 2>/dev/null || true
        done
        for pid in "${!PID_TO_NAME[@]}"; do
            wait "$pid" 2>/dev/null || true
        done
    fi
    rm -rf "$POOL_DIR"
    rm -f "$A2_SERIAL_LOCK"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
cd "$REPO_ROOT"

# A2-2180: SKIP != PASS audit of the mandatory gates (HOST, 0 boots).
# Fails fast before the heavy suites if any gate can silently pass on SKIP.
python3 -I -B scripts/check-skip-not-pass.py --self-test
python3 -I -B scripts/check-skip-not-pass.py

# CI-03: validate --no-firmware-preamble with an explicit allowlist.
# Only jobs proven not to need firmware/slot/spflash may skip the preamble;
# any new or firmware/card-dependent job fails closed and requires it.
PREAMBLE_SKIPPABLE_JOBS=" job_jq_bc job_lsx job_help job_lsslot job_host_refs job_tail job_wozix_ssh job_9p_hid job_a2sshgw job_public_host_tests job_hdk job_misc_emulation job_tnfs job_perf_ratchet "
if [ "$NO_FIRMWARE_PREAMBLE" -eq 1 ]; then
    if [ -z "$ONLY_JOBS" ]; then
        echo "test-host-scripts: --no-firmware-preamble requires --only-jobs" >&2
        exit 2
    fi
    IFS=',' read -r -a _chk_jobs <<< "$ONLY_JOBS"
    for _cj in "${_chk_jobs[@]}"; do
        [ -n "$_cj" ] || continue
        case "$PREAMBLE_SKIPPABLE_JOBS" in
            *" $_cj "*) ;;
            *)
                echo "test-host-scripts: --no-firmware-preamble refused for job '$_cj' (not in preamble-skippable allowlist)" >&2
                exit 2
                ;;
        esac
    done
fi

# A2-1299: spflash default-LTO link guard writes the shared spflash.bin, so
# run it before the pool starts (after --only-jobs validation).
run_firmware_preamble() {
echo "== host-scripts: mame-target firmware =="
make MACHINE_PROFILE=mame-target firmware stream-firmware

echo "== host-scripts: slot guards =="
echo "SKIP: scripts/test-physical-slot-guards.sh (excluded from public repo: private lab infrastructure)"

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
}

# --- serialized artifact writers -------------------------------------------
# Jobs that run in the real checkout serialize make/go on shared build/
# outputs.  Jobs inside a shadow view have private build outputs and run
# make concurrently.  go -o writes into the shared build tree are published
# atomically under a lock; other go invocations (tests, private -o) run
# freely.
if command -v make >/dev/null 2>&1; then
    REAL_MAKE=$(command -v make)
    mkdir -p "$POOL_DIR/bin"
    cat >"$POOL_DIR/bin/make" <<EOF
#!/usr/bin/env bash
set -euo pipefail
case "\$PWD" in
    "$POOL_DIR"/roots/*) exec "$REAL_MAKE" "\$@" ;;
esac
exec 8>"$POOL_DIR/make.lock"
flock 8
exec "$REAL_MAKE" "\$@"
EOF
    chmod +x "$POOL_DIR/bin/make"
fi
if command -v go >/dev/null 2>&1; then
    REAL_GO=$(command -v go)
    mkdir -p "$POOL_DIR/bin"
    cat >"$POOL_DIR/bin/go" <<EOF
#!/usr/bin/env bash
set -euo pipefail
args=()
out=""
prev=""
for arg in "\$@"; do
    if [ "\$prev" = "-o" ]; then
        out=\$arg
    else
        args+=("\$arg")
    fi
    prev=\$arg
done
if [ -z "\$out" ] || [ "\$out" = /dev/null ]; then
    exec "$REAL_GO" "\$@"
fi
out_dir=\$(dirname "\$out")
out_dir_abs=\$(cd "\$out_dir" 2>/dev/null && pwd -P) || out_dir_abs=\$(realpath -m "\$out_dir")
out_abs="\$out_dir_abs/\$(basename "\$out")"
case "\$out_abs" in
    "$POOL_DIR"/*) exec "$REAL_GO" "\$@" ;;
    "$REPO_ROOT"/build/*) ;;
    *) exec "$REAL_GO" "\$@" ;;
esac
exec 8>"$POOL_DIR/go.lock"
flock 8
tmp="\${out}.host-scripts-tmp.\$\$"
real_args=()
prev=""
for arg in "\$@"; do
    if [ "\$prev" = "-o" ]; then
        real_args+=("\$tmp")
    else
        real_args+=("\$arg")
    fi
    prev=\$arg
done
trap 'rm -f "\$tmp"' EXIT
"$REAL_GO" "\${real_args[@]}"
mv -f "\$tmp" "\$out"
trap - EXIT
EOF
    chmod +x "$POOL_DIR/bin/go"
fi
export PATH="$POOL_DIR/bin:$PATH"

# A2-3167: isolated symlink/hardlink view of the checkout for suites that
# rebuild shared `build/` outputs (a2pxe/a2boot family, direct kernel and
# workstation card).  The view has the same layout, but its own build/ with
# the named entries private, so those suites can run concurrently without
# racing each other's binaries/disks.  scripts/ and tools/ are hardlinked
# copies (cheap, same filesystem) so Python ROOT = Path(__file__).parent.parent
# resolves inside the view.
make_shadow_root() {
    local name=$1; shift
    local dest="$POOL_DIR/roots/$name"
    rm -rf "$dest"
    mkdir -p "$dest/build"
    local entry base ex priv
    for entry in "$REPO_ROOT"/* "$REPO_ROOT"/.[!.]*; do
        [ -e "$entry" ] || [ -L "$entry" ] || continue
        base=${entry##*/}
        case "$base" in
            build|.tmp|.gocache) continue ;;
            scripts|tools)
                cp -al "$entry" "$dest/$base" 2>/dev/null || {
                    rm -rf "$dest/$base"
                    cp -a "$entry" "$dest/$base"
                }
                ;;
            .git)
                if [ -f "$entry" ]; then
                    cp -a "$entry" "$dest/$base"
                else
                    ln -s "$entry" "$dest/$base"
                fi
                ;;
            *) ln -s "$entry" "$dest/$base" ;;
        esac
    done
    for entry in "$REPO_ROOT/build"/* "$REPO_ROOT/build"/.[!.]*; do
        [ -e "$entry" ] || [ -L "$entry" ] || continue
        base=${entry##*/}
        case "$base" in host-scripts-pool.*) continue ;; esac
        priv=0
        for ex in "$@"; do
            [ "$base" = "$ex" ] && priv=1 && break
        done
        (( priv == 0 )) || continue
        if [ "$base" = ".llvm-mos-compiler.stamp" ]; then
            cp -a "$entry" "$dest/build/$base"
        else
            ln -s "$entry" "$dest/build/$base"
        fi
    done
    for ex in "$@"; do
        mkdir -p "$dest/build/$ex"
    done
    mkdir -p "$dest/build/tmp" "$dest/build/reports"
    printf '%s\n' "$dest"
}

# --- job bodies ------------------------------------------------------------
job_compiler_stamp() {
    echo "== host-scripts: compiler stamp =="
    bash scripts/test-llvm-compiler-stamp.sh
}

job_maux_sdk() {
    echo "== host-scripts: maux SDK header parity =="
    bash scripts/test-maux-sdk-headers.sh
    bash scripts/test-maux-slab.sh
    bash scripts/test-maux-reentrancy.sh
    sh scripts/test-maux-spawn.sh
    echo "== host-scripts: maux errno mapping (A2-595) =="
    bash scripts/test-maux-osmaperrno.sh
    # A2-1930: pwd/grp single-slurp cache, ministdio 255 B stdout buffer, which single stat
    bash scripts/test-a21930-sdk-io.sh
}

job_net() {
    echo "== host-scripts: net.c reply offsets for ping/resolve (A2-678) =="
    bash "$REPO_ROOT/scripts/test-net-window.sh"
    bash scripts/test-maux-net-reply.sh
}

job_jq_bc() {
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
}

job_lsx() {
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
}

job_help() {
    echo "== host-scripts: /bin help contract (A2-1546) =="
    python3 -I -B "$REPO_ROOT/scripts/check-cli-help.py"
    gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$REPO_ROOT/apps/maux" \
        "$REPO_ROOT/apps/maux/cli_help_host_test.c" -o "$REPO_ROOT/build/cli_help_host_test"
    "$REPO_ROOT/build/cli_help_host_test"
    gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$REPO_ROOT/apps/maux" \
        "$REPO_ROOT/apps/maux/netstat_core_host_test.c" -o "$REPO_ROOT/build/netstat_core_host_test"
    "$REPO_ROOT/build/netstat_core_host_test"
}

job_lsslot() {
    echo "== host-scripts: lsslot core: CRC-16 + switch decode (A2-894) =="
    gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
        -I apps/maux -I sdk/maux/include -I firmware/wpu-rp2350 \
        -I firmware/wpu-rp2350/include \
        apps/maux/lsslot_host_test.c -o "$REPO_ROOT/build/lsslot_host_test"
    "$REPO_ROOT/build/lsslot_host_test"
    echo "== host-scripts: lsslot output: buffered one write per line (A2-1921) =="
    gcc -std=gnu99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -DLSS_HOST -Dmain=lsslot_main \
        -I apps/maux -I sdk/maux/include apps/maux/lsslot_out_host_test.c \
        -o "$REPO_ROOT/build/lsslot_out_host_test"
    "$REPO_ROOT/build/lsslot_out_host_test"
}

job_spflash_cogs() {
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
}

# A2-3167: each a2pxe/a2boot family suite runs in its own shadow view so
# their shared build/a2pxe, build/a2boot and build/disks/a2pxe.po outputs
# never race.  Every check is preserved verbatim.
job_a2pxe() {
    local root
    root=$(make_shadow_root a2pxe a2pxe a2boot disks a2pxe-test)
    cd "$root"
    echo "== host-scripts: A2PXE network boot loader and a2pxed (A2-935) =="
    bash scripts/test-a2pxe.sh
}

job_a2nbd() {
    local root
    root=$(make_shadow_root a2nbd a2pxe a2boot disks a2nbd-test)
    cd "$root"
    echo "== host-scripts: a2nbd, blocks over the network (A2-938) =="
    bash scripts/test-a2nbd.sh
}

job_a2bench() {
    local root
    root=$(make_shadow_root a2bench a2pxe a2boot disks a2bench-test)
    cd "$root"
    echo "== host-scripts: a2bench, lights-out control (A2-944) =="
    bash scripts/test-a2bench.sh
}

job_a2flash() {
    local root
    root=$(make_shadow_root a2flash a2pxe a2boot a2flash disks a2flash-test)
    cd "$root"
    echo "== host-scripts: a2flash, a disk image to the SmartPort card over the network (A2-958) =="
    bash scripts/test-a2flash.sh
    echo "== host-scripts: a2flash/CoGS/W5500 host regressions (A2-2464) =="
    python3 -I -B "$REPO_ROOT/tools/test-a2flash-w5500-regressions.py"
}

job_a2boot() {
    local root
    root=$(make_shadow_root a2boot a2pxe a2boot a2boot-floppy disks a2boot-test a2boot-floppy-test)
    cd "$root"
    echo "== host-scripts: a2boot Direct Minix Boot (A2-878) =="
    bash scripts/test-a2boot.sh
    # A2-932: a2boot's Disk II floppy bootstrap and its GCR 6-and-2 decoder
    echo "== a2boot Disk II floppy =="
    bash scripts/test-a2boot-floppy.sh
}

job_dos33() {
    echo "== host-scripts: disk tool hosts (dos33cp/prodoscp/fatcp) =="
    bash scripts/test-dos33cp.sh
    bash scripts/test-prodoscp.sh
    bash scripts/test-fatcp.sh
}

job_ip_serial() {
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
}

job_x11_demo() {
    echo "== host-scripts: libx11-lite remote display (A2-666) =="
    bash scripts/test-x11.sh --stage-only
    bash scripts/test-a2xterm.sh
    bash scripts/test-x11-keyboard-bench.sh
    bash scripts/test-x11-drawing-bench.sh
    echo "== host-scripts: Fun & Demo tools (A2-670) =="
    bash scripts/test-maux-demo.sh --stage-only
    bash scripts/test-httpd-24x7.sh
}

job_host_refs() {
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
}

job_tail() {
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
}

job_wozix_ssh() {
    echo "== host-scripts: wozix Stage-1 SSH bridge (A2-1075) =="
    python3 -I -B tests/wozix/ssh-bridge-test.py
    echo "== host-scripts: wozix Stage-1 SSH bridge contract (A2-1471) =="
    python3 -I -B scripts/test-wozix-ssh-bridge.py
    echo "== host-scripts: wozix first-commit audit (A2-1075) =="
    echo "SKIP: scripts/check-wozix-release-audit.py (excluded from public repo: private lab infrastructure)"
}

job_9p_hid() {
    echo "== host-scripts: 9P2000 host codec + loopback server (A2-2147) =="
    python3 -I -B "$REPO_ROOT/tools/test-a2-9p2000.py"
    echo "== host-scripts: mbplayd host reference (A2-2160) =="
    python3 -I -B "$REPO_ROOT/tools/test-mbplayd.py"
    echo "== host-scripts: a2hid CH9329 host reference (A2-2164) =="
    python3 -I -B "$REPO_ROOT/tools/test-a2hid.py"
    python3 -I -B "$REPO_ROOT/tools/test-a2hid-protocol.py"
    python3 -I -B "$REPO_ROOT/tools/test-a2hid-hardening.py"
    python3 -I -B "$REPO_ROOT/tools/test-a2hid-regressions.py"
}

job_a2sshgw() {
    echo "== host-scripts: a2sshgw SSH gateway host suite (A2-2034) =="
    bash scripts/test-a2sshgw.sh
    echo "== host-scripts: a2sshgw bind-validation/injection hardening regressions (A2-2488) =="
    python3 -I -B "$REPO_ROOT/tools/test-a2sshgw-hardening.py"
    echo "SKIP: private SSHv2 gateway oracle script (excluded from public repo: private lab infrastructure)"
    echo "SKIP: private SSHv2 gateway CLI/auth/PTY regression script (excluded from public repo: private lab infrastructure)"
}

job_hdk() {
    echo "== host-scripts: a2hdk device register schema host reference (A2-2173) =="
    python3 -I -B "$REPO_ROOT/tools/test-a2hdk.py"
    echo "== host-scripts: a2hdk conformance-case runner (A2-2421/A2-2477) =="
    python3 -I -B "$REPO_ROOT/tools/test-a2hdk-runner.py"
}

job_minix_userland() {
    echo "== host-scripts: Minix userland pack (A2-697) =="
    bash scripts/test-maux-minix-userland.sh --stage-only
}

job_qol() {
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
}

job_misc_emulation() {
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
    # A2-3529: the inetd/service --stage-only steps copy a staged
    # maux-unix.po; the pr-qualify host-fast path runs this job with
    # no card build (trunk-ci --full builds it first), so gate the
    # two staging steps on the same disk lookup the scripts use and
    # defer them to --full when absent. Host-only sub-checks inside
    # those scripts (telnetd IAC, netgw race) are covered by the
    # bridge/pty host suites below in that mode.
    local have_unix_card=0
    if [[ -n "${MAUX_UNIX_DISK:-}" && -f "$MAUX_UNIX_DISK" ]] \
        || [[ -f "$REPO_ROOT/build/disks/maux-unix.po" ]] \
        || [[ -f "$(dirname "$REPO_ROOT")/wozix/build/disks/maux-unix.po" ]]; then
        have_unix_card=1
    fi
    echo "== host-scripts: 24/7 daemons (A2-1083) =="
    if [[ $have_unix_card -eq 1 ]]; then
        bash scripts/test-maux-inetd.sh --stage-only
    else
        bash scripts/test-maux-inetd.sh --host-only
        echo "host-scripts: inetd staging deferred to --full (no maux-unix.po in this checkout)"
    fi
    echo "== host-scripts: inetd telnet bridge simulation (A2-1293) =="
    bash scripts/test-maux-inetd-bridge-host.sh
    echo "== host-scripts: PTY clients relay + allocation (A2-1383) =="
    bash scripts/test-pty-clients-host.sh
    echo "== host-scripts: SYS_KSTAT op 2 batched scan (A2-1103) =="
    bash scripts/test-kstat-batch.sh
    echo "== host-scripts: service-manager runlevels (P5.1, A2-1105) =="
    if [[ $have_unix_card -eq 1 ]]; then
        bash scripts/test-maux-service.sh --stage-only
    else
        echo "host-scripts: service staging deferred to --full (no maux-unix.po in this checkout)"
    fi
}

# A2-3167: direct-minix/static checks, .noinit and the workstation card each
# get their own shadow view so they run concurrently without racing
# build/direct and build/disks.
job_direct_minix() {
    local root
    root=$(make_shadow_root direct_minix direct direct-test disks)
    cd "$root"
    echo "== host-scripts: ProDOS-free maux kernel (A2-879) =="
    python3 -W error -B -m unittest discover -s scripts -p 'test_check_lc_map.py'
    bash scripts/test-direct-minix.sh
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
}

job_noinit() {
    local root
    root=$(make_shadow_root noinit direct direct-test workstation workstation-test disks)
    cd "$root"
    echo "== host-scripts: .noinit dirty-memory + recycled-bank/isolation contracts (A2-2120/A2-2202) =="
    bash scripts/test-noinit-dirty-mem.sh
}

job_workstation() {
    local root
    root=$(make_shadow_root workstation direct direct-test workstation workstation-test disks)
    cd "$root"
    echo "== host-scripts: ProDOS-free workstation card (A2-882) =="
    # A2-3084: independent card stages run in parallel workdirs (A2_WS_JOBS,
    # default 4); the runner builds the image and harness once up front.
    # A2-3827: cap the stage pool at 4 and at $POOL so this job, already one
    # slot of the host pool, cannot nest a second full-width pool inside it.
    local ws_jobs=${A2_WS_JOBS:-4}
    (( ws_jobs <= POOL )) || ws_jobs=$POOL
    bash scripts/test-direct-workstation.sh --parallel "$ws_jobs"
    echo "== host-scripts: shipped head/tail/nl/wc option + edge cases (A2-3157) =="
    python3 -I -B scripts/test-a2-3157-cmd-opt.py --card "${A2_WS_WORKDIR:-$root/build/workstation-test}/ws.hdv"
}

job_guards_media() {
    echo "== host-scripts: dirty-mount fsck hook (P6.8, A2-1211) =="
    python3 -I -B scripts/test-dirty-mount-fsck.py
    echo "== host-scripts: NUC-CI failure watcher + ci pipeline (A2-1111) =="
    echo "SKIP: scripts/test_ci_failure_watcher.py (excluded from public repo: private lab infrastructure)"
    echo "SKIP: scripts/test_woodpecker_pipeline.py (excluded from public repo: private lab infrastructure)"
    echo "SKIP: scripts/test-ci-isolation-provenance.py (excluded from public repo: private lab infrastructure)"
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
}

job_msh() {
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
}

job_sysupdate() {
    echo "== host-scripts: wozix-sysupdate signed A/B OTA (A2-2039) =="
    bash scripts/test-wozix-sysupdate.sh
    echo "== host-scripts: wozix-sysupdate unit tests (A2-2071) =="
    bash scripts/test-wozix-sysupdate-unit.sh
    echo "== host-scripts: wozix A/B OTA guest design FSM + vectors (A2-2192) =="
    python3 -I -B "$REPO_ROOT/tools/test-wozix-ota.py"
}

job_classic_guards() {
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
}

job_update() {
    echo "== host-scripts: wozix-update signed manifest tool (A2-2021) =="
    bash scripts/test-wozix-update.sh
    echo "== host-scripts: wozix-update signed manifest unit tests (A2-2241) =="
    python3 -I -B "$REPO_ROOT/tools/test-wozix-update.py"
    echo "== host-scripts: wozix-ota-bridge manifest/1 -> A/B slot (A2-2212) =="
    python3 -I -B "$REPO_ROOT/tools/test-wozix-ota-bridge.py"
    echo "== host-scripts: generic signed A/B OTA host manifest (A2-2372) =="
    python3 -I -B "$REPO_ROOT/tools/test-a2ota.py"
}

# A2-3819: run the independent command-option suites/drop-ins with a bounded
# worker pool so the ~19 min serial single-core tail cannot dominate pr-qualify.
run_cmd_opt_tasks() {
    local jobs=$1 tasks_file=$2
    local base="$POOL_DIR/cmdopt.$$"
    rm -rf "$base"
    mkdir -p "$base"
    local -a tasks
    mapfile -t tasks <"$tasks_file"
    local total=${#tasks[@]}
    rm -f "$tasks_file"
    if (( total == 0 )); then
        return 0
    fi
    local width=$jobs
    (( width <= total )) || width=$total
    printf '0\n' >"$base/next"
    rm -f "$base/failed"
    worker() {
        local idx cmd rc
        set +e
        while :; do
            exec 8>"$base/claim.lock"
            flock 8
            if [[ -e "$base/failed" ]]; then
                flock -u 8; exec 8>&-
                return 0
            fi
            idx=$(cat "$base/next")
            if (( idx >= total )); then
                flock -u 8; exec 8>&-
                return 0
            fi
            idx=$((idx + 1))
            printf '%s\n' "$idx" >"$base/next"
            flock -u 8; exec 8>&-
            cmd=${tasks[$((idx - 1))]}
            echo "== host-scripts: command-options task $idx/$total =="
            bash -eo pipefail -c "$cmd" </dev/null 2>&1 | sed -u "s/^/[cmdopt $idx] /"
            rc=${PIPESTATUS[0]}
            printf '%s\n' "$rc" >"$base/rc.$idx"
            if (( rc != 0 )); then
                echo "host-scripts: command-options task $idx FAIL rc=$rc: $cmd" >&2
                : >"$base/failed"
                return 1
            fi
        done
    }
    local pids=() w pid failed=0
    for ((w = 1; w <= width; w++)); do
        worker &
        pids+=("$!")
    done
    for pid in "${pids[@]}"; do
        wait "$pid" || failed=1
    done
    if [[ -e "$base/failed" ]] || (( failed != 0 )); then
        return 1
    fi
    return 0
}

job_command_options() {
    # A2-3827: task lines below run under child `bash -c` workers, which only
    # inherit exported variables; $REPO_ROOT must stay exported for them.
    export REPO_ROOT
    local default_jobs=$POOL
    (( default_jobs <= 4 )) || default_jobs=4
    local jobs=${A2_CMD_OPT_JOBS:-$default_jobs}
    case "$jobs" in
        ''|*[!0-9]*|0)
            echo "test-host-scripts: A2_CMD_OPT_JOBS must be a positive integer (got '$jobs')" >&2
            return 2
            ;;
    esac
    local tasks="$POOL_DIR/cmd-opt-tasks.$$"
    cat >"$tasks" <<'CMD_OPT_TASKS'
python3 -I -B scripts/test-command-option-matrix-host.py
python3 -I -B scripts/test-a3003-cmd-sim.py
python3 -I -B scripts/test-a2-3050-cmd-sim.py
python3 -I -B scripts/test-a3306-mount-list-sim.py
python3 -I -B scripts/test-cmd-options-diff-host.py
python3 -I -B scripts/test-a3156-cmd-sim.py
python3 -I -B scripts/test-a3130-cmd-sim.py
python3 -I -B scripts/test-a3140-cmd-sim.py
python3 -I -B scripts/test-a2-3204-cmd-opt.py --card build/disks/maux-direct-workstation.hdv
python3 -I -B "$REPO_ROOT/scripts/test-a2-3616-sum-block.py" --card build/disks/maux-direct-workstation.hdv
python3 -I -B scripts/test-command-option-mkdir-rmdir-rm-chmod-65c02-host.py
python3 -I -B scripts/test-a3058-cmd-sim.py
python3 -I -B "$REPO_ROOT/scripts/test-a2-3155-cmd-opt.py"
python3 -I -B scripts/test-a3061-cmd-sim.py
python3 -I -B "$REPO_ROOT/scripts/test-a2-3095-cmd-sim.py"
python3 -I -B scripts/test-a2-cp-mv-rm-mkdir-sim.py
python3 -I -B "$REPO_ROOT/scripts/test-a2-3189-cmd-opt.py"
python3 -I -B "$REPO_ROOT/scripts/test-a2-3170-cmd-opt.py"
python3 -I -B "$REPO_ROOT/scripts/test-cmdsim.py"
python3 -I -B "$REPO_ROOT/scripts/test-a2-3103-cmd-sim.py" --card "$REPO_ROOT/build/disks/maux-direct-workstation.hdv"
python3 -I -B "$REPO_ROOT/scripts/test-a2-3131-cmd-opt.py" --card "$REPO_ROOT/build/disks/maux-direct-workstation.hdv"
bash "$REPO_ROOT/scripts/run-host-dropins.sh" "$REPO_ROOT/scripts/host-tests.d" all
if [ -s "$REPO_ROOT/build/disks/maux-direct-workstation.hdv" ]; then python3 -I -B "$REPO_ROOT/scripts/test-cmdsim-ln-readlink.py" --card "$REPO_ROOT/build/disks/maux-direct-workstation.hdv"; else echo "host-scripts: ln/readlink cmdsim suite NOT RUN (no workstation card built; trunk-ci --full runs it unconditionally)"; fi
if [ -s "$REPO_ROOT/build/disks/maux-direct-workstation.hdv" ]; then python3 -I -B "$REPO_ROOT/scripts/test-a3114-cmd-sim.py"; else echo "host-scripts: A2-3114 seq/tee/xargs cmdsim suite NOT RUN (no workstation card built; trunk-ci --full runs it unconditionally after the card build)"; fi
CMD_OPT_TASKS
    # A2-3827: the drop-in task already runs inside this bounded pool; forcing
    # its own pool to $jobs would nest width^2 workers. Keep it serial here
    # (standalone run-host-dropins.sh still honours A2_DROPINS_JOBS).
    export A2_DROPINS_JOBS=1
    run_cmd_opt_tasks "$jobs" "$tasks"
}

job_tnfs() {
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
}

job_perf_ratchet() {
    echo "== host-scripts: perf ratchet contracts + SKIP != PASS (A2-2179) =="
    python3 -I -B "$REPO_ROOT/scripts/test-perf-ratchet-host.py"
    echo "== host-scripts: perf ratchet audit + auto ceiling ratchet (A2-2195) =="
    python3 -I -B "$REPO_ROOT/scripts/test-perf-ratchet-auto-host.py"
    echo "== host-scripts: wraptime benchmark integrity + explicit ratchet (A2-2976) =="
    python3 -I -B "$REPO_ROOT/scripts/test-wraptime-benchmark-host.py"
}

job_public_host_tests() {
    echo "== host-scripts: shipped SSH gateway PTY mock suite =="
    bash scripts/test-a2-ssh-gateway-pty-mock.sh
    echo "== host-scripts: shipped W5500 host tests =="
    python3 -I -B "$REPO_ROOT/tools/test-a2w5500.py"
    echo "== host-scripts: shipped A2 OTA pack host tests =="
    python3 -I -B "$REPO_ROOT/tools/test-a2-ota-pack.py"
    echo "== host-scripts: shipped A2RP2350 stream host tests =="
    python3 -I -B "$REPO_ROOT/tools/test-a2rp2350_stream.py"
    echo "== host-scripts: shipped idle-gate host checks =="
    python3 -I -B "$REPO_ROOT/scripts/test-a2-2215-idle-gate-host.py"
    echo "== host-scripts: shipped typist host checks =="
    python3 -I -B "$REPO_ROOT/scripts/test-a2-2444-typist-host.py"
    echo "== host-scripts: shipped fast-promote checker self-test =="
    python3 -I -B "$REPO_ROOT/scripts/check-qual-fast-promote.py" --self-test
    echo "== host-scripts: shipped workstation card reuse helper self-test =="
    python3 -I -B "$REPO_ROOT/scripts/reuse-base-workstation-card.py" --self-test
    echo "== host-scripts: shipped 9p2000 host protocol tests =="
    python3 -I -B "$REPO_ROOT/tools/test-9p2000-host-protocol.py"
    echo "== host-scripts: shipped dirty-mem host tests =="
    python3 -I -B "$REPO_ROOT/tools/test-dirty-mem.py"
    echo "== host-scripts: shipped FujiNet TNFSd host tests =="
    python3 -I -B "$REPO_ROOT/tools/test-fujinet-tnfsd-host.py"
    echo "== host-scripts: shipped a2tnfs host tests =="
    python3 -I -B "$REPO_ROOT/scripts/test-a2tnfs.py"
    echo "== host-scripts: shipped cogs6 host tests =="
    bash scripts/test-cogs6.sh
    echo "== host-scripts: shipped WPU host tests =="
    bash scripts/test-wpu-host.sh
    echo "== host-scripts: shipped WPU service host tests =="
    bash scripts/test-wpu-svc-host.sh
    echo "== host-scripts: shipped WPU HIL host tests =="
    bash scripts/test-wpuhil-host.sh
    echo "== host-scripts: shipped wpuctl host tests =="
    echo "NOTE: test-wpuctl-host.sh runs with VERILATOR= inside parallel pool; standalone RTL verified via make -C firmware/wpu-fpga test"
    VERILATOR= bash "$REPO_ROOT/scripts/test-wpuctl-host.sh"
    echo "== host-scripts: shipped A2-1879 firmware predictor tests =="
    bash scripts/test-a21879-fw-predictor.sh
    echo "== host-scripts: shipped a2flash host tests =="
    python3 -I -B "$REPO_ROOT/scripts/test-a2flash.py"
    echo "== host-scripts: shipped a2flash fast host tests =="
    python3 -I -B "$REPO_ROOT/scripts/test-a2flash-fast.py"
    echo "== host-scripts: shipped a2cogs slot6 host tests =="
    python3 -I -B "$REPO_ROOT/tools/test-a2cogs_slot6.py"
    echo "== host-scripts: shipped a2forth host tests =="
    python3 -I -B "$REPO_ROOT/tools/test-a2forth.py"
    echo "== host-scripts: shipped wozix sysupdate host tests =="
    python3 -I -B "$REPO_ROOT/tools/test-wozix-sysupdate.py"
    echo "== host-scripts: shipped A2-1870 65C02 mod-exec host tests =="
    python3 -I -B "$REPO_ROOT/scripts/test-a21870-65c02-mod-exec.py"
    echo "== host-scripts: shipped A2-1905 demo device host tests =="
    env A2_SKIP_UF2_BUDGET=1 bash scripts/test-a21905-demo-device.sh
    echo "== host-scripts: shipped tmp-guards host tests =="
    bash scripts/test-tmp-guards-host.sh
    echo "== host-scripts: shipped WPU replay mock host tests =="
    bash scripts/test-wpu-replay-mock.sh
    echo "== host-scripts: built-artifact 65C02 code gate =="
    if [ -e "$REPO_ROOT/third_party/src/maux-patched/build/play.po" ]; then bash scripts/test-65c02-code.sh --built; else echo "SKIP: scripts/test-65c02-code.sh (requires built patched maux tree third_party/src/maux-patched/build/play.po, absent on a bare clone)"; fi
    echo "== host-scripts: built-artifact A2-3559 CSEG_XU gate =="
    if [ -e "$REPO_ROOT/third_party/src/maux-patched/src/kernel/cutseg.s" ]; then python3 -I -B "$REPO_ROOT/scripts/test-a2-3559-csegxu-65c02.py"; else echo "SKIP: scripts/test-a2-3559-csegxu-65c02.py (requires seeded patched maux tree third_party/src/maux-patched, absent on a bare clone)"; fi
    echo "== host-scripts: built-artifact A2-1891 parity gate =="
    if [ -s "$REPO_ROOT/build/sdk/maux/libmaux.a" ]; then bash scripts/test-a21891-parity.sh; else echo "SKIP: scripts/test-a21891-parity.sh (requires built maux-sdk build/sdk/maux/libmaux.a, absent on a bare clone)"; fi
    echo "== host-scripts: built-card cmdsim echo/printf + tr/comm suites =="
    if [ -s "$REPO_ROOT/build/disks/maux-direct-workstation.hdv" ]; then python3 -I -B "$REPO_ROOT/scripts/test-cmdsim-echo-printf.py" --card "$REPO_ROOT/build/disks/maux-direct-workstation.hdv"; python3 -I -B "$REPO_ROOT/scripts/test-cmdsim-tr-comm.py" --card "$REPO_ROOT/build/disks/maux-direct-workstation.hdv"; else echo "SKIP: scripts/test-cmdsim-echo-printf.py (requires built workstation card build/disks/maux-direct-workstation.hdv, absent on a bare clone)"; echo "SKIP: scripts/test-cmdsim-tr-comm.py (requires built workstation card build/disks/maux-direct-workstation.hdv, absent on a bare clone)"; fi
    echo "SKIP: tests/ephyra/scripts/check-ci-pipeline.py (excluded from public repo: requires unshipped repo-root .ci.yml private CI pipeline definition)"
}

job_ci_parity() {
    echo "== host-scripts: ci CI parity gate (A2-3194) =="
    echo "SKIP: scripts/ci-parity-check.sh (excluded from public repo: private lab infrastructure)"
}

JOB_NAMES=(
    job_a2nbd
    job_workstation
    job_a2pxe
    job_a2bench
    job_a2flash
    job_a2boot
    job_direct_minix
    job_noinit
    job_dos33
    job_compiler_stamp
    job_maux_sdk
    job_net
    job_jq_bc
    job_lsx
    job_help
    job_lsslot
    job_spflash_cogs
    job_ip_serial
    job_x11_demo
    job_host_refs
    job_tail
    job_wozix_ssh
    job_9p_hid
    job_a2sshgw
    job_hdk
    job_minix_userland
    job_qol
    job_misc_emulation
    job_guards_media
    job_msh
    job_sysupdate
    job_classic_guards
    job_update
    job_command_options
    job_tnfs
    job_perf_ratchet
    job_ci_parity
    job_public_host_tests
)

if [ -n "$ONLY_JOBS" ]; then
    declare -A VALID_JOBS=()
    for j in "${JOB_NAMES[@]}"; do
        VALID_JOBS["$j"]=1
    done
    FILTERED_JOBS=()
    IFS=',' read -r -a REQ_JOBS <<< "$ONLY_JOBS"
    for rj in "${REQ_JOBS[@]}"; do
        [ -n "$rj" ] || continue
        if [ -z "${VALID_JOBS[$rj]:-}" ]; then
            echo "test-host-scripts: unknown job in --only-jobs: '$rj'" >&2
            exit 2
        fi
        FILTERED_JOBS+=("$rj")
    done
    if [ "${#FILTERED_JOBS[@]}" -eq 0 ]; then
        echo "test-host-scripts: --only-jobs matched no jobs" >&2
        exit 2
    fi
    JOB_NAMES=("${FILTERED_JOBS[@]}")
fi

if [ "$NO_FIRMWARE_PREAMBLE" -eq 0 ]; then
    run_firmware_preamble
fi

echo "host-scripts: running ${#JOB_NAMES[@]} jobs with pool -P$POOL"

# Job control gives each asynchronous job its own process group.
set -m
next=0
running=0
failed=0
n_jobs=${#JOB_NAMES[@]}
launch_job() {
    local name=$1
    (
        set -eu
        "$name"
    ) >"$POOL_DIR/$name.log" 2>&1 &
    local pid=$!
    PID_TO_NAME[$pid]=$name
    JOB_START[$name]=$(date +%s)
}

while (( running > 0 || ((failed == 0 || KEEP_GOING == 1) && next < n_jobs) )); do
    while (( (failed == 0 || KEEP_GOING == 1) && running < POOL && next < n_jobs )); do
        launch_job "${JOB_NAMES[$next]}"
        running=$((running + 1))
        next=$((next + 1))
    done
    progressed=0
    for pid in $(printf '%s\n' "${!PID_TO_NAME[@]}"); do
        if ! kill -0 "$pid" 2>/dev/null; then
            rc=0
            wait "$pid" 2>/dev/null || rc=$?
            name=${PID_TO_NAME[$pid]}
            elapsed=$(( $(date +%s) - ${JOB_START[$name]:-0} ))
            cat "$POOL_DIR/$name.log" 2>/dev/null || true
            if (( rc != 0 )); then
                echo "host-scripts: job $name FAIL rc=$rc seconds=$elapsed" >&2
                echo "host-scripts: FAIL job $name (rc=$rc)" >&2
                failed=1
                if [[ ${A2_FAIL_FAST:-0} == 1 ]]; then
                    echo "host-scripts: fail-fast stopping sibling jobs" >&2
                    exit 1
                fi
            else
                echo "host-scripts: job $name PASS seconds=$elapsed"
            fi
            unset "PID_TO_NAME[$pid]"
            running=$((running - 1))
            progressed=1
        fi
    done
    if (( progressed == 0 )); then
        sleep 0.2
    fi
done

if (( failed != 0 )); then
    echo "host-scripts: FAIL (one or more jobs failed)" >&2
    exit 1
fi
echo "host-scripts: ALL PASS"
