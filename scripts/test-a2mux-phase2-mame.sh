#!/usr/bin/env bash
# A2-1600: the a2mux MAME lifecycle harness was renamed to
# scripts/test-a2mux-mame.sh (it now covers Phases 2-4).  This thin wrapper
# keeps any existing caller green.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
exec "$here/test-a2mux-mame.sh" "$@"
