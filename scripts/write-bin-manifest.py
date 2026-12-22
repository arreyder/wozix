#!/usr/bin/env python3
"""A2-3123: machine-readable /bin manifest for a direct workstation image.

Writes deterministic JSON (wozix-bin-manifest-v1): every regular file in
the image /bin, hashed from the finished image bytes, with name ->
source/version/build/hash/toolchain.  Patched native text tools get source and toolchain provenance.

usage: write-bin-manifest.py --image FILE --manifest FILE [--git-sha HEX]
"""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--git-sha", default="")
    ap.add_argument("--native-tools", nargs="+", default=[])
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
    if not set(args.native_tools) <= set(names):
        sys.exit("write-bin-manifest: native tool missing from /bin")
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
        if name in args.native_tools:
            built = root / "third_party" / "src" / "maux-patched" / "build" / (name + ".bin")
            if data != built.read_bytes():
                sys.exit("write-bin-manifest: /bin/%s differs from %s" % (name, built))
            e.update(source="third_party/src/maux-patched/src/bin/%s.s" % name,
                     version="maux patch 0044", toolchain="merlin32")
        entries[name] = e
    doc = {"schema": "wozix-bin-manifest-v1", "git_sha": args.git_sha,
           "image": image.name, "bin": entries}
    out = Path(args.manifest)
    out.write_text(json.dumps(doc, indent=1, sort_keys=True) + "\n")
    print("write-bin-manifest: %d entries -> %s" % (len(entries), out))


if __name__ == "__main__":
    main()
