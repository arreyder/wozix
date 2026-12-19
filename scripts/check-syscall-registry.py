#!/usr/bin/env python3
"""Check maux system-call numbers against docs/architecture/syscalls.md.

Fails if:
  * an SDK `#define SYS_X n` disagrees with the patched kernel's
    `SYS_X equ n` (inc/*.equ in the patched maux tree);
  * the kernel defines a process call >= 27 that the registry table does
    not list with the same number and name;
  * the kernel's dispatch bound K_DISP_COUNT is below the highest call.
Usage: check-syscall-registry.py [PATCHED_MAUX_DIR]
"""
import pathlib
import re
import sys

root = pathlib.Path(__file__).resolve().parent.parent
maux = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else root / "third_party/src/maux-patched"
num = r"(\$[0-9A-Fa-f]+|0x[0-9A-Fa-f]+|\d+)"


def val(s):
    s = s.strip()
    return int(s[1:], 16) if s.startswith("$") else int(s, 0)


kernel = {}
for f in (maux / "inc").glob("*.equ"):
    for m in re.finditer(r"^(SYS_[A-Z0-9_]+)\s+equ\s+" + num, f.read_text(errors="replace"), re.M):
        kernel[m[1]] = val(m[2])
if not kernel:
    sys.exit(f"no SYS_* equates under {maux}/inc (build the patched tree first)")

problems = []
sdk = {}
for f in (root / "sdk/maux").rglob("*"):
    if f.suffix not in (".c", ".h", ".s", ".S"):
        continue
    for m in re.finditer(r"#define\s+(SYS_[A-Z0-9_]+)\s+" + num, f.read_text(errors="replace")):
        sdk.setdefault(m[1], set()).add((val(m[2]), f.relative_to(root).as_posix()))
aliases = {"SYS_GETEOF": "SYS_GET_EOF", "SYS_SETEOF": "SYS_SET_EOF", "SYS_GETMARK": "SYS_GET_MARK", "SYS_SETMARK": "SYS_SET_MARK"}
for name, defs in sorted(sdk.items()):
    kname = aliases.get(name, name)
    if kname not in kernel:
        continue  # SDK-only helper names (e.g. SYS_FLUSH) are not kernel calls
    for v, where in sorted(defs):
        if v != kernel[kname]:
            problems.append(f"{where}: {name} = {v}, kernel {kname} = {kernel[kname]}")

reg = {}
doc = (root / "docs/architecture/syscalls.md").read_text()
numbering = doc.split("## 1. Numbering", 1)[1].split("\n## ", 1)[0]
for m in re.finditer(r"^\|\s*(\d+)\s*\|\s*`(SYS_[A-Z0-9_]+)`", numbering, re.M):
    reg[int(m[1])] = m[2]
for name, v in sorted(kernel.items(), key=lambda kv: kv[1]):
    if 27 <= v < 0x40 and reg.get(v) != name:
        problems.append(f"kernel {name} = {v} is not registered as such in docs/architecture/syscalls.md")
for v, name in reg.items():
    if kernel.get(name) != v:
        problems.append(f"registry lists {name} = {v}, kernel has {kernel.get(name)}")

disp = re.search(r"^K_DISP_COUNT\s+equ\s+" + num, (maux / "inc/kdisp.equ").read_text(), re.M)
top = max(v for v in kernel.values() if v < 0x40)
if not disp or val(disp[1]) < top:
    problems.append(f"K_DISP_COUNT {disp and val(disp[1])} below highest process call {top}")

for p in problems:
    print("syscall registry:", p)
print(f"syscall registry: {len(kernel)} kernel calls, {len(sdk)} SDK names, {len(reg)} registered; {len(problems)} problem(s)")
sys.exit(1 if problems else 0)
