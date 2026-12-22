#!/usr/bin/env python3
"""A2-3123: machine-readable /bin manifest for a direct workstation image.

Writes deterministic JSON (wozix-bin-manifest-v1): every regular file in
the image /bin, hashed from the finished image bytes, with name ->
source/version/build/hash/toolchain.  sbase ports get full provenance.

usage: write-bin-manifest.py --image FILE --manifest FILE [--git-sha HEX]
"""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

SBASE_PIN = "c546c3a5724c81cee9a11d816a38ccdf17472129"
TOOLCHAIN = "llvm-mos-repaired -Oz -ffunction-sections -fdata-sections"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--git-sha", default="")
    ap.add_argument("--sbase-ports", nargs="+", default=[])
    args = ap.parse_args()
    root = Path(__file__).resolve().parent.parent
    image = Path(args.image).resolve()
    a2minix = root / "build" / "tools" / "a2minix"
    if not a2minix.is_file():
        sys.exit("write-bin-manifest: missing %s" % a2minix)
    r = subprocess.run([str(a2minix), "ls", str(image), "/bin"],
                       capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit("write-bin-manifest: a2minix ls failed: %s" % r.stderr.strip())
    # cmd/a2minix: plain ls emits one name per line, appending / to
    # directories; unlike ls -l it has no mode/size columns.
    names = sorted(n for n in r.stdout.splitlines()
                   if n and n not in (".", "..") and not n.endswith("/"))
    if not set(args.sbase_ports) <= set(names):
        sys.exit("write-bin-manifest: staged sbase port missing from /bin")
    if not names:
        sys.exit("write-bin-manifest: empty /bin listing")
    entries = {}
    for name in names:
        r = subprocess.run([str(a2minix), "cat", str(image), "/bin/" + name],
                           capture_output=True)
        if r.returncode != 0:
            sys.exit("write-bin-manifest: cannot read /bin/%s" % name)
        data = r.stdout
        e = {"sha256": hashlib.sha256(data).hexdigest(), "size": len(data)}
        if name in args.sbase_ports:
            built = root / "build" / "bin" / "ports" / (name + ".bin")
            if data != built.read_bytes():
                sys.exit("write-bin-manifest: /bin/%s differs from %s" % (name, built))
            e.update(source="third_party/src/sbase/%s.c" % name,
                     version="sbase %s" % SBASE_PIN, toolchain=TOOLCHAIN)
        entries[name] = e
    doc = {"schema": "wozix-bin-manifest-v1", "git_sha": args.git_sha,
           "image": image.name, "bin": entries}
    out = Path(args.manifest)
    out.write_text(json.dumps(doc, indent=1, sort_keys=True) + "\n")
    print("write-bin-manifest: %d entries -> %s" % (len(entries), out))


if __name__ == "__main__":
    main()
