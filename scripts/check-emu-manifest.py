#!/usr/bin/env python3
"""Check an a2test emulator run against tests/integration/emu-cases.tsv.

Usage: check-emu-manifest.py RUN_OUTPUT [REGISTERED_CASES_FILE]
Fails if a registered case is not in the manifest, a manifest case is not
registered, or a required case did not PASS in RUN_OUTPUT.
"""
import pathlib
import re
import sys

root = pathlib.Path(__file__).resolve().parent.parent
manifest = {}
for line in (root / "tests/integration/emu-cases.tsv").read_text().splitlines():
    if not line.strip() or line.startswith("#"):
        continue
    name, kind, *reason = line.split("\t")
    if kind not in ("required", "manual") or (kind == "manual" and not "".join(reason).strip()):
        sys.exit(f"manifest: bad entry {line!r}")
    manifest[name] = kind
run = pathlib.Path(sys.argv[1]).read_text()
results = dict(m.group(2, 1) for m in re.finditer(r"^(PASS|FAIL|BLOCKED)\s+(\S+)", run, re.M))
registered = set(pathlib.Path(sys.argv[2]).read_text().split()) if len(sys.argv) > 2 else set(results)
problems = []
problems += [f"registered case {n} is not in the manifest" for n in sorted(registered - set(manifest))]
problems += [f"manifest case {n} is no longer registered" for n in sorted(set(manifest) - registered)]
for n, kind in sorted(manifest.items()):
    if kind == "required" and results.get(n) != "PASS":
        problems.append(f"required case {n}: {results.get(n, 'NOT RUN')}")
for p in problems:
    print("manifest:", p)
req = sum(1 for k in manifest.values() if k == "required")
ok = sum(1 for n, k in manifest.items() if k == "required" and results.get(n) == "PASS")
print(f"manifest: {ok}/{req} required cases passed; {len(problems)} problem(s)")
sys.exit(1 if problems else 0)
