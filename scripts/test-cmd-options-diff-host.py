#!/usr/bin/env python3
"""HOST-only validation of tests/diff command-option cases (A2-2315).

Validates coreutils.json and rgrep.json specs (unique names, ProDOS-legal
fixture names, printable single-quote-free args), asserts the required
wc/sort/grep/head/tail/cut/tr option coverage is present, and runs the
host GNU reference side of the A2-2315-added cases in a temp directory.
0 MAME boots; the guest side remains the a2test difftest gate.
"""
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PRODOS = re.compile(r"^[A-Za-z][A-Za-z0-9.]{0,14}$")

# Cases added by A2-2315: name -> expected host exit status class.
NEW_CORE = {
    "wc-lw", "wc-stdin-l", "wc-stdin-wc", "sort-ru", "sort-nu",
    "sort-stdin-r", "grep-i", "grep-n", "grep-ic", "grep-vn",
    "grep-stdin-i", "head-c5", "head-stdin-n2", "tail-default",
    "tail-stdin-n2", "cut-f2", "cut-f24", "cut-f2open", "cut-c-list",
    "cut-stdin-f1", "tr-set2pad", "tr-s-upper", "tr-trans-squeeze",
    "tr-d-range",
}
NEW_RGREP = {
    f"{c}-{s}" for c in ("rgrep", "lrgrep")
    for s in ("count", "invert", "icase-number", "icase-invert", "icase-count")
}

REQUIRED = [
    ({"wc": ["-l"]}, {"wc": ["-w"]}, {"wc": ["-c"]}),
    ({"sort": ["-r"]}, {"sort": ["-n"]}, {"sort": ["-u"]},
     {"sort": ["-r", "-u"]}, {"sort": ["-r", "-n"]}),
    ({"grep": ["-i"]}, {"grep": ["-v"]}, {"grep": ["-n"]},
     {"grep": ["-c"]}, {"grep": ["-i", "-v"]}),
    ({"rgrep": ["-i"]}, {"rgrep": ["-v"]}, {"rgrep": ["-n"]},
     {"rgrep": ["-c"]}, {"rgrep": ["-i", "-n"]}),
    ({"head": ["-n"]}, {"head": ["-c"]}, {"tail": ["-n"]},
     {"tail": ["-c"]}),
    ({"cut": ["-f"]}, {"cut": ["-c"]}, {"cut": ["-b"]}),
    ({"tr": ["-d"]}, {"tr": ["-s"]}, {"tr": ["-c"]}),
]


def flag_seq(args):
    return [a for a in args[1:] if a.startswith("-") and a != "-"]


def covers(cases, want):
    (cmd, flags), = want.items()
    for c in cases:
        if c["args"][0] != cmd:
            continue
        seq = flag_seq(c["args"])
        args = " ".join(c["args"][1:])
        if all(f in args for f in flags):
            return True
    return False


def check_suite(path, new_names):
    data = json.loads(path.read_text())
    cases = data["cases"]
    names = [c["name"] for c in cases]
    assert len(names) == len(set(names)), f"{path.name}: duplicate case names"
    for c in cases:
        for a in c["args"]:
            assert "'" not in a and all(32 <= ord(ch) < 127 for ch in a), \
                f"{c['name']}: bad arg {a!r}"
        for kind in ("files",):
            for fname in c.get(kind, {}):
                assert PRODOS.match(fname) and not fname.upper().startswith("ZZ"), \
                    f"{c['name']}: bad fixture {fname!r}"
    present = NEW_RGREP if path.name == "rgrep.json" else NEW_CORE
    missing = present - set(names)
    assert not missing, f"{path.name}: missing new cases {sorted(missing)}"
    return data, {c["name"]: c for c in cases}


def ref_cmd(case, prefix):
    ref = case.get("ref_args") or case["args"]
    name = ref[0].lstrip("/")
    exe = shutil.which(prefix + name) or shutil.which(name)
    assert exe, f"no host reference for {name}"
    return [exe] + ref[1:]


def run_host(case, prefix):
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        for fname, spec in case.get("files", {}).items():
            text = spec.get("text", "")
            (td / fname).write_bytes(text.encode())
        stdin = case.get("stdin", {}).get("text", "").encode()
        r = subprocess.run(ref_cmd(case, prefix), cwd=td, input=stdin,
                           capture_output=True, timeout=15,
                           env={"LC_ALL": "C", "PATH": "/usr/bin:/bin"})
        return r


def main():
    core, cmap = check_suite(ROOT / "tests/diff/coreutils.json", NEW_CORE)
    rg, rmap = check_suite(ROOT / "tests/diff/rgrep.json", NEW_RGREP)
    all_cases = core["cases"] + rg["cases"]
    for group in REQUIRED:
        for want in group:
            assert covers(all_cases, want), f"missing coverage {want}"

    ran = 0
    for name in sorted(NEW_CORE):
        r = run_host(cmap[name], core.get("reference_prefix", ""))
        assert r.returncode == 0, f"{name}: host rc={r.returncode} {r.stderr!r}"
        ran += 1
    for name in sorted(NEW_RGREP):
        r = run_host(rmap[name], "")
        assert r.returncode == 0, f"{name}: host rc={r.returncode} {r.stderr!r}"
        ran += 1
    print(f"PASS cmd-options-diff-host: {ran} new cases host-run OK; "
          f"coreutils={len(core['cases'])} rgrep={len(rg['cases'])} cases; "
          f"0 MAME boots")
    return 0


if __name__ == "__main__":
    sys.exit(main())
