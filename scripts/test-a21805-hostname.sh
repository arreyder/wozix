#!/bin/sh
# A2-1805 hostname gate: the tracked etc/hostname + etc/hosts configuration,
# hostname(1) against a temp file, the resolver core against the real
# etc/hosts, and the consumer/patch audit; plain and under ASan/UBSan.
set -e
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
python3 -I -B "$ROOT/scripts/test-a21805-hostname.py" "$@"
python3 -I -B "$ROOT/scripts/test-a21805-hostname.py" --asan "$@"
