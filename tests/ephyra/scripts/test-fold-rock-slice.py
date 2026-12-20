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
import importlib.util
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
# A2-1344 documents its slice section *before* its `## Pin index` table, so a
# naive extraction embeds a duplicate pin table (A2-1354 regression).
EMBED_SRC = "3a8ee5f13411daa2fd41806c906199e7c2b8bc8c"
EMBED = "spflash_direct_root"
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


def pin(repo, slice_name):
    return run([sys.executable, "-I", "-B", str(SCRIPT),
                "--pin", slice_name, "--repo", str(repo)])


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

        # 3a-pin. pin-index coherence: the fold reports every missing
        # *_SHA constant of the folded slice with a pasteable hint, the
        # standalone --pin check fails while the rows are missing, and
        # it passes once the hinted rows are added (A2-1346).
        check("pin_check_reported", "pin check: 2 *_SHA constant(s)" in r.stdout
              and r.stdout.count("pin hint: ") == 2, r.stdout[-400:])
        hint_rows = [l.split("pin hint: ", 1)[1] for l in r.stdout.splitlines()
                     if l.startswith("pin hint: ")]
        r = pin(wt, SLICE)
        check("pin_missing_rc2", r.returncode == 2 and "pin MISSING ABW_TOOL_SHA256" in r.stdout
              and "missing=2" in r.stdout, "rc=%s %s" % (r.returncode, r.stdout[-300:]))
        prefixes = [re.search(r"`([0-9a-f]{8})`", h).group(1) for h in hint_rows]
        rows = "\n".join("| `art%d` `%s` | `a2benchctl_wire` (55) |" % (i, p)
                         for i, p in enumerate(prefixes))
        rd = located() / "README.md"
        rd.write_text(rd.read_text(encoding="utf-8") + "\n## Pin index\n\n" + rows + "\n",
                      encoding="utf-8")
        r = pin(wt, SLICE)
        check("pin_complete_rc0", r.returncode == 0 and "missing=0" in r.stdout
              and r.stdout.count("pin OK ") == 2, "rc=%s %s" % (r.returncode, r.stdout[-300:]))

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
        # The source README also places its slice section before its pin table
        # (a2-1327), so the hardened helper must not carry the source rows: the
        # target stays without a pin index and every constant is reported.
        check("nonadd_pin_not_embedded", "pin check: 6 *_SHA constant(s)" in r.stdout
              and "6 missing from ## Pin index" in r.stdout
              and "(no source pin row for SOCK_INC_SHA `bdb02176`" in r.stdout, r.stdout[-500:])
        check("nonadd_no_pin_index_added",
              (located() / "README.md").read_text(encoding="utf-8").count("## Pin index") == 0)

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

        # 3e. embedded-pin-table source (A2-1344 `spflash_direct_root`): the
        # source README places its slice section *before* its `## Pin index`,
        # so a naive extraction embeds the whole pin table and leaves the
        # folded README with two `## Pin index` headings. The hardened helper
        # trims the block at the next `## ` and keeps the target's single
        # authoritative table (A2-1354).
        run(["git", "reset", "--hard", BASE], cwd=wt)
        run(["git", "clean", "-fd", "tests/ephyra"], cwd=wt)
        rd = located() / "README.md"
        rd.write_text(rd.read_text(encoding="utf-8")
                      + "\n## Pin index (artifact SHA-256 prefix -> owning slices)\n\n"
                        "| Artifact | Owning slices |\n|---|---|\n| `x` `deadbeef` | `y` (1) |\n",
                      encoding="utf-8")
        run(["git", "add", "tests/ephyra/README.md"], cwd=wt)
        run(["git", "-c", "user.email=t@t", "-c", "user.name=t",
             "commit", "-q", "-m", "pin index base"], cwd=wt)
        r = fold(wt, "--apply", src=EMBED_SRC, slice_name=EMBED)
        check("embed_apply_exit0", r.returncode == 0, (r.stderr or "")[-300:])
        for rel in ("src/%s.rs" % EMBED, "tests/%s_slice.rs" % EMBED):
            want = run(["git", "show", "%s:tests/ephyra/%s" % (EMBED_SRC, rel)]).stdout
            got = (located() / rel).read_text(encoding="utf-8")
            check("embed_byte_identical:%s" % rel, want == got)
        readme = rd.read_text(encoding="utf-8")
        check("embed_single_pin_index", readme.count("## Pin index") == 1,
              "headings=%d" % readme.count("## Pin index"))
        bi = readme.find("## A2-1344 slice (`%s`)" % EMBED)
        pi = readme.find("## Pin index")
        check("embed_slice_before_pinindex", 0 <= bi < pi, "slice=%d pin=%d" % (bi, pi))
        check("embed_no_duplicate_pin_rows",
              readme.count("| Artifact (short SHA-256) | Owning slices |") == 0
              and readme.count("| `spflash.c` `dc10753e` |") == 0,
              "header=%d spflash=%d"
              % (readme.count("| Artifact (short SHA-256) | Owning slices |"),
                 readme.count("| `spflash.c` `dc10753e` |")))
        camp = (located() / "src/campaign.rs").read_text(encoding="utf-8")
        check("embed_count_55", "const SLICES: [(&str, SliceFn); 55]" in camp
              and '("spflash_direct_root", run_sdr_slice)' in camp, camp[-200:])
        st = run(["git", "status", "--porcelain"], cwd=wt).stdout
        paths = [l[3:] for l in st.splitlines() if l.strip()]
        check("embed_only_ephyra",
              bool(paths) and all(p.startswith("tests/ephyra/") for p in paths), str(paths[:5]))

        # reset temp tree to base for negative controls
        run(["git", "reset", "--hard", BASE], cwd=wt)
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

        # 6. --pin is standalone and refuses fold arguments or unknown slices.
        r = run([sys.executable, "-I", "-B", str(SCRIPT), "--pin", SLICE,
                 "--src-commit", SRC, "--repo", str(wt)])
        check("pin_fold_args_refused", r.returncode == 2 and "standalone" in r.stderr
              and "Traceback" not in r.stderr, "rc=%s %s" % (r.returncode, r.stderr[-200:]))
        r = pin(wt, "no_such_slice")
        check("pin_unknown_slice_refused", r.returncode == 2 and "not found" in r.stderr
              and "Traceback" not in r.stderr, "rc=%s %s" % (r.returncode, r.stderr[-200:]))

        # 7. direct helper units: constant extraction shapes and hint rows.
        spec = importlib.util.spec_from_file_location("fold_rock_slice", SCRIPT)
        helper = importlib.util.module_from_spec(spec)
        sys.modules[spec.name] = helper
        spec.loader.exec_module(helper)
        abw = run(["git", "show", "%s:tests/ephyra/src/a2benchctl_wire.rs" % SRC]).stdout
        check("unit_sha_constants_multiline",
              helper.sha_constants(abw) == [("ABW_TOOL_SHA256", "93f15081"),
                                            ("ABW_TEST_SHA256", "a8a2cf3f")],
              repr(helper.sha_constants(abw)))
        acu = run(["git", "show", "%s:tests/ephyra/src/a2boot_c010_uname.rs" % ACU_SRC]).stdout
        check("unit_sha_constants_array",
              helper.sha_constants(acu) == [("MAIN_C_SHA", "ad30b98e"),
                                            ("UNAME_S_SHA", "08bbc148"),
                                            ("ACU_SHA", "0a1b2c3d"),
                                            ("ACU_SHA", "fedcba98"),
                                            ("ACU_SHA", "00112233")],
              repr(helper.sha_constants(acu)))
        check("unit_import_line_plain",
              helper.import_line(["    AbwCase, abw_gen,"]) == ["AbwCase, abw_gen,"],
              repr(helper.import_line(["    AbwCase, abw_gen,"])))
        # A2-1375 `lsslot_hw_ids` imports an input type between the case and
        # its generator; the pair-diff fallback cannot recover it.
        check("unit_import_line_intermediate",
              helper.import_line(["    LhiCase, LhiInput, lhi_gen,"])
              == ["LhiCase, LhiInput, lhi_gen,"],
              repr(helper.import_line(["    LhiCase, LhiInput, lhi_gen,"])))
        # A2-1327 appends a second pair to a combined line: this must NOT be
        # treated as a new single import line or the old pair duplicates.
        check("unit_import_line_combined_excluded",
              helper.import_line(["    IttCase, itt_gen, BuhCase, buh_gen, KumCase, kum_gen,"]) == [],
              repr(helper.import_line(["    IttCase, itt_gen, BuhCase, buh_gen, KumCase, kum_gen,"])))
        src_readme = run(["git", "show", "%s:tests/ephyra/README.md" % NONADD_SRC]).stdout
        hints = helper.pin_hint_rows(src_readme, [("KSOCK_H_SHA", "5731c938"),
                                                  ("KSOCKT_SHA", "05101d2e")],
                                     "ksock_udp_mailbox", 55)
        check("unit_pin_hint_renumber",
              hints[0] == "| `ksock.h` `5731c938` | `ksock_udp_mailbox` (55) |", repr(hints[0]))
        check("unit_pin_hint_no_source_row",
              hints[1] == "(no source pin row for KSOCKT_SHA `05101d2e`; add one manually)",
              repr(hints[1]))
        hints = helper.pin_hint_rows(src_readme, [("MAIN_C_SHA", "ad30b98e")],
                                     "ksock_udp_mailbox", 55)
        check("unit_pin_hint_owner_append",
              hints[0] == ("| `main.c` `ad30b98e` | `a2boot_auto_select` (56), "
                           "`ksock_udp_mailbox` (55) |"), repr(hints[0]))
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
