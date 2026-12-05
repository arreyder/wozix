#!/usr/bin/env bash
# Fixture test for mem-ledger.py --record-inputs (HOST only, /tmp outputs).
#
# Verifies:
#   1. Default ledger behavior is unchanged by the opt-in flag
#      (ledger JSON byte-identical with and without --record-inputs).
#   2. The provenance sidecar carries the tool SHA-256, null checkout with
#      an explicit reason (fixture is not a git checkout), null toolchain
#      versions with reasons (no toolchains installed here), the real hash
#      of the present cc65 cpoll fixture, and a null+reason for the missing
#      LLVM-MOS cpoll fixture.
#   3. A missing-input run (--record-inputs without --json) still writes a
#      sidecar whose ledger entry records the gap explicitly.
#   5. With the sidecar, outputs aliasing measured inputs (cpoll.bin, its
#      hardlink, a measured directory or its symlink) are refused before any
#      write and the binary bytes survive; without it, legacy is unchanged.
#   4. Output-path collisions are rejected before any write and leave
#      already-existing files intact: same file for --json/--record-inputs,
#      a `./` alias pair, and the explicit --check-budget baseline input.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)

FIX=$(mktemp -d "${TMPDIR:-/tmp}/mem-ledger-prov-test.XXXXXX")
trap 'rm -rf "$FIX"' EXIT
mkdir -p "$FIX/toolchains/.install/llvm-mos-repaired/bin"
# Existence-only stub: never executed (fixture has no .elf files).
: > "$FIX/toolchains/.install/llvm-mos-repaired/bin/llvm-objdump"
mkdir -p "$FIX/build/bin/maux" "$FIX/build/bin/maux-llvm"
head -c 64 /dev/zero > "$FIX/build/bin/maux/cpoll.bin"
head -c 128 /dev/zero > "$FIX/build/bin/maux/chello.bin"
# NOTE: no build/bin/maux-llvm/cpoll.bin (missing-input case),
# no cc65 toolchain (missing-version case), not a git checkout.

LEDGER_A="$FIX/ledger-a.json"
LEDGER_B="$FIX/ledger-b.json"
PROV="$FIX/prov.json"
PROV_NOJSON="$FIX/prov-nojson.json"
python3 "$ROOT/scripts/mem-ledger.py" --root "$FIX" --json "$LEDGER_A" >/dev/null
python3 "$ROOT/scripts/mem-ledger.py" --root "$FIX" --json "$LEDGER_B" --record-inputs "$PROV" >/dev/null
python3 "$ROOT/scripts/mem-ledger.py" --root "$FIX" --record-inputs "$PROV_NOJSON" >/dev/null

cmp -s "$LEDGER_A" "$LEDGER_B" || {
    echo "test-mem-ledger-provenance: FAIL default ledger changed by --record-inputs" >&2
    exit 1
}

# Legacy behavior without the sidecar is preserved: colliding default
# outputs are not rejected (historical last-writer-wins).
printf '{"sentinel":"md"}' > "$FIX/legacy.json"
python3 "$ROOT/scripts/mem-ledger.py" --root "$FIX" \
    --json "$FIX/legacy.json" --markdown "$FIX/legacy.json" >/dev/null 2>&1 || {
    echo "test-mem-ledger-provenance: FAIL legacy no-sidecar collision rejected" >&2
    exit 1
}

TOOL_SHA=$(sha256sum "$ROOT/scripts/mem-ledger.py" | cut -d' ' -f1)
CPOLL_SHA=$(sha256sum "$FIX/build/bin/maux/cpoll.bin" | cut -d' ' -f1)
LEDGER_SHA=$(sha256sum "$LEDGER_B" | cut -d' ' -f1)
export FIX TOOL_SHA CPOLL_SHA LEDGER_SHA PROV PROV_NOJSON
python3 - <<'EOF'
import json
import os

prov = json.load(open(os.environ["PROV"]))
assert prov["schema"] == "mem-ledger-inputs/1", prov.get("schema")
assert prov["tool"]["sha256"] == os.environ["TOOL_SHA"], "tool sha"
assert prov["tool"]["path"].endswith("scripts/mem-ledger.py"), prov["tool"]
assert prov["checkout"]["head"] is None, prov["checkout"]
assert "reason" in prov["checkout"], "checkout reason"
for tc in ("cc65", "llvm-mos"):
    assert prov["toolchains"][tc]["version"] is None, tc
    assert "reason" in prov["toolchains"][tc], tc
assert prov["cpoll"]["cc65"]["sha256"] == os.environ["CPOLL_SHA"], "cpoll cc65"
assert prov["cpoll"]["llvm-mos"]["sha256"] is None, "cpoll llvm"
assert "maux-poll-images" in prov["cpoll"]["llvm-mos"]["reason"], prov["cpoll"]["llvm-mos"]
assert prov["ledger"]["sha256"] == os.environ["LEDGER_SHA"], "ledger sha"
assert prov["options"] == {"zx02": False}, prov["options"]

bare = json.load(open(os.environ["PROV_NOJSON"]))
assert bare["ledger"]["sha256"] is None, bare["ledger"]
assert "reason" in bare["ledger"], "ledger reason"
EOF

# Collision checks: pre-existing outputs must survive, exit must be non-zero.
printf '{"sentinel":"ledger"}' > "$FIX/keep-ledger.json"
printf '{"apps":{}}' > "$FIX/keep-budget.json"
if python3 "$ROOT/scripts/mem-ledger.py" --root "$FIX" \
    --json "$FIX/keep-ledger.json" --record-inputs "$FIX/keep-ledger.json" >/dev/null 2>&1; then
    echo "test-mem-ledger-provenance: FAIL same-file collision accepted" >&2
    exit 1
fi
if python3 "$ROOT/scripts/mem-ledger.py" --root "$FIX" \
    --json "$FIX/keep-ledger.json" --record-inputs "$FIX/./keep-ledger.json" >/dev/null 2>&1; then
    echo "test-mem-ledger-provenance: FAIL alias collision accepted" >&2
    exit 1
fi
if python3 "$ROOT/scripts/mem-ledger.py" --root "$FIX" \
    --record-inputs "$FIX/keep-budget.json" --check-budget "$FIX/keep-budget.json" >/dev/null 2>&1; then
    echo "test-mem-ledger-provenance: FAIL budget-input collision accepted" >&2
    exit 1
fi
[ "$(cat "$FIX/keep-ledger.json")" = '{"sentinel":"ledger"}' ] || {
    echo "test-mem-ledger-provenance: FAIL pre-existing ledger output modified" >&2
    exit 1
}
[ "$(cat "$FIX/keep-budget.json")" = '{"apps":{}}' ] || {
    echo "test-mem-ledger-provenance: FAIL pre-existing budget input modified" >&2
    exit 1
}

# Measured inputs (A2-033 F1): with the sidecar, an output that aliases a
# measured binary or lands in a measured directory is refused before any
# write, and the binary's bytes survive.
CPOLL="$FIX/build/bin/maux/cpoll.bin"
CPOLL_BEFORE=$(sha256sum "$CPOLL" | cut -d' ' -f1)
ln "$CPOLL" "$FIX/cpoll-hardlink.bin"
ln -s "$FIX/build/bin/maux" "$FIX/bindir-link"
refuse() { # description, mem-ledger args...
    local what=$1; shift
    if python3 "$ROOT/scripts/mem-ledger.py" --root "$FIX" "$@" >/dev/null 2>&1; then
        echo "test-mem-ledger-provenance: FAIL measured-input alias accepted ($what)" >&2
        exit 1
    fi
    [ "$(sha256sum "$CPOLL" | cut -d' ' -f1)" = "$CPOLL_BEFORE" ] || {
        echo "test-mem-ledger-provenance: FAIL cpoll.bin modified ($what)" >&2
        exit 1
    }
}
refuse "sidecar onto cpoll.bin" --record-inputs "$CPOLL"
refuse "ledger onto cpoll.bin" --json "$CPOLL" --record-inputs "$FIX/p-in1.json"
refuse "markdown into measured dir" --markdown "$FIX/build/bin/maux/new.md" --record-inputs "$FIX/p-in2.json"
refuse "hardlink of cpoll.bin" --json "$FIX/cpoll-hardlink.bin" --record-inputs "$FIX/p-in3.json"
refuse "symlinked measured dir" --json "$FIX/bindir-link/x.json" --record-inputs "$FIX/p-in4.json"
for f in p-in1.json p-in2.json p-in3.json p-in4.json; do
    [ ! -e "$FIX/$f" ] || { echo "test-mem-ledger-provenance: FAIL sidecar written despite refusal ($f)" >&2; exit 1; }
done
# Legacy without the sidecar is unchanged: the same request is not refused.
python3 "$ROOT/scripts/mem-ledger.py" --root "$FIX" --json "$FIX/cpoll-hardlink.bin" >/dev/null 2>&1 || {
    echo "test-mem-ledger-provenance: FAIL legacy no-sidecar measured-input path refused" >&2
    exit 1
}

echo "test-mem-ledger-provenance: PASS (default unchanged, nulls carry reasons, missing-input sidecar, collisions rejected with outputs intact, measured inputs protected, no-sidecar legacy preserved)"
