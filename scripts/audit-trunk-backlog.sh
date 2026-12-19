#!/usr/bin/env bash
# audit-trunk-backlog.sh -- READ-ONLY trunk-consolidation backlog audit (LAB-REVIEW-2026-12-19 §3.1).
#
# Classifies every live worktree and every branch unmerged into `main` of the
# apple2-lab repository against the consolidated trunk SHAs:
#
#   main, 8c0b6895 (RC5.1 OS roll-up), a79bbd02 (unified A2FPGA),
#   8bb1a0f8 (unified RP2350), 4b39d865 (ROCK-193)
#
# Categories
#   A  clean settled worktree whose HEAD is already merged into (ancestor of)
#      or superseded by (all its commits patch-equivalent to) a consolidated
#      trunk -- safe to prune after owner review.
#   B  dirty worktree (uncommitted/untracked changes) or active in-flight
#      worktree (a live process holds its path as cwd) -- DO NOT touch.
#   C  clean, not merged/superseded: unmerged commits that need preservation
#      or a tag before any pruning.
#   P  protected: the repository's main worktree and the canonical
#      wozix checkout -- never prune, shown outside the A/B/C
#      counts.
#
# This script has NO destructive mode by design: it never runs
# `git worktree remove`, `git branch -d/-D`, `git push`, `git tag`, or a
# cleanup. It only reads git objects, `git status`, and /proc cwds.
#
# Usage:
#   scripts/audit-trunk-backlog.sh [--repo DIR] [--trunks "REF..."]
#       [--deep|--no-deep] [--deep-branches] [--max-cherry N]
#       [--list[=A|B|C|P]] [--json] [--out FILE] [--dry-run] [-h|--help]
#
# Exit: 0 audit completed, 1 usage/repository error.
set -uo pipefail

REPO_DEFAULT="${A2_AUDIT_REPO:-~/wozix}"
TRUNKS_DEFAULT="${A2_AUDIT_TRUNKS:-main 8c0b6895 a79bbd02 8bb1a0f8 4b39d865}"
MAX_CHERRY_DEFAULT="${A2_AUDIT_MAX_CHERRY:-128}"

REPO="$REPO_DEFAULT"
TRUNKS_SPEC="$TRUNKS_DEFAULT"
DEEP=1
DEEP_BRANCHES=0
MAX_CHERRY="$MAX_CHERRY_DEFAULT"
LIST=0
LIST_FILTER=""
JSON=0
OUT=""
declare -a PROTECT=()

usage() {
    cat <<'EOF'
usage: audit-trunk-backlog.sh [options]

Read-only trunk/worktree backlog audit. No deletions, no writes to the repo.

  --repo DIR           repository to audit (default: $A2_AUDIT_REPO or
                       ~/wozix)
  --trunks "REFS..."   consolidated trunk refs (default: main 8c0b6895
                       a79bbd02 8bb1a0f8 4b39d865)
  --deep               also flag patch-equivalent ("folded") tips as A
                       (default on)
  --no-deep            ancestry-only classification for worktrees
  --deep-branches      run the patch-equivalence fold check for branches
                       too (slower; off by default)
  --max-cherry N       skip the cherry fold check when a tip is more than N
                       commits ahead of a trunk (default 128)
  --protect DIR        extra protected worktree path (repeatable)
  --list[=A|B|C|P]     print classified items (all, or one category)
  --json               emit counts as JSON
  --out FILE           also write the report atomically to FILE
  --dry-run            explicit no-op alias for the default read-only audit
  -h, --help           this help

Categories: A safe-to-prune, B do-not-touch, C preserve/tag first,
P protected canonical checkouts (outside A/B/C).
EOF
}

die() { printf 'audit-trunk-backlog: %s\n' "$*" >&2; exit 1; }

while [ $# -gt 0 ]; do
    case "$1" in
        --repo) [ $# -ge 2 ] || die "--repo needs a directory"; REPO=$2; shift 2 ;;
        --trunks) [ $# -ge 2 ] || die "--trunks needs a ref list"; TRUNKS_SPEC=$2; shift 2 ;;
        --deep) DEEP=1; shift ;;
        --no-deep) DEEP=0; shift ;;
        --deep-branches) DEEP_BRANCHES=1; shift ;;
        --max-cherry) [ $# -ge 2 ] || die "--max-cherry needs N"; MAX_CHERRY=$2; shift 2 ;;
        --protect) [ $# -ge 2 ] || die "--protect needs a directory"; PROTECT+=("$2"); shift 2 ;;
        --list) LIST=1; shift ;;
        --list=*) LIST=1; LIST_FILTER=${1#--list=}; shift ;;
        --json) JSON=1; shift ;;
        --out) [ $# -ge 2 ] || die "--out needs a file"; OUT=$2; shift 2 ;;
        --dry-run) shift ;;   # the only mode
        -h|--help) usage; exit 0 ;;
        *) die "unknown argument: $1 (see --help)" ;;
    esac
done

case "$LIST_FILTER" in ""|A|B|C|P) ;; *) die "--list filter must be A, B, C, or P" ;; esac
case "$MAX_CHERRY" in ''|*[!0-9]*) die "--max-cherry must be a non-negative integer" ;; esac

command -v git >/dev/null 2>&1 || die "git is not on PATH"
[ -d "$REPO" ] || die "repository directory not found: $REPO"
git -C "$REPO" rev-parse --git-dir >/dev/null 2>&1 || die "not a git repository: $REPO"

TMP=$(mktemp -d "${TMPDIR:-/tmp}/a2-trunk-audit.XXXXXX") || die "cannot create scratch dir"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT

# ---- resolve trunks -------------------------------------------------------
read -r -a TRUNK_NAMES <<<"$TRUNKS_SPEC"
[ "${#TRUNK_NAMES[@]}" -ge 1 ] || die "empty --trunks list"
declare -a TRUNK_SHAS=()
for name in "${TRUNK_NAMES[@]}"; do
    sha=$(git -C "$REPO" rev-parse --verify -q "${name}^{commit}" 2>/dev/null) \
        || die "trunk ref does not resolve: $name"
    TRUNK_SHAS+=("$sha")
    git -C "$REPO" rev-list "$sha" > "$TMP/reach.$(printf '%s' "$name" | tr '/ ' '__')" 2>/dev/null \
        || die "cannot enumerate commits reachable from $name"
done

# ---- repository context ---------------------------------------------------
MAIN_SHA=$(git -C "$REPO" rev-parse --verify -q 'main^{commit}' 2>/dev/null) || die "no main branch"
REPO_REAL=$(cd "$REPO" && pwd -P)
GEN_UTC=$(date -u '+%Y-%m-%dT%H:%M:%SZ')

# ---- worktrees ------------------------------------------------------------
git -C "$REPO" worktree list --porcelain > "$TMP/wt.porcelain" || die "git worktree list failed"
awk 'BEGIN{RS="";FS="\n"} {p="";h="";b="detached";
     for(i=1;i<=NF;i++){
       if($i ~ /^worktree /) p=substr($i,10);
       else if($i ~ /^HEAD /) h=substr($i,6);
       else if($i ~ /^branch /){b=substr($i,8); sub(/^refs\/heads\//,"",b)}
     }
     print p"\t"h"\t"b}' "$TMP/wt.porcelain" > "$TMP/wt.tsv"
WT_TOTAL=$(wc -l < "$TMP/wt.tsv" | tr -d ' ')

# ---- live process cwds ----------------------------------------------------
: > "$TMP/cwds"
for c in /proc/[0-9]*/cwd; do
    tgt=$(readlink "$c" 2>/dev/null) || continue
    [ -n "$tgt" ] && printf '%s\n' "$tgt" >> "$TMP/cwds"
done
sort -u -o "$TMP/cwds" "$TMP/cwds" 2>/dev/null || true

# ---- branches and tags ----------------------------------------------------
git -C "$REPO" for-each-ref '--format=%(refname:short)%09%(objectname)' refs/heads > "$TMP/branches.all" \
    || die "for-each-ref refs/heads failed"
git -C "$REPO" branch --no-merged main --format='%(refname:short)' > "$TMP/branches.unmerged" 2>/dev/null
if [ ! -s "$TMP/branches.unmerged" ] && [ "$(wc -l < "$TMP/branches.all" | tr -d ' ')" -gt 1 ]; then
    # older git without --format: reparse the plain listing
    git -C "$REPO" branch --no-merged main 2>/dev/null | awk '{sub(/^\* /,""); sub(/^  /,""); print}' \
        > "$TMP/branches.unmerged"
fi
BR_UNMERGED=$(grep -vc '^$' "$TMP/branches.unmerged" 2>/dev/null || true)
[ -n "$BR_UNMERGED" ] || BR_UNMERGED=0
git -C "$REPO" for-each-ref '--format=%(objectname)%09%(refname:short)' refs/tags > "$TMP/tags" 2>/dev/null || true

# ---- helpers --------------------------------------------------------------
# merged_into <sha> -> space-separated trunk names whose reachable set holds <sha>
merged_into() {
    local sha=$1 out=""
    local name
    for name in "${TRUNK_NAMES[@]}"; do
        [ -n "$sha" ] || break
        if grep -qxF "$sha" "$TMP/reach.$(printf '%s' "$name" | tr '/ ' '__')" 2>/dev/null; then
            out="${out:+$out,}$name"
        fi
    done
    printf '%s' "$out"
}

# folded_into <sha> -> space-separated trunks for which every unmerged commit
# is patch-equivalent (git cherry shows only '-'). Bounded by --max-cherry.
folded_into() {
    local sha=$1 out=""
    local i name count
    for i in "${!TRUNK_NAMES[@]}"; do
        [ -n "$sha" ] || break
        name=${TRUNK_NAMES[$i]}
        count=$(git -C "$REPO" rev-list --count "${TRUNK_SHAS[$i]}..$sha" 2>/dev/null) || continue
        [ "$count" -gt 0 ] || continue
        [ "$count" -le "$MAX_CHERRY" ] || continue
        local lines plus minus
        lines=$(git -C "$REPO" cherry "${TRUNK_SHAS[$i]}" "$sha" 2>/dev/null) || continue
        plus=$(printf '%s\n' "$lines" | grep -c '^+')
        minus=$(printf '%s\n' "$lines" | grep -c '^-')
        if [ "$plus" -eq 0 ] && [ "$minus" -gt 0 ]; then
            out="${out:+$out,}$name"
        fi
    done
    printf '%s' "$out"
}

tags_of() {
    local sha=$1
    [ -s "$TMP/tags" ] || { printf ''; return; }
    awk -F '\t' -v s="$sha" '$1==s{printf "%s%s", (n++?",":""), $2}' "$TMP/tags"
}

short() { printf '%s' "${1:0:12}"; }

# worktree categories by path (used to inherit into branch classification)
: > "$TMP/wt.cat"
: > "$TMP/wt.items"
: > "$TMP/br.items"

add_item() { # kind cat reason path extra
    local kind=$1 cat=$2 reason=$3 path=$4 extra=${5:-}
    case "$kind" in
        WT) printf '%s\t%s\t%s\t%s\t%s\n' "$kind" "$cat" "$reason" "$path" "$extra" >> "$TMP/wt.items" ;;
        BR) printf '%s\t%s\t%s\t%s\t%s\n' "$kind" "$cat" "$reason" "$path" "$extra" >> "$TMP/br.items" ;;
    esac
}

wt_index=0
while IFS=$'\t' read -r wt_path wt_head wt_branch; do
    wt_index=$((wt_index + 1))
    wt_real=""
    [ -d "$wt_path" ] && wt_real=$(cd "$wt_path" 2>/dev/null && pwd -P)
    cat=""
    reason=""

    # protected: the main worktree (git-dir == git-common-dir) and --protect paths
    is_main=0
    if [ -d "$wt_path" ]; then
        gd=$(git -C "$wt_path" rev-parse --git-dir 2>/dev/null)
        gcd=$(git -C "$wt_path" rev-parse --git-common-dir 2>/dev/null)
        if [ -n "$gd" ] && [ "$gd" = "$gcd" ]; then
            is_main=1
        else
            gda=$(git -C "$wt_path" rev-parse --path-format=absolute --absolute-git-dir 2>/dev/null)
            gcda=$(git -C "$wt_path" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)
            [ -n "$gda" ] && [ "$gda" = "$gcda" ] && is_main=1
        fi
    fi
    protected=0
    for p in "${PROTECT[@]:-}" "$REPO_REAL"; do
        [ -n "$p" ] || continue
        pr=$(cd "$p" 2>/dev/null && pwd -P)
        [ "$wt_real" = "$pr" ] && protected=1
    done
    if [ "$is_main" = 1 ]; then protected=1; fi

    if [ "$protected" = 1 ]; then
        if [ "$is_main" = 1 ]; then cat=P; reason="protected:main-worktree"; else cat=P; reason="protected:canonical"; fi
    elif [ ! -d "$wt_path" ]; then
        cat=A; reason="missing-worktree-metadata-only"
    else
        dirty=0
        if [ -n "$(git -C "$wt_path" status --porcelain --untracked-files=normal 2>/dev/null)" ]; then
            dirty=1
        fi
        live=0
        if [ -s "$TMP/cwds" ] && { grep -Fxq -- "$wt_real" "$TMP/cwds" 2>/dev/null || grep -Fq -- "$wt_real/" "$TMP/cwds" 2>/dev/null; }; then
            live=1
        fi
        if [ "$dirty" = 1 ] && [ "$live" = 1 ]; then
            cat=B; reason="dirty+active-cwd"
        elif [ "$dirty" = 1 ]; then
            cat=B; reason="dirty"
        elif [ "$live" = 1 ]; then
            cat=B; reason="active-cwd"
        else
            merged=$(merged_into "$wt_head")
            if [ -n "$merged" ]; then
                cat=A; reason="merged:$merged"
            elif [ "$DEEP" = 1 ]; then
                folded=$(folded_into "$wt_head")
                if [ -n "$folded" ]; then
                    cat=A; reason="folded-patch-equivalent:$folded"
                else
                    cat=C; reason="unmerged"
                fi
            else
                cat=C; reason="unmerged"
            fi
        fi
    fi

    printf '%s\t%s\t%s\t%s\n' "$wt_path" "$cat" "$reason" "$wt_branch" >> "$TMP/wt.cat"
    add_item WT "$cat" "$reason" "$wt_path" "$wt_branch@$(short "$wt_head")"
done < "$TMP/wt.tsv"

# ---- branches unmerged into main ------------------------------------------
declare -A WT_CAT_BY_BRANCH=()
if [ -s "$TMP/wt.cat" ]; then
    while IFS=$'\t' read -r wtp c r b; do
        [ -n "$b" ] && [ "$b" != detached ] && WT_CAT_BY_BRANCH["$b"]="$c|$r"
    done < "$TMP/wt.cat"
fi
while IFS=$'\t' read -r br_short br_tip; do
    [ -n "$br_short" ] || continue
    # keep only branches unmerged into main
    if ! grep -qxF "$br_short" "$TMP/branches.unmerged" 2>/dev/null; then
        continue
    fi
    cat=""; reason=""; inherited=0
    # inherit the category of a worktree that has this branch checked out
    wcat=${WT_CAT_BY_BRANCH[$br_short]:-}
    if [ -n "$wcat" ]; then
        c=${wcat%%|*}; r=${wcat#*|}
        inherited=1
        if [ "$c" = P ]; then cat=B; reason="in-worktree:protected-checkout"; else cat=$c; reason="in-worktree:$r"; fi
    fi
    if [ "$inherited" = 0 ]; then
        merged=$(merged_into "$br_tip")
        if [ -n "$merged" ]; then
            cat=A; reason="merged:$merged"
        elif [ "$DEEP_BRANCHES" = 1 ]; then
            folded=$(folded_into "$br_tip")
            if [ -n "$folded" ]; then cat=A; reason="folded-patch-equivalent:$folded"; else cat=C; reason="unmerged"; fi
        else
            cat=C; reason="unmerged"
        fi
    fi
    tags=$(tags_of "$br_tip")
    if [ "$cat" = C ] && [ -n "$tags" ]; then
        reason="$reason,preserved-tag:$tags"
    fi
    add_item BR "$cat" "$reason" "refs/heads/$br_short" "$(short "$br_tip")${tags:+,tags=$tags}"
done < "$TMP/branches.all"

# ---- counts ---------------------------------------------------------------
count_wt() { awk -F '\t' -v c="$1" '$2==c' "$TMP/wt.cat" | wc -l | tr -d ' '; }
count_br() { awk -F '\t' -v c="$1" '$2==c' "$TMP/br.items" | wc -l | tr -d ' '; }
WT_A=$(count_wt A); WT_B=$(count_wt B); WT_C=$(count_wt C); WT_P=$(count_wt P)
BR_A=$(count_br A); BR_B=$(count_br B); BR_C=$(count_br C)
BR_C_TAGGED=$(awk -F '\t' '$2=="C" && $3 ~ /preserved-tag:/' "$TMP/br.items" | wc -l | tr -d ' ')
BR_C_UNTAGGED=$((BR_C - BR_C_TAGGED))
WT_A_MERGED=$(awk -F '\t' '$2=="A" && $3 ~ /^merged:/' "$TMP/wt.items" | wc -l | tr -d ' ')
WT_A_FOLDED=$(awk -F '\t' '$2=="A" && $3 ~ /^folded-patch-equivalent:/' "$TMP/wt.items" | wc -l | tr -d ' ')
WT_A_MISSING=$(awk -F '\t' '$2=="A" && $3=="missing-worktree-metadata-only"' "$TMP/wt.items" | wc -l | tr -d ' ')

# ---- output ---------------------------------------------------------------
emit_list() {
    local file=$1
    if [ -s "$file" ]; then
        while IFS=$'\t' read -r kind c r p extra; do
            if [ -n "$LIST_FILTER" ] && [ "$c" != "$LIST_FILTER" ]; then continue; fi
            printf '%s\t%s\t%s\t%s\t%s\n' "$kind" "$c" "$r" "$p" "$extra"
        done < "$file" | LC_ALL=C sort -k2,2 -k4,4
    fi
}

build_text() {
    printf '# Apple II Lab Trunk Backlog Audit (READ-ONLY) — %s\n\n' "$GEN_UTC"
    printf 'repo: `%s`\n' "$REPO_REAL"
    printf 'trunks: '
    local i
    for i in "${!TRUNK_NAMES[@]}"; do
        printf ' `%s`=%s' "${TRUNK_NAMES[$i]}" "$(short "${TRUNK_SHAS[$i]}")"
    done
    printf '\n\n'
    printf '| Worktrees | Count |\n|---|---|\n'
    printf '| total live | %s |\n' "$WT_TOTAL"
    printf '| **A safe-to-prune (clean, merged/folded)** | **%s** |\n' "$WT_A"
    printf '| **B do-not-touch (dirty or active cwd)** | **%s** |\n' "$WT_B"
    printf '| **C preserve/tag first (clean, unmerged)** | **%s** |\n' "$WT_C"
    printf '| P protected canonical checkouts | %s |\n' "$WT_P"
    printf '\n| A breakdown | Count |\n|---|---|\n'
    printf '| merged (ancestor of a consolidated trunk) | %s |\n' "$WT_A_MERGED"
    printf '| folded (all commits patch-equivalent) | %s |\n' "$WT_A_FOLDED"
    printf '| missing worktree metadata | %s |\n' "$WT_A_MISSING"
    printf '\n| Branches unmerged into `main` | Count |\n|---|---|\n'
    printf '| total | %s |\n' "$BR_UNMERGED"
    printf '| **A merged/folded into a consolidated trunk** | **%s** |\n' "$BR_A"
    printf '| **B in-flight (checked out by a B worktree)** | **%s** |\n' "$BR_B"
    printf '| **C preserve/tag first** | **%s** (%s tagged, %s untagged) |\n' "$BR_C" "$BR_C_TAGGED" "$BR_C_UNTAGGED"
    printf '\nNo worktree or branch was modified. `--list` prints the per-item classification.\n'
}

build_json() {
    printf '{"generated_utc":"%s","repo":"%s","read_only":true,"trunks":{' "$GEN_UTC" "$REPO_REAL"
    local i sep=""
    for i in "${!TRUNK_NAMES[@]}"; do
        printf '%s"%s":"%s"' "$sep" "${TRUNK_NAMES[$i]}" "${TRUNK_SHAS[$i]}"
        sep=","
    done
    printf '},'
    printf '"worktrees":{"total":%s,"A":%s,"B":%s,"C":%s,"P":%s,' "$WT_TOTAL" "$WT_A" "$WT_B" "$WT_C" "$WT_P"
    printf '"A_merged":%s,"A_folded":%s,"A_missing":%s},' "$WT_A_MERGED" "$WT_A_FOLDED" "$WT_A_MISSING"
    printf '"branches_unmerged_into_main":{"total":%s,"A":%s,"B":%s,"C":%s,"C_tagged":%s,"C_untagged":%s}' \
        "$BR_UNMERGED" "$BR_A" "$BR_B" "$BR_C" "$BR_C_TAGGED" "$BR_C_UNTAGGED"
    printf '}\n'
}

REPORT=""
if [ "$JSON" = 1 ]; then
    REPORT=$(build_json)
else
    REPORT=$(build_text)
fi

printf '%s\n' "$REPORT"

if [ "$LIST" = 1 ]; then
    printf '\n## Items\n'
    printf 'kind\tcat\treason\tpath\tbranch@sha-or-tags\n'
    emit_list "$TMP/wt.items"
    emit_list "$TMP/br.items"
fi

if [ -n "$OUT" ]; then
    out_dir=$(dirname "$OUT")
    [ -d "$out_dir" ] || die "--out directory does not exist: $out_dir"
    out_tmp=$(mktemp "$out_dir/.audit-trunk-backlog.XXXXXX") || die "cannot write in $out_dir"
    { printf '%s\n' "$REPORT"; if [ "$LIST" = 1 ]; then
        printf '\n## Items\nkind\tcat\treason\tpath\tbranch@sha-or-tags\n'
        emit_list "$TMP/wt.items"; emit_list "$TMP/br.items"
      fi; } > "$out_tmp"
    mv -f "$out_tmp" "$OUT"
    printf 'wrote %s\n' "$OUT" >&2
fi

exit 0
