#!/usr/bin/env bash
# build-direct-workstation-image.sh [--out FILE] [--cmdline TEXT] -- A2-882:
# the ProDOS-free maux workstation card, 16 MiB of Minix v2:
#   a2boot and the direct kernel (build-direct-minix-image.sh)
#   /bin   the patched maux release tools, then the 84 lab tools of the
#          playground card and the classic //e tools over them
#   /etc   rc, rc.conf, motd, passwd, group, doas.conf, hosts, inetd.conf
#   users  root (password "root") and apple, uid 1000 (password "apple"); the
#          console still boots to root's msh. /tmp is 1777, /root 0700,
#          the guest user's home directory is theirs, su, passwd and doas
#          are set-user-ID root,
#          login, chpasswd, adduser, deluser, bye, shutdown, mount, umount
#          and fsck are root's alone (A2-893, A2-1070)
#   /usr   the release manual pages and license/attribution docs
#          (/usr/share/doc/wozix, with LICENSES/ and upstream/)
# It boots to /bin/msh. Needs os/maux/build.sh patched to have run.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
# Guest account home inside the image (image content, not a host path);
# overridable for a differently-named guest user.
GUEST_USER="${A2_GUEST_USER:-apple}"
GUEST_HOME="/home/$GUEST_USER"
OUT="$ROOT/build/disks/maux-direct-workstation.hdv"
CMDLINE=
REBUILD=
STAMP_SHA=
STAMP_UTC=
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT=$2; shift 2 ;;
        --cmdline) CMDLINE=$2; shift 2 ;;
        --stamp-sha) STAMP_SHA=$2; shift 2 ;;   # A2-1335, default HEAD
        --stamp-utc) STAMP_UTC=$2; shift 2 ;;   # A2-1335, default now/SOURCE_DATE_EPOCH
        --rebuild) REBUILD=--rebuild; shift ;;   # A2-1191: no stage reuse
        *) echo "usage: $0 [--out FILE] [--cmdline TEXT] [--stamp-sha HEX] [--stamp-utc UTC] [--rebuild]" >&2; exit 2 ;;
    esac
done
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/card-summary.sh"
stage_preflight_env "$ROOT" || exit 1

# A2-3933/A2-3927 feedback: fail closed when third_party/src/maux-patched was
# seeded from another checkout and its build outputs no longer match this
# worktree's patch stack. Already-fresh builds only read a tiny stamp file.
MAUX_TREE="$ROOT/third_party/src/maux-patched"
if ! python3 -I -B "$ROOT/scripts/patched-build-freshness.py" \
    --root "$ROOT" --patched "$MAUX_TREE" --check; then
    echo "workstation: stale third_party/src/maux-patched build; run os/maux/build.sh patched first" >&2
    exit 1
fi

# --- required-caller check (extracted by test-harness-failfast-host.sh) ---
# A2-1441 (A2-1429 feedback): a tool-list edit must not silently drop a
# required /bin caller.  REQUIRED_CALLERS are always required in the
# populated tools tree; sha256sum is required only when it was actually
# built (build/bin/maux-llvm/sha256sum.bin exists non-empty).
# A2-1526: the Step-B callers are crtblank (the mshwrap blanker execs
# /bin/crtblank) and mshwrap (staged as /bin/msh too); a list edit used
# to be able to drop either while the card still built.
REQUIRED_CALLERS="cogsfetch httpget rand timesync host crtblank mshwrap"
check_required_callers() {  # $1 = populated tools dir, $2 = build bin dir
    local dir=$1 bindir=${2:-} t missing=""
    [ -n "$dir" ] && [ -d "$dir" ] || {
        echo "workstation: required-caller check needs a tools dir (got '$dir')" >&2; return 2; }
    for t in $REQUIRED_CALLERS; do
        [ -s "$dir/$t" ] || missing="$missing $t"
    done
    if [ -n "$bindir" ] && [ -s "$bindir/sha256sum.bin" ] && [ ! -s "$dir/sha256sum" ]; then
        missing="$missing sha256sum"
    fi
    if [ -n "$missing" ]; then
        echo "workstation: missing required /bin caller(s):$missing (in $dir)" >&2
        return 1
    fi
    return 0
}
# --- end required-caller check ---
# --- os-image license staging (A2-4392) ---
# Minix v2 NameLen is 30 bytes (cmd/a2minix/minix.go NameLen; mkfs -n 30).
OS_DOC_NAMELEN=30

# Deterministic crisp image basename <= Minix v2 NameLen. Names that fit are
# preserved; longer LICENSES basenames keep a readable stem plus an 8-hex
# hash suffix derived from the original basename (so staging is stable).
minix_doc_name() {
    local name=$1 ext= stem hash keep
    if [ "${#name}" -le "$OS_DOC_NAMELEN" ]; then
        printf '%s' "$name"
        return 0
    fi
    case "$name" in
        *.txt) ext=.txt; stem=${name%.txt} ;;
        *) stem=$name ;;
    esac
    hash=$(printf '%s' "$name" | sha256sum | cut -c1-8)
    keep=$((OS_DOC_NAMELEN - ${#ext} - 9))
    printf '%s_%s%s' "${stem:0:$keep}" "$hash" "$ext"
}

# stage_os_image_licenses ROOT DEST [EPOCH]
# Stage deterministic license/attribution files under DEST (host staging tree
# for /usr/share/doc/wozix). Missing optional files are skipped; EPOCH (or
# SOURCE_DATE_EPOCH, default 0 matching a2minix's deterministic default) sets
# the mtime. All files are 0644 and dirs 0755; source order is LC_ALL=C sorted.
stage_os_image_licenses() {
    local root=$1 dest=$2 epoch=${3:-${SOURCE_DATE_EPOCH:-0}}
    local src base name dst count rel src_rel
    case "$epoch" in
        ''|*[!0-9]*)
            echo "workstation: license staging epoch must be a non-negative integer (got '$epoch')" >&2
            return 2 ;;
    esac
    if [ "${#epoch}" -gt 10 ] || [ "$((10#$epoch))" -gt 4294967295 ]; then
        echo "workstation: license staging epoch out of 32-bit range (got '$epoch')" >&2
        return 2
    fi
    epoch=$((10#$epoch))
    mkdir -p "$dest"
    chmod 0755 "$dest"

    # Root project license/notices (future public layout); optional here.
    for src in "$root/LICENSE" "$root/THIRD_PARTY_NOTICES.md"; do
        [ -f "$src" ] || continue
        base=${src##*/}
        name=$(minix_doc_name "$base")
        [ "${#name}" -le "$OS_DOC_NAMELEN" ] || {
            echo "workstation: license image name too long: '$name'" >&2; return 2; }
        dst="$dest/$name"
        cp -f "$src" "$dst"
        chmod 0644 "$dst"
        touch -d "@$epoch" "$dst"
    done

    # Root LICENSES/*.txt and LICENSES/upstream/*.txt, flattened into
    # LICENSES/ in LC_ALL=C sorted order (names >30 bytes get a crisp hash).
    if [ -d "$root/LICENSES" ]; then
        while IFS= read -r src; do
            [ -n "$src" ] || continue
            base=${src##*/}
            name=$(minix_doc_name "$base")
            dst="$dest/LICENSES/$name"
            mkdir -p "$dest/LICENSES"
            [ ! -e "$dst" ] || {
                echo "workstation: duplicate license image name: '$name'" >&2; return 1; }
            cp -f "$src" "$dst"
            chmod 0644 "$dst"
            touch -d "@$epoch" "$dst"
        done < <(find "$root/LICENSES" -maxdepth 1 -type f -name '*.txt' -print | LC_ALL=C sort)
        if [ -d "$root/LICENSES/upstream" ]; then
            while IFS= read -r src; do
                [ -n "$src" ] || continue
                base=${src##*/}
                name=$(minix_doc_name "$base")
                dst="$dest/LICENSES/$name"
                if [ -e "$dst" ]; then
                    name=$(minix_doc_name "up-$base")
                    dst="$dest/LICENSES/$name"
                    [ ! -e "$dst" ] || {
                        echo "workstation: duplicate upstream license image name: '$name'" >&2; return 1; }
                fi
                mkdir -p "$dest/LICENSES"
                cp -f "$src" "$dst"
                chmod 0644 "$dst"
                touch -d "@$epoch" "$dst"
            done < <(find "$root/LICENSES/upstream" -maxdepth 1 -type f -name '*.txt' -print | LC_ALL=C sort)
        fi
    fi

    # Always stage pinned upstream license/attribution copies available in a
    # private checkout too, even before top-level LICENSE/NOTICES land.
    for src_rel in \
        third_party/src/sbase/LICENSE:sbase-LICENSE \
        third_party/src/maux/LICENSE:maux-LICENSE \
        third_party/src/maux/docs/man/CALDERA-LICENSE:maux-CALDERA-LICENSE \
        third_party/src/maux/docs/man/BSD-LICENSE:maux-BSD-LICENSE \
        ports/sbase/README.md:sbase-README.md \
        third_party/decoders/lzsa/LICENSE:lzsa-LICENSE \
        third_party/decoders/zx02/LICENSE:zx02-LICENSE
    do
        rel=${src_rel%%:*}
        base=${src_rel#*:}
        src="$root/$rel"
        [ -f "$src" ] || continue
        name=$(minix_doc_name "$base")
        dst="$dest/upstream/$name"
        mkdir -p "$dest/upstream"
        [ ! -e "$dst" ] || {
            echo "workstation: duplicate upstream attribution image name: '$name'" >&2; return 1; }
        cp -f "$src" "$dst"
        chmod 0644 "$dst"
        touch -d "@$epoch" "$dst"
    done

    # A2-4393: required verbatim Caldera and Berkeley manual-page
    # acknowledgements, always present in both private and public images.
    dst="$dest/ACKNOWLEDGEMENTS.txt"
    printf '%s\n%s\n' \
        'This product includes software developed or owned by Caldera International, Inc.' \
        'This product includes software developed by the University of California, Berkeley and its contributors.' \
        >"$dst"
    chmod 0644 "$dst"
    touch -d "@$epoch" "$dst"

    # Normalize staged dirs and count everything for a deterministic build log.
    find "$dest" -type d -exec chmod 0755 {} +
    find "$dest" -type d -exec touch -d "@$epoch" {} +
    count=$(find "$dest" -type f | wc -l)
    echo "  os-image license docs staged: $count file(s) in /usr/share/doc/wozix"
}
# --- end os-image license staging (A2-4392) ---
export PYTHONDONTWRITEBYTECODE=1
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

# the playground card's tool set is the one list of "all the tools"
TOOLS=$(sed -n 's/^TOOLS="\(.*\)"$/\1/p' scripts/build-playground-card.sh)
[ "$(echo $TOOLS | wc -w)" -ge 83 ] || { echo "no tool list" >&2; exit 1; }
# A2-1592: append-only, one group per line.  A single literal assignment
# was rewritten wholesale by A2-1573 (adding wpuctl) and silently dropped
# a2mux, so the image shipped without /bin/a2mux.  Keep every change an
# append and never replace the whole value; test-harness-failfast-host.sh
# checks the critical names are still staged.
CLASSIC="stty mem peek poke getty a2mux who w login su passwd chpasswd"
CLASSIC="$CLASSIC credtest sesstest settime resvtest lattest write wall"
CLASSIC="$CLASSIC mesg a2xterm dos33cp prodoscp fatcp w5100ctl cogsctl"
CLASSIC="$CLASSIC cogsbench cogsfetch sha256sum mshwrap wpuctl"
CLASSIC="$CLASSIC nice renice"            # A2-1619
# A2-3092/A2-3093: promote the maux 65C02 ported sbase tools over the
# native apps/maux release binaries (65C02 Port & Command Promotion Standard):
# wc/cut/paste (A2-3092) and the LF/CR/CRLF-safe tail (A2-3093).  Native release
# /bin/cat stays unchanged (byte-exact raw copier + EISDIR already; A2-3356
# SIZE-01 keeps its 1,861 B instead of growing it to an 11 KB sbase port).
SBASE_PORTS="wc cut paste tail"
# A2-3321/A2-3474/A2-3617: retain the patched maux release tools in both
# image paths (nl/expand/unexpand LF/CR/CRLF from A2-3321, grep line
# endings + directory refusal from A2-3474, tsort LF token delimiters
# from A2-3617).
NATIVE_TEXT_TOOLS="nl expand unexpand grep tsort"
W="$ROOT/build/workstation"
rm -rf "$W"
mkdir -p "$W/tools" "$W/etc" "$ROOT/build/disks"
# A2-4392: deterministic image license docs mtime (SOURCE_DATE_EPOCH; 0 when
# unset, matching a2minix's deterministic default).
OS_DOC_MTIME="${SOURCE_DATE_EPOCH:-0}"
case "$OS_DOC_MTIME" in
    ''|*[!0-9]*) echo "build-direct-workstation: bad SOURCE_DATE_EPOCH" >&2; exit 1 ;;
esac
if [ "${#OS_DOC_MTIME}" -gt 10 ] || [ "$((10#$OS_DOC_MTIME))" -gt 4294967295 ]; then
    echo "build-direct-workstation: bad SOURCE_DATE_EPOCH" >&2; exit 1
fi
OS_DOC_MTIME=$((10#$OS_DOC_MTIME))

echo "== $(echo $TOOLS $CLASSIC | wc -w) tools, -j$(stage_jobs) =="
stage_make_tools $TOOLS $CLASSIC >"$W/tools.log" 2>&1 || {
    tail -30 "$W/tools.log"; exit 1; }
for t in $TOOLS $CLASSIC; do
    cp "build/bin/maux-llvm/$t.bin" "$W/tools/$t"
done
# A2-3092/A2-3093: build the promoted sbase PORTS_SBASE tools in one parallel make
# (they share libutil.a; stage_make_tools already built libmaux/crt0) and
# stage them over the release /bin.
sbase_targets=()
for t in $SBASE_PORTS; do
    sbase_targets+=("$ROOT/build/bin/ports/$t.bin")
done
make -C "$ROOT" -j"$(stage_jobs)" -Otarget "${sbase_targets[@]}" \
    >>"$W/tools.log" 2>&1 || {
    tail -30 "$W/tools.log"; exit 1; }
for t in $SBASE_PORTS; do
    [ -s "build/bin/ports/$t.bin" ] ||
        { echo "workstation: missing sbase port $t" >&2; exit 1; }
    cp "build/bin/ports/$t.bin" "$W/tools/$t"
done
echo "  sbase ports staged: $SBASE_PORTS"
# A2-3321: verify the patched native release tools are built before importing play.po.
for t in $NATIVE_TEXT_TOOLS; do
    native="$ROOT/third_party/src/maux-patched/build/$t.bin"
    [ -s "$native" ] || { echo "workstation: missing native $t" >&2; exit 1; }
done
# A2-1494: /bin/msh is the console wrapper; the real shell is staged
# beside it as /bin/msh.real (the wrapper passes through to it for any
# argument or non-console session, and relays at the local console).
# A2-1521: re-wired after the kernel PTY slave-inherit fix.
cp "build/bin/maux-llvm/msh.bin" "$W/tools/msh.real"
cp "build/bin/maux-llvm/mshwrap.bin" "$W/tools/msh"
# The shared list supplies both serial stacks. Keep a list edit from
# silently dropping one while still meeting the tool count above.
for t in netd pppnetd service ifconfig route nslookup ping nc httpget; do
    [ -s "$W/tools/$t" ] || { echo "workstation: missing /bin/$t" >&2; exit 1; }
done
# A2-1441: required-caller presence in the populated tree (incl. the CoGS
# Step B callers), plus sha256sum when built. Fails the build, not a boot.
check_required_callers "$W/tools" "$ROOT/build/bin/maux-llvm" || exit 1
echo "  required callers present: $REQUIRED_CALLERS"
# The two peers run on the host. Keep them beside this checkout's card.
stage_make tools/a2netgw "$ROOT/build/tools/a2slipd" >>"$W/tools.log" 2>&1 ||
    { tail -30 "$W/tools.log"; exit 1; }

# plain text: the lab tools and msh read it as it is
cp etc/hosts etc/hostname etc/inetd.conf etc/route.conf etc/resolv.conf etc/profile "$W/etc/"
# A2-1814: /etc/profile sets the interactive PS1 read by the
# /bin/msh wrapper; staged here like the other plain-text /etc files.
# A2-1637: /etc/timezone is written below from the rc.conf TZ= value, so
# the key and the runtime file cannot drift at build time.

# A2-1335: /etc/wozix-release -- the one build identity uname reads.
# The format is the ROCK-62 contract: 40 lower-case hex git SHA, one
# space, then a UTC timestamp.  SOURCE_DATE_EPOCH keeps the image
# byte-reproducible when a gate builds it twice.
[ -n "$STAMP_SHA" ] || STAMP_SHA=$(git rev-parse --verify HEAD)
if [ -z "$STAMP_UTC" ]; then
    if [ -n "${SOURCE_DATE_EPOCH:-}" ]; then
        STAMP_UTC=$(date -u -d "@$SOURCE_DATE_EPOCH" +%Y-%m-%dT%H:%M:%SZ) ||
            { echo "build-direct-workstation: bad SOURCE_DATE_EPOCH" >&2; exit 1; }
    else
        STAMP_UTC=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    fi
fi
printf '%s\n' "$STAMP_SHA" | grep -Eq '^[0-9a-f]{40}$' ||
    { echo "build-direct-workstation: stamp SHA must be 40 lower-case hex" >&2; exit 1; }
printf '%s\n' "$STAMP_UTC" | grep -Eq '^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$' ||
    { echo "build-direct-workstation: stamp UTC must be YYYY-MM-DDTHH:MM:SSZ" >&2; exit 1; }
printf '%s %s\n' "$STAMP_SHA" "$STAMP_UTC" >"$W/etc/wozix-release"
# A2-3092/A2-3335/A2-3356: /etc/bin-manifest.txt -- machine-readable registry
# rows for all four promoted sbase binaries (wc/cut/paste/tail) that replace
# the native release /bin tools.  The hashes/sizes are from the built port
# outputs; the post-build check below reads the shipped /bin members and
# manifest back from the finished image and proves every row matches
# byte-for-byte.
SBASE_VERSION="c546c3a5724c81cee9a11d816a38ccdf17472129 + lab patches through 0013"
SBASE_TOOLCHAIN="llvm-mos-repaired LLVM 24.0.0git mos-common-clang"
printf '# name\tsource\tversion\tbuild\tsha256\tbytes\ttoolchain\n' >"$W/etc/bin-manifest.txt"
for t in wc cut paste tail; do
    f="$ROOT/build/bin/ports/$t.bin"
    [ -s "$f" ] || {
        echo "workstation: missing sbase port $f for manifest" >&2
        exit 1
    }
    case "$t" in
        wc) extra="libutil-oz, raw fd I/O, LF/CR/CRLF decode"; patch=0013-maux-wc-cut-paste-raw-io.patch ;;
        cut) extra="libutil-oz, raw fd I/O, 4 KiB line cap"; patch=0013-maux-wc-cut-paste-raw-io.patch ;;
        paste) extra="libutil-oz, raw fd I/O, 4 KiB per-source line cap"; patch=0013-maux-wc-cut-paste-raw-io.patch ;;
        tail) extra="libutil-oz, LF/CR/CRLF decode, 0x4800 B retained-window cap"; patch=0011-tail-cat-maux-conformance.patch ;;
        *) echo "workstation: no manifest metadata for $t" >&2; exit 1 ;;
    esac
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$t" \
        "third_party/src/sbase/$t.c + ports/sbase/patches/$patch ($extra)" \
        "sbase $SBASE_VERSION" \
        "make -Oz -ffunction-sections -fdata-sections via PORTS_SBASE (build/bin/ports/$t.bin)" \
        "$(sha256sum "$f" | cut -d' ' -f1)" \
        "$(stat -c %s "$f")" \
        "$SBASE_TOOLCHAIN" >>"$W/etc/bin-manifest.txt"
done
# A2-3119: /etc/bin-manifest.txt -- machine-readable /bin registry for the
# promoted LF-safe native tools (name, source, version, build, sha256,
# bytes, toolchain). Hashes come from the patched maux build outputs this
# card layers in as native text tools; the build fails closed if
# any output is missing (run os/maux/build.sh patched first).
for t in sort uniq $NATIVE_TEXT_TOOLS; do
    case "$t" in
        sort|uniq) patch=0043; version="a6cc1a2bc86aa0fae728cc4eeeb2b55efbed5912 + 43 lab patches" ;;
        grep) patch=0045; version="599db109a251b7e774198aaeadbb632b77592975 + lab patches through 0045 (A2-3474)" ;;
        tsort) patch=0047; version="599db109a251b7e774198aaeadbb632b77592975 + lab patches through 0047 (A2-3617)" ;;
        *) patch=0044; version="599db109a251b7e774198aaeadbb632b77592975 + lab patches through 0044" ;;
    esac
    f="$ROOT/third_party/src/maux-patched/build/$t.bin"
    [ -s "$f" ] || { echo "workstation: manifest source missing: $f" >&2; exit 1; }
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$t" \
        "third_party/src/maux-patched (patch $patch)" \
        "$version" \
        "Merlin32 (os/maux/build.sh patched)" \
        "$(sha256sum "$f" | cut -d' ' -f1)" "$(wc -c <"$f")" \
        "Merlin32 (maux-patched build)" >>"$W/etc/bin-manifest.txt"
done
# A2-3199: machine-readable manifest rows for the native assembly
# /bin/echo and /bin/printf shipped from the patched maux play.po.
# Bar 1 of the 65C02 promotion standard: name -> source, version,
# build, sha256, bytes, toolchain, recorded on the card itself.  The
# post-build check below proves the bytes in /bin are exactly the
# patched maux-patched build outputs named here.
MAUX_NPATCH=$(ls "$ROOT"/third_party/patches/maux/*.patch | wc -l)
for t in echo printf; do
    [ -s "$MAUX_TREE/build/$t.bin" ] || {
        echo "workstation: missing patched maux build/$t.bin (run os/maux/build.sh patched)" >&2
        exit 1
    }
done
printf 'echo\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "third_party/src/maux-patched/src/bin/echo.s (+liba argv,print,stdio,stdiofl,string,syscalls,libabss)" \
    "maux 1.0 (599db109) + $MAUX_NPATCH lab patches" \
    "Merlin32 v1.1.10 via os/maux/build.sh patched (play.po)" \
    "$(sha256sum "$MAUX_TREE/build/echo.bin" | cut -d' ' -f1)" \
    "$(stat -c %s "$MAUX_TREE/build/echo.bin")" \
    "Merlin32 6502 asm" >>"$W/etc/bin-manifest.txt"
printf 'printf\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "third_party/src/maux-patched/src/bin/{printf,printffmt,printfnum,printfcnv}.s (+liba argv,num,print,stdio,stdiofl,string,syscalls,libabss)" \
    "maux 1.0 (599db109) + $MAUX_NPATCH lab patches (A2-3199 0044 wide fields)" \
    "Merlin32 v1.1.10 via os/maux/build.sh patched (play.po)" \
    "$(sha256sum "$MAUX_TREE/build/printf.bin" | cut -d' ' -f1)" \
    "$(stat -c %s "$MAUX_TREE/build/printf.bin")" \
    "Merlin32 6502 asm" >>"$W/etc/bin-manifest.txt"
# name:hash:uid:gid:gecos:dir:shell. The hashes are scripts/a2pw.py's, with
# fixed salts so the card is the same every build.
ROOT_HASH=$(python3 -I scripts/a2pw.py hash 'rT.0' root)
APPLE_HASH=$(python3 -I scripts/a2pw.py hash 'aP.1' apple)
cat >"$W/etc/passwd" <<PW
# /etc/passwd -- name:hash:uid:gid:gecos:dir:shell. A hash is \$ and 15 characters
# (apps/maux/pwhash.h); * or x is a locked account; empty, no password.
# Change one with passwd (yours) or chpasswd (root's).
root:$ROOT_HASH:0:0:Super User:/root:/bin/msh
bin:*:1:1:System Binaries:/bin:/bin/false
apple:$APPLE_HASH:1000:100:Apple User:$GUEST_HOME:/bin/msh
PW
cat >"$W/etc/group" <<'GR'
# /etc/group -- name:password:gid:members
root:x:0:
bin:x:1:
wheel:x:10:apple
users:x:100:apple
GR
# A2-1070: the default doas policy -- apple is in wheel and root is named,
# so either may doas after typing their own password. maux has one id per
# process, so a set-user-ID doas cannot tell who ran it; nopass would trust
# $LOGNAME, and this card does not use it. First matching rule wins.
cat >"$W/etc/doas.conf" <<'DOAS'
# /etc/doas.conf -- first matching rule wins; anything else is denied.
permit :wheel
permit root
DOAS
cat >"$W/etc/rc.conf" <<'RC'
DEFAULT_RUNLEVEL=2
VIDMODE=
# A2-1494: CRT auto-blank after this many idle seconds at the local
# console prompt (0 disables; invalid -> 300).  Read by the /bin/msh
# wrapper; $CRTBLANK_TIMEOUT overrides it.
CRTBLANK_TIMEOUT=300
ENABLE_DMESG=NO
# A2-1361: set the wall clock from the A2CoGS card's NTP time at boot.
# The probe is read-only and a missing card is a fast, clean no-op.
ENABLE_TIMESYNC=YES
TIMESYNC_COGS=YES
TIMESYNC_HOST=
# A2-1246: AUTO keeps the level-2 preset and starts inetd at boot when
# the machine has >= 8 probed banks AND a socket chip (Uthernet II), so a
# 4 MB RamWorks workstation gets the /etc/inetd.conf port-23 shell. NO
# turns it off everywhere.
ENABLE_INETD=AUTO
ENABLE_CROND=NO
ENABLE_NETD=NO
ENABLE_GETTY=AUTO
GETTY_ARGS="9600 8n1"
SYSLOG_HOST=
# A2-1385: YES makes service(1) write /var/run/boot.verbose at boot, so
# /etc/rc sources /etc/rc.verbose (console and /var/log/boot.log); NO is
# the terse default.
BOOT_VERBOSE=NO
# P6.8: boot-time dirty-superblock policy (0 kernel bytes). The kernel
# already warns when "/" was not unmounted cleanly at mount; FSCK_ON_DIRTY=YES
# adds an /etc/rc check of FSCK_IMAGE (read-only, or fsck -p when
# FSCK_AUTO_REPAIR=YES). Off by default: a clean boot is silent.
FSCK_ON_DIRTY=NO
FSCK_AUTO_REPAIR=NO
FSCK_IMAGE=/mnt/MINIX
# A2-1616: NO keeps the dev/bench auto-msh$ console, serial getty and
# port-23 telnet shell; YES runs /bin/login (name + password) on all
# three. Read by /bin/msh (the console wrapper), getty and inetd.
LOGIN_REQUIRED=NO
# A2-1637: system timezone.  date/ls -l/w/logger/crond read $TZ, then
# /etc/timezone, then UTC.  This key seeds /etc/timezone at build time;
# `tzset SPEC` rewrites the file at runtime and /etc/rc exports it.
TZ=UTC
RC
# A2-1637: seed /etc/timezone from the TZ= just written (tzset owns it after
# the first boot).
TZVAL=$(sed -n 's/^TZ=//p' "$W/etc/rc.conf" | head -n1)
printf '%s\n' "${TZVAL:-UTC}" >"$W/etc/timezone"
cat >"$W/etc/fstab" <<'FSTAB'
# /etc/fstab -- mounts offered to `mount -a` at boot (A2-1391).
# <device> <mount point> <type> <options>; noauto skips an entry.
# The kernel mounts "/" itself; its row here is a no-op for `mount -a`.
# The slot is the lab card's SmartPort slot (lsslot names it at boot).
/dev/s7d1  /  minix2  rw
#/dev/s7d2  /mnt  minix2  rw
#/dev/s7d3  /home  minix2  rw
FSTAB
cat >"$W/etc/rc" <<'RC'
# /etc/rc -- direct boot (A2-882). The kernel has reported the hardware; this
# reports what is started, to the screen and to /var/log/dmesg.
# A2-1385: BOOT_VERBOSE=YES in /etc/rc.conf makes service(1) write
# /var/run/boot.verbose; the extra bring-up pass then comes from
# /etc/rc.verbose, so a terse boot keeps this script's size and timing.
ok() { echo "[ OK ] $*"; echo "[ OK ] $*" >>/var/log/dmesg; }
warn() { echo "[WARN] $*"; echo "[WARN] $*" >>/var/log/dmesg; }
fail() { echo "[FAIL] $*"; echo "[FAIL] $*" >>/var/log/dmesg; }
rm -rf /tmp/* /var/run/*
ok "Cleared /tmp and /var/run"
# A2-1637: export the system timezone so interactive shells and every
# program they run inherit it; /etc/timezone is what tzset writes.
if [ -r /etc/timezone ]; then
    TZ=$(cat /etc/timezone)
    [ -n "$TZ" ] && export TZ
fi
# P6.8: opt-in dirty-superblock hook (FSCK_ON_DIRTY / FSCK_AUTO_REPAIR /
# FSCK_IMAGE in /etc/rc.conf). The kernel reports a "/" that was not
# unmounted cleanly at mount time; `service fsck` (C, in /bin/service)
# checks FSCK_IMAGE read-only, or preens it with `fsck -p` when asked.
# Silent and inert unless FSCK_ON_DIRTY=YES, so a clean boot is unchanged.
# The policy lives in service(1) rather than in shell so the one-pass
# rc.conf parse stays in C -- an awk/read loop here measured tens of
# millions of cycles of extra boot and shifted the fixed-cycle serial
# tests.
service fsck || warn "dirty volume: run fsck -p (or set FSCK_AUTO_REPAIR=YES)"
mount -a || warn "mounting /etc/fstab"
# P4.2: the Buddy Holly boot chime. Silent and instant when slot 4 is
# empty, and skipped when /boot/cmdline (which chime reads itself) says
# nochime; the kernel's timer probe uses the same card, so there is
# nothing to start.
chime
if service boot; then ok "Services (/etc/rc.conf)"; else fail "Services"; fi
# A2-1385: the verbose pass (runlevel, daemons/PIDs, routes, drivers) is a
# separate sourced file: only a verbose boot loads it.
if [ -r /var/run/boot.verbose ]; then . /etc/rc.verbose; fi
motd
RC
cat >"$W/etc/rc.verbose" <<'RCV'
# /etc/rc.verbose -- A2-1385: the BOOT_VERBOSE=YES bring-up pass, sourced by
# /etc/rc when /var/run/boot.verbose exists (written by `service boot`).
# lg() prints one line to the console/dmesg through ok() and appends it to
# /var/log/boot.log; the raw tables (routes, drivers) are mirrored too. Every
# line is under 78 columns.
cat /var/log/dmesg >/var/log/boot.log
lg() { l="$1"; ok "$l"; echo "[ OK ] $l" >>/var/log/boot.log; }
r=$(service runlevel)
lg "$r"
for s in inetd crond netd getty httpd gopherd; do
    p=""
    if [ -r /tmp/$s.pid ]; then read p < /tmp/$s.pid; fi
    if [ -n "$p" ]; then lg "$s pid $p"; else lg "$s off"; fi
done
lg "Routes (/etc/route.conf)"
route show
route show >>/var/log/boot.log
lg "Drivers (/var/log/dmesg)"
rgrep -E '^\[ OK \] Driver' /var/log/dmesg
rgrep -E '^\[ OK \] Driver' /var/log/dmesg >>/var/log/boot.log
if rgrep -q 'TIMESYNC_COGS=YES' /etc/rc.conf 2>/dev/null; then
    lg "timesync: CoGS NTP"
fi
RCV
cat >"$W/etc/motd" <<'MOTD'

Wozix on Minix v2, booted directly: no ProDOS.
TAB completes commands and file names. "ls /bin" lists the tools.
"dmesg" shows the boot log; "bye" reboots.

MOTD
# motd is also read with cat: maux text (high bit, CR) shows right both ways
python3 -I - "$W/etc/motd" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
open(sys.argv[1], 'wb').write(bytes(0x8D if c == 10 else c | 0x80 for c in data))
PY

# A2-4392: deterministic license/attribution staging tree for /usr/share/doc/wozix.
stage_os_image_licenses "$ROOT" "$W/usr/share/doc/wozix" "$OS_DOC_MTIME"

# A2-929: the boot-time micro-drivers, in /lib/drv
scripts/build-direct-drivers.sh "$W/drv" >"$W/drv.log"
args=(--out "$OUT" --tools "$W/tools" --etc "$W/etc" --drv "$W/drv" --usr
      --tmpfs --zones 16384 --inodes 1024 --mkdir /root --mkdir /usr/log
      --mkdir /usr/pkg --mkdir "$(dirname "$GUEST_HOME")" --mkdir "$GUEST_HOME")
[ -z "$CMDLINE" ] || args+=(--cmdline "$CMDLINE")
[ -z "$REBUILD" ] || args+=("$REBUILD")
scripts/build-direct-minix-image.sh "${args[@]}"
# A2-894: the //e's usual verbs exist as hard links (one inode, two names, so
# nothing drifts and no extra zone is spent): halt -> shutdown, reboot -> bye.
# Made before the modes below: the inode is root's 0700 under both names.
A2M="$ROOT/build/tools/a2minix"
# A2-4392: populate the staged license/attribution docs into the volume;
# populate writes deterministic uid 0, 0644 files and SOURCE_DATE_EPOCH mtime.
"$A2M" populate "$OUT" "$W/usr" --dest /usr --mode 0644 --uid 0 --mtime "$OS_DOC_MTIME" >/dev/null
"$A2M" ln "$OUT" /bin/shutdown /bin/halt
"$A2M" ln "$OUT" /bin/bye /bin/reboot
"$A2M" ls -l "$OUT" /bin | grep -E ' (halt|reboot)$'

# A2-1075: the live guestbook on the persistent Minix volume (Bank 58 holds
# /tmp and /var/run; this file is on the disk, world-writable so any user's
# httpd can append to it).  /var already exists in the base volume, so the
# mkdir is best-effort and then the seed is placed.
"$A2M" mkdir "$OUT" /var/www 2>/dev/null || true
printf 'Wozix: welcome -- sign the guestbook at /guestbook\n' >"$W/guestbook.seed"
"$A2M" put "$OUT" "$W/guestbook.seed" /var/www/guestbook.txt --mode 0666
rm -f "$W/guestbook.seed"
# A2-1768: the A2CoGS offload A/B bench (source it on the guest, or drive it
# from the host with scripts/bench-cogs-offload-ab.py over telnet).
"$A2M" put "$OUT" scripts/cogs-ab-bench.msh /root/cogs-ab-bench.msh --mode 0644

# who owns what (A2-893); a tool's gid is its load address, so only chmod
"$A2M" chmod "$OUT" /tmp 1777
"$A2M" chmod "$OUT" /root 0700
"$A2M" chown "$OUT" "$GUEST_HOME" 1000 100
"$A2M" chmod "$OUT" "$GUEST_HOME" 0755
"$A2M" chmod "$OUT" /bin/su 4755
"$A2M" chmod "$OUT" /bin/passwd 4755
"$A2M" chmod "$OUT" /bin/mesg 4755
"$A2M" chmod "$OUT" /bin/login 0700
"$A2M" chmod "$OUT" /bin/chpasswd 0700
# A2-1070: doas is set-user-ID root; the account editors are root's alone
"$A2M" chmod "$OUT" /bin/doas 4755
for t in adduser deluser; do "$A2M" chmod "$OUT" /bin/$t 0700; done
for t in bye shutdown mount umount fsck; do "$A2M" chmod "$OUT" /bin/$t 0700; done
echo "tools in /bin: $("$A2M" ls "$OUT" /bin | wc -l)"
# A2-1441: the populated tree is not enough -- prove the callers landed
# in the image's /bin too (same fail-fast contract, before any boot).
# A2-1457: capture the listing first -- piping into `grep -q` under
# pipefail turns a successful early match into a SIGPIPE failure.
bin_listing=$("$A2M" ls -l "$OUT" /bin)
for t in $REQUIRED_CALLERS; do
    grep -Eq " ${t}\$" <<<"$bin_listing" ||
        { echo "workstation: required caller /bin/$t missing from the image" >&2; exit 1; }
done
echo "  required callers present in image /bin: $REQUIRED_CALLERS"
# A2-3092/A2-3335/A2-3356: the promoted sbase wc/cut/paste/tail replaced the
# release /bin members; prove every one landed with its built bytes AND that
# /etc/bin-manifest.txt read back from the image carries the matching
# name/sha256/bytes row.
# A2-3199: prove the shipped /bin/echo and /bin/printf are byte-identical
# to the patched maux-patched build outputs named in /etc/bin-manifest.txt.
"$A2M" cat "$OUT" /etc/bin-manifest.txt >"$W/etc/bin-manifest.readback" ||
    { echo "workstation: cannot read /etc/bin-manifest.txt from image" >&2; exit 1; }
manifest_header=$(head -n 1 "$W/etc/bin-manifest.readback")
[ "$manifest_header" = "$(printf '# name\tsource\tversion\tbuild\tsha256\tbytes\ttoolchain')" ] ||
    { echo "workstation: bad /etc/bin-manifest.txt header" >&2; exit 1; }
manifest_rows=$(awk 'NR > 1 && NF { n++ } END { print n + 0 }' "$W/etc/bin-manifest.readback")
# Sbase PORTS_SBASE rows plus patched native sort/uniq, text tools, grep,
# tsort and echo/printf rows (A2-3119 + A2-3199 + A2-3321 + A2-3474 +
# A2-3617).
manifest_want=$(( $(echo $SBASE_PORTS $NATIVE_TEXT_TOOLS | wc -w) + 2 + 2 ))
[ "$manifest_rows" -eq "$manifest_want" ] ||
    { echo "workstation: expected $manifest_want manifest rows, got $manifest_rows" >&2; exit 1; }
for t in $SBASE_PORTS; do
    grep -Eq " ${t}\$" <<<"$bin_listing" ||
        { echo "workstation: sbase port /bin/$t missing from the image" >&2; exit 1; }
    "$A2M" cat "$OUT" "/bin/$t" >"$W/$t.shipped"
    cmp -s "$W/$t.shipped" "build/bin/ports/$t.bin" ||
        { echo "workstation: /bin/$t differs from build/bin/ports/$t.bin" >&2; exit 1; }
    rowcount=$(awk -F '\t' -v t="$t" '$1 == t { n++; if (NF != 7) bad=1 } END { if (bad) print "bad"; else print n + 0 }' "$W/etc/bin-manifest.readback")
    [ "$rowcount" = "1" ] ||
        { echo "workstation: bad /etc/bin-manifest.txt row for $t ($rowcount)" >&2; exit 1; }
    msha=$(awk -F '\t' -v t="$t" '$1 == t { print $5 }' "$W/etc/bin-manifest.readback")
    mbytes=$(awk -F '\t' -v t="$t" '$1 == t { print $6 }' "$W/etc/bin-manifest.readback")
    asha=$(sha256sum "$W/$t.shipped" | cut -d' ' -f1)
    abytes=$(stat -c %s "$W/$t.shipped")
    [ "$msha" = "$asha" ] && [ "$mbytes" = "$abytes" ] ||
        { echo "workstation: manifest row for $t does not match shipped /bin/$t (manifest $mbytes:$msha, shipped $abytes:$asha)" >&2; exit 1; }
    echo "  bin-manifest: $(awk -F '\t' -v t="$t" '$1 == t { print }' "$W/etc/bin-manifest.readback")"
done
echo "  sbase ports present in image /bin and manifest-verified: $SBASE_PORTS"
# Verify the patched native tools against the shipped /bin bytes.
for t in sort uniq $NATIVE_TEXT_TOOLS; do
    grep -Eq " ${t}\$" <<<"$bin_listing" ||
        { echo "workstation: native /bin/$t missing from the image" >&2; exit 1; }
    "$A2M" cat "$OUT" "/bin/$t" >"$W/$t.shipped"
    cmp -s "$W/$t.shipped" "$ROOT/third_party/src/maux-patched/build/$t.bin" ||
        { echo "workstation: /bin/$t differs from maux-patched build/$t.bin" >&2; exit 1; }
    rowcount=$(awk -F '\t' -v t="$t" '$1 == t { n++; if (NF != 7) bad=1 } END { if (bad) print "bad"; else print n + 0 }' "$W/etc/bin-manifest.readback")
    [ "$rowcount" = "1" ] ||
        { echo "workstation: bad /etc/bin-manifest.txt row for $t ($rowcount)" >&2; exit 1; }
    msha=$(awk -F '\t' -v t="$t" '$1 == t { print $5 }' "$W/etc/bin-manifest.readback")
    mbytes=$(awk -F '\t' -v t="$t" '$1 == t { print $6 }' "$W/etc/bin-manifest.readback")
    asha=$(sha256sum "$W/$t.shipped" | cut -d' ' -f1)
    abytes=$(stat -c %s "$W/$t.shipped")
    [ "$msha" = "$asha" ] && [ "$mbytes" = "$abytes" ] ||
        { echo "workstation: manifest row for $t does not match shipped /bin/$t (manifest $mbytes:$msha, shipped $abytes:$asha)" >&2; exit 1; }
    echo "  bin-manifest: $(awk -F '\t' -v t="$t" '$1 == t { print }' "$W/etc/bin-manifest.readback")"
done
# A2-3199: prove the shipped /bin/echo and /bin/printf are byte-identical
# to the patched maux-patched build outputs named in /etc/bin-manifest.txt.
for t in echo printf; do
    "$A2M" cat "$OUT" "/bin/$t" > "$W/$t.shipped"
    cmp -s "$W/$t.shipped" "$MAUX_TREE/build/$t.bin" || {
        echo "workstation: shipped /bin/$t differs from patched maux build/$t.bin" >&2
        exit 1
    }
    rowcount=$(awk -F '\t' -v t="$t" '$1 == t { n++; if (NF != 7) bad=1 } END { if (bad) print "bad"; else print n + 0 }' "$W/etc/bin-manifest.readback")
    [ "$rowcount" = "1" ] ||
        { echo "workstation: bad /etc/bin-manifest.txt row for $t ($rowcount)" >&2; exit 1; }
    msha=$(awk -F '\t' -v t="$t" '$1 == t { print $5 }' "$W/etc/bin-manifest.readback")
    mbytes=$(awk -F '\t' -v t="$t" '$1 == t { print $6 }' "$W/etc/bin-manifest.readback")
    asha=$(sha256sum "$W/$t.shipped" | cut -d' ' -f1)
    abytes=$(stat -c %s "$W/$t.shipped")
    [ "$msha" = "$asha" ] && [ "$mbytes" = "$abytes" ] ||
        { echo "workstation: manifest row for $t does not match shipped /bin/$t (manifest $mbytes:$msha, shipped $abytes:$asha)" >&2; exit 1; }
    echo "  bin-manifest: $(awk -F '\t' -v t="$t" '$1 == t { print }' "$W/etc/bin-manifest.readback")"
done
echo "  shipped echo/printf match patched maux-patched builds; manifest rows present (A2-3199)"
"$A2M" cat "$OUT" /etc/bin-manifest.txt | cmp -s - "$W/etc/bin-manifest.txt" ||
    { echo "workstation: /etc/bin-manifest.txt differs from staging" >&2; exit 1; }
# A2-3093 bar 1 + A2-3123: deterministic machine-readable /bin manifest beside
# the finished card (read back from the image bytes, not the staging tree).
python3 -I -B scripts/write-bin-manifest.py --image "$OUT" \
    --manifest "${OUT}.bin-manifest.json" --git-sha "$STAMP_SHA" \
    --native-tools $NATIVE_TEXT_TOOLS
cp "${OUT}.bin-manifest.json" "${OUT%.*}.manifest.json"
echo "  /bin manifest: ${OUT}.bin-manifest.json (${OUT%.*}.manifest.json)"
# CB-11 (A2-1582): the FINAL card line, after every hardlink/chmod/seed --
# the mid-flow hash table above is intermediate (A2-1534).
card_summary_line "$OUT"
