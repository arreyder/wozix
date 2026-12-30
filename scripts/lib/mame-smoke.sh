# mame-smoke.sh -- shared one-boot headless MAME smoke helper (A2-1881).
#
# Factored from the A2-1674/A2-1874 harness pattern (see the
# apple2-mame-smoke skill): never scrape transient screen output; stage a
# scratch copy of the image with a guest .msh at /root/<name>, boot once
# with -nothrottle, then read the guest's log off the booted volume.
# A harness re-runs its checks with --check-only (0 boots) via
# mame_smoke_extract.
#
# Source from a harness after ROOT is set and the script has cd'd there:
#
#   . "$ROOT/scripts/lib/mame-smoke.sh"
#   mame_smoke_init "$OUT"                      # $OUT must be under $ROOT
#   mame_smoke_stage "$IMG" scripts/x.msh x.msh
#   mame_smoke_run a2-NNNN-smoke /root/x.msh "$FRAMES" "$WALL" "$KEYS_WAIT"
#   mame_smoke_extract x.log                    # -> "$MS_DIR/guest.log"
#
# Exported for the caller's checks:
#   MS_DIR        per-run boot dir ($OUT/boot)
#   MS_A2MINIX    a2minix tool path
#   MS_IMAGE      source image passed to mame_smoke_stage
#   MS_CONTAINER  container name of the last mame_smoke_run
#   MS_RC         emu-run exit status of the last mame_smoke_run

MS_DIR=""
MS_A2MINIX=""
MS_IMAGE=""
MS_CONTAINER=""
MS_RC=0

# mame_smoke_init OUT_DIR -- build the minix tool, resolve the MAME ROMs
# (cached under OUT_DIR/roms), export MAME_ROMPATH relative to $ROOT.
mame_smoke_init() {
    local out="$1"
    case "$out" in
        "$ROOT"/*) ;;
        *) echo "mame-smoke: --out must be under \$ROOT" >&2; return 2 ;;
    esac
    MS_DIR="$out/boot"
    mkdir -p "$MS_DIR"
    MS_A2MINIX="$ROOT/build/tools/a2minix"
    if [ ! -x "$MS_A2MINIX" ]; then
        mkdir -p "$(dirname "$MS_A2MINIX")"
        GOFLAGS=-buildvcs=false go build -o "$MS_A2MINIX" ./cmd/a2minix || return 1
    fi
    local romsrc="" c
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")"/*/roms/mame; do
        [ -d "$c/apple2ee" ] && { romsrc="$c"; break; }
    done
    # Main checkout via git common dir (no checkout name baked in).
    if [ -z "$romsrc" ]; then
        _ms_common=$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
        [ -n "$_ms_common" ] && [ -d "$(dirname "$_ms_common")/roms/mame/apple2ee" ] && \
            romsrc="$(dirname "$_ms_common")/roms/mame"
    fi
    if [ -z "$romsrc" ]; then
        echo "mame-smoke: no MAME ROMs (apple2ee) found" >&2
        return 1
    fi
    # A2-2246: roms/mame may be a symlink to the NUC read-only /roms mount.
    # Dereference before cp -a so the per-run cache is a real writable copy,
    # not an absolute symlink into /roms.
    romsrc=$(realpath "$romsrc")
    local cached="$out/roms/mame"
    if [ ! -d "$cached/apple2ee" ] ||
       ! cmp -s "$romsrc/apple2ee"/*.chr "$cached/apple2ee"/*.chr 2>/dev/null; then
        mkdir -p "$out/roms"
        rm -rf "$cached"
        cp -a "$romsrc" "$cached"
    fi
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$cached")"
    echo "  roms: $MAME_ROMPATH (from $romsrc)"
}

# mame_smoke_stage IMAGE MSH_SRC GUEST_NAME -- scratch copy + staged script.
mame_smoke_stage() {
    local img="$1" msh="$2" name="$3"
    MS_IMAGE="$img"
    cp "$img" "$MS_DIR/card.hdv" || return 1
    "$MS_A2MINIX" put "$MS_DIR/card.hdv" "$msh" "/root/$name" --mode 0755 \
        >/dev/null || return 1
    "$MS_A2MINIX" cat "$MS_DIR/card.hdv" "/root/$name" >/dev/null 2>&1 ||
        { echo "mame-smoke: staged script unreadable" >&2; return 1; }
    return 0
}

# mame_smoke_run CONTAINER GUEST_SCRIPT FRAMES WALL KEYS_WAIT [SPEED]
# One bounded boot; always removes its own container afterwards.
mame_smoke_run() {
    local cname="$1" script="$2" frames="$3" wall="$4" keys_wait="$5"
    local speed="${6:-}"
    local k=""
    k+=$'\r{w:600}\r{w:600}'
    k+=$'msh '"$script"$'\r{w:'"$keys_wait"'}'
    local args=(-i "$MS_DIR/card.hdv" -o "$MS_DIR/run" -p target -d apple2ee
                -n "$cname" -f "$frames" -t "$wall"
                -e A2_CAPS=off -e A2_KEY_DELAY=600 -e "A2_KEYS=$k")
    [ -n "$speed" ] && args+=(-s "$speed")
    MS_CONTAINER="$cname"
    printf 'MAME_ROMPATH=%q scripts/emu-run.sh' "$MAME_ROMPATH" > "$MS_DIR/run.cmd.txt"
    printf ' %q' "${args[@]}" >> "$MS_DIR/run.cmd.txt"
    printf '\n' >> "$MS_DIR/run.cmd.txt"
    echo "== MAME smoke boot (container $cname) =="
    scripts/emu-run.sh "${args[@]}" > "$MS_DIR/runner.log" 2>&1
    MS_RC=$?
    if [[ ${A2_EMU_DIRECT:-0} != 1 ]] && command -v docker >/dev/null 2>&1; then
        docker rm -f "$cname" >/dev/null 2>&1 || true
    fi
    echo "  emu-run rc=$MS_RC -> $MS_DIR/run/result.json"
    return $MS_RC
}

# mame_smoke_extract GUEST_LOG_NAME -- pull /root/<name> off the booted
# volume, decode the //e high bit + CR line endings into "$MS_DIR/guest.log".
mame_smoke_extract() {
    local guest="$1"
    [ -f "$MS_DIR/run/disk.hdv" ] || { echo "  no booted disk" >&2; return 1; }
    "$MS_A2MINIX" cat "$MS_DIR/run/disk.hdv" "/root/$guest" \
        > "$MS_DIR/guest.raw" 2> "$MS_DIR/guest.log.err" || true
    python3 -c 'import sys; d = bytes(b & 0x7f for b in open(sys.argv[1], "rb").read()); sys.stdout.buffer.write(d.replace(b"\r\n", b"\n").replace(b"\r", b"\n"))' \
        "$MS_DIR/guest.raw" > "$MS_DIR/guest.log" 2>/dev/null || true
    if command -v fsck.minix >/dev/null 2>&1; then
        fsck.minix -f "$MS_DIR/run/disk.hdv" > "$MS_DIR/fsck-minix.log" 2>&1 || true
    fi
    "$MS_A2MINIX" fsck "$MS_DIR/run/disk.hdv" > "$MS_DIR/a2minix-fsck.log" 2>&1 || true
    return 0
}
