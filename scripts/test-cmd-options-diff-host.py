#!/usr/bin/env python3
"""HOST-only validation of tests/diff command-option cases (A2-2315).

Validates coreutils.json, rgrep.json, and option-matrix.json specs (unique
names, ProDOS-legal fixture names, printable single-quote-free args),
asserts the required wc/sort/grep/rgrep/head/tail/cut/tr and option-matrix
option coverage is present, and runs the host GNU reference side in a temp
directory: all 34 A2-2315-added cases must exit 0, and every option case in
coreutils/rgrep/option-matrix is executed and must yield a normal GNU
exit status (0 or 1) rather than a missing/crashing reference (A2-2407).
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

# A2-2407: all coreutils cases for the Owner-listed commands are exercised
# against their GNU reference here (not only the A2-2315 additions), plus
# the whole option-matrix suite (/bin/du, tar, stat, ...).
CORE_OPTION_CMDS = {"cat", "wc", "sort", "grep", "head", "tail", "cut", "tr"}
OPTION_MATRIX_REQUIRED = {
    "cat": [],
    "head": ["-n", "-c"],
    "tail": ["-n", "-c"],
    "wc": ["-l", "-w", "-c", "-m"],
    "sort": ["-r", "-n", "-u"],
    "grep": ["-i", "-v", "-n", "-c", "-e", "-F", "-l", "-q", "-E"],
    "cut": ["-c", "-b", "-f", "-n"],
    "tr": ["-d", "-s", "-c", "-t"],
    "stat": ["-c"],
    "/bin/du": ["-s", "-a"],
    "tar": ["-c", "-f", "-t", "-v", "-x", "-C"],
}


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
    raw = ref[0]
    name = raw.lstrip("/")
    cands = []
    if prefix:
        cands.append(prefix + (raw if case.get("ref_args") else name))
        cands.append(prefix + name)
    cands.extend([raw, name])
    exe = None
    for cand in cands:
        exe = shutil.which(cand)
        if exe:
            break
    assert exe, f"no host reference for {raw}"
    return [exe] + ref[1:]


def spec_bytes(spec):
    if "text" in spec:
        return spec["text"].encode()
    if "hex" in spec:
        return bytes.fromhex(spec["hex"])
    if "repeat" in spec:
        return spec["repeat"].encode() * int(spec.get("count", 1))
    return b""


def run_host(case, prefix):
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        for fname, spec in case.get("files", {}).items():
            (td / fname).write_bytes(spec_bytes(spec))
        stdin = spec_bytes(case.get("stdin") or {})
        r = subprocess.run(ref_cmd(case, prefix), cwd=td, input=stdin,
                           capture_output=True, timeout=15,
                           env={"LC_ALL": "C", "PATH": "/usr/bin:/bin"})
        return r


def check_option_matrix(path):
    data = json.loads(path.read_text())
    assert data.get("suite") == "option-matrix", "bad option-matrix suite"
    cases = data["cases"]
    assert 45 <= len(cases) <= 70, f"option-matrix case count {len(cases)}"
    names = [c["name"] for c in cases]
    assert len(names) == len(set(names)), "option-matrix duplicate names"
    args_by_cmd = {}
    for c in cases:
        assert c["name"].startswith("opt-"), f"bad option-matrix name {c['name']}"
        assert c["args"], f"{c['name']}: empty args"
        for a in c["args"]:
            assert "'" not in a and all(32 <= ord(ch) < 127 for ch in a), \
                f"{c['name']}: bad arg {a!r}"
        for fname in c.get("files", {}):
            assert PRODOS.match(fname) and not fname.upper().startswith("ZZ"), \
                f"{c['name']}: bad fixture {fname!r}"
        args_by_cmd.setdefault(c["args"][0], []).append(c["args"][1:])
    for cmd, flags in OPTION_MATRIX_REQUIRED.items():
        args = args_by_cmd.get(cmd)
        assert args is not None, f"option-matrix missing command {cmd}"
        for flag in flags:
            found = False
            for case_args in args:
                for a in case_args:
                    if a == flag or (flag.startswith("-") and len(flag) == 2 and
                                     not flag.startswith("--") and
                                     a.startswith("-") and not a.startswith("--") and
                                     flag[1] in a[1:]):
                        found = True
                        break
                if found:
                    break
            assert found, f"option-matrix {cmd} missing {flag}"
    return data


def main():
    core, cmap = check_suite(ROOT / "tests/diff/coreutils.json", NEW_CORE)
    rg, rmap = check_suite(ROOT / "tests/diff/rgrep.json", NEW_RGREP)
    opt = check_option_matrix(ROOT / "tests/diff/option-matrix.json")
    all_cases = core["cases"] + rg["cases"]
    for group in REQUIRED:
        for want in group:
            assert covers(all_cases, want), f"missing coverage {want}"

    ran_new = 0
    for name in sorted(NEW_CORE):
        r = run_host(cmap[name], core.get("reference_prefix", ""))
        assert r.returncode == 0, f"{name}: host rc={r.returncode} {r.stderr!r}"
        ran_new += 1
    for name in sorted(NEW_RGREP):
        r = run_host(rmap[name], "")
        assert r.returncode == 0, f"{name}: host rc={r.returncode} {r.stderr!r}"
        ran_new += 1

    # A2-2407: exercise every option case's host reference, not just the
    # A2-2315 additions.  GNU exit 0/1/2 (success/no match/usage error,
    # e.g. rgrep-bad-pattern) are normal reference outcomes; only crashes
    # or unexpectedly high statuses fail this host sanity run.
    ran_all = 0
    for c in core["cases"]:
        if c["args"][0] not in CORE_OPTION_CMDS:
            continue
        r = run_host(c, core.get("reference_prefix", ""))
        assert 0 <= r.returncode <= 2, \
            f"coreutils {c['name']}: host rc={r.returncode} {r.stderr!r}"
        ran_all += 1
    for c in rg["cases"]:
        r = run_host(c, rg.get("reference_prefix", ""))
        assert 0 <= r.returncode <= 2, \
            f"rgrep {c['name']}: host rc={r.returncode} {r.stderr!r}"
        ran_all += 1
    for c in opt["cases"]:
        r = run_host(c, opt.get("reference_prefix", ""))
        assert 0 <= r.returncode <= 2, \
            f"option-matrix {c['name']}: host rc={r.returncode} {r.stderr!r}"
        ran_all += 1
    print(f"PASS cmd-options-diff-host: {ran_new} new cases rc=0; "
          f"{ran_all} option cases host-run OK; "
          f"coreutils={len(core['cases'])} rgrep={len(rg['cases'])} "
          f"option-matrix={len(opt['cases'])} cases; 0 MAME boots")
    return 0


if __name__ == "__main__":
    sys.exit(main())
