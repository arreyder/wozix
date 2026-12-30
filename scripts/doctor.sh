#!/usr/bin/env bash
# Check every prerequisite and report what works today.
# Human table on stdout; JSON in build/reports/doctor.json.
# Exit 0 when the ROM-free build+test path is usable.
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="$ROOT/toolchains/.install"
source "$ROOT/toolchains/versions.lock"
mkdir -p "$ROOT/build/reports"
json=() ok_core=1

row() { # name status(ok|missing|warn|blocked) detail core(0/1)
  printf '%-22s %-8s %s\n' "$1" "$2" "$3"
  local d=${3//\\/\\\\}; d=${d//\"/\\\"}
  json+=("{\"check\":\"$1\",\"status\":\"$2\",\"detail\":\"$d\"}")
  if [[ $4 == 1 && $2 != ok ]]; then ok_core=0; fi
  return 0
}
ver() { "$@" 2>&1 | head -1; }

printf '%-22s %-8s %s\n' CHECK STATUS DETAIL
[[ -x $TC/cc65/bin/cl65 ]] && row cc65 ok "$(ver "$TC/cc65/bin/cc65" --version) (pin ${CC65_COMMIT:0:10})" 1 || row cc65 missing "make bootstrap" 1
[[ -x $TC/llvm-mos/bin/mos-clang ]] && row llvm-mos ok "SDK $LLVM_MOS_VERSION, $(ver "$TC/llvm-mos/bin/mos-clang" --version)" 1 || row llvm-mos missing "make bootstrap" 1
[[ -x $TC/bin/acx ]] && row applecommander ok "$("$TC/bin/acx" --version 2>&1 | head -1) (acx $ACX_VERSION)" 1 || row applecommander missing "make bootstrap" 1
[[ -x $TC/bin/tnfsd ]] && row tnfsd ok "$("$TC/bin/tnfsd" -v 2>&1) + bind patch (pin ${TNFSD_COMMIT:0:10})" 0 || row tnfsd missing "make bootstrap" 0
[[ -f $ROOT/toolchains/.src/ii-pix/data/rgb24_to_cam16ucs.npy ]] && row ii-pix ok "pin ${IIPIX_COMMIT:0:10}, tables precomputed" 0 || row ii-pix missing "scripts/bootstrap.sh iipix" 0
command -v go >/dev/null && row go ok "$(go version | cut -d' ' -f3)" 1 || row go missing "install Go >= 1.25" 1
command -v gcc >/dev/null && row host-cc ok "$(ver gcc --version)" 1 || row host-cc missing "needed for host oracle" 1
if docker info >/dev/null 2>&1; then
  if docker image inspect apple2-lab:dev >/dev/null 2>&1; then
    row mame ok "$(docker run --rm apple2-lab:dev mame -version 2>/dev/null | head -1) in apple2-lab:dev" 0
  else row mame missing "make container" 0; fi
else row docker missing "docker not usable by this user" 0; fi
[[ -f $ROOT/third_party/cache/ProDOS_2_4_3.po ]] && row prodos ok "2.4.3 (pinned sha256)" 1 || row prodos missing "make third-party" 1
[[ -f $ROOT/third_party/cache/maux-1.0.po ]] && row maux-image ok "v1.0 release (pinned sha256)" 0 || row maux-image missing "make third-party" 0
[[ -x $TC/maux-tools/bin/merlin32 && -x $TC/maux-tools/bin/acme ]] && row maux-tools ok "merlin32 1.1.10, ACME 0.97" 0 || row maux-tools missing "os/maux/build.sh tools" 0
if [[ -x $ROOT/build/tools/a2rom ]]; then
  if (cd "$ROOT" && build/tools/a2rom status >/dev/null 2>&1); then
    row roms ok "apple2ee set verified (SSC/Disk II PROMs: dump pending)" 0
  else row roms blocked "make roms (see docs/references/roms.md)" 0; fi
fi
[[ -e /dev/ttyUSB0 ]] && row serial ok "/dev/ttyUSB0 present" 0 || row serial warn "no /dev/ttyUSB0 (hardware not attached)" 0
[[ -e /dev/video0 ]] && row video-capture ok "/dev/video0 present" 0 || row video-capture warn "no /dev/video0 (capture not attached)" 0

( IFS=,; printf '{"core_ok":%s,"checks":[%s]}\n' "$([[ $ok_core == 1 ]] && echo true || echo false)" "${json[*]}" ) >"$ROOT/build/reports/doctor.json"
echo
[[ $ok_core == 1 ]] && echo "core build/test path: OK" || echo "core build/test path: INCOMPLETE"
exit $((1 - ok_core))
