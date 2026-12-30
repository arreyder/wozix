#!/usr/bin/env python3
"""Deterministic physical-bench /bin/* audit runner (A2-1432, HOST-tested).

This runner is meant to be executed later by Agent 0 / the owner on the
physical Enhanced //e bench. It is NEVER run against /dev/ttyUSB0 by
default and never in HOST tests: the only transport wired up by default
is the mock fixture transport used by scripts/test-bench-cmd-audit.py.

Transports (pluggable CommandRunner interface):
  MockRunner     --fixture JSON: HOST-only, deterministic.
  ShellRunner    --shell-prefix CMD...: runs probes through an explicit
                  owner-supplied command prefix (for example an ssh or
                  serial-console bridge the owner already sanctions).
  SerialRunner   --serial-device PATH: placeholder interface for a future
                  owner-authorized bench transport. Refuses to open any
                  device unless --allow-physical is also given, and the
                  device path is used only by that future wiring.

What it does:
  (a) enumerates live /bin entries on the target and diffs them against
      the in-tree manifest from scripts/audit-bin-commands.py, flagging
      inherited-only entries (live but not in the in-tree list, for
      example upstream maux 1.0 release binaries);
  (b) runs one bounded, read-only `--help` probe per in-tree, live,
      non-destructive command from a fixed safe allowlist policy:
      destructive/state-mutating names are always skipped, never probed;
  (c) emits deterministic JSON + Markdown reports (sorted, no
      timestamps) with verdicts: clean, missing-help, broken-flag,
      stubbed, timeout, skipped-destructive, inherited-only.

Probe classification (on stdout+stderr of `<cmd> --help`, bounded by
--timeout seconds):
  timeout                                   -> timeout
  real stub marker (tightened A2-1432 set)  -> stubbed
  no usage/help text at all                 -> missing-help
  usage text present but exit != 0          -> broken-flag
  otherwise                                 -> clean
"""
import argparse
import importlib.util
import json
import re
import subprocess
import sys
from pathlib import Path

DESTRUCTIVE = {
    "mkfs", "mkswap", "fsck", "rm", "dd", "shutdown", "bye", "halt",
    "reboot", "spflash", "cutover", "fdisk", "format", "poweroff",
    "init", "rmdir", "mv", "cp", "chmod", "chown", "ln", "mount",
    "umount", "kill", "reboot",
}
VERDICTS = (
    "clean", "missing-help", "broken-flag", "stubbed", "timeout",
    "skipped-destructive", "inherited-only",
)
RE_STUB_REAL = re.compile(
    r"\bTODO\b|\bFIXME\b|not implemented|unimplemented"
    r"|ENOSYS stub|SDK stub|is a stub|stub until|stub implementation",
    re.IGNORECASE,
)
RE_USAGE = re.compile(r"usage:", re.IGNORECASE)


class ProbeTimeout(Exception):
    pass


class CommandRunner:
    """Transport interface: list_bin() + run_probe(name, timeout)."""

    def list_bin(self):
        raise NotImplementedError

    def run_probe(self, name, timeout):
        """Return (exit_code, stdout, stderr) or raise ProbeTimeout."""
        raise NotImplementedError


class MockRunner(CommandRunner):
    def __init__(self, fixture):
        self.bin_entries = sorted(fixture.get("bin", []))
        self.results = fixture.get("results", {})

    def list_bin(self):
        return list(self.bin_entries)

    def run_probe(self, name, timeout):
        spec = self.results.get(name)
        if spec is None:
            raise ProbeTimeout(f"no mock probe for {name}")
        if spec.get("timeout"):
            raise ProbeTimeout(name)
        return (
            int(spec.get("exit", 0)),
            str(spec.get("stdout", "")),
            str(spec.get("stderr", "")),
        )


class ShellRunner(CommandRunner):
    """Owner-supplied shell prefix transport (never a default).

    `prefix` is a command startswith list, e.g. ["ssh", "apple@bench"].
    list_bin runs `<prefix> ls /bin`; probes run `<prefix> /bin/<name> --help`.
    """

    def __init__(self, prefix):
        if not prefix:
            raise SystemExit("bench-cmd-audit: empty --shell-prefix")
        self.prefix = list(prefix)

    def _run(self, argv, timeout):
        try:
            p = subprocess.run(
                self.prefix + argv, capture_output=True, text=True,
                timeout=timeout, check=False,
            )
        except subprocess.TimeoutExpired as exc:
            raise ProbeTimeout(str(argv)) from exc
        return p.returncode, p.stdout or "", p.stderr or ""

    def list_bin(self):
        code, out, _ = self._run(["ls", "/bin"], timeout=30)
        if code != 0:
            raise SystemExit(f"bench-cmd-audit: ls /bin failed (exit {code})")
        return sorted(
            line.strip().rsplit("/", 1)[-1]
            for line in out.splitlines() if line.strip()
        )

    def run_probe(self, name, timeout):
        return self._run([f"/bin/{name}", "--help"], timeout=timeout)


class SerialRunner(CommandRunner):
    """Future owner-authorized serial bench transport (interface only).

    Refuses construction unless the caller explicitly passes
    allow_physical=True. Even then, opening the device is left to the
    future bench wiring: this class exists so the guard rail and the
    interface are pinned by HOST tests long before any bench run.
    """

    def __init__(self, device, allow_physical=False):
        if not allow_physical:
            raise SystemExit(
                "bench-cmd-audit: refusing serial device without "
                "--allow-physical (HOST default: never open a bench "
                "serial device)"
            )
        self.device = device

    def list_bin(self):
        raise NotImplementedError(
            "serial bench transport not wired; use --shell-prefix or --mock-fixture"
        )

    def run_probe(self, name, timeout):
        raise NotImplementedError(
            "serial bench transport not wired; use --shell-prefix or --mock-fixture"
        )


def in_tree_names(root):
    spec = importlib.util.spec_from_file_location(
        "audit_bin_commands", Path(root) / "scripts/audit-bin-commands.py"
    )
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    names, _, _ = mod.shipped_names(Path(root))
    return set(names)


def classify(exit_code, stdout, stderr):
    text = stdout + stderr
    if RE_STUB_REAL.search(text):
        return "stubbed"
    if not RE_USAGE.search(text):
        return "missing-help"
    if exit_code != 0:
        return "broken-flag"
    return "clean"


def audit(runner, in_tree, timeout):
    live = sorted(runner.list_bin())
    live_set = set(live)
    rows = []
    for name in live:
        if name in DESTRUCTIVE:
            rows.append({"name": name, "verdict": "skipped-destructive", "detail": "destructive allowlist guard"})
            continue
        if name not in in_tree:
            rows.append({"name": name, "verdict": "inherited-only", "detail": "live on target, not in in-tree manifest"})
            continue
        try:
            code, out, err = runner.run_probe(name, timeout=timeout)
        except ProbeTimeout:
            rows.append({"name": name, "verdict": "timeout", "detail": f"no reply within {timeout}s"})
            continue
        verdict = classify(code, out, err)
        rows.append({"name": name, "verdict": verdict, "detail": f"exit {code}"})
    counts = {v: 0 for v in VERDICTS}
    for r in rows:
        counts[r["verdict"]] += 1
    return {
        "live_count": len(live),
        "in_tree_count": len(in_tree),
        "missing_on_target": sorted(in_tree - live_set),
        "inherited_only": sorted(
            n for n in live_set - in_tree if n not in DESTRUCTIVE
        ),
        "counts": counts,
        "rows": rows,
    }


def render_json(report):
    return json.dumps(report, indent=2, sort_keys=True) + "\n"


def render_md(report):
    out = []
    out.append("# Physical /bin/* bench audit report (A2-1432)")
    out.append("")
    out.append(
        "Deterministic runner output from `scripts/bench-cmd-audit.py`. "
        "No wall-clock timestamps; identical inputs give byte-identical reports."
    )
    out.append("")
    out.append("## Summary")
    out.append("")
    out.append(f"- Live /bin entries: {report['live_count']}")
    out.append(f"- In-tree manifest entries: {report['in_tree_count']}")
    for verdict in VERDICTS:
        out.append(f"- {verdict}: {report['counts'].get(verdict, 0)}")
    out.append(f"- Missing on target ({len(report['missing_on_target'])}): "
               + (", ".join(report["missing_on_target"]) or "-"))
    out.append(f"- Inherited-only ({len(report['inherited_only'])}): "
               + (", ".join(report["inherited_only"]) or "-"))
    out.append("")
    out.append("## Per-command verdicts")
    out.append("")
    out.append("| Command | Verdict | Detail |")
    out.append("|---|---|---|")
    for r in report["rows"]:
        out.append(f"| {r['name']} | {r['verdict']} | {r['detail']} |")
    out.append("")
    return "\n".join(out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", default=None)
    ap.add_argument("--mock-fixture", default=None, help="HOST-only fixture JSON")
    ap.add_argument("--shell-prefix", nargs="*", default=None,
                    help="owner-supplied transport prefix, e.g. --shell-prefix ssh host")
    ap.add_argument("--serial-device", default=None)
    ap.add_argument("--allow-physical", action="store_true",
                    help="explicit owner authorization for a serial bench transport")
    ap.add_argument("--timeout", type=int, default=15)
    ap.add_argument("--json-out", required=True)
    ap.add_argument("--md-out", required=True)
    args = ap.parse_args(argv)
    root = Path(args.root) if args.root else Path(__file__).resolve().parent.parent

    if args.mock_fixture:
        fixture = json.loads(Path(args.mock_fixture).read_text())
        runner = MockRunner(fixture)
    elif args.serial_device:
        runner = SerialRunner(args.serial_device, allow_physical=args.allow_physical)
    elif args.shell_prefix:
        runner = ShellRunner(args.shell_prefix)
    else:
        ap.error(
            "no transport selected: pass --mock-fixture PATH (HOST tests) "
            "or an explicit owner-authorized bench transport; refusing "
            "to open any serial device by default"
        )
    report = audit(runner, in_tree_names(root), timeout=args.timeout)
    Path(args.json_out).write_text(render_json(report))
    Path(args.md_out).write_text(render_md(report))
    print(f"wrote {args.json_out} and {args.md_out} "
          f"({report['live_count']} live, {report['in_tree_count']} in-tree)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
