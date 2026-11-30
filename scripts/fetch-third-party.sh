#!/usr/bin/env bash
# Fetch pinned third-party disk images into third_party/cache (git-ignored).
# Pins and provenance: third_party/README.md.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CACHE="$ROOT/third_party/cache"
mkdir -p "$CACHE"

# name|url|sha256
PINS=(
  # ProDOS 8 v2.4.3 (John Brooks, 2023-12-30 build of PRODOS/BASIC.SYSTEM).
  # Served from AppleWin's repository at a pinned commit over HTTPS; the
  # canonical https://releases.prodos8.com host presents a certificate for
  # the wrong name (2026-11-29). Byte-identical to the http:// copy there.
  "ProDOS_2_4_3.po|https://raw.githubusercontent.com/AppleWin/AppleWin/d3c98baeca3d1b79651080fcc0fb8a4528bf0b78/bin/ProDOS_2_4_3.po|398d333cb2ab92df9f8bb2cf64b946f2567116910eb8359cf4bdee5d4194f0fa"
)

for pin in "${PINS[@]}"; do
  IFS='|' read -r name url sum <<<"$pin"
  f="$CACHE/$name"
  if [[ -f $f ]] && echo "$sum  $f" | sha256sum -c --status; then continue; fi
  echo "[third-party] fetch $name" >&2
  curl -fsSL --retry 3 -o "$f.part" "$url"
  echo "$sum  $f.part" | sha256sum -c --status || { echo "SHA256 mismatch for $name" >&2; rm -f "$f.part"; exit 1; }
  mv "$f.part" "$f"
done
