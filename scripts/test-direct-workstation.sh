#!/usr/bin/env bash
# test-direct-workstation.sh -- A2-882: the ProDOS-free workstation card,
# booted to msh and used. HOST only (vrEmu6502 harness; no MAME, no Docker).
# SKIPs without the patched release volume or the CPU core.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
if [ ! -f third_party/src/maux-patched/build/play.po ] ||
   [ ! -f "$VR/vrEmu6502.c" ]; then
    echo "test-direct-workstation: SKIP (needs os/maux/build.sh patched and $VR)"
    exit 0
fi
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1
# A2-1335: /etc/wozix-release stamps the build identity into the image.  Pin
# the epoch so the two-build byte comparison below still covers every byte.
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1767225600}"
W="$ROOT/build/workstation-test"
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

echo "== workstation: boot and use =="
gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
    os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c" 2>"$W/sim.log" ||
    { cat "$W/sim.log"; exit 1; }
"$ROOT/toolchains/.install/llvm-mos-repaired/bin/mos-common-clang" \
    -mcpu=mos65c02 -nostdlib -T os/maux/direct/test/sp.ld -o "$W/sp.bin" \
    os/maux/direct/test/sp.S
timeout 2400 python3 -I -B scripts/check-direct-workstation.py "$W/sim" \
    "$W/sp.bin" "$W" "$W/ws.hdv" "$ROOT" --tmpfs

python3 -I -B scripts/check-direct-ssc-burst.py "$W" "$W/ws.hdv" \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt
# A2-1141: a write must not stop its own 6551 (the A2-1132 --slip SER_TXWAIT wedge)
timeout 900 python3 -I -B scripts/check-direct-ssc-tx-enable.py "$W" "$W/ws.hdv" \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt
# A2-982: the kernel's chip sockets against sim.c's W5100 socket model
timeout 900 python3 -I -B scripts/check-direct-ksock.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
# A2-1533: the telnet session on port 23 (PTY pairs, no console collision)
timeout 900 python3 -I -B scripts/test-maux-inetd-telnet-sim.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
# A2-989: httpd on those sockets and, without a chip, on the serial gateway (about 2 minutes)
timeout 1800 python3 -I -B scripts/check-direct-httpd.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
# A2-992: httpget and nc as clients on those sockets, and through the gateway without a chip
timeout 1800 python3 -I -B scripts/check-direct-clients.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
# A2-999: SDK opt-in consumers and the legacy gateway contract.
timeout 900 python3 -I -B scripts/check-net-raw.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"
# A2-977: pppnetd, nc and httpget against the real a2slipd (live peer, about a minute)
timeout 900 python3 -I -B scripts/check-direct-ppp.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$ROOT"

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
# A2-934: booted from the A2Pico softSP in slot 5 (/dev/s5d1), lsslot's softSP and Uthernet II
# (W5100) detection, and the cards that must not be taken for one
echo "== workstation: slot 5 softSP, Uthernet II =="
timeout 1800 python3 -I -B scripts/check-direct-slot5.py "$W/sim" "$W/slot5" "$W/nsc-only.hdv" "$ROOT"
# A2-1254: the data pool in both configurations: no pool at 8 banks, and the live RamWorks
# pool (14 banks here) taken bare and with its own N. A pre-fix cbank failed 3 checks here.
echo "== workstation: data pool, cbank in both configurations =="
mkdir -p "$W/cbank"
timeout 2400 python3 -I -B scripts/check-direct-cbank.py "$W/sim" "$W/sp.bin" "$W/cbank" "$W/ws.hdv" "$ROOT"
# A2-961: poll() and O_NONBLOCK: pipes, the console, /dev/ttya0, and gateway connections (the
# last need Go, for scripts/pollgw)
echo "== workstation: poll() and O_NONBLOCK =="
mkdir -p "$W/poll"
timeout 2400 python3 -I -B scripts/check-direct-poll.py "$W/sim" "$W/sp.bin" "$W/poll" "$W/ws.hdv" "$ROOT"
# A2-1122: the tmpfs-disabled path (4 banks) must boot to msh and run the
# smoke script; 8 banks is the tmpfs-on control.
echo "== workstation: tmpfs-disabled 4-bank boot (A2-1122) =="
timeout 1200 python3 -I -B scripts/check-a21122-banks.py "$W/sim" "$W/sp.bin" "$W/ws.hdv" "$W" "$ROOT"
echo "test-direct-workstation: PASS"
