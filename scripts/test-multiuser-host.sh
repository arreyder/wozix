#!/usr/bin/env bash
# test-multiuser-host.sh -- A2-893/A2-896, HOST: the password hash in C against the
# Python one that seeds the card, pwdb.h's reading and atomic update, and the
# session and message cores (which processes a ^C or a hangup reaches; write, wall).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
export PYTHONDONTWRITEBYTECODE=1
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
CFLAGS="-std=gnu99 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I apps/maux/test/hostinc -I apps/maux"
gcc $CFLAGS -o "$W/hash" apps/maux/pwhash_host_test.c
gcc $CFLAGS -o "$W/db" apps/maux/pwdb_host_test.c
n=0
while read -r salt pw; do
    pw=${pw//\'/}
    c=$("$W/hash" "$salt" "$pw")
    p=$(python3 -I scripts/a2pw.py hash "$salt" "$pw")
    [ "$c" = "$p" ] || { echo "pwhash: C $c, Python $p ($salt/$pw)"; exit 1; }
    n=$((n + 1))
done <<'VEC'
aP.1 apple
rT.0 root
Zz09 x
.... 
LnTs aaaaaaaaaaaa
LnTs aaaaaaaaaaaaa
LnTs abcdefghijklmnopqrstuvwx
LnTs abcdefghijklmnopqrstuvwxyz0123
a/b. p@ss w0rd!
A1b2 n3wpass
VEC
for i in $(seq 1 40); do
    salt=$(python3 -I -c "import random; r = random.Random($i); print(''.join(r.choice('./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz') for _ in range(4)))")
    pw=$(python3 -I -c "import random; r = random.Random(100 + $i); print(''.join(r.choice('abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#%&*+,-.=?@^_') for _ in range(r.randint(1, 30))))")
    c=$("$W/hash" "$salt" "$pw")
    p=$(python3 -I scripts/a2pw.py hash "$salt" "$pw")
    [ "$c" = "$p" ] || { echo "pwhash: C $c, Python $p ($salt/$pw)"; exit 1; }
    n=$((n + 1))
done
echo "pwhash: C and Python agree on $n values"
mkdir "$W/d"
"$W/db" "$W/d"
gcc $CFLAGS -o "$W/sess" apps/maux/sess_host_test.c
"$W/sess"
gcc $CFLAGS -o "$W/utmp" apps/maux/utmp_host_test.c
"$W/utmp"
echo "test-multiuser-host: PASS"
