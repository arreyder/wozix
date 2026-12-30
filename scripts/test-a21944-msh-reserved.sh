#!/usr/bin/env bash
# test-a21944-msh-reserved.sh -- A2-1944 (F1): reserved words are only
# keywords in command position.  `echo for` used to make msh treat the rest
# of the script as an unterminated `for` and exit silently.  HOST + ASan/UBSan.
#   MSH=/path/to/host-msh  reuse a prebuilt binary (red-first on the base).
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
MSH=${MSH:-}
if [ -z "$MSH" ]; then
    gcc -std=gnu99 -O1 -g -w -fsanitize=address,undefined -DMSH_HOST \
        -I "$ROOT/apps/maux" -o "$T/msh" "$ROOT/apps/maux/msh.c" || exit 1
    MSH=$T/msh
fi
export ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1
export PATH=/bin:/usr/bin
fail=0
check() {  # name, script, expected stdout
    local got rc
    got=$(printf '%b' "$2" | timeout 10 "$MSH" 2>"$T/err"); rc=$?
    if [ "$got" != "$(printf '%b' "$3")" ] || [ $rc -ne 0 ] || [ -s "$T/err" ]; then
        echo "FAIL $1 rc=$rc got=[$got] err=[$(head -c 200 "$T/err")]"; fail=1
    else
        echo "ok   $1"
    fi
}
for w in for if while until case do done then fi esac else elif in; do
    check "echo $w" "echo $w\necho AFTER\n" "$w\nAFTER"
done
for pair in 'xthen if' 'xdo for' 'xelse while' 'xelif until'; do
    check "prefix $pair" "echo $pair\necho AFTER\n" "$pair\nAFTER"
done
printf 'a for b\nif x\n' > "$T/g"
check "grep for" "grep for $T/g\necho AFTER\n" "a for b\nAFTER"
check "grep if" "grep if $T/g; echo AFTER\n" "if x\nAFTER"
check "echo args mid" "echo x while y; echo AFTER\n" "x while y\nAFTER"
check "for loop" "for i in a b c; do echo \$i; done\necho AFTER\n" "a\nb\nc\nAFTER"
check "for body echo done" "for i in 1 2; do echo done \$i; done; echo AFTER\n" "done 1\ndone 2\nAFTER"
check "if oneline" "if true; then echo ok; fi\necho AFTER\n" "ok\nAFTER"
check "if echo fi" "if true; then echo fi then; else echo no; fi; echo AFTER\n" "fi then\nAFTER"
check "if multiline elif" "if false\nthen\n echo a\nelif true\nthen\n echo b\nelse\n echo c\nfi\necho AFTER\n" "b\nAFTER"
check "nested if" "if true; then if false; then echo x; else echo y; fi; fi; echo AFTER\n" "y\nAFTER"
check "while" "i=0; while test \$i != 3; do echo \$i; i=\$((i+1)); done; echo AFTER\n" "0\n1\n2\nAFTER"
check "until" "i=0; until test \$i = 2; do echo until \$i; i=\$((i+1)); done; echo AFTER\n" "until 0\nuntil 1\nAFTER"
check "case" "case b in a) echo A;; b) echo case B;; esac; echo AFTER\n" "case B\nAFTER"
check "case for body" "case x in x) for j in 1; do echo for \$j; done;; esac; echo AFTER\n" "for 1\nAFTER"
check "do-nested for" "for i in 1; do for j in 2; do echo \$i\$j; done; done; echo AFTER\n" "12\nAFTER"
check "pipe compound" "echo q | while read l; do echo got \$l; done; echo AFTER\n" "got q\nAFTER"
check "and-or compound" "true && if true; then echo y; fi; echo AFTER\n" "y\nAFTER"
check "not compound" "! if false; then :; fi; echo AFTER\n" "AFTER"
check "brace for" "{ for i in z; do echo \$i; done; }; echo AFTER\n" "z\nAFTER"
[ $fail -eq 0 ] && echo "test-a21944-msh-reserved: PASS" || { echo "test-a21944-msh-reserved: FAIL"; exit 1; }
