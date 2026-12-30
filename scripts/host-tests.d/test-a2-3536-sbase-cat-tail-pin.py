#!/usr/bin/env python3
"""A2-3536: shipped sbase-tail / retained-native-cat pin and manifest sync.

Card-backed, fail-closed HOST suite (0 MAME boots).  It proves the shipped
binary pins in the A2-3157 and A2-3141 option suites agree with the card,
with the A2-3162 tail-ring pins, and with the bar-1 manifests:

  * /bin/tail is the promoted sbase port (A2-3093/A2-3356/A2-3452):
    matches the A2-3157 EXPECTED tail pin, the A2-3162
    SBASE_PROMOTED_TAIL pin, and build/bin/ports/tail.bin when staged.
  * /bin/cat is the retained native release binary (A2-3356 SIZE-01):
    matches the A2-3141 EXPECTED cat pin and
    third_party/src/maux-patched/build/cat.bin when staged; the A2-3162
    native tail pin matches the patched native build/tail.bin when staged.
  * The builder promotes exactly wc/cut/paste/tail (not cat), the
    reused-card target list carries the same sbase ports, and sbase patch
    0011 touches only tail.c (never cat.c).
  * On-card /etc/bin-manifest.txt has the exact header, unique rows with
    7 non-empty fields, and every row's sha256/bytes match the shipped
    /bin member; tail carries the sbase 0011 provenance and cat is absent
    from the promoted-sbase TSV.
  * The machine-readable JSON manifest staged beside the card (when built
    locally) matches the card SHA-256/bytes, the card release SHA, and the
    tail/cat bar-1 source/version/build/flags/patch/toolchain fields.

Missing/empty card or a2minix is a SETUP ERROR (rc 2), never PASS.  In
cardless --host-only runs run-host-dropins.sh defers this drop-in (no
'# a2-host-only: yes' marker).
"""
from __future__ import annotations

import argparse
import ast
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CARD = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
A2MINIX = ROOT / "build" / "tools" / "a2minix"
SBASE_PIN = "c546c3a5724c81cee9a11d816a38ccdf17472129"
SBASE_PATCH_TAIL = "ports/sbase/patches/0011-tail-cat-maux-conformance.patch"


class SetupError(Exception):
    pass


def fail(msg: str) -> None:
    raise SetupError(msg)


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def run(cmd):
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True)


def literal_assignments(path: Path, names):
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    out = {}
    for node in tree.body:
        if isinstance(node, ast.Assign):
            for target in node.targets:
                if isinstance(target, ast.Name) and target.id in names:
                    out[target.id] = ast.literal_eval(node.value)
        elif isinstance(node, ast.AnnAssign):
            if isinstance(node.target, ast.Name) and node.target.id in names \
                    and node.value is not None:
                out[node.target.id] = ast.literal_eval(node.value)
    missing = sorted(set(names) - set(out))
    if missing:
        fail("%s: missing literal assignment(s): %s" %
             (path.relative_to(ROOT), ", ".join(missing)))
    return out


def check_pin(label: str, got, want, errors) -> None:
    ok = (isinstance(got, (tuple, list)) and len(got) == 2 and
          got[0] == want[0] and got[1] == want[1])
    if ok:
        print("ok   %s pin %d B %s" % (label, want[0], want[1]))
    else:
        errors.append("%s pin mismatch: got %r want %r" % (label, got, want))


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    args = ap.parse_args(argv)
    try:
        card = Path(args.card) if args.card else CARD
        if not card.is_file() or card.stat().st_size == 0:
            fail("staged workstation card missing/empty: %s (build the card "
                 "first; clean --host-only checkouts defer this drop-in)" % card)
        if not A2MINIX.is_file():
            fail("missing %s (build cmd/a2minix)" % A2MINIX)

        errors = []
        checks = 0

        def ck(cond, msg):
            nonlocal checks
            checks += 1
            if cond:
                print("ok   " + msg)
            else:
                print("FAIL " + msg)
                errors.append(msg)

        def a2cat(path: str) -> bytes:
            r = subprocess.run([str(A2MINIX), "cat", str(card), path],
                               capture_output=True)
            if r.returncode != 0:
                fail("cannot extract %s from %s: %s" %
                     (path, card, r.stderr.decode("utf-8", "replace")[:200]))
            return r.stdout

        # -- pins from the two option suites + A2-3162 dual-pin suite ----
        a3157 = literal_assignments(
            ROOT / "scripts/test-a2-3157-cmd-opt.py", ("EXPECTED",))["EXPECTED"]
        a3141 = literal_assignments(
            ROOT / "scripts/host-tests.d/test-a2-3141-cmd-opt.py",
            ("EXPECTED",))["EXPECTED"]
        a3162 = literal_assignments(
            ROOT / "scripts/host-tests.d/test-a2-3162-tail-ring.py",
            ("EXPECTED", "SBASE_PROMOTED_TAIL"))
        tail_pin = tuple(a3157.get("tail", ()))
        cat_pin = tuple(a3141.get("cat", ()))
        native_tail_pin = tuple(a3162["EXPECTED"].get("tail", ()))
        promoted_tail_pin = tuple(a3162["SBASE_PROMOTED_TAIL"])
        ck(len(tail_pin) == 2 and tail_pin == promoted_tail_pin,
           "A2-3157 tail pin agrees with A2-3162 SBASE_PROMOTED_TAIL")
        ck(len(cat_pin) == 2 and len(native_tail_pin) == 2,
           "A2-3141 cat and A2-3162 native tail pins are size/sha pairs")

        # -- shipped card binaries --------------------------------------
        card_sha = sha256(card.read_bytes())
        tail_bytes = a2cat("/bin/tail")
        cat_bytes = a2cat("/bin/cat")
        got_tail = (len(tail_bytes), sha256(tail_bytes))
        got_cat = (len(cat_bytes), sha256(cat_bytes))
        ck(got_tail == tail_pin,
           "card /bin/tail matches promoted sbase pin (%d B %s)" % got_tail)
        ck(got_cat == cat_pin,
           "card /bin/cat matches retained native pin (%d B %s)" % got_cat)

        # -- optional local provenance targets --------------------------
        tail_target = ROOT / "build/bin/ports/tail.bin"
        if tail_target.is_file():
            ck(tail_target.read_bytes() == tail_bytes,
               "build/bin/ports/tail.bin matches card /bin/tail")
        else:
            print("note local %s absent; card pin + manifest still checked" %
                  tail_target.relative_to(ROOT))
        cat_target = ROOT / "third_party/src/maux-patched/build/cat.bin"
        if cat_target.is_file():
            ck(cat_target.read_bytes() == cat_bytes,
               "third_party/src/maux-patched/build/cat.bin matches card /bin/cat")
        else:
            print("note local %s absent; card pin + manifest still checked" %
                  cat_target.relative_to(ROOT))
        native_tail = ROOT / "third_party/src/maux-patched/build/tail.bin"
        if native_tail.is_file():
            ntb = native_tail.read_bytes()
            ck((len(ntb), sha256(ntb)) == native_tail_pin,
               "patched native build/tail.bin matches A2-3162 native pin")
        else:
            print("note local %s absent; dual pin still checked" %
                  native_tail.relative_to(ROOT))

        # -- builder/patch promotion scope ------------------------------
        build_sh = (ROOT / "scripts/build-direct-workstation-image.sh").read_text(
            encoding="utf-8")
        m = re.search(r'^SBASE_PORTS="([^"]*)"', build_sh, re.M)
        ck(m is not None and set(m.group(1).split()) ==
           {"wc", "cut", "paste", "tail"},
           "builder SBASE_PORTS is exactly wc/cut/paste/tail (cat retained)")
        trunk_path = ROOT / "scripts/test-trunk-ci.sh"
        if trunk_path.is_file():
            trunk = trunk_path.read_text(encoding="utf-8")
            m = re.search(r'^REUSED_CARD_SBASE_PORTS=\(([^)]*)\)', trunk, re.M)
            ck(m is not None and set(m.group(1).split()) ==
               {"wc", "cut", "paste", "tail"},
               "reused-card SBASE_PORTS carries wc/cut/paste/tail")
        else:
            print("note scripts/test-trunk-ci.sh not shipped; skipped trunk wiring check")
        patch = ROOT / SBASE_PATCH_TAIL
        ck(patch.is_file(), "%s tracked" % SBASE_PATCH_TAIL)
        touched = set()
        for line in patch.read_text(encoding="latin-1").splitlines():
            if line.startswith(("--- ", "+++ ")):
                p = line.split(None, 1)[1].split("\t", 1)[0].strip()
                if p != "/dev/null":
                    touched.add(re.sub(r"^[ab]/", "", p))
        ck(touched == {"tail.c"},
           "sbase patch 0011 touches only tail.c (not cat.c): %r" %
           sorted(touched))

        # -- on-card /etc/bin-manifest.txt ------------------------------
        manifest = a2cat("/etc/bin-manifest.txt").decode("latin-1").splitlines()
        header = "# name\tsource\tversion\tbuild\tsha256\tbytes\ttoolchain"
        ck(bool(manifest) and manifest[0] == header,
           "on-card /etc/bin-manifest.txt header exact")
        rows = {}
        bad_rows = []
        for line in manifest[1:]:
            if not line.strip():
                continue
            f = line.split("\t")
            if len(f) != 7 or not all(f) or f[0] in rows:
                bad_rows.append(line)
                continue
            rows[f[0]] = f
        ck(not bad_rows and set(rows) >= {"wc", "cut", "paste", "tail"},
           "on-card manifest rows are unique 7-field records incl. sbase ports")
        ck("cat" not in rows,
           "retained native /bin/cat is not listed as a promoted manifest row")
        row_bad = []
        for name, f in sorted(rows.items()):
            data = a2cat("/bin/" + name)
            if f[4] != sha256(data) or f[5] != str(len(data)):
                row_bad.append(name)
        ck(not row_bad,
           "all %d on-card manifest rows match shipped /bin sha256/bytes" %
           len(rows))
        tail_row = rows.get("tail", [""] * 7)
        tail_row_ok = (
            "third_party/src/sbase/tail.c" in tail_row[1] and
            SBASE_PATCH_TAIL in tail_row[1] and
            SBASE_PIN in tail_row[2] and
            "build/bin/ports/tail.bin" in tail_row[3] and
            tail_row[4] == tail_pin[1] and
            tail_row[5] == str(tail_pin[0]) and bool(tail_row[6]))
        ck(tail_row_ok,
           "tail manifest row carries sbase 0011 pin/source/build/sha/bytes "
           "and agrees with A2-3157 pin")

        # -- machine-readable JSON manifest (when staged locally) -------
        json_paths = [Path(str(card) + ".bin-manifest.json"),
                      card.with_suffix(".manifest.json")]
        staged_json = [p for p in json_paths if p.is_file()]
        if not staged_json:
            print("note no JSON bin manifest staged beside %s; on-card TSV "
                  "verified" % card)
        for jp in staged_json:
            doc = json.loads(jp.read_text(encoding="utf-8"))
            entries = doc.get("entries", {})
            ck(doc.get("schema") == "wozix-bin-manifest-v1" and
               doc.get("image_sha256") == card_sha and
               doc.get("image_bytes") == card.stat().st_size and
               doc.get("bin_count") == len(entries) and bool(entries),
               "%s matches card schema/sha/bytes/count" % jp.name)
            te = entries.get("tail", {})
            ck(te.get("size") == tail_pin[0] and
               te.get("sha256") == tail_pin[1] and
               te.get("hash") == "sha256:" + tail_pin[1] and
               "third_party/src/sbase/tail.c" in te.get("source", "") and
               SBASE_PIN in te.get("version", "") and
               "build/bin/ports/tail.bin" in te.get("build", "") and
               te.get("flags") == "-Oz -ffunction-sections -fdata-sections" and
               any(pp.get("path") == SBASE_PATCH_TAIL
                   for pp in (te.get("patches") or [])) and
               bool(te.get("toolchain")),
               "%s tail entry carries full bar-1 sbase provenance" % jp.name)
            ce = entries.get("cat", {})
            ck(ce.get("size") == cat_pin[0] and
               ce.get("sha256") == cat_pin[1] and
               ce.get("hash") == "sha256:" + cat_pin[1] and
               ce.get("source") ==
               "maux 1.0 release (third_party/src/maux-patched play.po)" and
               ce.get("version") == "maux-1.0" and
               ce.get("build") == "release /bin overlay from play.po",
               "%s cat entry records retained native release provenance" %
               jp.name)
            release = a2cat("/etc/wozix-release").decode(
                "latin-1", "replace").split()
            if release:
                ck(doc.get("git_sha") == release[0],
                   "%s git_sha matches card /etc/wozix-release" % jp.name)

        if errors:
            print("A2-3536: FAIL (%d failures, %d checks)" %
                  (len(errors), checks))
            return 1
        print("A2-3536: PASS (%d checks; /bin/tail %d B %s sbase, /bin/cat "
              "%d B %s native, %d manifest rows, 0 MAME boots)" %
              (checks, tail_pin[0], tail_pin[1], cat_pin[0], cat_pin[1],
               len(rows)))
        return 0
    except SetupError as e:
        print("A2-3536: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
