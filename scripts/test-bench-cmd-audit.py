#!/usr/bin/env python3
"""Permanent HOST self-test for scripts/bench-cmd-audit.py (A2-1432).

Runs the runner only through --mock-fixture (never a serial device) and
checks: live /bin diffing against the real in-tree manifest (including
inherited-only entries), clean / missing-help / broken-flag / stubbed /
timeout verdicts, the destructive-command skip guard, the no-transport
and serial-refusal guard rails, and 2x byte-identical JSON + Markdown.
"""
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FAILURES = []


def check(label, cond):
    print(f"{'PASS' if cond else 'FAIL'}: {label}")
    if not cond:
        FAILURES.append(label)


def run_cli(args):
    return subprocess.run(
        [sys.executable, str(ROOT / "scripts/bench-cmd-audit.py"), *args],
        cwd=ROOT, capture_output=True, text=True,
    )


FIXTURE = {
    "bin": [
        "msh", "awk", "cc", "tar", "ed", "fsck", "shutdown", "spflash",
        "cutover", "zeta-oldtool", "httpd",
    ],
    "results": {
        "msh": {"exit": 0, "stdout": "usage: msh [-c cmd]\n", "stderr": ""},
        "awk": {"exit": 0, "stdout": "awk reads a program\n", "stderr": ""},
        "cc": {"exit": 2, "stdout": "", "stderr": "usage: cc [-c] file\n"},
        "tar": {"exit": 0, "stdout": "tar: not implemented yet\n", "stderr": ""},
        "ed": {"timeout": True},
        "httpd": {"exit": 0, "stdout": "", "stderr": "usage: httpd [port]\n"},
        # Destructive names carry tempting clean probes: the guard must
        # skip them anyway and never consult these entries.
        "fsck": {"exit": 0, "stdout": "usage: fsck\n", "stderr": ""},
        "shutdown": {"exit": 0, "stdout": "usage: shutdown\n", "stderr": ""},
        "spflash": {"exit": 0, "stdout": "usage: spflash\n", "stderr": ""},
    },
}


def main():
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        fixture_path = td / "fixture.json"
        fixture_path.write_text(json.dumps(FIXTURE))
        outs = []
        for i in (1, 2):
            j, m = td / f"r{i}.json", td / f"r{i}.md"
            r = run_cli([
                "--mock-fixture", str(fixture_path),
                "--json-out", str(j), "--md-out", str(m),
            ])
            check(f"run {i} exit 0", r.returncode == 0)
            outs.append((j.read_bytes(), m.read_bytes()))
        check("2x JSON byte-identical", outs[0][0] == outs[1][0])
        check("2x Markdown byte-identical", outs[0][1] == outs[1][1])
        print("json sha256: " + hashlib.sha256(outs[0][0]).hexdigest())
        print("md sha256: " + hashlib.sha256(outs[0][1]).hexdigest())

        report = json.loads(outs[0][0])
        verdicts = {r["name"]: r["verdict"] for r in report["rows"]}
        expect = {
            "msh": "clean",
            "awk": "missing-help",
            "cc": "broken-flag",
            "tar": "stubbed",
            "ed": "timeout",
            "httpd": "clean",
            "fsck": "skipped-destructive",
            "shutdown": "skipped-destructive",
            "spflash": "skipped-destructive",
            "cutover": "skipped-destructive",
            "zeta-oldtool": "inherited-only",
        }
        for name, want in expect.items():
            check(f"verdict {name} == {want}", verdicts.get(name) == want)
        check("live_count is 11", report["live_count"] == 11)
        check("in_tree_count is 127", report["in_tree_count"] == 127)
        check("inherited_only lists zeta-oldtool only",
              report["inherited_only"] == ["zeta-oldtool"])
        check("missing_on_target includes httpd-free in-tree names (e.g. awk is live, trigram absent)",
              "zx02-notreal" not in report["missing_on_target"]
              and "pkg" in report["missing_on_target"])
        check("counts sum to live_count",
              sum(report["counts"].values()) == report["live_count"])
        check("json is sorted-keys deterministic",
              outs[0][0].decode() == json.dumps(report, indent=2, sort_keys=True) + "\n")
        md = outs[0][1].decode()
        check("markdown names every verdict member",
              all(v in md for v in ("clean", "missing-help", "broken-flag",
                                    "stubbed", "timeout",
                                    "skipped-destructive", "inherited-only")))

        # Guard rails: no transport at all, and bare serial device.
        r = run_cli(["--json-out", str(td / "x.json"), "--md-out", str(td / "x.md")])
        check("no-transport invocation refused (nonzero)", r.returncode != 0)
        check("no-transport message names the mock/transport choice",
              "mock" in (r.stderr + r.stdout).lower())
        r = run_cli([
            "--serial-device", "/dev/ttyUSB0",
            "--json-out", str(td / "y.json"), "--md-out", str(td / "y.md"),
        ])
        check("bare --serial-device /dev/ttyUSB0 refused (nonzero)",
              r.returncode != 0)
        check("serial refusal says refusing/allow-physical",
              "refus" in (r.stderr + r.stdout).lower()
              or "allow-physical" in (r.stderr + r.stdout))

    print(f"{len(FAILURES)} failed" if FAILURES else "all checks passed")
    return 1 if FAILURES else 0


if __name__ == "__main__":
    raise SystemExit(main())
