#!/usr/bin/env python3
"""Deterministic HOST audit of shipped /bin/* commands (A2-1431).

Enumerates the workstation /bin overlay from the repo build rules:
  TOOLS   = scripts/build-playground-card.sh        (TOOLS="...")
  CLASSIC = scripts/build-direct-workstation-image.sh (CLASSIC="...")
plus the /bin/bye and /bin/shutdown names the workstation script installs
from the direct kernel tree (hard links halt->shutdown, reboot->bye).
The inherited upstream maux 1.0 release /bin is copied at image-build time
from a generated manifest (scripts/build-direct-minix-image.sh) and is not
enumerable from this tree; it is documented, not row-audited, below.

For each shipped name the primary source is apps/maux/<name>.c (peek/poke
share mem.c per the Makefile cp rule). Companion <name>_core.h / <name>.h
headers in the same directory are scanned with it.

Categories (each finding carries an exact file:line):
  prodos     ProDOS-era leftover tokens outside intentional tools
  stub       real stub markers only (A2-1432 tightening): TODO/FIXME,
             not-implemented/unimplemented diagnostics, ENOSYS-stub /
             SDK-stub phrases, stub-until notes, or ENOSYS return paths
             (return ENOSYS / return -ENOSYS, errno = ENOSYS)
  stub-note  benign prose: bare "stub" word (access stub, return stub,
             test stub) or ENOSYS handling (errno == ENOSYS fallbacks).
             Recorded for triage; never downgrades status on its own.
  help       missing --help / usage handling
  path       ProDOS-style path assumptions (/PRODOS, S<D>D<n> prefixes)
Status precedence: stubbed > needs-physical-check > minor-leftover > clean.
Only prodos/path/help findings (or a real stub) downgrade a row.
Output is deterministic: sorted names, sorted findings, no timestamps.
"""
import argparse
import re
import sys
from pathlib import Path

INTENTIONAL_PRODOS = {"prodoscp", "dos33cp", "fatcp"}
ALIASES = {"halt": "shutdown", "reboot": "bye"}
KERNEL_TREE_NAMES = {"bye", "shutdown"}
# peek/poke are copies of mem.bin (Makefile: mem.bin rule + cp).
SOURCE_ALIAS = {"peek": "mem", "poke": "mem"}

RE_PRODOS = re.compile(r"PRODOS", re.IGNORECASE)
RE_STUB_REAL = re.compile(
    r"\bTODO\b|\bFIXME\b|not implemented|unimplemented"
    r"|ENOSYS stub|SDK stub|is a stub|stub until|stub implementation"
    r"|errno\s*=\s*ENOSYS|return\s+-?ENOSYS\b",
    re.IGNORECASE,
)
RE_STUB_PROSE = re.compile(r"\bstub\b|ENOSYS", re.IGNORECASE)
# Back-compat alias: the tightened real-stub pattern.
RE_STUB = RE_STUB_REAL
RE_HELP = re.compile(r"--help|\busage\s*\(|usage:", re.IGNORECASE)
RE_PATH = re.compile(r"/PRODOS|\b[Ss]\d[Dd]\d\b")


def extract_list(path, var):
    text = path.read_text(encoding="utf-8", errors="replace")
    m = re.search(rf'^{var}="(.*)"$', text, re.MULTILINE)
    if not m:
        raise SystemExit(f"audit-bin-commands: no {var}= list in {path}")
    return m.group(1).split()


def shipped_names(root):
    tools = extract_list(root / "scripts/build-playground-card.sh", "TOOLS")
    classic = extract_list(
        root / "scripts/build-direct-workstation-image.sh", "CLASSIC"
    )
    names = sorted(set(tools) | set(classic) | KERNEL_TREE_NAMES | set(ALIASES))
    return names, tools, classic


def source_files(root, name):
    """Return (display_source, [paths]) for a shipped name."""
    if name in ALIASES:
        return f"alias of {ALIASES[name]}", []
    src_name = SOURCE_ALIAS.get(name, name)
    primary = root / "apps/maux" / f"{src_name}.c"
    if not primary.is_file():
        return None, []
    files = [primary]
    for suffix in ("_core.h", ".h"):
        cand = root / "apps/maux" / f"{src_name}{suffix}"
        if cand.is_file() and cand not in files:
            files.append(cand)
    rel = primary.relative_to(root).as_posix()
    if src_name != name:
        rel = f"{rel} (as {name})"
    return rel, files


def scan_file(root, path, intentional):
    findings = []  # (category, relpath:line)
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    rel = path.relative_to(root).as_posix()
    for i, line in enumerate(lines, 1):
        if RE_PRODOS.search(line) and not intentional:
            findings.append(("prodos", f"{rel}:{i}"))
        if RE_STUB_REAL.search(line):
            findings.append(("stub", f"{rel}:{i}"))
        elif RE_STUB_PROSE.search(line):
            findings.append(("stub-note", f"{rel}:{i}"))
        if RE_PATH.search(line) and not intentional:
            findings.append(("path", f"{rel}:{i}"))
    return findings, lines


def clean_line(line):
    return line.strip()[:120]


def audit_tree(root):
    root = Path(root)
    names, tools, classic = shipped_names(root)
    rows = []
    for name in names:
        intentional = name in INTENTIONAL_PRODOS
        display, files = source_files(root, name)
        if name in ALIASES:
            rows.append(
                {
                    "name": name,
                    "source": display,
                    "status": "needs-physical-check",
                    "findings": [("alias", ALIASES[name])],
                    "intentional": intentional,
                }
            )
            continue
        if display is None:
            rows.append(
                {
                    "name": name,
                    "source": "(no apps/maux source; direct kernel tree)",
                    "status": "needs-physical-check",
                    "findings": [("nosource", name)],
                    "intentional": intentional,
                }
            )
            continue
        findings = []
        has_help = False
        for path in files:
            found, lines = scan_file(root, path, intentional)
            findings.extend(found)
            if any(RE_HELP.search(l) for l in lines):
                has_help = True
        if not has_help:
            main_line = next(
                (f"{files[0].relative_to(root).as_posix()}:{i}"
                 for i, l in enumerate(
                     files[0].read_text(encoding="utf-8", errors="replace").splitlines(), 1)
                 if re.search(r"\bmain\s*\(", l)),
                f"{files[0].relative_to(root).as_posix()}:1",
            )
            findings.append(("help", main_line))
        def _key(f):
            path, _, line = f[1].rpartition(":")
            return (path, int(line) if line.isdigit() else 0, f[0])

        findings.sort(key=_key)
        cats = {c for c, _ in findings}
        if "stub" in cats:
            status = "stubbed"
        elif cats - {"stub-note"}:
            status = "minor-leftover"
        else:
            status = "clean"
        rows.append(
            {
                "name": name,
                "source": display,
                "status": status,
                "findings": findings,
                "intentional": intentional,
            }
        )
    return rows, tools, classic


def top10(rows):
    rank = {"stubbed": 0, "needs-physical-check": 1, "minor-leftover": 2, "clean": 3}

    def severity(row):
        cats = [c for c, _ in row["findings"]]
        if "prodos" in cats:
            return 0
        if "path" in cats:
            return 1
        if "help" in cats:
            return 2
        return 3

    pool = [r for r in rows if r["status"] != "clean"]
    pool.sort(key=lambda r: (rank[r["status"]], severity(r), -len(r["findings"]), r["name"]))
    return pool[:10]


def render(root, rows, tools, classic):
    counts = {}
    for r in rows:
        counts[r["status"]] = counts.get(r["status"], 0) + 1
    out = []
    out.append("# Shipped /bin/* command audit (A2-1431, HOST pre-audit for P2-PHYS-CMD-AUDIT)")
    out.append("")
    out.append(
        "Deterministic static/contract audit generated by "
        "`scripts/audit-bin-commands.py`. No wall-clock timestamps; "
        "re-running `--write` on the same tree is byte-identical."
    )
    out.append("")
    out.append("## Scope and enumeration")
    out.append("")
    out.append(
        f"- Workstation overlay from `scripts/build-playground-card.sh` "
        f"TOOLS ({len(tools)} names) plus "
        f"`scripts/build-direct-workstation-image.sh` CLASSIC ({len(classic)} names)."
    )
    out.append(
        "- Plus `/bin/bye` and `/bin/shutdown` installed by the workstation "
        "script from the direct kernel tree, and hard-link aliases "
        "`halt` -> `shutdown`, `reboot` -> `bye` "
        "(`scripts/build-direct-workstation-image.sh` hard-link lines)."
    )
    out.append(
        "- Source per name: `apps/maux/<name>.c` plus `<name>_core.h` / "
        "`<name>.h` companions when present. `peek`/`poke` share `mem.c` "
        "(Makefile copies `mem.bin`). No `src/bin/` tree exists in this "
        "checkout (0 files), so no sources come from there."
    )
    out.append(
        "- The inherited upstream maux 1.0 release `/bin` is copied at "
        "image-build time from a generated manifest "
        "(`scripts/build-direct-minix-image.sh`, release-manifest lines; "
        "`/bin/cutover` explicitly excluded there). Its sources are not in "
        "this tree, so it is not row-audited here; enumerate the built "
        "image manifest on the bench before the physical sweep."
    )
    out.append(
        "- Intentional ProDOS handling (findings suppressed, still "
        "physical-check candidates): `prodoscp`, `dos33cp`, `fatcp`."
    )
    out.append("")
    out.append("## Summary")
    out.append("")
    out.append(f"- Shipped names audited: {len(rows)}")
    for status in ("clean", "minor-leftover", "stubbed", "needs-physical-check"):
        out.append(f"- {status}: {counts.get(status, 0)}")
    out.append("")
    out.append(
        "Status precedence: `stubbed` (real stub marker: TODO/FIXME, "
        "not-implemented/unimplemented diagnostic, ENOSYS-stub/SDK-stub "
        "phrase, stub-until note, or ENOSYS return path) > "
        "`needs-physical-check` (no lab source in `apps/maux/`, or "
        "hard-link alias) > `minor-leftover` (ProDOS token, ProDOS-style "
        "path, or missing `--help`/usage) > `clean`. Benign prose hits "
        "(bare `stub` word such as an access-stub or return-stub note, or "
        "ENOSYS fallback handling such as `errno == ENOSYS`) are recorded "
        "as `stub-note` citations for triage and never downgrade a row "
        "on their own (A2-1432 tightening; before it, a bare `stub` word "
        "or any ENOSYS mention made the row `stubbed`)."
    )
    out.append("")
    out.append("## Per-command findings")
    out.append("")
    out.append("| Command | Source | Status | Findings (category file:line) |")
    out.append("|---|---|---|---|")
    for r in rows:
        if r["findings"]:
            cell = "; ".join(f"{c} {loc}" for c, loc in r["findings"])
        else:
            cell = "-"
        out.append(f"| {r['name']} | {r['source']} | {r['status']} | {cell} |")
    out.append("")
    out.append("## Prioritized top-10 physical-bench check list")
    out.append("")
    out.append(
        "Ranked by status, then ProDOS/path severity, then finding count, "
        "then name. Check these first on the physical Enhanced //e."
    )
    out.append("")
    for i, r in enumerate(top10(rows), 1):
        cats = ", ".join(sorted({c for c, _ in r["findings"]}))
        out.append(
            f"{i}. `{r['name']}` ({r['status']}; {cats}; source {r['source']})"
        )
    out.append("")
    return "\n".join(out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", default=None, help="repo root (default: parent of scripts/)")
    ap.add_argument("--write", action="store_true", help="write docs/architecture/bin-command-audit.md")
    ap.add_argument("--check", action="store_true", help="exit 1 if the written doc differs")
    args = ap.parse_args(argv)
    root = Path(args.root) if args.root else Path(__file__).resolve().parent.parent
    rows, tools, classic = audit_tree(root)
    text = render(root, rows, tools, classic)
    out_path = root / "docs/architecture/bin-command-audit.md"
    if args.write:
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(text, encoding="utf-8")
        print(f"wrote {out_path.relative_to(root)} ({len(rows)} commands)")
        return 0
    if args.check:
        current = out_path.read_text(encoding="utf-8") if out_path.is_file() else ""
        if current != text:
            print("check: docs/architecture/bin-command-audit.md is stale", file=sys.stderr)
            return 1
        print("check: OK")
        return 0
    sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
