#!/usr/bin/env bash
# test-direct-workstation.sh -- A2-882: the ProDOS-free workstation card,
# booted to msh and used. HOST only (vrEmu6502 harness; no MAME, no Docker).
# SKIPs without the patched release volume or the CPU core.
#
# A2-1530: the run is cut into named stages.  The default is fail-fast in
# stage order.  --list-stages names them, --stage NAME runs one (building
# the card and the harness first when they are missing), and --continue
# runs every stage and prints a PASS/FAIL table before exiting non-zero if
# any failed.
# A2-3084: --parallel [N] builds the image + harness once, then runs the
# independent read-only card stages in N isolated workdirs (default 4 or
# A2_WS_JOBS) and prints the same PASS/FAIL table. slot5 waits for
# microdrivers (its nsc-only.hdv fixture).
set -euo pipefail
ulimit -c 0  # RLIMIT_CORE=0 (A2-2322): no core dumps from mandatory host gates
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
W="${A2_WS_WORKDIR:-$ROOT/build/workstation-test}"

STAGES="image sim boot ssc ksock httpd clients netraw ppp microdrivers slot5 cbank poll banks"

stage_desc() {
    case "$1" in
        image)        echo "the card: built twice + cmp, tool-stack/lc-map/fsck, QoL pack, tool bytes, cols=40" ;;
        sim)          echo "the vrEmu6502 harness and the sp.bin loader" ;;
        boot)         echo "boot to msh and use it (check-direct-workstation.py, tmpfs, mount vroot)" ;;
        ssc)          echo "SSC burst and tx-enable matrices" ;;
        ksock)        echo "the kernel chip sockets (check-direct-ksock.py)" ;;
        httpd)        echo "httpd on chip sockets and the serial gateway" ;;
        clients)      echo "httpget/nc clients on the chip and the gateway" ;;
        netraw)       echo "SDK raw opt-in and the netgw refusal (check-net-raw.py)" ;;
        ppp)          echo "pppnetd, nc and httpget against a2slipd" ;;
        microdrivers) echo "nsc/w5100/cogs driver units, boot checks, crtidle, direct-drv" ;;
        slot5)        echo "the A2Pico softSP in slot 5 and Uthernet II detection" ;;
        cbank)        echo "the RamWorks data pool under cbank, bare and explicit" ;;
        poll)         echo "poll() and O_NONBLOCK on the card" ;;
        banks)        echo "the tmpfs-disabled 4-bank boot (A2-1122)" ;;
        *)            echo "" ;;
    esac
}

usage() {
    echo "usage: $0 [--list-stages | --stage NAME | --continue | --parallel [N]]" >&2
}

mode=all
stage=
jobs=""
case "${1:-}" in
    --list-stages)
        [ $# -eq 1 ] || { usage; exit 2; }
        printf '%-14s %s\n' stage description
        for s in $STAGES; do printf '%-14s %s\n' "$s" "$(stage_desc "$s")"; done
        exit 0 ;;
    --stage)
        [ $# -eq 2 ] || { usage; exit 2; }
        case " $STAGES " in
            *" $2 "*) ;;
            *) echo "test-direct-workstation: unknown stage '$2'" >&2; usage; exit 2 ;;
        esac
        mode=stage; stage=$2 ;;
    --continue)
        [ $# -eq 1 ] || { usage; exit 2; }
        mode=continue ;;
    --parallel)
        jobs=${A2_WS_JOBS:-4}
        case "$#" in
            1) ;;
            2)
                case "$2" in
                    ''|*[!0-9]*|0) echo "test-direct-workstation: --parallel N must be a positive integer" >&2; usage; exit 2 ;;
                    *) jobs=$2 ;;
                esac ;;
            *) usage; exit 2 ;;
        esac
        mode=parallel ;;
    --help|-h)
        usage; exit 0 ;;
    '')
        ;;
    *)
        usage; exit 2 ;;
esac

. "$ROOT/scripts/lib/skip-guard.sh"
if [ ! -f third_party/src/maux-patched/build/play.po ] ||
   [ ! -f "$VR/vrEmu6502.c" ]; then
    skip_or_fail "test-direct-workstation: needs os/maux/build.sh patched and $VR"
fi
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1
# A2-1335: /etc/wozix-release stamps the build identity into the image.  Pin
# the epoch so the two-build byte comparison below still covers every byte.
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1767225600}"
mkdir -p "$W"

stage_image() {
    rm -rf "$W"
    mkdir -p "$W"

    echo "== workstation: image =="
    scripts/build-direct-workstation-image.sh --out "$W/ws.hdv" >"$W/build.log" 2>&1 ||
        { tail -30 "$W/build.log"; exit 1; }
    scripts/build-direct-workstation-image.sh --out "$W/again.hdv" >>"$W/build.log" 2>&1
    cmp "$W/ws.hdv" "$W/again.hdv" ||
        { echo "test-direct-workstation: volume not reproducible"; exit 1; }
    # A2-922: every tool's largest soft-stack frame fits between its image and $BF00
    python3 -I -B scripts/check-tool-stack.py
    # A2-933: COPYIN_LC, the driver arena and KSEG share the card's $D400-$FFFF and must not meet
    python3 -I -B scripts/check-lc-map.py
    build/tools/a2minix fsck "$W/ws.hdv" >/dev/null
    if command -v fsck.minix >/dev/null; then fsck.minix -f "$W/ws.hdv" >/dev/null; fi
    echo "  built twice, same bytes; fsck clean"
    # A2-1070: the QoL pack is installed; doas is set-user-ID root, the account
    # editors are root's alone
    for t in doas adduser deluser pgrep pkill which watch tree unzx02; do
        build/tools/a2minix stat "$W/ws.hdv" /bin/$t >/dev/null 2>&1 ||
            { echo "test-direct-workstation: /bin/$t is missing"; exit 1; }
    done
    mode=$(build/tools/a2minix stat "$W/ws.hdv" /bin/doas |
           sed -n 's/.*mode: \([0-9]*\).*/\1/p')
    [ "$mode" = "4755" ] ||
        { echo "test-direct-workstation: /bin/doas mode $mode, want 4755"; exit 1; }
    for t in adduser deluser; do
        mode=$(build/tools/a2minix stat "$W/ws.hdv" /bin/$t |
               sed -n 's/.*mode: \([0-9]*\).*/\1/p')
        [ "$mode" = "0700" ] ||
            { echo "test-direct-workstation: /bin/$t mode $mode, want 0700"; exit 1; }
    done
    echo "  QoL pack: doas 4755, adduser/deluser 0700, all 9 tools in /bin"
    # A2-3092/A2-3093: the card's /bin/{wc,cut,paste,tail} are the maux
    # 65C02 sbase ports with their built bytes (native release /bin/cat is
    # kept unchanged per A2-3356 SIZE-01), and the bar-1 /bin manifest is
    # generated deterministically beside both reproducible builds.
    SBASE_PORTS=$(sed -n 's/^SBASE_PORTS="\(.*\)"$/\1/p' \
        scripts/build-direct-workstation-image.sh)
    [ -n "$SBASE_PORTS" ] || { echo "test-direct-workstation: no SBASE_PORTS in builder"; exit 1; }
    for t in $SBASE_PORTS; do
        build/tools/a2minix stat "$W/ws.hdv" /bin/$t >/dev/null 2>&1 ||
            { echo "test-direct-workstation: /bin/$t is missing"; exit 1; }
        build/tools/a2minix cat "$W/ws.hdv" /bin/$t | cmp -s - "build/bin/ports/$t.bin" ||
            { echo "test-direct-workstation: /bin/$t differs from build/bin/ports/$t.bin"; exit 1; }
    done
    stack_elfs=()
    for t in $SBASE_PORTS; do stack_elfs+=("build/bin/ports/$t.bin.elf"); done
    python3 -I -B scripts/check-tool-stack.py "${stack_elfs[@]}"
    sizes=""
    for t in $SBASE_PORTS; do
        sizes="$sizes, $(stat -c %s build/bin/ports/$t.bin) B $t"
    done
    echo "  LF-safe sbase ports: $SBASE_PORTS (${sizes#, })"
    python3 -I -B - "$W/ws.hdv" "$W/again.hdv" \
        "$W/ws.hdv.bin-manifest.json" "$W/again.hdv.bin-manifest.json" <<'PY'
import hashlib, json, sys
from pathlib import Path
img, img2, mpath, mpath2 = sys.argv[1:5]
m1 = Path(mpath).read_bytes()
m2 = Path(mpath2).read_bytes()
if m1 != m2:
    sys.exit('test-direct-workstation: /bin manifests are not reproducible')
doc = json.loads(m1)
if doc.get('schema') != 'wozix-bin-manifest-v1':
    sys.exit('test-direct-workstation: bad manifest schema')
if doc.get('image_sha256') != hashlib.sha256(Path(img).read_bytes()).hexdigest():
    sys.exit('test-direct-workstation: manifest image_sha256 mismatch')
if doc.get('bin_count') != sum(1 for _ in doc.get('entries', {})):
    sys.exit('test-direct-workstation: manifest bin_count mismatch')
for name in ('tail',):
    e = doc.get('entries', {}).get(name, {})
    data = Path('build/bin/ports/%s.bin' % name).read_bytes()
    if (e.get('hash') != 'sha256:' + hashlib.sha256(data).hexdigest() or
            e.get('size') != len(data) or
            e.get('flags') != '-Oz -ffunction-sections -fdata-sections' or
            not e.get('source') or not e.get('version') or
            not e.get('build') or not e.get('toolchain')):
        sys.exit('test-direct-workstation: manifest /bin/%s incomplete' % name)
ce = doc.get('entries', {}).get('cat', {})
if (ce.get('source') != 'maux 1.0 release (third_party/src/maux-patched play.po)' or
        ce.get('version') != 'maux-1.0'):
    sys.exit('test-direct-workstation: native /bin/cat provenance changed')
for e in doc.get('entries', {}).values():
    for k in ('source', 'version', 'build', 'hash', 'toolchain'):
        if not e.get(k):
            sys.exit('test-direct-workstation: manifest entry missing %s' % k)
print('  /bin manifest: %d entries, reproducible, tail bar-1 fields complete, native cat provenance'
      % doc['bin_count'])
PY
    python3 -I -B scripts/test-direct-network.py "$W/ws.hdv"
    build/tools/a2minix cat "$W/ws.hdv" /bin/dos33cp | cmp - build/bin/maux-llvm/dos33cp.bin
    build/tools/a2minix cat "$W/ws.hdv" /bin/prodoscp | cmp - build/bin/maux-llvm/prodoscp.bin
    build/tools/a2minix cat "$W/ws.hdv" /bin/fatcp | cmp - build/bin/maux-llvm/fatcp.bin
    build/tools/a2minix cat "$W/ws.hdv" /bin/nfscp | cmp - build/bin/maux-llvm/nfscp.bin
    build/tools/a2minix cat "$W/ws.hdv" /bin/w5100ctl | cmp - build/bin/maux-llvm/w5100ctl.bin
    python3 -I -B scripts/check-w5100-io.py build/workstation/drv/w5100.drv build/bin/maux-llvm/w5100ctl.bin.elf
    build/tools/a2minix cat "$W/ws.hdv" /bin/cogsctl | cmp - build/bin/maux-llvm/cogsctl.bin
    python3 -I -B scripts/check-cogs-io.py build/workstation/drv/cogs.drv build/bin/maux-llvm/cogsctl.bin.elf
    if command -v a2emu65 >/dev/null; then
        python3 -I -B scripts/check-lsslot-rom.py
    fi
    scripts/build-direct-workstation-image.sh --out "$W/cols40.hdv" \
        --cmdline cols=40 >>"$W/build.log" 2>&1
}

stage_sim() {
    echo "== workstation: boot and use =="
    gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
        os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c" 2>"$W/sim.log" ||
        { cat "$W/sim.log"; exit 1; }
    "$ROOT/toolchains/.install/llvm-mos-repaired/bin/mos-common-clang" \
        -mcpu=mos65c02 -nostdlib -T os/maux/direct/test/sp.ld -o "$W/sp.bin" \
        os/maux/direct/test/sp.S
}

stage_boot() {
    timeout 2400 python3 -I -B scripts/check-direct-workstation.py "$W/sim" \
        "$W/sp.bin" "$W" "$W/ws.hdv" "$ROOT" --tmpfs
    # A2-3139: SYS_VROOT mount/umount, real / and /mnt listing, and the
    # user-bank path copy into Main for the Bank-59 VFS
    timeout 1000 python3 -I -B scripts/check-mount-vroot-sim.py "$W/sim" \
        "$W/sp.bin" "$W/mountvroot" "$W/ws.hdv"
    # A2-1820: directories under the tmpfs /tmp (mkdir, mktemp -d, rmdir)
    timeout 1000 python3 -I -B scripts/check-tmp-mkdir-sim.py "$W/sim" \
        "$W/sp.bin" "$W/tmpdir" "$W/ws.hdv"
    # A2-3678 (PR #66 EVID-01): shipped rmdir/rm + SDK typed deletion on
    # the direct kernel -- wrong-type survival both ways, missing and
    # non-empty operands, rmdir -p traversal, controlled concurrent
    # replacement (dir<->file) with a raw-DESTROY negative control.
    timeout 1200 python3 -I -B scripts/check-a2-3678-xunlink-sim.py "$W/sim" \
        "$W/sp.bin" "$W/xunlink" "$W/ws.hdv"
    # A2-1832 (GitHub #14): sha256sum digests + WOZIX_OFFLOAD_TRACE provenance
    timeout 1900 python3 -I -B scripts/check-sha256-trace-sim.py "$W/sim" \
        "$W/sp.bin" "$W/shatrace" "$W/ws.hdv"
    # A2-1848: msh VAR=val cmd prefixes reach the child, never the shell
    timeout 1600 python3 -I -B scripts/check-msh-prefix-env-sim.py "$W/sim" \
        "$W/sp.bin" "$W/pfxenv" "$W/ws.hdv"
    # A2-3092: the actual shipped sbase /bin/wc, /bin/cut and /bin/paste on
    # LF/CR/CRLF/mixed/blank/unterminated/>255-512 B/2000-line corpora.
    timeout 1800 python3 -I -B scripts/check-a2-3092-workstation-text-sim.py "$W/sim" \
        "$W/sp.bin" "$W/text" "$W/ws.hdv" "$ROOT"
    # A2-3092 EVID-01: replaced apps/maux binaries vs promoted sbase ports on
    # the same LF/CR/CRLF matrix; CRLF collapse differences are enumerated.
    timeout 1200 python3 -I -B scripts/check-a2-3092-native-parity.py \
        --mode diff "$W/sim" "$W/sp.bin" "$W/parity" "$W/ws.hdv" "$ROOT"
    # A2-3352: the shipped native-asm /bin/head and /bin/fold on LF, CR, CRLF
    # and mixed text, raw card bytes (the -n/width matrix, file and pipe).
    timeout 1800 python3 -I -B scripts/check-a2-3352-head-fold-lf-sim.py "$W/sim" \
        "$W/sp.bin" "$W/headfold" "$W/ws.hdv" "$ROOT"
    # A2-3033: shipped 65C02 /bin/{grep,sed,diff,cmp} option/encoding suite
    timeout 1800 python3 -I -B scripts/check-command-option-grep-sed-diff-cmp-sim.py \
        "$W/sim" "$W/sp.bin" "$W/grepsed" "$W/ws.hdv" "$ROOT"
    # A2-3321: verify the patched native release binaries on the card.
    for t in nl expand unexpand; do
        build/tools/a2minix stat "$W/ws.hdv" /bin/$t >/dev/null 2>&1 ||
            { echo "test-direct-workstation: /bin/$t is missing"; exit 1; }
        build/tools/a2minix cat "$W/ws.hdv" /bin/$t | cmp -s - "$ROOT/third_party/src/maux-patched/build/$t.bin" ||
            { echo "test-direct-workstation: /bin/$t differs from native build"; exit 1; }
    done
    # A2-3123: actual shipped 65C02 nl/expand/unexpand on LF/CR/CRLF/mixed/
    # blank/unterminated/>512 B/2000-line corpora, file/stdin/pipe.
    timeout 3200 python3 -I -B scripts/check-a2-3123-workstation-nl-expand-sim.py "$W/sim" \
        "$W/sp.bin" "$W/nl3123" "$W/ws.hdv" "$ROOT"
    # A2-3093: the actual shipped sbase /bin/tail and retained native /bin/cat
    # on LF/CR/high-bit/CRLF/mixed/blank/unterminated/>255-512 B/2000-line
    # corpora, file/stdin/pipe, exact raw stdout, exit codes and manifest.
    timeout 1800 python3 -I -B scripts/check-a2-3093-workstation-tail-cat-sim.py "$W/sim" \
        "$W/sp.bin" "$W/tc" "$W/ws.hdv" "$ROOT"
    # A2-3335/A2-3356 PERF-01: same-harness 65C02 cycle comparison of shipped
    # sbase tail against the replaced native-asm tail (and retained native cat
    # as a zero-delta control) over >=16 KiB files, stdin and pipes, with
    # same-card no-op baseline subtraction, exact host-oracle stdout, a +10%
    # ceiling and a deliberately slowed negative control that must fail.
    timeout 1800 python3 -I -B scripts/check-a2-3093-native-cycles.py \
        --jobs "${A2_WS_JOBS:-4}" "$W/sim" "$W/sp.bin" "$W/cycles" \
        "$W/ws.hdv" "$ROOT"
    # A2-3335 MAN-01/A2-3356 SIZE-01: old/new tail binary, BSS and heap deltas
    # plus byte-exact verification of all thirteen /etc/bin-manifest.txt rows
    # (four promoted sbase + A2-3119/A2-3321 sort/uniq/nl/expand/unexpand +
    # A2-3474 grep + A2-3617 tsort + A2-3199 echo/printf) on the card; native
    # cat retained
    # unchanged at 0 delta.
    timeout 300 python3 -I -B scripts/check-a2-3093-tail-cat-size.py \
        "$W/ws.hdv" "$ROOT"
}

stage_ssc() {
    python3 -I -B scripts/check-direct-ssc-burst.py "$W" "$W/ws.hdv" \
        build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt
    # A2-1141: a write must not stop its own 6551 (the A2-1132 --slip SER_TXWAIT wedge)
    timeout 900 python3 -I -B scripts/check-direct-ssc-tx-enable.py "$W" "$W/ws.hdv" \
        build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt
}

stage_ksock() {
    # A2-982: the kernel's chip sockets against sim.c's W5100 socket model
    timeout 900 python3 -I -B scripts/check-direct-ksock.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
    # A2-1533: the telnet session on port 23 (PTY pairs, no console collision)
    timeout 900 python3 -I -B scripts/test-maux-inetd-telnet-sim.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
    # A2-2215: quiescent idle CPU -- no 60 Hz W5100 poll storm (cycle
    # occupancy >= 85% idle and SYS_POLL <= 20/s at a clean prompt)
    timeout 900 python3 -I -B scripts/check-a2-2215-idle-sim.py --sim "$W/sim" \
        --sp "$W/sp.bin" --image "$W/ws.hdv" \
        --listing "$ROOT/build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt" \
        --out "$W/idle-a2-2215"
    # A2-2430: the same floor with idle users at their prompts -- 1 telnet
    # session, then + msh -i on /dev/tty2../dev/tty4 (base: 79% idle, 30 polls/s)
    for u in 1 2 4; do
        timeout 900 python3 -I -B scripts/check-a2-2215-idle-sim.py --sim "$W/sim" \
            --sp "$W/sp.bin" --image "$W/ws.hdv" --users "$u" \
            --listing "$ROOT/build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt" \
            --out "$W/idle-a2-2430-u$u"
    done
    # A2-2444: telnet session matrix -- client FIN / server exit + re-arm,
    # typeahead burst (EAGAIN/short-write), ^C, timeout(1) + cold key after
    # 30 s quiet, keystroke latency under a console busy loop.  signal
    # (^C over the telnet PTY) is fixed by A2-2451: no XFAIL.
    timeout 900 python3 -I -B scripts/check-a2-2444-session-matrix.py --sim "$W/sim" \
        --sp "$W/sp.bin" --image "$W/ws.hdv" \
        --out "$W/session-a2-2444" --json "$W/session-a2-2444.json"
    # A2-3525: the shipped bounded-event relay on the card -- two concurrent
    # sessions + refused third, max-sessions 1 relisten after close, peer FIN
    # with queued bytes, child reap (ps), and invalid quotas / wrapped ports.
    timeout 900 python3 -I -B scripts/check-a2-3525-inetd-event-sim.py \
        --sim "$W/sim" --sp "$W/sp.bin" --image "$W/ws.hdv" \
        --root "$ROOT" --out "$W/event-a2-3525" \
        --json "$W/event-a2-3525.json"
}

stage_httpd() {
    # A2-989: httpd on those sockets and, without a chip, on the serial gateway (about 2 minutes)
    timeout 1800 python3 -I -B scripts/check-direct-httpd.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
}

stage_clients() {
    # A2-992: httpget and nc as clients on those sockets, and through the gateway without a chip
    timeout 1800 python3 -I -B scripts/check-direct-clients.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
}

stage_netraw() {
    # A2-999: SDK opt-in consumers and the legacy gateway contract.
    timeout 900 python3 -I -B scripts/check-net-raw.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
}

stage_ppp() {
    # A2-977: pppnetd, nc and httpget against the real a2slipd (live peer, about a minute)
    timeout 900 python3 -I -B scripts/check-direct-ppp.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
}

stage_microdrivers() {
    # A2-929: the boot-time micro-drivers (/lib/drv): nsc.drv on its own against a
    # DS1216E model, then the loader and the clock through the real boot
    echo "== workstation: micro-drivers =="
    gcc -std=gnu99 -O2 -Wall -DVR_EMU_6502_STATIC -I "$VR" -o "$W/drv_test" \
        os/maux/direct/test/drv_test.c "$VR/vrEmu6502.c" 2>"$W/drv_test.log" ||
        { cat "$W/drv_test.log"; exit 1; }
    "$W/drv_test" build/workstation/drv/nsc.drv | tail -3
    gcc -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-error=maybe-uninitialized \
        -DVR_EMU_6502_STATIC -I "$VR" -o "$W/w5100_test" \
        os/maux/direct/test/w5100_test.c "$VR/vrEmu6502.c" 2>"$W/w5100_test.log"
    "$W/w5100_test" build/workstation/drv/w5100.drv
    gcc -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-error=maybe-uninitialized \
        -DVR_EMU_6502_STATIC -I "$VR" -o "$W/cogs_test" \
        os/maux/direct/test/cogs_test.c "$VR/vrEmu6502.c" 2>"$W/cogs_test.log"
    "$W/cogs_test" build/workstation/drv/cogs.drv
    timeout 600 python3 -I -B scripts/check-w5100-boot.py "$W/sim" "$W/sp.bin" "$W" "$W/ws.hdv" "$ROOT"
    timeout 900 python3 -I -B scripts/check-cogs-boot.py "$W/sim" "$W/sp.bin" "$W/cogs" "$W/ws.hdv" "$ROOT"
    # A2-1494: CRT auto-blank through the /bin/msh wrapper (2 s staged timeout)
    timeout 900 python3 -I -B scripts/check-crtidle-sim.py "$W/sim" "$W/sp.bin" "$W/crtidle" "$W/ws.hdv" "$ROOT"
    # A2-1546: every shipped option tool answers -h/--help in the sim; netstat's
    # W5100 section degrades to its no-chip line on this card
    timeout 1800 python3 -I -B scripts/check-cli-help-sim.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" --jobs 6
    # The original loader and slot-probe suites test a one-driver card and exact
    # I/O counts. Keep that fixture while testing the combined card above.
    cp "$W/ws.hdv" "$W/nsc-only.hdv"
    build/tools/a2minix rm "$W/nsc-only.hdv" /lib/drv/w5100.drv
    build/tools/a2minix rm "$W/nsc-only.hdv" /lib/drv/cogs.drv
    timeout 1800 python3 -I -B scripts/check-direct-drv.py "$W/sim" "$W/sp.bin" \
        "$W/drv" "$W/nsc-only.hdv" "$ROOT"
}

stage_slot5() {
    # A2-934: booted from the A2Pico softSP in slot 5 (/dev/s5d1), lsslot's softSP and Uthernet II
    # (W5100) detection, and the cards that must not be taken for one
    echo "== workstation: slot 5 softSP, Uthernet II =="
    timeout 1800 python3 -I -B scripts/check-direct-slot5.py "$W/sim" "$W/slot5" "$W/nsc-only.hdv" "$ROOT"
}

stage_cbank() {
    # A2-1254: the data pool in both configurations: no pool at 8 banks, and the live RamWorks
    # pool (14 banks here) taken bare and with its own N. A pre-fix cbank failed 3 checks here.
    echo "== workstation: data pool, cbank in both configurations =="
    mkdir -p "$W/cbank"
    timeout 2400 python3 -I -B scripts/check-direct-cbank.py "$W/sim" "$W/sp.bin" "$W/cbank" "$W/ws.hdv" "$ROOT"
}

stage_poll() {
    # A2-961: poll() and O_NONBLOCK: pipes, the console, /dev/ttya0, and gateway connections (the
    # last need Go, for scripts/pollgw)
    echo "== workstation: poll() and O_NONBLOCK =="
    mkdir -p "$W/poll"
    timeout 2400 python3 -I -B scripts/check-direct-poll.py "$W/sim" "$W/sp.bin" "$W/poll" "$W/ws.hdv" "$ROOT"
    # A2-2217: deterministic PTY / SYS_POLL / poll() contract matrix
    timeout 600 python3 -I -B scripts/check-a2-2217-pty-contract.py "$W/sim" \
        "$W/sp.bin" "$W/ptycontract" "$W/ws.hdv" "$ROOT"
    # A2-1619: nice/renice, ps and top NI on the booted card
    echo "== workstation: nice/renice (A2-1619) =="
    timeout 1800 python3 -I -B scripts/check-direct-nice-sim.py "$W/sim" "$W/sp.bin" "$W" "$W/ws.hdv"
}

stage_banks() {
    # A2-1122: the tmpfs-disabled path (4 banks) must boot to msh and run the
    # smoke script; 8 banks is the tmpfs-on control.
    echo "== workstation: tmpfs-disabled 4-bank boot (A2-1122) =="
    timeout 1200 python3 -I -B scripts/check-a21122-banks.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$W" "$ROOT"
}

# --stage runs one stage; build whatever it needs first (the card, then
# the harness) so a single stage is useful on its own.
prepare_stage() {
    case "$1" in
        image) ;;
        sim)   [ -f "$W/ws.hdv" ] || stage_image ;;
        *)     [ -f "$W/ws.hdv" ] || stage_image
               { [ -f "$W/sim" ] && [ -f "$W/sp.bin" ]; } || stage_sim ;;
    esac
}

if [ "$mode" = stage ]; then
    prepare_stage "$stage"
    "stage_$stage"
    echo "test-direct-workstation: stage $stage PASS"
    exit 0
fi

if [ "$mode" = parallel ]; then
    echo "== workstation parallel: image + sim (jobs=$jobs) =="
    stage_image
    stage_sim
    PAR="$W/parallel"
    rm -rf "$PAR"
    mkdir -p "$PAR/logs" "$PAR/status"
    # Some stage checkers resolve a2minix as <workdir>.parent/tools/a2minix;
    # the isolated stage dirs live under $W, so expose build/tools there once.
    ln -s "$ROOT/build/tools" "$W/tools"

    run_stage_bg() {
        local s=$1 d="$W/stage-$1"
        rm -rf "$d"
        mkdir -p "$d"
        cp "$W/ws.hdv" "$d/ws.hdv"
        # A2-3309: keep the bar-1 /bin manifest beside each isolated card copy
        # (A2-3093 boot stage validates it against the card bytes).
        cp "$W/ws.hdv.bin-manifest.json" "$d/ws.hdv.bin-manifest.json"
        ln -s "$W/sim" "$d/sim"
        ln -s "$W/sp.bin" "$d/sp.bin"
        ln -s "$W/cols40.hdv" "$d/cols40.hdv"
        if A2_WS_WORKDIR="$d" bash "$0" --stage "$s" >"$PAR/logs/$s.log" 2>&1; then
            printf 'PASS\n' > "$PAR/status/$s"
        else
            printf 'FAIL\n' > "$PAR/status/$s"
        fi
    }

    # Longest stages first; slot5 is serialized after microdrivers because
    # it consumes the nsc-only.hdv fixture produced there.
    active=0
    for s in netraw clients httpd boot ssc microdrivers ksock ppp cbank poll banks; do
        while [ "$active" -ge "$jobs" ]; do
            wait -n || true
            active=$((active - 1))
        done
        run_stage_bg "$s" &
        active=$((active + 1))
    done
    wait || true

    d="$W/stage-slot5"
    rm -rf "$d"
    mkdir -p "$d"
    cp "$W/ws.hdv" "$d/ws.hdv"
    cp "$W/ws.hdv.bin-manifest.json" "$d/ws.hdv.bin-manifest.json"
    ln -s "$W/sim" "$d/sim"
    ln -s "$W/sp.bin" "$d/sp.bin"
    ln -s "$W/cols40.hdv" "$d/cols40.hdv"
    if [ -f "$W/stage-microdrivers/nsc-only.hdv" ]; then
        cp "$W/stage-microdrivers/nsc-only.hdv" "$d/nsc-only.hdv"
        if A2_WS_WORKDIR="$d" bash "$0" --stage slot5 >"$PAR/logs/slot5.log" 2>&1; then
            printf 'PASS\n' > "$PAR/status/slot5"
        else
            printf 'FAIL\n' > "$PAR/status/slot5"
        fi
    else
        echo "slot5 missing nsc-only.hdv (microdrivers failed)" > "$PAR/logs/slot5.log"
        printf 'FAIL\n' > "$PAR/status/slot5"
    fi

    echo "================ test-direct-workstation stage summary ================"
    failed=0; n_failed=0
    for s in $STAGES; do
        if [ "$s" = image ] || [ "$s" = sim ]; then
            printf '%-14s %s\n' "$s" PASS
            continue
        fi
        st=FAIL
        [ -f "$PAR/status/$s" ] && st=$(cat "$PAR/status/$s")
        printf '%-14s %s\n' "$s" "$st"
        if [ "$st" = PASS ]; then
            rm -rf "$W/stage-$s"
        else
            failed=1; n_failed=$((n_failed + 1))
            echo "---- $s log tail ----" >&2
            tail -40 "$PAR/logs/$s.log" >&2 || true
        fi
    done
    if [ "$failed" != 0 ]; then
        echo "test-direct-workstation: FAIL ($n_failed stage(s) failed; logs under $PAR/logs)"
        exit 1
    fi
    echo "test-direct-workstation: PASS"
    exit 0
fi

if [ "$mode" = continue ]; then
    declare -a RESULT=() ORDER=()
    failed=0
    for s in $STAGES; do
        echo "== workstation stage: $s =="
        if bash "$0" --stage "$s"; then
            RESULT+=("PASS")
        else
            RESULT+=("FAIL"); failed=1
        fi
        ORDER+=("$s")
    done
    echo "================ test-direct-workstation stage summary ================"
    i=0
    for s in "${ORDER[@]}"; do
        printf '%-14s %s\n' "$s" "${RESULT[$i]}"
        i=$((i + 1))
    done
    if [ "$failed" != 0 ]; then
        echo "test-direct-workstation: FAIL ($(printf '%s\n' "${RESULT[@]}" | grep -c FAIL) stage(s) failed)"
        exit 1
    fi
    echo "test-direct-workstation: PASS"
    exit 0
fi

for s in $STAGES; do "stage_$s"; done
echo "test-direct-workstation: PASS"
