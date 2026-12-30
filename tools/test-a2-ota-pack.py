#!/usr/bin/env python3
"""Pure-HOST tests for tools/a2-ota-pack.py (A2-2106).

Drives the wrapper CLI (which delegates to wozix-sysupdate.py) over
seeded keys and a deterministic 16 MiB payload: valid bundle,
tampering, truncation, wrong/attacker keys, wrong slot, and the BCB
rollback lifecycle. No card, serial device or emulator is touched.
Exit 0 iff every check passes.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "a2-ota-pack.py")
SIZE = 16_777_216
COMMIT = "1234567890abcdef1234567890abcdef12345678"

fails = []


def run(args):
    p = subprocess.run([sys.executable, TOOL] + args,
                       capture_output=True, text=True)
    return p.returncode, p.stdout.strip(), p.stderr.strip()


def check(name, cond, detail=""):
    print("%s %s %s" % ("ok  " if cond else "FAIL", name, detail[:120]))
    if not cond:
        fails.append(name)


def make_image(path, tag=b"A2-2106"):
    block = tag * 512
    chunk = (block * (65536 // 512))[:65536]
    with open(path, "wb") as f:
        for _ in range(SIZE // 65536):
            f.write(chunk)


def pack_args(image, slot, key, out, rbi=5):
    return ["pack", "--image", image, "--slot", slot, "--commit", COMMIT,
            "--source-date-epoch", "1766000000", "--rollback-index", str(rbi),
            "--signing-key", key, "--out", out]


def main():
    with tempfile.TemporaryDirectory(prefix="a2ota-") as d:
        img = os.path.join(d, "wozix.hdv")
        make_image(img)
        key, pub = os.path.join(d, "rel.pem"), os.path.join(d, "rel.pub")
        akey, apub = os.path.join(d, "atk.pem"), os.path.join(d, "atk.pub")
        rc, _, err = run(["keygen", "--out-key", key, "--out-pub", pub])
        check("keygen", rc == 0, err)
        rc, _, err = run(["keygen", "--out-key", akey, "--out-pub", apub])
        check("keygen-attacker", rc == 0, err)
        kr = os.path.join(d, "keyring.json")
        rc, out, err = run(["keyring-init", "--pubkey", pub, "--out", kr])
        check("keyring-init passthrough", rc == 0 and os.path.isfile(kr), err or out)
        rc, out, err = run(["keyring-show", "--keyring", kr])
        check("keyring-show passthrough", rc == 0 and "active" in out, err or out)

        man = os.path.join(d, "m.json")
        bundle = os.path.join(d, "bundle")
        rc, out, err = run(pack_args(img, "B", key, man) + ["--keyring", kr,
                                                              "--bundle-dir", bundle,
                                                              "--json"])
        check("pack+bundle", rc == 0 and os.path.isfile(os.path.join(bundle, "manifest.json"))
              and os.path.isfile(os.path.join(bundle, "image.hdv")), err or out)
        try:
            pack_json = json.loads(out)
        except ValueError:
            pack_json = {}
        check("pack --json+bundle clean stdout",
              pack_json.get("schema") == "wozix-sysupdate/result/1"
              and pack_json.get("command") == "pack" and pack_json.get("slot") == "B",
              out)
        rc, out, err = run(["verify", "--bundle-dir", bundle, "--slot", "B", "--pubkey", pub])
        check("verify bundle ok", rc == 0, err or out)
        rc, out, err = run(["verify", "--manifest", man, "--image", img, "--slot", "B",
                            "--pubkey", pub, "--json"])
        try:
            verify_json = json.loads(out)
        except ValueError:
            verify_json = {}
        check("verify --json passthrough",
              rc == 0 and verify_json.get("command") == "verify"
              and verify_json.get("slot") == "B", err or out)
        rc, out, err = run(["verify", "--bundle-dir", bundle, "--slot", "B", "--keyring", kr])
        check("verify bundle with keyring", rc == 0, err or out)
        # Path-traversal confinement: a pre-planted symlink at a bundle
        # destination must be refused, never written through.
        victim = os.path.join(d, "victim.txt")
        with open(victim, "w") as f:
            f.write("do-not-touch")
        evil = os.path.join(d, "evil-bundle")
        os.makedirs(evil)
        os.symlink(victim, os.path.join(evil, "manifest.json"))
        rc, out, err = run(pack_args(img, "B", key, man) +
                           ["--bundle-dir", evil, "--json"])
        try:
            evil_err = json.loads(err)
        except ValueError:
            evil_err = {}
        check("pack bundle symlink dest refused (--json error)",
              rc == 1 and evil_err.get("error_type") == "RefusedError"
              and "symlink" in evil_err.get("error", ""), err)
        check("pack bundle symlink victim untouched",
              open(victim).read() == "do-not-touch")
        # Verify must likewise refuse a bundle whose image is a symlink.
        linkbundle = os.path.join(d, "link-bundle")
        os.makedirs(linkbundle)
        shutil.copyfile(man, os.path.join(linkbundle, "manifest.json"))
        os.symlink(img, os.path.join(linkbundle, "image.hdv"))
        rc, out, err = run(["verify", "--bundle-dir", linkbundle, "--slot", "B",
                            "--pubkey", pub, "--json"])
        try:
            link_err = json.loads(err)
        except ValueError:
            link_err = {}
        check("verify bundle symlink image refused (--json error)",
              rc == 1 and "symlink" in link_err.get("error", ""), err)
        # deterministic re-pack
        man2 = os.path.join(d, "m2.json")
        rc, _, err = run(pack_args(img, "B", key, man2) + ["--keyring", kr])
        check("re-pack byte-identical", rc == 0 and
              open(man, "rb").read() == open(man2, "rb").read(), err)

        def verify(m=man, i=img, slot="B", pk=pub, extra=()):
            return run(["verify", "--manifest", m, "--image", i, "--slot", slot,
                        "--pubkey", pk] + list(extra))

        # tamper: flipped payload byte
        bad = os.path.join(d, "bad.hdv")
        shutil.copyfile(img, bad)
        with open(bad, "r+b") as f:
            f.seek(12345); f.write(b"\xFF")
        check("tampered image refused", verify(i=bad)[0] == 1)
        # tamper: edited signed body (chunk 0 digest)
        doc = json.load(open(man))
        doc["chunks"][0] = "0" * 64
        tman = os.path.join(d, "t.json"); json.dump(doc, open(tman, "w"))
        check("tampered manifest refused", verify(m=tman)[0] == 1)
        # tamper: re-targeted slot in signed body
        doc = json.load(open(man)); doc["target"]["slot"] = "A"
        json.dump(doc, open(tman, "w"))
        check("slot-edited manifest refused", verify(m=tman, slot="A")[0] == 1)
        # wrong key / attacker-signed manifest
        check("wrong pubkey refused", verify(pk=apub)[0] == 1)
        aman = os.path.join(d, "a.json")
        rc, _, _ = run(pack_args(img, "B", akey, aman))
        check("attacker-signed refused under trusted key",
              rc == 0 and verify(m=aman)[0] == 1)
        # wrong slot
        check("wrong slot refused", verify(slot="A")[0] == 1)
        # truncation: image 1 byte short, half image, cut manifest
        trunc = os.path.join(d, "trunc.hdv")
        with open(img, "rb") as f:
            data = f.read(SIZE - 1)
        open(trunc, "wb").write(data)
        check("truncated image refused", verify(i=trunc)[0] == 1)
        open(trunc, "wb").write(data[:SIZE // 2])
        check("half image refused", verify(i=trunc)[0] == 1)
        raw = open(man, "rb").read()
        open(tman, "wb").write(raw[:len(raw) // 2])
        check("truncated manifest refused", verify(m=tman)[0] == 1)

        # BCB lifecycle + rollback
        bcb = os.path.join(d, "bcb.bin")
        rc, _, err = run(["bcb-init", "--out", bcb, "--active", "A"])
        check("bcb-init", rc == 0, err)
        rc, out, err = run(["bcb-validate", "--bcb", bcb, "--json"])
        try:
            val_json = json.loads(out)
        except ValueError:
            val_json = {}
        check("bcb-validate --json passthrough",
              rc == 0 and val_json.get("command") == "bcb-validate"
              and val_json.get("bcb_view", {}).get("active") == "A", err or out)
        bcb_before = open(bcb, "rb").read()
        rc, out, err = run(["bcb-stage", "--bcb", bcb, "--manifest", man, "--image", img,
                            "--slot", "B", "--pubkey", pub, "--dry-run", "--json"])
        try:
            dry_json = json.loads(out)
        except ValueError:
            dry_json = {}
        check("bcb-stage --dry-run passthrough leaves BCB",
              rc == 0 and dry_json.get("command") == "bcb-stage"
              and dry_json.get("dry_run") is True
              and dry_json.get("bcb_written") is False
              and open(bcb, "rb").read() == bcb_before, err or out)
        rc, _, err = run(["bcb-stage", "--bcb", bcb, "--manifest", man, "--image", img,
                          "--slot", "B", "--pubkey", pub])
        check("bcb-stage B rbi=5", rc == 0, err)
        rc, out, err = run(["bcb-boot", "--bcb", bcb])
        check("bcb-boot pending B", rc == 0 and "B" in out, err or out)
        rc, _, err = run(["bcb-commit", "--bcb", bcb])
        check("bcb-commit raises min_rollback", rc == 0, err)
        # B is now active, so the BCB verifier refuses it as a write target
        check("committed (now active) slot refused with BCB",
              verify(extra=["--bcb", bcb])[0] == 1)
        # older rollback_index, validly signed, must be refused under BCB
        old = os.path.join(d, "old.json")
        rc, _, _ = run(pack_args(img, "A", key, old, rbi=3))
        check("old rbi packs (valid signature)", rc == 0)
        check("old rbi refused with BCB (rollback)",
              verify(m=old, slot="A", extra=["--bcb", bcb])[0] == 1)
        check("old rbi verifies without BCB (signature only)",
              verify(m=old, slot="A")[0] == 0)
        # staging into the now-active slot B must be refused
        rc, _, _ = run(["bcb-stage", "--bcb", bcb, "--manifest", man, "--image", img,
                        "--slot", "B", "--pubkey", pub])
        check("stage into active slot refused", rc == 1)
        # truncated BCB refused
        tb = os.path.join(d, "tbcb.bin")
        open(tb, "wb").write(open(bcb, "rb").read()[:511])
        check("truncated BCB refused", verify(extra=["--bcb", tb])[0] == 1)

        # --flag=value forms must behave like --flag value (A2-2454)
        eq_bundle = os.path.join(d, "eqbundle")
        eq_man = os.path.join(d, "eq.json")
        rc, _, err = run(["pack", "--image=" + img, "--slot", "B",
                          "--commit", COMMIT, "--source-date-epoch", "1766000000",
                          "--rollback-index", "5", "--signing-key", key,
                          "--out=" + eq_man, "--bundle-dir=" + eq_bundle])
        check("pack --flag=value bundle", rc == 0 and os.path.isfile(
            os.path.join(eq_bundle, "manifest.json")) and os.path.isfile(
            os.path.join(eq_bundle, "image.hdv")), err)
        rc, _, err = run(["verify", "--bundle-dir=" + eq_bundle,
                          "--slot", "B", "--pubkey", pub])
        check("verify --bundle-dir=value", rc == 0, err)
        rc, _, err = run(["verify", "--bundle-dir=" + eq_bundle, "--manifest=" + eq_man,
                          "--slot", "B", "--pubkey", pub])
        check("verify --bundle-dir=value with --manifest=value refused rc=2",
              rc == 2 and "Traceback" not in err, err)
        mx_bundle = os.path.join(d, "mxbundle")
        mx_man = os.path.join(d, "mx.json")
        rc, _, err = run(["pack", "--image", img, "--slot", "B",
                          "--commit", COMMIT, "--source-date-epoch", "1766000000",
                          "--rollback-index", "5", "--signing-key", key,
                          "--out=" + mx_man, "--bundle-dir", mx_bundle])
        check("pack mixed --out=value bundle (no traceback)",
              rc == 0 and "Traceback" not in err and os.path.isfile(
                  os.path.join(mx_bundle, "image.hdv")), err)

        # A2-2484: bundle prevalidation, same-file copy and no stdout leak.
        sb = os.path.join(d, "same-bundle")
        os.makedirs(sb)
        sbimg = os.path.join(sb, "image.hdv")
        shutil.copyfile(img, sbimg)
        sb_before = open(sbimg, "rb").read()
        sbman = os.path.join(d, "same-man.json")
        rc, out, err = run(pack_args(sbimg, "B", key, sbman) +
                           ["--bundle-dir", sb, "--json"])
        check("bundle destination image overwriting source refused",
              rc == 1 and "would overwrite its source" in err
              and open(sbimg, "rb").read() == sb_before
              and not os.path.exists(sbman), err)

        sb2 = os.path.join(d, "same-bundle-man")
        os.makedirs(sb2)
        sbman2 = os.path.join(sb2, "manifest.json")
        shutil.copyfile(man, sbman2)
        man2_before = open(sbman2, "rb").read()
        rc, out, err = run(pack_args(img, "B", key, sbman2) +
                           ["--bundle-dir", sb2, "--json"])
        check("bundle destination manifest overwriting source refused",
              rc == 1 and "would overwrite its source" in err
              and open(sbman2, "rb").read() == man2_before, err)

        evil_out = os.path.join(evil, "manifest.json")
        rc, out, err = run(pack_args(img, "B", key, evil_out) +
                           ["--bundle-dir", evil, "--json"])
        check("bundle symlink prevalidation before sysupdate write",
              rc == 1 and "symlink" in err and out == ""
              and open(victim).read() == "do-not-touch", err)

        nbundle = os.path.join(d, "noout-bundle")
        rc, out, err = run(["pack", "--image", img, "--slot", "B",
                            "--commit", COMMIT, "--source-date-epoch", "1766000000",
                            "--rollback-index", "5", "--signing-key", key,
                            "--bundle-dir", nbundle])
        check("bundle without --out writes no stdout manifest",
              rc == 2 and out == "" and "requires --out" in err
              and not os.path.exists(nbundle), err)
        rc, out, err = run(pack_args(img, "B", key, os.path.join(d, "empty-man.json")) +
                           ["--bundle-dir", "", "--json"])
        check("empty --bundle-dir refused cleanly",
              rc == 2 and out == "" and "non-empty" in err, err)
        notdir = os.path.join(d, "notdir-bundle")
        with open(notdir, "w") as fh:
            fh.write("not a dir")
        rc, out, err = run(pack_args(img, "B", key, os.path.join(d, "nd-man.json")) +
                           ["--bundle-dir", notdir, "--json"])
        check("bundle path regular file refused cleanly",
              rc == 1 and out == "" and "not a directory" in err
              and "Traceback" not in err, err)
        rc, out, err = run(["verify", "--bundle-dir", "", "--slot", "B",
                            "--pubkey", pub, "--json"])
        check("verify empty --bundle-dir refused cleanly",
              rc == 2 and out == "" and "non-empty" in err, err)

    print("test-a2-ota-pack: %s (%d failures)" % ("FAIL" if fails else "PASS", len(fails)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
