#!/usr/bin/env bash
# HOST-only deterministic tests for tools/wozix-sysupdate.py (A2-2039).
# No MAME, no Docker, no serial devices, no card writes.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TOOL="$ROOT/tools/wozix-sysupdate.py"
W="$(mktemp -d "${TMPDIR:-/tmp}/wozix-sysupdate-test.XXXXXX")"
trap 'rm -rf "$W"' EXIT
export TMPDIR="$W"
cd "$W"
PASS=0; FAILN=0
ok()   { PASS=$((PASS+1)); echo "ok   $*"; }
bad()  { FAILN=$((FAILN+1)); echo "FAIL $*"; }
expect_rc() { # want desc cmd...
  local want="$1" desc="$2"; shift 2
  "$@" >out.txt 2>err.txt; local rc=$?
  if [ "$rc" = "$want" ]; then ok "$desc (rc=$rc) $(head -c 120 err.txt | tr '\n' ' ')"
  else bad "$desc: rc=$rc want $want; $(cat out.txt err.txt | head -c 300)"; fi
}
T() { python3 "$TOOL" "$@"; }

# deterministic Ed25519 keys from fixed seeds (PKCS#8 DER prefix + 32-byte seed)
# PEM is emitted at runtime by openssl; no literal private-key block lives in source.
mkkey() {
  local der="$2.der"
  python3 - "$1" "$der" <<'EOF'
import hashlib, sys
seed = hashlib.sha256(sys.argv[1].encode()).digest()
open(sys.argv[2], "wb").write(bytes.fromhex("302e020100300506032b657004220420") + seed)
EOF
  openssl pkey -inform DER -in "$der" -outform PEM -out "$2" || exit 1
  rm -f "$der"
  openssl pkey -in "$2" -pubout -out "${2%.pem}.pub" 2>/dev/null || exit 1
}
mkkey release-seed rel.pem
mkkey attacker-seed evil.pem

# deterministic 16 MiB images from a seeded SHA-256 stream
mkimg() { python3 - "$1" "$2" <<'EOF'
import hashlib, sys
seed, out = sys.argv[1].encode(), sys.argv[2]
blk = b"".join(hashlib.sha256(seed + i.to_bytes(4, "little")).digest() for i in range(2048))  # 64 KiB
with open(out, "wb") as f:
    for c in range(256):
        f.write(hashlib.sha256(seed + b"c" + c.to_bytes(2, "little")).digest() + blk[32:])
EOF
}
mkimg v1 v1.hdv
mkimg v2 v2.hdv
C1=1111111111111111111111111111111111111111
C2=2222222222222222222222222222222222222222

expect_rc 0 "pack v2 -> slot B, rbi 2"  T pack --image v2.hdv --slot B --commit $C2 --source-date-epoch 1766100000 --rollback-index 2 --version 2.0 --signing-key rel.pem --out v2B.json
expect_rc 0 "pack again (determinism)"  T pack --image v2.hdv --slot B --commit $C2 --source-date-epoch 1766100000 --rollback-index 2 --version 2.0 --signing-key rel.pem --out v2B.again.json
if cmp -s v2B.json v2B.again.json; then ok "manifest byte-identical across packs"; else bad "manifest not deterministic"; fi
expect_rc 0 "verify valid"              T verify --manifest v2B.json --image v2.hdv --slot B --pubkey rel.pub

# --- tampered ---
cp v2.hdv flip.hdv; printf '\xff' | dd of=flip.hdv bs=1 seek=8388608 conv=notrunc status=none
expect_rc 1 "tampered image (1 byte)"   T verify --manifest v2B.json --image flip.hdv --slot B --pubkey rel.pub
python3 -c "
import json;m=json.load(open('v2B.json'));m['release']['rollback_index']=99
open('tam-body.json','w').write(json.dumps(m))"
expect_rc 1 "tampered signed body (rbi)" T verify --manifest tam-body.json --image v2.hdv --slot B --pubkey rel.pub
python3 -c "
import json;m=json.load(open('v2B.json'));m['target']['slot']='A'
open('tam-slot.json','w').write(json.dumps(m))"
expect_rc 1 "tampered slot field (re-target)" T verify --manifest tam-slot.json --image v2.hdv --slot A --pubkey rel.pub
python3 -c "
import json;m=json.load(open('v2B.json'));m['chunks'][7]='0'*64
open('tam-chunk.json','w').write(json.dumps(m))"
expect_rc 1 "tampered chunk digest"     T verify --manifest tam-chunk.json --image v2.hdv --slot B --pubkey rel.pub
python3 -c "
import json;m=json.load(open('v2B.json'));m['target']['device']='unit1'
open('tam-unit1.json','w').write(json.dumps(m))"
expect_rc 1 "device=unit1 refused"      T verify --manifest tam-unit1.json --image v2.hdv --slot B --pubkey rel.pub
python3 -c "
import json;m=json.load(open('v2B.json'));m['extra']=1
open('tam-extra.json','w').write(json.dumps(m))"
expect_rc 1 "unknown key refused"       T verify --manifest tam-extra.json --image v2.hdv --slot B --pubkey rel.pub
expect_rc 1 "wrong trusted key"         T verify --manifest v2B.json --image v2.hdv --slot B --pubkey evil.pub
expect_rc 0 "attacker packs own manifest" T pack --image flip.hdv --slot B --commit $C2 --source-date-epoch 1 --rollback-index 9 --signing-key evil.pem --out evil.json
expect_rc 1 "attacker manifest vs release key" T verify --manifest evil.json --image flip.hdv --slot B --pubkey rel.pub

# --- wrong slot ---
expect_rc 1 "wrong slot (B manifest -> A)" T verify --manifest v2B.json --image v2.hdv --slot A --pubkey rel.pub
expect_rc 1 "invalid slot C"            T verify --manifest v2B.json --image v2.hdv --slot C --pubkey rel.pub

# --- truncated ---
head -c 16777215 v2.hdv > trunc.hdv
expect_rc 1 "truncated image (-1 byte)" T verify --manifest v2B.json --image trunc.hdv --slot B --pubkey rel.pub
head -c 8388608 v2.hdv > half.hdv
expect_rc 1 "pack truncated image"      T pack --image half.hdv --slot B --commit $C2 --source-date-epoch 1 --rollback-index 2 --signing-key rel.pem --out x.json
head -c 4000 v2B.json > trunc.json
expect_rc 1 "truncated manifest"        T verify --manifest trunc.json --image v2.hdv --slot B --pubkey rel.pub
cat v2.hdv v2.hdv | head -c 16777728 > over.hdv
expect_rc 1 "oversized image (+512)"    T verify --manifest v2B.json --image over.hdv --slot B --pubkey rel.pub

# --- A/B lifecycle + rollback ---
expect_rc 0 "bcb-init active A"         T bcb-init --out bcb.bin --active A
expect_rc 1 "stage B manifest as slot A refused" T bcb-stage --bcb bcb.bin --manifest v2B.json --image v2.hdv --slot A --pubkey rel.pub
T pack --image v2.hdv --slot A --commit $C2 --source-date-epoch 1766100000 --rollback-index 2 --signing-key rel.pem --out v2A.json
expect_rc 1 "stage A-signed into active slot A refused" T bcb-stage --bcb bcb.bin --manifest v2A.json --image v2.hdv --slot A --pubkey rel.pub
grep -q "active slot" err.txt && ok "active-slot rule fired" || bad "active-slot rule not reached: $(cat err.txt)"
expect_rc 1 "stage wrong slot image"    T bcb-stage --bcb bcb.bin --manifest v2B.json --image v1.hdv --slot B --pubkey rel.pub
expect_rc 0 "stage v2 into B"           T bcb-stage --bcb bcb.bin --manifest v2B.json --image v2.hdv --slot B --pubkey rel.pub
cp bcb.bin bcb-staged.bin
expect_rc 0 "boot 1 tries pending B"    T bcb-boot --bcb bcb.bin
grep -q "slot=B" out.txt && ok "boot1 selected B" || bad "boot1 not B"
T bcb-boot --bcb bcb.bin >/dev/null; T bcb-boot --bcb bcb.bin >/dev/null
expect_rc 0 "boot 4 after 3 failed tries" T bcb-boot --bcb bcb.bin
grep -q "slot=A" out.txt && ok "auto-rollback to A after tries exhausted" || bad "no fallback: $(cat out.txt)"
T bcb-show --bcb bcb.bin | grep -q '"B": {"rollback_index": 2, "sha256": "[0-9a-f]*", "state": "bad"' && ok "slot B marked bad" || bad "B not bad: $(T bcb-show --bcb bcb.bin)"
cp bcb-staged.bin bcb.bin
T bcb-boot --bcb bcb.bin >/dev/null
expect_rc 0 "commit healthy B"          T bcb-commit --bcb bcb.bin
T bcb-show --bcb bcb.bin | grep -q '"active": "B", "booted": "B", "min_rollback": 2' && ok "B active, min_rollback raised to 2" || bad "commit state: $(T bcb-show --bcb bcb.bin)"
expect_rc 0 "pack v1 -> slot A, rbi 1 (older)" T pack --image v1.hdv --slot A --commit $C1 --source-date-epoch 1766000000 --rollback-index 1 --signing-key rel.pem --out v1A.json
expect_rc 0 "verify old v1 without device state" T verify --manifest v1A.json --image v1.hdv --slot A --pubkey rel.pub
expect_rc 1 "rollback refused (rbi 1 < min 2)" T verify --manifest v1A.json --image v1.hdv --slot A --pubkey rel.pub --bcb bcb.bin
expect_rc 1 "stage rollback refused"   T bcb-stage --bcb bcb.bin --manifest v1A.json --image v1.hdv --slot A --pubkey rel.pub
expect_rc 1 "commit with nothing booted" T bcb-commit --bcb bcb-staged.bin

# --- BCB integrity ---
cp bcb.bin bcbflip.bin; printf '\x01' | dd of=bcbflip.bin bs=1 seek=40 conv=notrunc status=none
expect_rc 1 "BCB bit flip (CRC)"        T bcb-show --bcb bcbflip.bin
head -c 511 bcb.bin > bcbtr.bin
expect_rc 1 "truncated BCB"             T bcb-show --bcb bcbtr.bin
SHA_BCB=$(sha256sum bcb.bin | cut -d' ' -f1)
echo "pins: v2B.json $(sha256sum v2B.json | cut -d' ' -f1) $(wc -c < v2B.json)B; bcb.bin $SHA_BCB 512B"
echo "summary: $PASS passed, $FAILN failed"
[ "$FAILN" = 0 ]
