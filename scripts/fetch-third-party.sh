#!/usr/bin/env bash
# Fetch pinned third-party disk images into third_party/cache (git-ignored).
# Pins and provenance: third_party/README.md.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CACHE="$ROOT/third_party/cache"
mkdir -p "$CACHE"

# name|url|sha256
PINS=(
  # maux v1.0 release disk (MIT). 65,536 blocks: the 65,535-block volume
  # plus one zero pad block that MAME's AppleIISd requires. Reproduced
  # bit-for-bit from the public v1.0 tag by os/maux/build.sh (2026-11-29).
  # A2osX 0.95 stable 32 MB image from the repository at a pinned commit.
  "A2osX-STABLE.32MB.po|https://raw.githubusercontent.com/A2osX/A2osX/f3fe66f75c59a78195f40aa66d8047beca62240f/_Media/STABLE.32MB.po|552694eebfc7b3e8263202a5d63c9d240f5230e749a0ff22b4c751530dcf1455"
  "maux-1.0.po|https://github.com/maux-os/maux/releases/download/v1.0/maux-1.0.po|2fa8e7fb49b4c5d6a9c689ac92842e2e64c6c358325703e5a471d262b3a7a75c"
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
  if [[ -n ${A2_THIRD_PARTY_CACHE:-} && -f "$A2_THIRD_PARTY_CACHE/$name" ]] \
      && echo "$sum  $A2_THIRD_PARTY_CACHE/$name" | sha256sum -c --status; then
    echo "[third-party] cache hit $name ($A2_THIRD_PARTY_CACHE)" >&2
    cp -f "$A2_THIRD_PARTY_CACHE/$name" "$f.part"
    mv "$f.part" "$f"
    continue
  fi
  echo "[third-party] fetch $name" >&2
  curl -fsSL --retry 3 -o "$f.part" "$url"
  echo "$sum  $f.part" | sha256sum -c --status || { echo "SHA256 mismatch for $name" >&2; rm -f "$f.part"; exit 1; }
  mv "$f.part" "$f"
done
