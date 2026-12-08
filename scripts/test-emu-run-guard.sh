#!/bin/sh
# A2-493: emu-run.sh must reject -i/-o paths outside $ROOT before touching
# Docker (A2-467 saw mame rc=4 because /tmp paths are invisible under the
# container's -v "$ROOT:/work"). Host-only, no MAME/Docker: a rejected
# invocation must exit 2 before any docker call.
set -eu
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
EMU="$REPO_ROOT/scripts/emu-run.sh"

# Outside $ROOT -> exit 2 with the documented diagnostic.
set +e
out=$(bash "$EMU" -i /tmp/wozix-493-x.po -o /tmp/wozix-493-out 2>&1)
rc=$?
set -e
[ "$rc" = 2 ] || { echo "emu-run guard: exit $rc, want 2: $out" >&2; exit 1; }
case "$out" in
  *"must reside under \$ROOT"*) ;;
  *) echo "emu-run guard: missing diagnostic: $out" >&2; exit 1 ;;
esac

# A path under $ROOT must pass the guard (it may then fail for other reasons,
# e.g. a missing image; the guard message must NOT appear).
guard_out="$REPO_ROOT/build/emu/a2-493-guard-out"
set +e
out2=$(bash "$EMU" -i build/emu/a2-493-guard.po -o build/emu/a2-493-guard-out 2>&1)
set -e
rm -rf "$guard_out"
case "$out2" in
  *"must reside under"*) echo "emu-run guard: false positive: $out2" >&2; exit 1 ;;
esac

echo "emu-run guard: PASS"
