#!/usr/bin/env bash
# Play this checkout's direct workstation. The lab launcher still owns
# the default boot and other targets, including the qualified playground.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
mode=
target=
keep=0
die() { echo "play-maux: $*" >&2; exit 1; }
for arg in "$@"; do
    case "$arg" in
        -h|--help)
            cat <<'HELP'
Usage: scripts/play-maux.sh minix-root [--keep] [--netgw | --slip | --ppp]
  --netgw  a2netgw with LAN/Internet access and ping
  --slip   a2slipd peer, then enter "service netd start" in msh
  --ppp    a2slipd PPP peer, then enter "pppnetd -b 9600 -t &" in msh
SLIP_PCAP sets an optional capture file for SLIP or PPP.
Other targets and no arguments use the lab's existing play-maux.sh.
HELP
            exit 0 ;;
        -k|--keep) keep=1 ;;
        --netgw|--slip|--ppp)
            [[ -z $mode || $arg == "$mode" ]] || die "choose one serial peer for slot 2"
            mode=$arg ;;
        -*) die "unknown option $arg" ;;
        *) [[ -z $target ]] || die "choose one target"; target=$arg ;;
    esac
done
if [[ $target != minix-root ]]; then
    [[ $mode != --ppp ]] || die "--ppp requires minix-root"
    exec "$ROOT/../play-maux.sh" "$@"
fi

src="$ROOT/build/disks/maux-direct-workstation.hdv"
[[ -f $src ]] || die "run scripts/build-direct-workstation-image.sh first"
roms="${MAME_ROMS:-$ROOT/roms/mame}"
if [[ ! -d $roms ]]; then
    _common=$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
    [[ -n $_common && -d $(dirname "$_common")/roms/mame ]] && roms="$(dirname "$_common")/roms/mame"
fi
if [[ ! -d $roms ]]; then
    for _d in "$ROOT"/../*/roms/mame; do [[ -d $_d ]] && { roms=$_d; break; }; done
fi
[[ -d $roms ]] || die "set MAME_ROMS to your MAME ROM directory"
work="$ROOT/build/play-maux"
mkdir -p "$work/cfg" "$work/roms/a2ssc"
exec 9>"$work/lock"
flock -n 9 || die "workstation scratch disk in use"
disk="$work/workstation.hdv"
if [[ $keep == 0 || ! -f $disk ]]; then
    cp "$src" "$disk"
    chmod u+w "$disk"
fi
# Same slot-signature stub as the lab launcher.
python3 -I - "$work/roms/a2ssc/341-0065-a.bin" <<'PY'
import sys
rom = bytearray(2048)
rom[0x705], rom[0x707], rom[0x70b], rom[0x70c] = 0x38, 0x18, 1, 0x31
with open(sys.argv[1], 'wb') as f:
    f.write(rom)
PY

container=()
serial=(-sl2 ssc)
if [[ -n ${XAUTHORITY:-} && -f $XAUTHORITY ]]; then
    container+=(-e XAUTHORITY=/tmp/.xauth -v "$XAUTHORITY:/tmp/.xauth:ro")
fi
if [[ -n $mode ]]; then
    peer=a2slipd
    args=(-listen 127.0.0.1:0)
    if [[ $mode == --netgw ]]; then
        peer=a2netgw
        credits=${A2_NETGW_CREDITS:-8}
        [[ $credits =~ ^[1-8]$ ]] || die "A2_NETGW_CREDITS must be 1..8"
        args+=(-max-credit "$credits")
        [[ $credits == 8 ]] || echo "Set NET_REPLY_WINDOW=$credits in the guest to match the gateway window."
        args+=(-v -allow-ping -allow 0.0.0.0/0 -allow ::/0)
        echo "Gateway permits LAN and Internet access. Leave netd and pppnetd stopped."
    else
        [[ -z ${SLIP_PCAP:-} ]] || args+=(-pcap "$SLIP_PCAP")
        if [[ $mode == --ppp ]]; then
            args+=(-ppp)
            echo 'At the msh prompt enter: pppnetd -b 9600 -t &'
        else
            echo 'At the msh prompt enter: service netd start'
        fi
        echo 'Once the link is up, try: ping -c 2 10.77.0.1'
    fi
    [[ -x $ROOT/build/tools/$peer ]] || die "rebuild workstation to install $peer"
    # Let the OS allocate a loopback port. Both Go peers announce their
    # bound address, so no probe has to consume the first serial connection.
    log="$work/$peer.log"
    : >"$log"
    "$ROOT/build/tools/$peer" "${args[@]}" >>"$log" 2>&1 &
    pid=$!
    cleanup() { kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; }
    trap cleanup EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
    port=
    for ((i=0; i<100; i++)); do
        kill -0 "$pid" 2>/dev/null || break
        port=$(sed -nE 's/.*listening on 127\.0\.0\.1:([0-9]+).*/\1/p' "$log")
        [[ -z $port ]] || break
        sleep .05
    done
    if [[ ! $port =~ ^[0-9]+$ ]] || ! kill -0 "$pid" 2>/dev/null; then
        die "$peer failed to start, see $log"
    fi
    container+=(--net=host -e A2_SSC_FOLLOW_BAUD=2 -e A2_SSC_FLOW=2:rts
                -v "$ROOT/emulator/mame/direct-ssc.lua:/direct-ssc.lua:ro")
    serial+=(-sl2:ssc:rs232 null_modem -bitb "socket.127.0.0.1:$port"
             -autoboot_script /direct-ssc.lua)
fi

echo 'Direct Minix workstation. Turn Caps Lock off for msh. Use --keep to reuse this scratch disk.'
docker run --rm -it -u "$(id -u):$(id -g)" -e DISPLAY="${DISPLAY:-:0}" \
    "${container[@]}" -v /tmp/.X11-unix:/tmp/.X11-unix:ro \
    -v "$roms:/roms:ro" -v "$work/roms:/sliproms:ro" -v "$disk:/disk.hdv" -v "$work/cfg:/cfg" \
    apple2-lab:dev mame apple2ee -rompath '/roms;/sliproms' \
    -aux rw3 "${serial[@]}" -sl4 mockingboard -sl6 "" -sl7 a2sd \
    -hard /disk.hdv -cfg_directory /cfg -uimodekey F12 -window -nomaximize \
    -resolution 1120x768 -video soft -nofilter -nomouse -sound none -skip_gameinfo
