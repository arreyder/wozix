#!/usr/bin/env bash
# a2-host-only: yes
# A2-3706 (CI-01): wire scripts/test-wpu-slot1-stream-host.sh into the
# HOST drop-in gate. Pure host C (0 MAME boots, 0 Docker, no card needed).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
exec bash "$ROOT/scripts/test-wpu-slot1-stream-host.sh"
