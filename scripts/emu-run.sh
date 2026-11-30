#!/usr/bin/env bash
# Run one headless MAME session against a disk image and collect results.
#
#   emu-run.sh -i IMAGE.po -o OUTDIR [-p PROFILE] [-f FRAMES] [-k KEYS] [-t SECONDS]
#              [-m START:LEN,...] [-e A2_VAR=VALUE]... [-N none|host] [-P PORT]
# -N host is only for profiles whose bitbanger connects to a 127.0.0.1
# listener on the host (MAME opens no listening sockets itself).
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
network=none port="" cname="" speed="" gdbport=""
while (($#)); do
  case "$1" in
    -i) img=$2; shift 2 ;;
    -o) out=$2; shift 2 ;;
    -p) profile=$2; shift 2 ;;
    -f) frames=$2; shift 2 ;;
    -k) keys=$2; shift 2 ;;
    -t) secs=$2; shift 2 ;;
    -m) memdumps=$2; shift 2 ;;
    -e) extra_env+=(-e "$2"); shift 2 ;;   # harness env, e.g. -e A2_CAPS=off -e A2_KEY_DELAY=900
    -N) network=$2; shift 2 ;;              # docker network: none (default) or host (live serial socket)
    -P) port=$2; shift 2 ;;                 # substituted for @PORT@ in the profile
    -n) cname=$2; shift 2 ;;                # docker container name
    -T) speed=$2; shift 2 ;;                # throttle at N x real time (live sessions)
    -G) gdbport=$2; shift 2 ;;              # MAME gdbstub on 127.0.0.1:PORT (needs -N host); CPU halts at reset
    *) echo "emu-run: unknown arg $1" >&2; exit 2 ;;
  esac
done
[[ -n $img && -n $out ]] || { echo "usage: emu-run.sh -i IMAGE -o OUTDIR" >&2; exit 2; }
[[ -f $ROOT/emulator/mame/profiles/$profile ]] || { echo "emu-run: no profile $profile" >&2; exit 2; }

rm -rf "$out"
mkdir -p "$out"
rel() { realpath --relative-to="$ROOT" "$1"; }
# MAME writes to hard-disk images in place; run on a scratch copy so the
# published/built image is never modified (and is never mounted twice).
hdv="$out/disk.hdv"
cp "$img" "$hdv"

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
if [[ " ${extra_env[*]} " == *" A2_SSC_IRQ=on "* ]]; then
  cat >"$cfgdir/apple2ee.cfg" <<'CFG'
<?xml version="1.0"?>
<mameconfig version="10">
    <system name="apple2ee">
        <input>
            <port tag=":sl2:ssc:DSWX" type="DIPSWITCH" mask="4" defvalue="4" value="0" />
        </input>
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
name_args=()
[[ -n $cname ]] && name_args=(--name "$cname")
timeout $((secs + 30)) docker run --rm "${name_args[@]}" --network "$network" -u "$(id -u):$(id -g)" -e HOME=/tmp \
  -e A2_OUT="/work/$(rel "$out")" -e A2_FRAMES="$frames" -e A2_KEYS="$keys" \
  -e A2_MEMDUMPS="$memdumps" "${extra_env[@]}" \
  -v "$ROOT:/work" -w /work "$MAME_IMAGE" \
  mame apple2ee -rompath "$ROMPATH" "${debugargs[@]}" "${slots[@]}" -hard "$(rel "$hdv")" \
    -video none -sound none "${timing[@]}" -skip_gameinfo -nomouse -cfg_directory "$(rel "$cfgdir")" -snapview native -snapsize 560x192 \
    -seconds_to_run "$secs" -snapshot_directory "$(rel "$out")" -snapname snap \
    -autoboot_script emulator/mame/harness.lua >"$out/mame.log" 2>&1
rc=$?
set -e
png=$(find "$out" -name '*.png' | head -1)
[[ -n $png && $png != "$out/snap.png" ]] && mv "$png" "$out/snap.png"
find "$out" -mindepth 1 -type d -empty -delete
if [[ ! -f $out/result.json ]]; then
  echo "emu-run: harness produced no result (mame rc=$rc); see $out/mame.log" >&2
  exit 1
fi
