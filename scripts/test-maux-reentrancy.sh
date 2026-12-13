#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
make maux-sdk
python3 -I -B scripts/check-maux-reentrancy.py
