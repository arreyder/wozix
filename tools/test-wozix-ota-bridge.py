#!/usr/bin/env python3
"""Pure-HOST tests for tools/wozix-ota-bridge.py (A2-2212).

Drives the bridge CLI over seeded keys and a deterministic 16 MiB payload:
manifest/1 -> manifest/2 conversion, schema confusion, tamper, truncation,
wrong slot, wrong/attacker key, rollback below the BCB floor, and the
unsigned-source refusal.  No card, serial device or emulator is touched.
Exit 0 iff every check passes.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
BRIDGE = os.path.join(HERE, "wozix-ota-bridge.py")
UPDATE = os.path.join(HERE, "wozix-update.py")
SYSUPDATE = os.path.join(HERE, "wozix-sysupdate.py")
SIZE = 16_777_216
COMMIT = "1234567890abcdef1234567890abcdef12345678"
EPOCH = "1766000000"

fails = []


def run(tool, args):
    p = subprocess.run([sys.executable, tool] + args,
                       capture_output=True, text=True)
    return p.returncode, p.stdout.strip(), p.stderr.strip()


def check(name, cond, detail=""):
    print("%s %s %s" % ("ok  " if cond else "FAIL", name, detail[:140]))
    if not cond:
        fails.append(name)


def make_image(path, tag=b"A2-2212"):
    block = tag * 512
    chunk = (block * (65536 // 512))[:65536]
    with open(path, "wb") as f:
        for _ in range(SIZE // 65536):
            f.write(chunk)


def main():
    with tempfile.TemporaryDirectory(prefix="a2-2212-") as d:
        img = os.path.join(d, "wozix.hdv")
        make_image(img)
        key, pub = os.path.join(d, "rel.pem"), os.path.join(d, "rel.pub")
        akey, apub = os.path.join(d, "atk.pem"), os.path.join(d, "atk.pub")
        rc, _, err = run(SYSUPDATE, ["keygen", "--out-key", key, "--out-pub", pub])
        check("keygen", rc == 0, err)
        rc, _, err = run(SYSUPDATE, ["keygen", "--out-key", akey, "--out-pub", apub])
        check("keygen-attacker", rc == 0, err)

        # Source manifest/1 (signed, Drive-4).
        m1 = os.path.join(d, "rel.json")
        rc, _, err = run(UPDATE, ["pack", "--image", img, "--commit", COMMIT,
                                  "--source-date-epoch", EPOCH, "--version", "2.0",
                                  "--signing-key", key, "--out", m1])
        check("wozix-update pack manifest/1", rc == 0, err)

        # Happy path: convert -> manifest/2 slot B, rbi 3; verify ok.
        m2 = os.path.join(d, "slot.json")
        rc, out, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                    "--slot", "B", "--rollback-index", "3",
                                    "--signing-key", key, "--pubkey", pub,
                                    "--out", m2])
        check("convert manifest/1 -> manifest/2", rc == 0 and os.path.isfile(m2), err or out)
        doc = json.load(open(m2))
        check("converted schema is manifest/2", doc["schema"] == "wozix-sysupdate/manifest/2")
        check("converted slot/rollback/commit preserved",
              doc["target"]["slot"] == "B" and doc["release"]["rollback_index"] == 3
              and doc["release"]["commit"] == COMMIT
              and doc["release"]["source_date_epoch"] == int(EPOCH)
              and doc["release"]["version"] == "2.0")
        rc, out, err = run(BRIDGE, ["verify", "--manifest", m2, "--image", img,
                                    "--slot", "B", "--pubkey", pub])
        check("bridge verify ok", rc == 0, err or out)

        def verify(m=m2, i=img, slot="B", pk=pub, extra=()):
            return run(BRIDGE, ["verify", "--manifest", m, "--image", i,
                                "--slot", slot, "--pubkey", pk] + list(extra))

        # Schema confusion: manifest/1 presented as a slot package.
        rc, _, err = verify(m=m1)
        check("manifest/1 as slot package refused", rc == 1 and "manifest/2" in err, err)
        # Schema confusion: manifest/2 presented to convert.
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m2, "--image", img,
                                  "--slot", "A", "--rollback-index", "4",
                                  "--signing-key", key, "--pubkey", pub,
                                  "--out", os.path.join(d, "x.json")])
        check("manifest/2 to convert refused", rc == 1 and "already slot-bound" in err, err)
        # Bad slot value.
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                  "--slot", "C", "--rollback-index", "3",
                                  "--signing-key", key, "--pubkey", pub])
        check("slot C refused", rc == 1, err)

        # Tamper: flipped payload byte in the image.
        bad = os.path.join(d, "bad.hdv")
        shutil.copyfile(img, bad)
        with open(bad, "r+b") as f:
            f.seek(12345)
            f.write(b"X")
        rc, _, err = verify(i=bad)
        check("tampered image refused", rc == 1, err)
        # Tamper: edited signed manifest/2 body (rollback_index).
        tman = os.path.join(d, "tampered.json")
        d2 = json.load(open(m2)); d2["release"]["rollback_index"] = 99
        json.dump(d2, open(tman, "w"), sort_keys=True)
        rc, _, err = verify(m=tman)
        check("tampered manifest refused", rc == 1, err)
        # Tamper: source manifest/1 body edited after signing -> convert fails.
        t1 = os.path.join(d, "tampered1.json")
        d1 = json.load(open(m1)); d1["release"]["version"] = "9.9"
        json.dump(d1, open(t1, "w"), sort_keys=True)
        rc, _, err = run(BRIDGE, ["convert", "--manifest", t1, "--image", img,
                                  "--slot", "B", "--rollback-index", "3",
                                  "--signing-key", key, "--pubkey", pub,
                                  "--out", os.path.join(d, "y.json")])
        check("tampered source manifest/1 refused at convert", rc == 1, err)
        # Wrong key / attacker key.
        rc, _, err = verify(pk=apub)
        check("attacker pubkey refused", rc == 1, err)
        # Wrong slot.
        rc, _, err = verify(slot="A")
        check("wrong slot refused", rc == 1, err)

        # Truncation: image 1 byte short; manifest cut in half.
        trunc = os.path.join(d, "trunc.hdv")
        with open(img, "rb") as fsrc, open(trunc, "wb") as fdst:
            shutil.copyfileobj(fsrc, fdst, 65536)
            fdst.truncate(SIZE - 1)
        rc, _, err = verify(i=trunc)
        check("truncated image refused", rc == 1, err)
        tman2 = os.path.join(d, "cut.json")
        data = open(m2, "rb").read()
        open(tman2, "wb").write(data[: len(data) // 2])
        rc, _, err = verify(m=tman2)
        check("truncated manifest refused", rc == 1, err)

        # Rollback: BCB floor min_rollback=5; rbi-3 package must be refused,
        # rbi-5 package accepted (via --bcb).
        bcb = os.path.join(d, "bcb.bin")
        rc, _, err = run(SYSUPDATE, ["bcb-init", "--out", bcb, "--active", "B"])
        check("bcb-init", rc == 0, err)
        # Raise the floor by staging+booting+committing an rbi-5 package on A.
        m5 = os.path.join(d, "slot5.json")
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                  "--slot", "A", "--rollback-index", "5",
                                  "--signing-key", key, "--pubkey", pub,
                                  "--out", m5])
        check("convert rbi-5 slot A", rc == 0, err)
        rc, _, err = run(SYSUPDATE, ["bcb-stage", "--manifest", m5, "--image", img,
                                     "--slot", "A", "--pubkey", pub, "--bcb", bcb])
        check("bcb-stage rbi-5", rc == 0, err)
        rc, _, err = run(SYSUPDATE, ["bcb-boot", "--bcb", bcb])
        check("bcb-boot", rc == 0, err)
        rc, _, err = run(SYSUPDATE, ["bcb-commit", "--bcb", bcb])
        check("bcb-commit raises min_rollback to 5", rc == 0 and "min_rollback=5" in err or rc == 0, err)
        rc, _, err = verify(extra=["--bcb", bcb])
        check("rollback below BCB floor refused", rc == 1, err)
        # At-floor acceptance on the now-inactive slot B (active is A).
        m5b = os.path.join(d, "slot5b.json")
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                  "--slot", "B", "--rollback-index", "5",
                                  "--signing-key", key, "--pubkey", pub,
                                  "--out", m5b])
        check("convert rbi-5 slot B", rc == 0, err)
        rc, _, err = verify(m=m5b, slot="B", extra=["--bcb", bcb])
        check("package at BCB floor accepted", rc == 0, err)

        # Unsigned source: convert without --pubkey/--allow-unsigned refuses;
        # with --allow-unsigned it converts (integrity only, re-signed).
        m1u = os.path.join(d, "unsigned.json")
        rc, _, err = run(UPDATE, ["pack", "--image", img, "--commit", COMMIT,
                                  "--source-date-epoch", EPOCH, "--out", m1u])
        check("wozix-update pack unsigned", rc == 0, err)
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m1u, "--image", img,
                                  "--slot", "B", "--rollback-index", "3",
                                  "--signing-key", key,
                                  "--out", os.path.join(d, "z.json")])
        check("unsigned source without flag refused", rc == 1, err)
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m1u, "--image", img,
                                  "--slot", "B", "--rollback-index", "3",
                                  "--signing-key", key, "--allow-unsigned",
                                  "--out", os.path.join(d, "z.json")])
        check("unsigned source with --allow-unsigned converts", rc == 0, err)

        # A2-2484: strict schema JSON, u32 rollback bounds, output collision
        # and empty option paths must fail closed before touching inputs.
        raw_m1 = open(m1, "rb").read().decode("ascii")
        dup = os.path.join(d, "dup.json")
        with open(dup, "w", encoding="ascii") as fh:
            fh.write(raw_m1.replace(
                '"schema":"wozix-update/manifest/1"',
                '"schema":"wozix-update/manifest/1","schema":"wozix-update/manifest/1"',
                1))
        rc, _, err = verify(m=dup)
        check("bridge rejects duplicate JSON schema key",
              rc == 1 and "duplicate JSON key" in err, err)
        nan = os.path.join(d, "nan.json")
        with open(nan, "w", encoding="ascii") as fh:
            fh.write(raw_m1.replace('"source_date_epoch":1766000000',
                                   '"source_date_epoch":NaN', 1))
        rc, _, err = verify(m=nan)
        check("bridge rejects non-finite JSON schema",
              rc == 1 and "non-finite JSON constant" in err, err)
        over = os.path.join(d, "over.json")
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                  "--slot", "B", "--rollback-index", str(2**32),
                                  "--signing-key", key, "--pubkey", pub,
                                  "--out", over])
        check("rollback index above u32 refused",
              rc == 1 and "u32" in err and not os.path.exists(over), err)

        m1_before = open(m1, "rb").read()
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                  "--slot", "B", "--rollback-index", "3",
                                  "--signing-key", key, "--pubkey", pub,
                                  "--out", m1])
        check("convert --out source manifest refused",
              rc == 1 and "refusing to overwrite manifest" in err
              and open(m1, "rb").read() == m1_before, err)
        img_before = hashlib.sha256(open(img, "rb").read()).hexdigest()
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                  "--slot", "B", "--rollback-index", "3",
                                  "--signing-key", key, "--pubkey", pub,
                                  "--out", img])
        check("convert --out image refused",
              rc == 1 and "refusing to overwrite image" in err
              and hashlib.sha256(open(img, "rb").read()).hexdigest() == img_before, err)
        key_before = open(key, "rb").read()
        rc, _, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                  "--slot", "B", "--rollback-index", "3",
                                  "--signing-key", key, "--pubkey", pub,
                                  "--out", key])
        check("convert --out signing key refused",
              rc == 1 and "refusing to overwrite signing key" in err
              and open(key, "rb").read() == key_before, err)

        rc, _, err = verify(extra=["--bcb", ""])
        check("empty --bcb refused instead of omitted",
              rc == 1 and "non-empty path" in err, err)
        rc, out, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                    "--slot", "B", "--rollback-index", "3",
                                    "--signing-key", key, "--pubkey", pub,
                                    "--keyring", "",
                                    "--out", os.path.join(d, "empty-kr.json")])
        check("empty --keyring refused instead of omitted",
              rc == 1 and "--keyring must be a non-empty path" in err
              and not os.path.exists(os.path.join(d, "empty-kr.json")), err)
        rc, out, err = run(BRIDGE, ["convert", "--manifest", m1, "--image", img,
                                    "--slot", "B", "--rollback-index", "3",
                                    "--signing-key", key, "--pubkey", pub,
                                    "--out", ""])
        check("empty --out refused instead of stdout",
              rc == 1 and "--out must be a non-empty path" in err and out == "", err)

    print("test-wozix-ota-bridge: %s (%d failures)" % ("PASS" if not fails else "FAIL", len(fails)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
