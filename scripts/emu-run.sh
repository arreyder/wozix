#!/usr/bin/env bash
# Run one headless MAME session against a disk image and collect results.
#
#   emu-run.sh -i IMAGE.po -o OUTDIR [-p PROFILE] [-f FRAMES] [-k KEYS] [-t SECONDS]
#              [-m START:LEN,...] [-e A2_VAR=VALUE]... [-N none|host] [-P PORT]
# --expect-sha256 <sha> (or $A2_EXPECT_SHA256) hashes -i before any
# Docker/MAME launch and aborts (<1 s) on mismatch (HF-01, A2-1387);
# --preflight-only exits right after that check (HOST tests, 0 boots).
# -N host is only for profiles whose bitbanger connects to a 127.0.0.1
# listener on the host (MAME opens no listening sockets itself).
# -U adds a Uthernet (CS8900A) in slot 3 on a private TAP network inside
# the container (container side 203.0.113.1/24; the guest is expected at
# 203.0.113.2): the container starts as root only to create its own TAP
# (CAP_NET_ADMIN in its own network namespace, nothing on the host), then
# runs MAME as the calling user. While MAME runs the container probes the
# guest (scripts/net-probe.sh): OUTDIR/ping.txt (ICMP), OUTDIR/tcp.txt
# (TCP connect to port 80, retried until it succeeds), OUTDIR/http.txt (a
# GET / over that connection and the reply), OUTDIR/tap.pcap (every frame, via build/tools/a2pcap), OUTDIR/tap.txt (TAP
# counters). Run throttled
# (-T): unthrottled, the guest's minutes pass in seconds of real time and
# the probes never get a chance.
#
# PROFILE names a file in emulator/mame/profiles/ (default: target), which
# holds the MAME slot arguments. Outputs (see emulator/mame/harness.lua):
#   OUTDIR/result.json  OUTDIR/screen.txt  OUTDIR/snap.png  OUTDIR/mame.log
# Profiles may use @OUT@ for per-run paths. MAME_ROMPATH overrides the
# rompath (';'-separated, relative to the repo root).
# Exit status: 0 if MAME ran and the harness wrote result.json.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
img="" out="" profile="target" frames=600 keys="" secs=120 memdumps=""
extra_env=()
direct_env=()
direct=0
[[ ${A2_EMU_DIRECT:-0} == 1 ]] && direct=1
network=none port="" cname="" speed="" gdbport="" uthernet=0 driver=apple2ee
expect_sha="${A2_EXPECT_SHA256:-}" preflight_only=0
while (($#)); do
  case "$1" in
    -i) img=$2; shift 2 ;;
    -d) driver=$2; shift 2 ;;              # apple2e (NMOS) or apple2ee (CMOS)
    -o) out=$2; shift 2 ;;
    -p) profile=$2; shift 2 ;;
    -f) frames=$2; shift 2 ;;
    -k) keys=$2; shift 2 ;;
    -t) secs=$2; shift 2 ;;
    -m) memdumps=$2; shift 2 ;;
    -e) extra_env+=(-e "$2"); direct_env+=("$2"); shift 2 ;;   # harness env, e.g. -e A2_CAPS=off -e A2_KEY_DELAY=900
    -N) network=$2; shift 2 ;;              # docker network: none (default) or host (live serial socket)
    -P) port=$2; shift 2 ;;                 # substituted for @PORT@ in the profile
    -n) cname=$2; shift 2 ;;                # docker container name
    -T) speed=$2; shift 2 ;;                # throttle at N x real time (live sessions)
    -U) uthernet=1; shift ;;                # Uthernet in slot 3 on a container-private TAP network
    -G) gdbport=$2; shift 2 ;;              # MAME gdbstub on 127.0.0.1:PORT (needs -N host); CPU halts at reset
    --expect-sha256) expect_sha=$2; shift 2 ;;
    --preflight-only) preflight_only=1; shift ;;
    *) echo "emu-run: unknown arg $1" >&2; exit 2 ;;
  esac
done
[[ -n $out && ( -n $img || $profile == live-nmos || $profile == stock-nmos || $profile == wire-nmos ) ]] || { echo "usage: emu-run.sh -i IMAGE -o OUTDIR" >&2; exit 2; }
[[ $driver == apple2e || $driver == apple2ee ]] || { echo "emu-run: unsupported driver $driver" >&2; exit 2; }
[[ -f $ROOT/emulator/mame/profiles/$profile ]] || { echo "emu-run: no profile $profile" >&2; exit 2; }
use_direct=0
if ((direct)) && ((uthernet == 0)); then use_direct=1; fi

# A2-467: docker run mounts $ROOT at /work, so the disk image and the output
# dir must resolve under $ROOT; a /tmp path is unreachable inside the container
# (MAME exits 4 with no useful diagnostic). Fail closed before touching the
# filesystem or calling Docker, so a bad invocation costs nothing.
for p in "$img" "$out"; do
  [[ -n $p ]] || continue
  case "$(realpath -m --relative-to="$ROOT" "$p")" in
    ""|"."|..*|/*) echo "emu-run: -i/-o paths must reside under \$ROOT (e.g. build/emu/...) for Docker /work mount" >&2; exit 2 ;;
  esac
done

# HF-01 (A2-1387): fail fast on a stale/wrong card BEFORE wiping $out or
# launching Docker/MAME -- a full boot to discover a pin mismatch costs
# 10+ minutes. Runs on the caller's image, not the scratch copy.
if [[ -n $expect_sha ]]; then
  [[ -n $img && -f $img ]] || { echo "emu-run: --expect-sha256 requires an existing -i IMAGE" >&2; exit 2; }
  [[ $expect_sha =~ ^[0-9a-fA-F]{64}$ ]] || { echo "emu-run: --expect-sha256 must be 64 hex chars, got '$expect_sha'" >&2; exit 2; }
  actual_sha=$(sha256sum -- "$img" | cut -d' ' -f1)
  if [[ ${actual_sha,,} != ${expect_sha,,} ]]; then
    echo "emu-run: sha256 mismatch (HF-01): expected $expect_sha actual $actual_sha image $img" >&2
    exit 1
  fi
  echo "emu-run: sha256 preflight PASS $actual_sha"
fi
# CB-11 (A2-1582): resolve/validate the romset BEFORE wiping $out or
# launching Docker.  A worktree's `$(dirname "$ROOT")` is the worktrees
# directory, so the old implicit default lost the shared main-checkout
# set and MAME failed after the container had started.  An explicitly set
# MAME_ROMPATH/A2_MAME_ROMS is validated fail-fast; otherwise a usable
# shared set is adopted when one exists (a real run with no set at all is
# still refused before Docker).
. "$ROOT/scripts/lib/emu-roms.sh"
if [[ -n ${MAME_ROMPATH:-} || -n ${A2_MAME_ROMS:-} ]]; then
  if [[ -z ${MAME_ROMPATH:-} ]]; then
    MAME_ROMPATH=$(a2_mame_roms_require "$ROOT" emu-run) || exit 2
  fi
  rom_ok=0
  while IFS= read -r _entry; do
    [[ -n $_entry ]] || continue
    _dir=$_entry
    [[ $_dir = /* ]] || _dir=$ROOT/$_dir
    [[ -f $_dir/$driver/342-0303-a.e8 ]] && rom_ok=1
  done < <(printf '%s\n' "$MAME_ROMPATH" | tr ';' '\n')
  if ((!rom_ok)); then
    echo "emu-run: MAME_ROMPATH '$MAME_ROMPATH' has no usable $driver romset under $ROOT (need $driver/342-0303-a.e8; CB-11: set A2_MAME_ROMS or stage a set under build/roms/mame)" >&2
    exit 2
  fi
  export MAME_ROMPATH
elif romdir=$(a2_mame_roms_dir "$ROOT"); then
  MAME_ROMPATH=$(realpath --relative-to="$ROOT" "$romdir")
  export MAME_ROMPATH
elif ((!preflight_only)); then
  echo "emu-run: no usable $driver romset found (CB-11); set A2_MAME_ROMS or stage a set under build/roms/mame; candidates: $ROOT/roms/mame, $ROOT/build/roms/mame, a sibling/main-checkout roms/mame (see scripts/lib/emu-roms.sh)" >&2
  exit 2
fi
((preflight_only)) && exit 0

rm -rf "$out"
mkdir -p "$out"
rel() { realpath --relative-to="$ROOT" "$1"; }
# MAME writes to hard-disk images in place; run on a scratch copy so the
# published/built image is never modified (and is never mounted twice).
media=()
if [[ -n $img ]]; then
  hdv="$out/disk.hdv"
  cp "$img" "$hdv"
  media=(-hard "$(rel "$hdv")")
fi

mapfile -t slots < <(grep -v '^\s*#' "$ROOT/emulator/mame/profiles/$profile" | tr -s ' \n' '\n' | sed '/^$/d')
for i in "${!slots[@]}"; do
  [[ ${slots[$i]} == '""' ]] && slots[$i]=""
  slots[$i]=${slots[$i]//@OUT@/$(rel "$out")}   # per-run paths (e.g. serial capture)
  slots[$i]=${slots[$i]//@PORT@/$port}
done
ROMPATH="${MAME_ROMPATH:-roms/mame}"
# Per-run MAME config dir. A2_SSC_IRQ=on sets the Super Serial Card's
# Interrupts jumper (default Off) BEFORE power-on: the card latches it at
# reset, so changing it later from Lua has no effect.
cfgdir="$out/cfg"
mkdir -p "$cfgdir"
# -U: MAME leaves network cards unattached (interface -1) unless the
# machine cfg selects an adapter; 0 is the TUN/TAP provider's only one.
cfg_input="" cfg_net=""
if [[ " ${extra_env[*]} " == *" A2_SSC_IRQ=on "* ]]; then
  cfg_input='        <input>
            <port tag=":sl2:ssc:DSWX" type="DIPSWITCH" mask="4" defvalue="4" value="0" />
        </input>'
fi
if ((uthernet)); then
  cfg_net='        <network>
            <device tag=":sl3:uthernet:cs8900a" interface="0" mac="00:0e:3a:12:34:56" />
        </network>'
fi
if [[ -n $cfg_input$cfg_net ]]; then
  cat >"$cfgdir/$driver.cfg" <<CFG
<?xml version="1.0"?>
<mameconfig version="10">
    <system name="$driver">
$cfg_input
$cfg_net
    </system>
</mameconfig>
CFG
fi
timing=(-nothrottle)
debugargs=()
[[ " ${extra_env[*]} " == *" A2_PROFILE="* ]] && debugargs=(-debug -debugger none)
if [[ -n ${gdbport:-} ]]; then
  [[ $network == host ]] || { echo "emu-run: -G needs -N host" >&2; exit 2; }
  debugargs=(-debug -debugger gdbstub -debugger_host 127.0.0.1 -debugger_port "$gdbport")
fi
[[ -n $speed ]] && timing=(-throttle -speed "$speed")

MAME_IMAGE="${MAME_IMAGE:-apple2-lab:dev}"
set +e
[[ $network == none || $network == host ]] || { echo "emu-run: network must be none or host" >&2; exit 2; }
# A2-875: always named, so a caller (or we, below) can stop exactly this one.
cname=${cname:-a2emu-$$-$(date +%s)}
name_args=(--name "$cname")
mamecmd=(mame "$driver" -rompath "$ROMPATH" "${debugargs[@]}" "${slots[@]}" "${media[@]}"
  -video none -sound none "${timing[@]}" -skip_gameinfo -nomouse -cfg_directory "$(rel "$cfgdir")" -snapview native -snapsize 560x192
  -seconds_to_run "$secs" -snapshot_directory "$(rel "$out")" -snapname snap
  -autoboot_script emulator/mame/harness.lua)
userargs=(-u "$(id -u):$(id -g)")
netargs=()
if ((uthernet)); then
  [[ $network == none ]] || { echo "emu-run: -U needs -N none" >&2; exit 2; }
  uid=$(id -u) gid=$(id -g)
  tap="tap-mess-$uid-0"         # the name MAME's taptun provider opens
  mamecmd+=(-sl3 uthernet -networkprovider taptun)
  userargs=()
  netargs=(--cap-add NET_ADMIN --device /dev/net/tun)
  printf -v quoted '%q ' "${mamecmd[@]}"
  wrapper="set -e
ip tuntap add dev $tap mode tap user $uid group $gid
ip addr add 203.0.113.1/24 dev $tap
ip link set $tap up
ip neigh replace 203.0.113.2 lladdr 00:0e:3a:12:34:56 dev $tap nud permanent
bash /work/scripts/net-probe.sh /work/$(rel "$out") $tap ${secs}
exec setpriv --reuid $uid --regid $gid --clear-groups env HOME=/tmp $quoted"
  mamecmd=(sh -c "$wrapper")
  printf '%s\n' "$wrapper" >"$out/wrapper.sh"   # what ran, for debugging
  : >"$out/ping.txt"; : >"$out/tap.txt"; : >"$out/tcp.txt"; : >"$out/http.txt"   # created as the user, appended by root
fi
if ((use_direct)); then
  # A2-2246: native MAME in the current environment (NUC CI apple2-lab:dev
  # has no Docker-in-Docker).  Run from $ROOT so relative -rompath/harness
  # paths match the Docker /work layout; -U (uthernet) falls back to Docker
  # below because its TAP network needs CAP_NET_ADMIN.  Each run gets its
  # own HOME so parallel MAME cases do not share NVRAM.
  mkdir -p "$out/home"
  ( cd "$ROOT" && timeout --kill-after=5 $((secs + 30)) env HOME="$ROOT/$(rel "$out")/home" \
      A2_OUT="$ROOT/$(rel "$out")" A2_FRAMES="$frames" A2_KEYS="$keys" \
      A2_MEMDUMPS="$memdumps" "${direct_env[@]}" \
      "${mamecmd[@]}" ) >"$out/mame.log" 2>&1
  rc=$?
else
  timeout $((secs + 30)) docker run --rm "${name_args[@]}" --network "$network" "${userargs[@]}" "${netargs[@]}" -e HOME=/tmp \
    -e A2_OUT="/work/$(rel "$out")" -e A2_FRAMES="$frames" -e A2_KEYS="$keys" \
    -e A2_MEMDUMPS="$memdumps" "${extra_env[@]}" \
    -v "$ROOT:/work" -w /work "$MAME_IMAGE" \
    "${mamecmd[@]}" >"$out/mame.log" 2>&1
  rc=$?
fi
set -e
# timeout kills the docker client, which can leave MAME running
if ((use_direct == 0)) && [[ $rc == 124 || $rc == 137 ]]; then
  docker rm -f "$cname" >/dev/null 2>&1 || true
fi
png=$(find "$out" -name '*.png' | head -1)
[[ -n $png && $png != "$out/snap.png" ]] && mv "$png" "$out/snap.png"
find "$out" -mindepth 1 -type d -empty -delete
if [[ ! -f $out/result.json ]]; then
  echo "emu-run: harness produced no result (mame rc=$rc); see $out/mame.log" >&2
  exit 1
fi
