#!/bin/sh
# stage-preflight.sh -- shared fresh-checkout preflight for HOST-only stage
# runners (A2-634). Sourced, not executed:
#
#   . "$ROOT/scripts/lib/stage-preflight.sh"
#   stage_preflight_env "$ROOT"          # build/ dir, GOFLAGS, toolchain check
#   stage_make bin/maux-llvm/iotop.bin   # absolute Makefile target
#
# Why it exists: the same class of failure has bitten five times (A2-600,
# A2-601, A2-602, A2-610/A2-612/A2-627, A2-633). A runner that assumes the
# caller's worktree already has build/ dies in the compiler-stamp rule with
# "Directory nonexistent"; a runner that spells a Makefile target relative to
# the repo root can never match, because $(BIN) is absolute
# (ROOT := $(abspath .), Makefile:8,10,40). Both are silent on the machine
# where the runner was written and loud on a fresh checkout.

# stage_preflight_ccache_guard
#   CB-09 (A2-1584): a ccache whose cache dir exists but is not writable
#   (the sandbox's read-only $HOME) failed image/build steps opaquely
#   (A2-1550/A2-1553).  Export CCACHE_DISABLE=1 with a one-line note when
#   the effective cache dir cannot be written; leave a usable ccache alone.
stage_preflight_ccache_guard() {
    [ "${CCACHE_DISABLE:-0}" = 1 ] && return 0
    if [ -n "${CCACHE_DIR:-}" ]; then
        if [ -e "$CCACHE_DIR" ] && [ ! -w "$CCACHE_DIR" ]; then
            export CCACHE_DISABLE=1
            echo "stage-preflight: CCACHE_DIR $CCACHE_DIR is not writable; CCACHE_DISABLE=1" >&2
        elif [ ! -e "$CCACHE_DIR" ] && [ ! -w "$(dirname "$CCACHE_DIR")" ]; then
            export CCACHE_DISABLE=1
            echo "stage-preflight: CCACHE_DIR $CCACHE_DIR is missing and its parent is not writable; CCACHE_DISABLE=1" >&2
        fi
        return 0
    fi
    for _sp_cache in "$HOME/.ccache" "${XDG_CACHE_HOME:-$HOME/.cache}/ccache"; do
        if [ -e "$_sp_cache" ] && [ ! -w "$_sp_cache" ]; then
            export CCACHE_DISABLE=1
            echo "stage-preflight: ccache dir $_sp_cache is not writable; CCACHE_DISABLE=1" >&2
            return 0
        fi
    done
    return 0
}

# stage_preflight_env ROOT
#   Creates build/, exports the GOFLAGS the gate stages use, defaults the Go
#   build/module caches into the ignored build/ tree (the default GOCACHE
#   lives under $HOME, which is read-only in the lab sandbox), links the
#   canonical toolchain install if the gitignored link is absent (A2-701),
#   and fails closed if it still cannot be found. Sets STAGE_PREFLIGHT_ROOT.
stage_preflight_env() {
    STAGE_PREFLIGHT_ROOT=${1:?stage-preflight: repo root required}
    # A2-701: provision the toolchain link ourselves before checking for
    # it. Calling the link helper later was useless (this function failed
    # first on a cold checkout) and every runner had to know the order;
    # linking here makes env-first runners (all current users) just work.
    stage_preflight_link_toolchain "$STAGE_PREFLIGHT_ROOT" || return 1
    STAGE_TOOLCHAINS="$STAGE_PREFLIGHT_ROOT/toolchains/.install"
    export GOFLAGS="${GOFLAGS:--buildvcs=false}"
    export GOCACHE="${GOCACHE:-$STAGE_PREFLIGHT_ROOT/build/gocache}"
    export GOPATH="${GOPATH:-$STAGE_PREFLIGHT_ROOT/build/gopath}"
    # CB-09 (A2-1584): harnesses default TMPDIR into build/tmp but failed
    # when it did not exist (A2-1552); the ccache guard keeps a read-only
    # cache from failing the build opaquely (A2-1550/A2-1553).
    mkdir -p "$STAGE_PREFLIGHT_ROOT/build/reports" "$STAGE_PREFLIGHT_ROOT/build/tmp"
    stage_preflight_ccache_guard
    if [ ! -d "$STAGE_TOOLCHAINS" ]; then
        echo "stage-preflight: $STAGE_TOOLCHAINS missing -- link the toolchain" \
             "(wozix/toolchains/.install) or run the fetch script" >&2
        return 1
    fi
    return 0
}

# stage_preflight_try_link_toolchain DST SRC -- link SRC to DST when DST is
# still absent and SRC is a directory. No-op otherwise.
stage_preflight_try_link_toolchain() {
    [ -n "${2:-}" ] || return 0
    if [ ! -e "$1" ] && [ -d "$2" ]; then
        mkdir -p "$(dirname "$1")"
        ln -sfn "$2" "$1"
    fi
    return 0
}

# stage_preflight_find_lab_root ROOT -- print the first provisioned lab
# checkout that carries third_party/src/maux. A2-3084: no developer-specific
# hardcoded path; prefer explicit A2_LAB_INTEG, the checkout itself, sibling
# wozix beside the worktree, the git common-dir checkout and its
# sibling wozix, then /opt/wozix.
stage_preflight_find_lab_root() {
    _spl_root=${1:?stage_preflight_find_lab_root: ROOT required}
    _spl_cands=""
    [ -n "${A2_LAB_INTEG:-}" ] && _spl_cands="$A2_LAB_INTEG
"
    _spl_cands="${_spl_cands}$_spl_root
$(dirname "$_spl_root")/wozix
$(dirname "$(dirname "$_spl_root")")/wozix
"
    _spl_common=$(git -C "$_spl_root" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
    if [ -n "$_spl_common" ]; then
        _spl_main=$(dirname "$_spl_common")
        _spl_cands="${_spl_cands}$_spl_main
$(dirname "$_spl_main")/wozix
"
    fi
    _spl_cands="${_spl_cands}/opt/wozix
"
    # Prefer a tree with both maux and maux-patched; fall back to one with either.
    _spl_pass=0
    while [ "$_spl_pass" -lt 2 ]; do
        _spl_c=""
        while IFS= read -r _spl_c; do
            [ -n "$_spl_c" ] || continue
            if [ "$_spl_pass" = 0 ]; then
                [ -d "$_spl_c/third_party/src/maux" ] && [ -d "$_spl_c/third_party/src/maux-patched" ] || continue
            else
                [ -d "$_spl_c/third_party/src/maux" ] || [ -d "$_spl_c/third_party/src/maux-patched" ] || continue
            fi
            printf '%s\n' "$_spl_c"; return 0
        done <<EOF
$_spl_cands
EOF
        _spl_pass=$((_spl_pass + 1))
    done
    return 1
}

# stage_preflight_link_toolchain ROOT [TOOLCHAINS]
#   A detached scratch worktree has no toolchains/.install (it is gitignored),
#   so a build there fails with "ca65: No such file or directory". Link the
#   provisioned install in if the link is missing. A2-3084: resolve portable
#   candidates (A2_TOOLCHAINS_SRC, sibling wozix, git main checkout,
#   /opt) instead of a developer-specific default. Idempotent.
stage_preflight_link_toolchain() {
    _sp_root=${1:?stage-preflight: repo root required}
    _sp_dst="$_sp_root/toolchains/.install"
    if [ ! -e "$_sp_dst" ]; then
        if [ -n "${2:-}" ]; then
            stage_preflight_try_link_toolchain "$_sp_dst" "$2"
        else
            stage_preflight_try_link_toolchain "$_sp_dst" "${A2_TOOLCHAINS_SRC:-}"
            stage_preflight_try_link_toolchain "$_sp_dst" "$(dirname "$_sp_root")/wozix/toolchains/.install"
            stage_preflight_try_link_toolchain "$_sp_dst" "$(dirname "$(dirname "$_sp_root")")/wozix/toolchains/.install"
            _sp_common=$(git -C "$_sp_root" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
            if [ -n "$_sp_common" ]; then
                _sp_main=$(dirname "$_sp_common")
                stage_preflight_try_link_toolchain "$_sp_dst" "$_sp_main/toolchains/.install"
                stage_preflight_try_link_toolchain "$_sp_dst" "$(dirname "$_sp_main")/wozix/toolchains/.install"
            fi
            stage_preflight_try_link_toolchain "$_sp_dst" /opt/apple2-toolchains/.install
            stage_preflight_try_link_toolchain "$_sp_dst" /opt/wozix/toolchains/.install
        fi
    fi
    [ -d "$_sp_dst" ] || {
        echo "stage-preflight: no toolchain at $_sp_dst and none to link from (set A2_TOOLCHAINS_SRC or seed toolchains/.install)" >&2
        return 1
    }
    return 0
}

# stage_preflight_build_tools ROOT [TARGET...]
#   A detached scratch worktree has no build/tools/ either: its stages and the
#   VFS e2e stage shell out to a2disk/a2scan, and they fail with a bare
#   "No such file or directory" if the tools are missing. Build them in the
#   scratch (default: the tools the stage runners use). Idempotent.
stage_preflight_build_tools() {
    _sp_root=${1:?stage-preflight: repo root required}
    shift || true
    [ $# -gt 0 ] || set -- tools/a2disk
    _sp_src_root="${STAGE_PREFLIGHT_ROOT:?call stage_preflight_env first}"
    for _sp_t in "$@"; do
        if [ -x "$_sp_root/build/$_sp_t" ]; then continue; fi
        # Build in the caller's tree -- a scratch worktree may predate the tool
        # rules or have its own Makefile without them -- then install the binary
        # into the scratch, which is where its stages look for it.
        if [ ! -x "$_sp_src_root/build/$_sp_t" ]; then
            ( cd "$_sp_src_root" && GOFLAGS="${GOFLAGS:--buildvcs=false}" make "$_sp_src_root/build/$_sp_t" ) ||
                { echo "stage-preflight: cannot build $_sp_t" >&2; return 1; }
        fi
        mkdir -p "$_sp_root/build/$(dirname "$_sp_t")"
        cp -p "$_sp_src_root/build/$_sp_t" "$_sp_root/build/$_sp_t"
    done
    return 0
}

# stage_preflight_seed_cache SRC_ROOT DST_ROOT [FILE...]
#   Copies pinned third-party cache files from a tree that has them into a
#   scratch that does not (a scratch has no third_party/cache). Every sha is
#   checked against the pin in scripts/fetch-third-party.sh before the copy, and
#   the copy is a copy -- never a symlink to another agent's third_party/src
#   (A2-637's isolation finding). Idempotent.
stage_preflight_seed_cache() {
    _sp_src=${1:?stage-preflight: source root required}
    _sp_dst=${2:?stage-preflight: destination root required}
    shift 2
    _sp_pins="$_sp_src/scripts/fetch-third-party.sh"
    [ -f "$_sp_pins" ] || _sp_pins="${STAGE_PREFLIGHT_ROOT:-}/scripts/fetch-third-party.sh"
    [ -f "$_sp_pins" ] || {
        echo "stage-preflight: no fetch-third-party.sh to read pins from" >&2
        return 1
    }
    [ $# -gt 0 ] || set -- ProDOS_2_4_3.po
    for _sp_f in "$@"; do
        _sp_want=$(sed -n "s/^ *\"$_sp_f|.*|\([0-9a-f]\{64\}\)\"$/\1/p" "$_sp_pins" | head -1)
        [ -n "$_sp_want" ] || {
            echo "stage-preflight: $_sp_f is not pinned in $_sp_pins" >&2
            return 1
        }
        if [ -f "$_sp_dst/third_party/cache/$_sp_f" ] &&
            [ "$(sha256sum "$_sp_dst/third_party/cache/$_sp_f" | cut -d' ' -f1)" = "$_sp_want" ]; then
            continue
        fi
        [ -f "$_sp_src/third_party/cache/$_sp_f" ] || {
            echo "stage-preflight: no $_sp_f in $_sp_src/third_party/cache" >&2
            return 1
        }
        _sp_got=$(sha256sum "$_sp_src/third_party/cache/$_sp_f" | cut -d' ' -f1)
        [ "$_sp_got" = "$_sp_want" ] || {
            echo "stage-preflight: $_sp_f sha256 $_sp_got != pin $_sp_want" >&2
            return 1
        }
        mkdir -p "$_sp_dst/third_party/cache"
        cp -p "$_sp_src/third_party/cache/$_sp_f" "$_sp_dst/third_party/cache/$_sp_f"
        echo "stage-preflight: seeded $_sp_f into $_sp_dst (sha256 $_sp_want)"
    done
    return 0
}

# stage_build_b59 B59WT PINFILE LOG
#   Builds B59WT's Bank-59 image through its e2e stage. A2-875: that stage
#   writes the image and then fails assembling its own loader (B59IMG
#   overflows MAIN). The card needs only the image, so a failure is accepted
#   when the image is the one pinned for this patch series; otherwise the
#   image is removed, so a rerun cannot pick it up.
stage_build_b59() {
    _sp_bin="$1/build/m7e2e/bank59_vfs.bin"
    if ( cd "$1" && GOFLAGS=-buildvcs=false bash scripts/test-m7-vfs-e2e.sh --stage-only ) >>"$3" 2>&1; then
        return 0
    fi
    _sp_want=$(cat "$2" 2>/dev/null)
    _sp_got=$(sha256sum "$_sp_bin" 2>/dev/null | cut -d' ' -f1)
    if [ -n "$_sp_want" ] && [ "$_sp_got" = "$_sp_want" ]; then
        echo "stage-preflight: e2e stage failed after writing the pinned Bank-59 image; continuing" >>"$3"
        return 0
    fi
    rm -f "$_sp_bin"
    echo "stage-preflight: Bank-59 build failed and left no pinned image (want ${_sp_want:-<no pin>}, got ${_sp_got:-<none>}; see $3)" >&2
    return 1
}

# stage_make TARGET
#   Runs make with TARGET resolved under the repo's build/ directory, i.e. the
#   absolute spelling $(BIN) demands. One target per call: call it twice for
#   two binaries. Call stage_preflight_env first.
#   A2-640: -C into the root first, so an off-cwd caller cannot silently
#   no-op: without a makefile GNU make treats an existing absolute target
#   as up to date and the script would then validate stale binaries.
#   A2-872: runs in parallel, stage_jobs wide.
stage_make() {
    [ -n "${STAGE_PREFLIGHT_ROOT:-}" ] || {
        echo "stage-preflight: call stage_preflight_env first" >&2
        return 1
    }
    _sp_target=$1
    shift
    make -C "$STAGE_PREFLIGHT_ROOT" -j"$(stage_jobs)" \
        "$STAGE_PREFLIGHT_ROOT/build/$_sp_target" "$@"
}

# stage_preflight_direct_image_hint ROOT -- A2-1571: when the direct-minix
# image metadata (build/direct/maux/build/MAUXPLAY.SYSTEM) is missing, name
# the exact prerequisites instead of letting test-65c02-code.sh --built or
# build-direct-minix-image.sh fail later with a bare "run patched first".
# Hint only: never fails, never builds anything.
stage_preflight_direct_image_hint() {
    _sp_root=${1:?stage_preflight_direct_image_hint: ROOT required}
    _sp_sys="$_sp_root/build/direct/maux/build/MAUXPLAY.SYSTEM"
    if [ ! -f "$_sp_sys" ]; then
        echo "stage-preflight: $_sp_sys missing (fresh worktree?). Prerequisites:" >&2
        echo "  1. seed the pristine pinned clone at third_party/src/maux" >&2
        echo "     (os/maux/build.sh clones maux-os/maux @ 599db109a251b7e774198aaeadbb632b77592975;" >&2
        echo "      an existing canonical clone may be copied there instead)" >&2
        echo "  2. run: bash os/maux/build.sh patched" >&2
        echo "     (applies third_party/patches/maux/*.patch; builds third_party/src/maux-patched/build/play.po)" >&2
        echo "  3. then run the full gate once: sh scripts/test-65c02-code.sh" >&2
        echo "     (--built reuses the image it stages; it does not build one)" >&2
    fi
}

# stage_preflight_seed_maux_tree ROOT [SRCROOT] -- A2-1572: seed
# third_party/src/{maux,maux-patched} under ROOT from SRCROOT (default:
# the nearest provisioned lab checkout via stage_preflight_find_lab_root)
# WITHOUT copying .git metadata, so no dangling .git/worktrees pointers
# into the source tree survive. Idempotent: an existing non-empty
# destination tree is left untouched. Returns non-zero when neither source
# tree exists.
# Mode --git (A2-1573): seed via a real clone + worktree inside ROOT so
# image-build consumers (rev-parse/clone/am) work and no .git pointer
# references SRCROOT; tar mode stays for source-only consumers.
stage_preflight_seed_maux_tree() {
    _sp_root=${1:?stage_preflight_seed_maux_tree: ROOT required}
    if [ -n "${2:-}" ]; then
        _sp_src=$2
    else
        _sp_src=$(stage_preflight_find_lab_root "$_sp_root") || _sp_src=""
    fi
    _sp_mode=${3:-tar}
    [ -n "$_sp_src" ] || {
        echo "stage-preflight: no provisioned lab checkout to seed maux from (set A2_LAB_INTEG or pass SRCROOT)" >&2
        return 1
    }
    _sp_seeded=0
    if [ "$_sp_mode" = "--git" ]; then
        # Real-repo mode for image-build consumers (git rev-parse/clone/am):
        # clone the pristine tree, then worktree-add the patched tree from
        # the destination clone at the source patched tip. Every .git
        # pointer stays inside ROOT; nothing references SRCROOT.
        _sp_from="$_sp_src/third_party/src/maux"
        _sp_to="$_sp_root/third_party/src/maux"
        if [ -d "$_sp_to" ] && [ -n "$(ls -A "$_sp_to" 2>/dev/null)" ]; then
            _sp_seeded=1
        elif [ -d "$_sp_from/.git" ] || [ -f "$_sp_from/.git" ]; then
            mkdir -p "$_sp_root/third_party/src" || return 1
            git clone -q --no-hardlinks "$_sp_from" "$_sp_to" || return 1
            _sp_seeded=1
        fi
        _sp_pfrom="$_sp_src/third_party/src/maux-patched"
        _sp_pto="$_sp_root/third_party/src/maux-patched"
        if [ -d "$_sp_pto" ] && [ -n "$(ls -A "$_sp_pto" 2>/dev/null)" ]; then
            _sp_seeded=1
        elif [ -d "$_sp_to/.git" ] && [ -d "$_sp_pfrom" ]; then
            _sp_tip=$(git -C "$_sp_pfrom" rev-parse HEAD) || return 1
            git -C "$_sp_to" worktree add -q --detach "$_sp_pto" "$_sp_tip" || return 1
            _sp_seeded=1
        elif [ -d "$_sp_pfrom/.git" ] || [ -f "$_sp_pfrom/.git" ]; then
            mkdir -p "$_sp_root/third_party/src" || return 1
            git clone -q --no-hardlinks "$_sp_pfrom" "$_sp_pto" || return 1
            _sp_seeded=1
        fi
        [ "$_sp_seeded" = 1 ]
        return
    fi
    for _sp_t in maux maux-patched; do
        _sp_from="$_sp_src/third_party/src/$_sp_t"
        _sp_to="$_sp_root/third_party/src/$_sp_t"
        if [ -d "$_sp_to" ] && [ -n "$(ls -A "$_sp_to" 2>/dev/null)" ]; then
            continue
        fi
        [ -d "$_sp_from" ] || continue
        mkdir -p "$_sp_to" || return 1
        tar -C "$_sp_from" --exclude=.git -cf - . | tar -C "$_sp_to" -xf - || return 1
        _sp_seeded=1
    done
    [ "$_sp_seeded" = 1 ]
}

# stage_jobs -- parallel make width. A2-875: nproc-4, at least 1 and at most
# 12, so cores stay free for MAME's serial pacing and the terminals.
# A2_MAKE_JOBS overrides.
stage_jobs() {
    [ -n "${A2_MAKE_JOBS:-}" ] && { echo "$A2_MAKE_JOBS"; return; }
    _sp_j=$(($(nproc 2>/dev/null || echo 1) - 4))
    [ "$_sp_j" -ge 1 ] || _sp_j=1
    [ "$_sp_j" -le 12 ] || _sp_j=12
    echo "$_sp_j"
}

# stage_make_tools NAME...
#   Builds build/bin/maux-llvm/NAME.bin for every NAME in one parallel make,
#   after the SDK archive and crt0 every link reads. Fails if any tool fails.
stage_make_tools() {
    [ -n "${STAGE_PREFLIGHT_ROOT:-}" ] || {
        echo "stage-preflight: call stage_preflight_env first" >&2
        return 1
    }
    [ $# -gt 0 ] || { echo "stage-preflight: no tools named" >&2; return 1; }
    make -C "$STAGE_PREFLIGHT_ROOT" -j"$(stage_jobs)" -Otarget \
        "$STAGE_PREFLIGHT_ROOT/build/sdk/maux/libmaux.a" \
        "$STAGE_PREFLIGHT_ROOT/build/sdk/maux/crt0.o" || return 1
    for _sp_t in "$@"; do   # names -> absolute targets, in place
        set -- "$@" "$STAGE_PREFLIGHT_ROOT/build/bin/maux-llvm/$_sp_t.bin"
        shift
    done
    make -C "$STAGE_PREFLIGHT_ROOT" -j"$(stage_jobs)" -Otarget "$@"
}
