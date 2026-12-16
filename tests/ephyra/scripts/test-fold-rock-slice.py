#!/usr/bin/env python3
"""Self-test for fold-rock-slice.py (A2-1324).

Replays the A2-1320 fold end-to-end (a2benchctl_wire onto the
54-slice a2-1316 base) in an isolated temporary worktree and
asserts byte-identical payloads, the 54 -> 55 count bump, and
the honest fold trailer, plus a slice with in-file tests and no
per-slice integration test (A2-1323 `ksock_udp_reply`). Negative
controls: duplicate slice name refusal, dirty-tree refusal,
missing-anchor refusal.

Run: python3 -I -B tests/ephyra/scripts/test-fold-rock-slice.py
"""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SRC = "12349d0de2a405053b5cd80f860b5111c575ce8a"
BASE = "2c5d951303963eea418f7040c056d07b51546033"
SLICE = "a2benchctl_wire"
NOSLICE_SRC = "f64f259ea77a819d0e9734c70f0ce59a264d858b"
NOSLICE = "ksock_udp_reply"
NONADD_SRC = "ed54675014e2df89e6237fbc63290afb0e988219"
NONADD = "ksock_udp_mailbox"
ACU_SRC = "8f449a27edb45cfec8a0609291e9ae4a397c48ff"
ACU = "a2boot_c010_uname"
SCRIPT = Path(__file__).resolve().with_name("fold-rock-slice.py")
REPO = SCRIPT.parents[3]  # tests/ephyra/scripts -> worktree root

FAILURES = []


def run(args, cwd=None):
    return subprocess.run(args, cwd=cwd or REPO, capture_output=True, text=True)


def check(name, cond, detail=""):
    if cond:
        print("PASS %s" % name)
    else:
        print("FAIL %s %s" % (name, detail))
        FAILURES.append(name)


def fold(repo, *extra, src=SRC, slice_name=SLICE):
    return run([sys.executable, "-I", "-B", str(SCRIPT),
                "--src-commit", src, "--slice", slice_name,
                "--repo", str(repo), *extra])


def main():
    tmp = Path(tempfile.mkdtemp(prefix="a2-fold-test-"))
    wt = tmp / "wt"
    try:
        r = run(["git", "worktree", "add", "--detach", str(wt), BASE])
        assert r.returncode == 0, r.stderr

        def located(wt=wt):
            return wt / "tests/ephyra"

        # 1. dry-run on the 54-slice base: plans, writes nothing.
        r = fold(wt, "--dry-run")
        check("dry_run_exit0", r.returncode == 0, r.stderr[-300:])
        check("dry_run_trailer", BASE in r.stdout and SRC in r.stdout and "55" in r.stdout, r.stdout[-300:])
        st = run(["git", "status", "--porcelain"], cwd=wt)
        check("dry_run_writes_nothing", st.stdout.strip() == "", st.stdout[:200])

        # 2. duplicate slice name refused (this repo already has it).
        r = fold(REPO, "--dry-run")
        check("duplicate_refused", r.returncode != 0 and "collision" in r.stderr
              and "Traceback" not in r.stderr, "rc=%s %s" % (r.returncode, r.stderr[-200:]))

        # 3. apply in the temp worktree.
        r = fold(wt, "--apply")
        check("apply_exit0", r.returncode == 0, (r.stderr or "")[-300:])
        check("apply_trailer", ("ROCK-Fold-Base: %s" % BASE) in r.stdout
              and ("ROCK-Fold-Source: %s" % SRC) in r.stdout
              and "slice 55 of 55" in r.stdout, r.stdout[-300:])
        for rel in ("src/%s.rs" % SLICE, "src/%s/harness.py" % SLICE,
                    "tests/%s_slice.rs" % SLICE):
            want = run(["git", "show", "%s:tests/ephyra/%s" % (SRC, rel)]).stdout
            got = (located() / rel).read_text(encoding="utf-8")
            check("byte_identical:%s" % rel, want == got)
        camp = (located() / "src/campaign.rs").read_text(encoding="utf-8")
        check("count_55_campaign", "const SLICES: [(&str, SliceFn); 55]" in camp
              and '("a2benchctl_wire", run_abw_slice)' in camp)
        cs = (located() / "tests/campaign_slice.rs").read_text(encoding="utf-8")
        check("count_55_slice_test", "Some(55)" in cs and "slices.len(), 55," in cs
              and '"a2benchctl_wire"]' in cs)
        man = (located() / "scripts/check-campaign-manifest.py").read_text(encoding="utf-8")
        check("count_55_manifest", '"ssc_hold_tx_dirty", "a2benchctl_wire")' in man
              and 'manifest.get("replay_commands",' not in man)
        readme = (located() / "README.md").read_text(encoding="utf-8")
        check("count_55_readme", "# 55 slices;" in readme and "## A2-1310 slice (`a2benchctl_wire`)" in readme)
        lib = (located() / "src/lib.rs").read_text(encoding="utf-8")
        check("count_55_lib", "pub mod a2benchctl_wire;" in lib)
        st = run(["git", "status", "--porcelain"], cwd=wt).stdout
        paths = [l[3:] for l in st.splitlines() if l.strip()]
        check("only_ephyra_touched", bool(paths) and all(p.startswith("tests/ephyra/") for p in paths),
              str(paths[:5]))

        # reset temp tree to base for the in-file-test control
        run(["git", "checkout", "--", "."], cwd=wt)
        run(["git", "clean", "-fd", "tests/ephyra"], cwd=wt)

        # 3b. a slice with in-file tests and no tests/<slice>_slice.rs still folds.
        r = fold(wt, "--apply", src=NOSLICE_SRC, slice_name=NOSLICE)
        check("noslice_apply_exit0", r.returncode == 0, (r.stderr or "")[-300:])
        check("noslice_note", ("note: source has no tests/%s_slice.rs" % NOSLICE) in r.stdout,
              r.stdout[-300:])
        for rel in ("src/%s.rs" % NOSLICE, "src/%s/harness.c" % NOSLICE):
            want = run(["git", "show", "%s:tests/ephyra/%s" % (NOSLICE_SRC, rel)]).stdout
            got = (located() / rel).read_text(encoding="utf-8")
            check("noslice_byte_identical:%s" % rel, want == got)
        check("noslice_test_not_created",
              not (located() / ("tests/%s_slice.rs" % NOSLICE)).exists())
        camp = (located() / "src/campaign.rs").read_text(encoding="utf-8")
        check("noslice_count_55", "const SLICES: [(&str, SliceFn); 55]" in camp
              and '("ksock_udp_reply", run_kur_slice)' in camp)
        st = run(["git", "status", "--porcelain"], cwd=wt).stdout
        paths = [l[3:] for l in st.splitlines() if l.strip()]
        check("noslice_only_ephyra",
              bool(paths) and all(p.startswith("tests/ephyra/") for p in paths), str(paths[:5]))

        # reset temp tree to base for the non-additive source control
        run(["git", "checkout", "--", "."], cwd=wt)
        run(["git", "clean", "-fd", "tests/ephyra"], cwd=wt)

        # 3c. source with a non-additive case.rs hunk and a combined import
        # line (A2-1327 `ksock_udp_mailbox`): the hunk is applied
        # context-anchored and the new import pair is recovered.
        sht_lines = [
            "        (0, 3, 0, 0, 0),",
            "        (2, 0, 0, 0, 0),",
            "        (2, 3, 0, 0, 0),",
            "        (0, 2, 0, 0, 0),",
            "        (1, 4, 0, 0, 0),",
            "        (2, 5, 0, 0, 0),",
            "        (0, 4, 0, 0, 0),",
        ]
        sht_before = "\n".join(sht_lines)
        sht_after = sht_before.replace("        (0, 2, 0, 0, 0),",
                                       "        (0, 6, 0, 0, 0),")
        r = fold(wt, "--apply", src=NONADD_SRC, slice_name=NONADD)
        check("nonadd_apply_exit0", r.returncode == 0, (r.stderr or "")[-300:])
        for rel in ("src/%s.rs" % NONADD, "tests/%s_slice.rs" % NONADD):
            want = run(["git", "show", "%s:tests/ephyra/%s" % (NONADD_SRC, rel)]).stdout
            got = (located() / rel).read_text(encoding="utf-8")
            check("nonadd_byte_identical:%s" % rel, want == got)
        case_rs = (located() / "src/case.rs").read_text(encoding="utf-8")
        check("nonadd_case_hunk_applied", case_rs.count(sht_after) == 1)
        camp = (located() / "src/campaign.rs").read_text(encoding="utf-8")
        check("nonadd_import_pair", "    KumCase, kum_gen,\n" in camp)
        check("nonadd_count_55", "const SLICES: [(&str, SliceFn); 55]" in camp
              and '("ksock_udp_mailbox", run_kum_slice)' in camp)

        # negative: a tampered context line must refuse, not mis-apply.
        run(["git", "checkout", "--", "."], cwd=wt)
        run(["git", "clean", "-fd", "tests/ephyra"], cwd=wt)
        p = located() / "src/case.rs"
        text = p.read_text(encoding="utf-8")
        check("nonadd_setup_before_unique", text.count(sht_before) == 1)
        p.write_text(text.replace(
            sht_before,
            sht_before.replace("        (1, 4, 0, 0, 0),", "        (1, 9, 0, 0, 0),"), 1),
            encoding="utf-8")
        r = fold(wt, "--dry-run", src=NONADD_SRC, slice_name=NONADD)
        check("nonadd_context_mismatch_refused",
              r.returncode != 0 and "does not apply" in r.stderr and "Traceback" not in r.stderr,
              "rc=%s %s" % (r.returncode, r.stderr[-200:]))
        run(["git", "checkout", "--", "."], cwd=wt)

        # reset temp tree to base for the bullet-README source control
        run(["git", "clean", "-fd", "tests/ephyra"], cwd=wt)

        # 3d. sibling slice documented as a bullet inside an existing `##`
        # section rather than its own heading (A2-1331 `a2boot_c010_uname`):
        # the bullet block folds and the count/list wiring bumps 54 -> 55.
        r = fold(wt, "--apply", src=ACU_SRC, slice_name=ACU)
        check("acu_apply_exit0", r.returncode == 0, (r.stderr or "")[-300:])
        for rel in ("src/%s.rs" % ACU, "tests/%s_slice.rs" % ACU):
            want = run(["git", "show", "%s:tests/ephyra/%s" % (ACU_SRC, rel)]).stdout
            got = (located() / rel).read_text(encoding="utf-8")
            check("acu_byte_identical:%s" % rel, want == got)
        readme = (located() / "README.md").read_text(encoding="utf-8")
        check("acu_bullet_readme", "# 55 slices;" in readme
              and "- **`a2boot_c010_uname`" in readme
              and "a2boot_c010_uname (A2-1331)" in readme)
        camp = (located() / "src/campaign.rs").read_text(encoding="utf-8")
        check("acu_count_55", "const SLICES: [(&str, SliceFn); 55]" in camp
              and '("a2boot_c010_uname", run_acu_slice)' in camp
              and "    AcuCase, acu_gen,\n" in camp)
        st = run(["git", "status", "--porcelain"], cwd=wt).stdout
        paths = [l[3:] for l in st.splitlines() if l.strip()]
        check("acu_only_ephyra",
              bool(paths) and all(p.startswith("tests/ephyra/") for p in paths), str(paths[:5]))

        # reset temp tree to base, add a pin index, and re-fold: the bullet
        # block must be inserted before `## Pin index` so the table stays last.
        run(["git", "checkout", "--", "."], cwd=wt)
        run(["git", "clean", "-fd", "tests/ephyra"], cwd=wt)
        rd = located() / "README.md"
        rd.write_text(rd.read_text(encoding="utf-8")
                      + "\n## Pin index (artifact SHA-256 prefix -> owning slices)\n\n"
                        "| Artifact | Owning slices |\n|---|---|\n| `x` `deadbeef` | `y` (1) |\n",
                      encoding="utf-8")
        run(["git", "add", "tests/ephyra/README.md"], cwd=wt)
        run(["git", "-c", "user.email=t@t", "-c", "user.name=t",
             "commit", "-q", "-m", "pin index base"], cwd=wt)
        r = fold(wt, "--apply", src=ACU_SRC, slice_name=ACU)
        check("acu_pinindex_apply_exit0", r.returncode == 0, (r.stderr or "")[-300:])
        readme = rd.read_text(encoding="utf-8")
        bi = readme.find("- **`a2boot_c010_uname`")
        pi = readme.find("## Pin index")
        check("acu_bullet_before_pinindex", 0 <= bi < pi, "bullet=%d pin=%d" % (bi, pi))

        # reset temp tree to base for negative controls
        run(["git", "checkout", "--", "."], cwd=wt)
        run(["git", "clean", "-fd", "tests/ephyra"], cwd=wt)

        # 4. dirty tree refused on apply.
        (located() / "README.md").write_text(
            (located() / "README.md").read_text(encoding="utf-8") + "\ndirty\n", encoding="utf-8")
        r = fold(wt, "--apply")
        check("dirty_refused", r.returncode != 0 and "dirty" in r.stderr
              and "Traceback" not in r.stderr, "rc=%s %s" % (r.returncode, r.stderr[-200:]))
        run(["git", "checkout", "--", "."], cwd=wt)

        # 5. missing anchor refused (dry-run allows dirty; tamper SLICES).
        p = located() / "src/campaign.rs"
        p.write_text(p.read_text(encoding="utf-8").replace("const SLICES:", "const SLICEZ:", 1),
                     encoding="utf-8")
        r = fold(wt, "--dry-run")
        check("missing_anchor_refused", r.returncode != 0 and "missing anchor" in r.stderr
              and "Traceback" not in r.stderr, "rc=%s %s" % (r.returncode, r.stderr[-200:]))
    finally:
        if wt.exists():
            run(["git", "worktree", "remove", "--force", str(wt)])
        shutil.rmtree(tmp, ignore_errors=True)
    if FAILURES:
        print("test-fold-rock-slice: FAIL (%d): %s" % (len(FAILURES), ", ".join(FAILURES)))
        return 1
    print("test-fold-rock-slice: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
