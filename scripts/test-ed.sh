#!/usr/bin/env bash
# test-ed.sh -- A2-1000: HOST/ASan/UBSan tests for the native maux line
# editor (apps/maux/ed.c, built with -DED_HOST). Drives the real binary
# through piped command scripts, exactly how admin automation uses it,
# and checks stdout bytes, exit codes, stderr markers and file results.
# HOST only: no MAME, no Docker, no hardware.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
export PYTHONDONTWRITEBYTECODE=1
BIN="$ROOT/build/ed-host-test"
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
FAIL=0
PASS=0

echo "== ed: build (ASan/UBSan) =="
mkdir -p "$ROOT/build"
gcc -std=c99 -O1 -g -Wall -Wextra -Werror -DED_HOST \
    -fsanitize=address,undefined -o "$BIN" apps/maux/ed.c || exit 1
export ASAN_OPTIONS=detect_leaks=0

# run_ed NAME EXPECTED_RC EXPECTED_STDOUT FILE... -- reads stdin script
# from $T/script. On mismatch prints diagnostics and counts a failure.
run_ed() {
    local name=$1 want_rc=$2 want_out=$3
    shift 3
    local out rc
    out=$("$BIN" "$@" <"$T/script" 2>"$T/err")
    rc=$?
    if [ "$rc" != "$want_rc" ]; then
        echo "FAIL $name: rc=$rc want $want_rc (stdout=[$out] stderr=[$(cat "$T/err")])"
        FAIL=$((FAIL + 1)); return
    fi
    if [ "$out" != "$want_out" ]; then
        echo "FAIL $name: stdout=[$out] want [$want_out]"
        FAIL=$((FAIL + 1)); return
    fi
    PASS=$((PASS + 1))
    echo "ok $name"
}

check_file() { # NAME FILE EXPECTED_CONTENT
    local name=$1 file=$2 want=$3
    if [ ! -f "$file" ]; then
        echo "FAIL $name: $file missing"; FAIL=$((FAIL + 1)); return
    fi
    if [ "$(cat "$file")" != "$want" ]; then
        echo "FAIL $name: $file=[$(cat "$file")] want [$want]"
        FAIL=$((FAIL + 1)); return
    fi
    PASS=$((PASS + 1)); echo "ok $name"
}

check_err() { # NAME SUBSTRING
    if ! grep -q "$2" "$T/err"; then
        echo "FAIL $1: stderr missing [$2], got [$(cat "$T/err")]"
        FAIL=$((FAIL + 1)); return
    fi
    PASS=$((PASS + 1)); echo "ok $1"
}

printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"

# 1. create a new file with a/i text input, w prints the byte count
printf 'a\nhello\nworld\n.\nw\nq\n' >"$T/script"
run_ed create 0 "12" "$T/new.txt"
check_file create-file "$T/new.txt" "hello
world"

# 2. ranges and printing: 1,$p, $p, numbered n, bare address, =
printf '1,$p\n$p\n1,2n\n2\n=\nq\n' >"$T/script"
run_ed ranges 0 "17
alpha
beta
gamma
gamma
1	alpha
2	beta
beta
2" "$T/f.txt"

# 3. i inserts before, 0a prepends, c changes a range, d deletes
printf '2i\ninserted\n.\n1c\nCHANGED\n.\n3d\nw\nq\n' >"$T/script"
run_ed edit-basic 0 "17
23" "$T/f.txt"
check_file edit-basic-file "$T/f.txt" "CHANGED
inserted
gamma"
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf '0a\nfirst\n.\nw\nq\n' >"$T/script"
run_ed prepend 0 "17
23" "$T/f.txt"
check_file prepend-file "$T/f.txt" "first
alpha
beta
gamma"
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"

# 4. substitution: first-only, g, p flag, & expansion, alternate delim
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf '1s/a/A/\n1p\ns/l/L/gp\ns#ph#P&H#\np\nw\nq\n' >"$T/script"
run_ed subst 0 "17
Alpha
ALpha
ALPphHa
19" "$T/f.txt"
check_file subst-file "$T/f.txt" "ALPphHa
beta
gamma"

# 5. s// reuses the last pattern; no match is an error, file untouched
printf 'foo bar\nfoo baz\n' >"$T/f.txt"
printf '1s/foo/FOO/\n2s//BAR/\nw\nq\n' >"$T/script"
run_ed subst-reuse 0 "16
16" "$T/f.txt"
check_file subst-reuse-file "$T/f.txt" "FOO bar
BAR baz"
printf 's/nothere/x/\nq\n' >"$T/script"
run_ed subst-nomatch 1 "16" "$T/f.txt"
check_err subst-nomatch-err "no match"

# 6. r inserts a file after the address; missing r file errors
printf 'second\n' >"$T/r.txt"
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf '1r '"$T/r.txt"$'\nw\nq\n' >"$T/script"
run_ed read-insert 0 "17
7
24" "$T/f.txt"
check_file read-insert-file "$T/f.txt" "alpha
second
beta
gamma"
printf 'r '"$T/missing.txt"$'\nq\n' >"$T/script"
run_ed read-missing 1 "24" "$T/f.txt"
check_err read-missing-err "cannot read"

# 7. w otherfile writes there and does NOT retarget the current file
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf 'w '"$T/other.txt"$'\na\ntail\n.\nw\nq\n' >"$T/script"
run_ed w-other 0 "17
17
22" "$T/f.txt"
check_file w-other-current "$T/f.txt" "alpha
beta
gamma
tail"
check_file w-other-other "$T/other.txt" "alpha
beta
gamma"

# 8. dirty-buffer guards: q warns and refuses, second q quits (rc 1);
#    Q quits at once; EOF with unsaved changes exits 1; file untouched
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf 'a\nx\n.\nq\nQ\n' >"$T/script"
run_ed dirty-q 1 "17" "$T/f.txt"
check_err dirty-q-err "unsaved"
check_file dirty-q-file "$T/f.txt" "alpha
beta
gamma"
printf 'a\nx\n.\nQ\n' >"$T/script"
run_ed dirty-Q 0 "17" "$T/f.txt"
check_file dirty-Q-file "$T/f.txt" "alpha
beta
gamma"
printf 'a\nx\n.\n' >"$T/script"
run_ed eof-dirty 1 "17" "$T/f.txt"
check_err eof-dirty-err "unsaved"
printf 'a\nx\n' >"$T/script"
run_ed eof-in-text 1 "17" "$T/f.txt"

# 9. offsets and separators: $-1, ;p (dot..end), bare +1, empty line
printf '1\n\n$-1p\np\nq\n' >"$T/script"
run_ed offsets 0 "17
alpha
beta
beta
beta" "$T/f.txt"
printf '2\n;p\nq\n' >"$T/script"
run_ed semicolon 0 "17
beta
beta
gamma" "$T/f.txt"

# 10. errors stay in sync: bad address / unknown command, then clean quit
printf '99p\nq\n' >"$T/script"
run_ed bad-address 1 "17" "$T/f.txt"
check_err bad-address-err "invalid address"
printf '99999999p\nq\n' >"$T/script"
run_ed huge-address 1 "17" "$T/f.txt"
check_err huge-address-err "invalid address"
printf 'zap\nq\n' >"$T/script"
run_ed unknown-cmd 1 "17" "$T/f.txt"
check_err unknown-cmd-err "unknown command"
printf '1px\nq\n' >"$T/script"
run_ed trailing-junk 1 "17" "$T/f.txt"
check_err trailing-junk-err "trailing"

# 11. over-long text lines are rejected, never silently truncated;
#     an over-long substitution leaves the line unchanged
python3 -c "print('x'*251)" >"$T/long.txt"
printf 'a\nshort\n' >"$T/script"
cat "$T/long.txt" >>"$T/script"
printf '.\nw\nq\n' >>"$T/script"
run_ed long-line 1 "17
23" "$T/f.txt"
check_err long-line-err "too long"
check_file long-line-file "$T/f.txt" "alpha
beta
gamma
short"
python3 -c "print('a'*250)" >"$T/f250.txt"
printf 's/a/bbbbb/\nw\nq\n' >"$T/script"
run_ed subst-too-long 1 "251
251" "$T/f250.txt"
check_err subst-too-long-err "too long"
if [ "$(wc -c <"$T/f250.txt")" = "251" ]; then
    PASS=$((PASS + 1)); echo "ok subst-too-long-size"
else
    echo "FAIL subst-too-long-size: $(wc -c <"$T/f250.txt")"; FAIL=$((FAIL + 1))
fi

# 12. files without a trailing newline, and CRLF files, load cleanly
printf 'one\ntwo' >"$T/nonl.txt"
printf '2p\nw\nq\n' >"$T/script"
run_ed no-final-newline 0 "7
two
8" "$T/nonl.txt"
printf 'aa\r\nbb\r\n' >"$T/crlf.txt"
printf '1,$p\nq\n' >"$T/script"
run_ed crlf 0 "8
aa
bb" "$T/crlf.txt"
printf 'aa\rbb\r' >"$T/cronly.txt"
printf '1,$p\nq\n' >"$T/script"
run_ed cr-only 0 "6
aa
bb" "$T/cronly.txt"
printf '\341\354\360\350\341\215\342\345\364\341\215' >"$T/mauxtext.txt"
printf '1,$p\nq\n' >"$T/script"
run_ed maux-text 0 "11
alpha
beta" "$T/mauxtext.txt"
printf 'alpha\nbeta\n' >"$T/f.txt"
printf '1p\rq\r' >"$T/script"
run_ed cr-commands 0 "11
alpha" "$T/f.txt"

# 13. empty-buffer editing: i on a fresh file, 1,$d clears, w writes 0
printf 'i\nfirst\n.\nw\nq\n' >"$T/script"
run_ed insert-on-empty 0 "6" "$T/brand-new.txt"
check_file insert-on-empty-file "$T/brand-new.txt" "first"
printf '1,$d\nw\nq\n' >"$T/script"
run_ed delete-all 0 "11
0" "$T/f.txt"
check_file delete-all-file "$T/f.txt" ""

# 14. usage errors exit 2 (message on stderr)
printf '' >"$T/script"
run_ed usage-two-files 2 "" x y
check_err usage-two-files-err "usage: ed"
run_ed usage-bad-opt 2 "" -z
check_err usage-bad-opt-err "usage: ed"

# 15. A2-1251: a w that wrote the WHOLE buffer clears the dirty flag
#     whatever file it went to. The real-silicon bug: `w <file>` with no
#     current filename left the buffer dirty and `q` still warned. A
#     partial-range w keeps the buffer dirty, as before. (Opening an
#     existing file prints its byte count first: 17 for f.txt below.)
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf 'a\ntail\n.\nw '"$T/wdirty.txt"$'\nq\n' >"$T/script"
run_ed write-other-clears-dirty 0 "17
22" "$T/f.txt"
check_file write-other-clears-dirty-file "$T/wdirty.txt" "alpha
beta
gamma
tail"

# the exact physical repro: ed with NO current file, w <newfile>, q
printf 'a\nhello\nworld\n.\nw '"$T/ed_ok.txt"$'\nq\n' >"$T/script"
run_ed write-newfile-clears-dirty 0 "12"
check_file write-newfile-clears-dirty-file "$T/ed_ok.txt" "hello
world"

# an explicit whole-buffer range (1,$w) clears it too
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf 'a\ntail\n.\n1,$w '"$T/wall.txt"$'\nq\n' >"$T/script"
run_ed write-range-all-clears-dirty 0 "17
22" "$T/f.txt"
check_file write-range-all-clears-dirty-file "$T/wall.txt" "alpha
beta
gamma
tail"

# a PARTIAL range leaves it dirty: q warns (EOF then exits 1)
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf 'a\ntail\n.\n1,2w '"$T/wpart.txt"$'\nq\n' >"$T/script"
run_ed write-partial-keeps-dirty 1 "17
11" "$T/f.txt"
check_err write-partial-keeps-dirty-err "unsaved"
check_file write-partial-keeps-dirty-file "$T/wpart.txt" "alpha
beta"

# a full-buffer save, then an edit: dirty again, so q warns
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf 'a\ntail\n.\nw '"$T/wfull.txt"$'\na\nmore\n.\nq\n' >"$T/script"
run_ed write-then-edit-again 1 "17
22" "$T/f.txt"
check_err write-then-edit-again-err "unsaved"
check_file write-then-edit-again-file "$T/wfull.txt" "alpha
beta
gamma
tail"

# an empty buffer written to another file also counts as saved
printf 'alpha\nbeta\ngamma\n' >"$T/f.txt"
printf '1,$d\nw '"$T/wempty.txt"$'\nq\n' >"$T/script"
run_ed write-empty-clears-dirty 0 "17
0" "$T/f.txt"
check_file write-empty-clears-dirty-file "$T/wempty.txt" ""

# a FAILED write does not clear the flag (bad directory -> error, q warns)
printf 'a\nx\n.\nw /no/such/dir/out.txt\nq\n' >"$T/script"
run_ed write-fail-keeps-dirty 1 ""
check_err write-fail-keeps-dirty-err "cannot create"
check_err write-fail-keeps-dirty-unsaved "unsaved"

echo "ed: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
