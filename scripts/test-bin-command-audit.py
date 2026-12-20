#!/usr/bin/env python3
"""Permanent HOST self-test for scripts/audit-bin-commands.py (A2-1431).

Checks:
  1. Real repo manifest parses to the expected shipped-name counts and the
     peek/poke -> mem.c source mapping.
  2. Intentional ProDOS tools (prodoscp) are not downgraded for PRODOS tokens.
  3. Synthetic fixtures: a PRODOS leftover, a TODO stub, and a missing
     --help are each caught with exact file:line citations; a clean fixture
     stays clean.
  3b. A2-1432 stub tightening: a real stub hit (TODO / ENOSYS-stub phrase)
     is classified stubbed, while benign prose (access-stub comment,
     errno == ENOSYS fallback handling) is only a stub-note and does not
     downgrade the row.
  4. Two runs over the real tree produce byte-identical output, and the
     written docs/architecture/bin-command-audit.md matches a fresh render.
"""
import hashlib
import importlib.util
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location(
    "audit_bin_commands", ROOT / "scripts/audit-bin-commands.py"
)
mod = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = mod
spec.loader.exec_module(mod)

FAILURES = []


def check(label, cond):
    print(f"{'PASS' if cond else 'FAIL'}: {label}")
    if not cond:
        FAILURES.append(label)


def row_for(rows, name):
    return next(r for r in rows if r["name"] == name)


def main():
    rows, tools, classic = mod.audit_tree(ROOT)
    check("real TOOLS count is 96", len(tools) == 96)
    check("real CLASSIC count is 27", len(classic) == 27)
    check("real shipped rows are 127 (123 overlay + bye/shutdown + 2 aliases)",
          len(rows) == 127)
    check("peek maps to mem.c", "mem.c" in row_for(rows, "peek")["source"])
    check("poke maps to mem.c", "mem.c" in row_for(rows, "poke")["source"])
    check("halt is alias needs-physical-check",
          row_for(rows, "halt")["status"] == "needs-physical-check")
    check("bye has no apps/maux source",
          row_for(rows, "bye")["status"] == "needs-physical-check")
    check("prodoscp intentional-ProDOS not downgraded",
          row_for(rows, "prodoscp")["status"] == "clean")
    check("real tree stubbed count is the tightened 3 (ln/lsx/readlink)",
          sum(1 for r in rows if r["status"] == "stubbed") == 3)
    check("mem access-stub prose is stub-note only, row clean",
          row_for(rows, "mem")["status"] == "clean"
          and any(c == "stub-note" for c, _ in row_for(rows, "mem")["findings"])
          and not any(c == "stub" for c, _ in row_for(rows, "mem")["findings"]))
    check("cogsfetch ENOSYS-fallback handling is not stubbed",
          row_for(rows, "cogsfetch")["status"] != "stubbed")
    check("readlink SDK ENOSYS-stub phrase is a real stub hit",
          row_for(rows, "readlink")["status"] == "stubbed")
    check("every row has a known status",
          all(r["status"] in {"clean", "minor-leftover", "stubbed",
                              "needs-physical-check"} for r in rows))
    check("every finding cites file:line or a named nosource/alias",
          all((":" in loc and loc.rpartition(":")[2].isdigit())
              or cat in ("nosource", "alias")
              for r in rows for cat, loc in r["findings"]))

    # Synthetic fixture tree.
    with tempfile.TemporaryDirectory() as td:
        fx = Path(td)
        (fx / "scripts").mkdir(parents=True)
        (fx / "apps/maux").mkdir(parents=True)
        (fx / "docs/architecture").mkdir(parents=True)
        (fx / "scripts/build-playground-card.sh").write_text(
            'TOOLS="fxprodos fxstub fxclean fxbenign fxenosysstub prodoscp"\n')
        (fx / "scripts/build-direct-workstation-image.sh").write_text(
            'CLASSIC="fxprodos"\n')
        (fx / "apps/maux/fxprodos.c").write_text(
            "int main(void) { return 0; } /* /PRODOS prefix */\n"
            "static const char *u = \"usage: fxprodos\\n\";\n")
        (fx / "apps/maux/fxstub.c").write_text(
            "int main(void) { /* TODO: wire syscall */ return 0; }\n"
            "static const char *u = \"usage: fxstub\\n\";\n")
        (fx / "apps/maux/fxclean.c").write_text(
            "int main(void) { return 0; }\n"
            "static const char *u = \"usage: fxclean --help\\n\";\n")
        (fx / "apps/maux/fxbenign.c").write_text(
            "/* access stub note: goes through the stub for bank safety */\n"
            "int main(void) { if (errno == ENOSYS) return 0; return 0; }\n"
            "static const char *u = \"usage: fxbenign --help\\n\";\n")
        (fx / "apps/maux/fxenosysstub.c").write_text(
            "/* readlink(2) is the SDK ENOSYS stub until Phase 3b */\n"
            "int main(void) { return 0; }\n"
            "static const char *u = \"usage: fxenosysstub\\n\";\n")
        (fx / "apps/maux/prodoscp.c").write_text(
            "int main(void) { return 0; } /* PRODOS volume */\n"
            "static const char *u = \"usage: prodoscp\\n\";\n")
        frows, _, _ = mod.audit_tree(fx)
        by_name = {r["name"]: r for r in frows}
        check("fixture fxprodos classified minor-leftover",
              by_name["fxprodos"]["status"] == "minor-leftover")
        check("fixture fxprodos cites prodos at line 1",
              any(c == "prodos" and loc.endswith(":1")
                  for c, loc in by_name["fxprodos"]["findings"]))
        check("fixture fxstub classified stubbed",
              by_name["fxstub"]["status"] == "stubbed")
        check("fixture fxstub cites stub at line 1",
              any(c == "stub" and loc.endswith(":1")
                  for c, loc in by_name["fxstub"]["findings"]))
        check("fixture fxclean stays clean",
              by_name["fxclean"]["status"] == "clean")
        check("fixture fxbenign access-stub/ENOSYS-handling not stubbed",
              by_name["fxbenign"]["status"] == "clean"
              and not any(c == "stub" for c, _ in by_name["fxbenign"]["findings"])
              and any(c == "stub-note" for c, _ in by_name["fxbenign"]["findings"]))
        check("fixture fxenosysstub ENOSYS-stub phrase is stubbed",
              by_name["fxenosysstub"]["status"] == "stubbed"
              and any(c == "stub" and loc.endswith(":1")
                      for c, loc in by_name["fxenosysstub"]["findings"]))
        check("fixture prodoscp intentional stays clean",
              by_name["prodoscp"]["status"] == "clean")
        # Missing-help fixture: no usage anywhere.
        (fx / "apps/maux/fxclean.c").write_text("int main(void) { return 0; }\n")
        frows2, _, _ = mod.audit_tree(fx)
        clean2 = {r["name"]: r for r in frows2}["fxclean"]
        check("fixture missing --help classified minor-leftover with help finding",
              clean2["status"] == "minor-leftover"
              and any(c == "help" for c, _ in clean2["findings"]))

    # Determinism over the real tree (in-process render twice).
    text1 = mod.render(ROOT, rows, tools, classic)
    rows2, tools2, classic2 = mod.audit_tree(ROOT)
    text2 = mod.render(ROOT, rows2, tools2, classic2)
    check("2x in-process render byte-identical", text1 == text2)
    written = (ROOT / "docs/architecture/bin-command-audit.md").read_text()
    check("written doc matches fresh render", written == text1)
    h = hashlib.sha256(text1.encode()).hexdigest()
    print(f"render sha256: {h}")

    # CLI --check agrees.
    r = subprocess.run(
        [sys.executable, str(ROOT / "scripts/audit-bin-commands.py"), "--check"],
        cwd=ROOT, capture_output=True, text=True)
    check("CLI --check exits 0", r.returncode == 0)

    print(f"{len(FAILURES)} failed" if FAILURES else "all checks passed")
    return 1 if FAILURES else 0


if __name__ == "__main__":
    raise SystemExit(main())
