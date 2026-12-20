#!/usr/bin/env python3
"""wozix-ota-bridge -- HOST bridge from manifest/1 releases to A/B slot packages (A2-2212).

Trunk already has two HOST halves that do not interoperate:

* ``wozix-update.py`` (A2-2021) packs/verifies ``wozix-update/manifest/1``
  Drive-4 release manifests.  It has *no* slot and *no* rollback index, so
  a manifest/1 alone can never be staged into an A/B slot safely.
* ``wozix-sysupdate.py`` (A2-2039) packs/verifies slot-bound
  ``wozix-sysupdate/manifest/2`` packages with rollback/BCB rules, but it
  cannot consume a manifest/1.

This bridge closes that gap without reimplementing any cryptography or
hashing: it delegates verification and signing to the two canonical tools
via subprocess, exactly as ``a2-ota-pack.py`` delegates to
``wozix-sysupdate.py``.

    wozix-ota-bridge.py convert --manifest rel.json --image wozix.hdv \
        --slot B --rollback-index 3 --signing-key release.pem \
        [--pubkey release.pub] [--allow-unsigned] [--out slot.json]
    wozix-ota-bridge.py verify --manifest slot.json --image wozix.hdv \
        --slot B (--pubkey release.pub | --keyring keyring.json) [--bcb bcb.bin]

``convert`` first verifies the manifest/1 fail-closed (signature, whole
image, every chunk, unit != 1), then re-packs the *same* image with the
manifest/1 commit/epoch/version into a signed manifest/2 bound to
``--slot`` and ``--rollback-index``.  A manifest/2 (or any other schema)
presented to ``convert`` is refused: it is already slot-bound.

``verify`` refuses anything that is not a ``wozix-sysupdate/manifest/2``
document -- in particular a manifest/1 presented as a slot package --
then delegates to ``wozix-sysupdate.py verify`` (slot binding, signature,
image/chunk hashes, and, with ``--bcb``, the anti-rollback rule).
A2-2484: the schema reader is bounded strict JSON (duplicate/non-finite
keys refused); rollback-index must be u32; empty optional paths are
refused; and ``convert --out`` may not overwrite source manifest/image/key
or keyring files.

Exit: 0 ok, 1 refused / verification failed, 2 usage.  HOST only: never
opens a card, serial device or emulator.
"""
import argparse
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
UPDATE_TOOL = os.path.join(HERE, "wozix-update.py")
SYSUPDATE_TOOL = os.path.join(HERE, "wozix-sysupdate.py")
MANIFEST1 = "wozix-update/manifest/1"
MANIFEST2 = "wozix-sysupdate/manifest/2"
SLOTS = ("A", "B")
MAX_MANIFEST_BYTES = 1 << 20


class Fail(Exception):
    """A refusal: exit 1."""


def run_tool(tool, args):
    """Run a canonical tool; return (rc, stdout, stderr)."""
    p = subprocess.run([sys.executable, tool] + args,
                       capture_output=True, text=True)
    return p.returncode, p.stdout.strip(), p.stderr.strip()


def _json_no_duplicates(pairs):
    out = {}
    for key, value in pairs:
        if key in out:
            raise ValueError("duplicate JSON key %r" % key)
        out[key] = value
    return out


def _json_reject_constant(name):
    raise ValueError("non-finite JSON constant %s" % name)


def _same_path(a, b):
    if not a or not b:
        return False
    try:
        if os.path.exists(a) and os.path.exists(b) and os.path.samefile(a, b):
            return True
    except OSError:
        pass
    return os.path.realpath(os.path.abspath(a)) == os.path.realpath(os.path.abspath(b))


def load_schema(path):
    try:
        with open(path, "rb") as fh:
            raw = fh.read(MAX_MANIFEST_BYTES + 1)
    except OSError as exc:
        raise Fail("cannot read manifest %s: %s" % (path, exc))
    if len(raw) > MAX_MANIFEST_BYTES:
        raise Fail("manifest %s exceeds %d bytes" % (path, MAX_MANIFEST_BYTES))
    try:
        doc = json.loads(raw.decode("utf-8"),
                         object_pairs_hook=_json_no_duplicates,
                         parse_constant=_json_reject_constant)
    except (UnicodeDecodeError, ValueError) as exc:
        raise Fail("cannot read manifest %s: %s" % (path, exc))
    if not isinstance(doc, dict) or not isinstance(doc.get("schema"), str):
        raise Fail("manifest %s has no schema field" % path)
    return doc


def check_slot(slot):
    if slot not in SLOTS:
        raise Fail("--slot must be A or B, got %r" % (slot,))
    return slot


def cmd_convert(a):
    check_slot(a.slot)
    if isinstance(a.rollback_index, bool) or not 0 <= a.rollback_index < 2**32:
        raise Fail("--rollback-index must be a u32 (0..4294967295)")
    for label, value in (("--manifest", a.manifest), ("--image", a.image),
                         ("--signing-key", a.signing_key)):
        if not value:
            raise Fail("%s must be a non-empty path" % label)
    for label, value in (("--pubkey", a.pubkey), ("--keyring", a.keyring),
                         ("--out", a.out)):
        if value is not None and not value:
            raise Fail("%s must be a non-empty path" % label)
    if a.out is not None:
        for label, path in (("manifest", a.manifest), ("image", a.image),
                            ("signing key", a.signing_key),
                            ("public key", a.pubkey), ("keyring", a.keyring)):
            if _same_path(a.out, path):
                raise Fail("refusing to overwrite %s with --out: %s" % (label, path))
    doc = load_schema(a.manifest)
    if doc["schema"] != MANIFEST1:
        raise Fail("convert expects a %s manifest, got %r (already slot-bound "
                   "or unknown schema)" % (MANIFEST1, doc["schema"]))
    # Fail-closed verification of the source release before re-packing.
    vargs = ["verify", "--manifest", a.manifest, "--image", a.image]
    if a.pubkey is not None:
        vargs += ["--pubkey", a.pubkey]
    elif a.allow_unsigned:
        vargs += ["--allow-unsigned"]
    else:
        raise Fail("source manifest is signed or trust is unestablished: "
                   "pass --pubkey (or --allow-unsigned for integrity only)")
    rc, out, err = run_tool(UPDATE_TOOL, vargs)
    if rc != 0:
        raise Fail("source manifest/1 verification failed: %s" % (err or out))
    release = doc.get("release") or {}
    commit, epoch = release.get("commit"), release.get("source_date_epoch")
    if not isinstance(commit, str) or not isinstance(epoch, int) or isinstance(epoch, bool):
        raise Fail("source manifest/1 release lacks commit/source_date_epoch")
    pargs = ["pack", "--image", a.image, "--slot", a.slot, "--commit", commit,
             "--source-date-epoch", str(epoch),
             "--rollback-index", str(a.rollback_index),
             "--signing-key", a.signing_key]
    if release.get("version"):
        pargs += ["--version", release["version"]]
    if a.keyring is not None:
        pargs += ["--keyring", a.keyring]
    if a.out is not None:
        pargs += ["--out", a.out]
    rc, out, err = run_tool(SYSUPDATE_TOOL, pargs)
    if rc != 0:
        raise Fail("manifest/2 pack failed: %s" % (err or out))
    print("converted %s -> %s slot=%s rollback_index=%d"
          % (a.manifest, a.out if a.out is not None else "<stdout>",
             a.slot, a.rollback_index))
    return 0


def cmd_verify(a):
    check_slot(a.slot)
    for label, value in (("--pubkey", a.pubkey), ("--keyring", a.keyring),
                         ("--bcb", a.bcb)):
        if value is not None and not value:
            raise Fail("%s must be a non-empty path" % label)
    if (a.pubkey is None) == (a.keyring is None):
        raise Fail("verify needs exactly one of --pubkey or --keyring")
    doc = load_schema(a.manifest)
    if doc["schema"] != MANIFEST2:
        raise Fail("verify expects a %s manifest, got %r: manifest/1 has no "
                   "slot/rollback binding and must be converted first"
                   % (MANIFEST2, doc["schema"]))
    vargs = ["verify", "--manifest", a.manifest, "--image", a.image,
             "--slot", a.slot]
    if a.pubkey is not None:
        vargs += ["--pubkey", a.pubkey]
    if a.keyring is not None:
        vargs += ["--keyring", a.keyring]
    if a.bcb is not None:
        vargs += ["--bcb", a.bcb]
    rc, out, err = run_tool(SYSUPDATE_TOOL, vargs)
    if rc != 0:
        raise Fail("manifest/2 verification failed: %s" % (err or out))
    print("bridge verify: OK %s" % out)
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(prog="wozix-ota-bridge.py",
                                description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd", required=True)

    c = sub.add_parser("convert", help="verify a manifest/1 and re-pack as slot-bound manifest/2")
    c.add_argument("--manifest", required=True)
    c.add_argument("--image", required=True)
    c.add_argument("--slot", required=True)
    c.add_argument("--rollback-index", type=int, required=True)
    c.add_argument("--signing-key", required=True)
    c.add_argument("--pubkey", default=None)
    c.add_argument("--allow-unsigned", action="store_true")
    c.add_argument("--keyring", default=None)
    c.add_argument("--out", default=None)
    c.set_defaults(func=cmd_convert)

    v = sub.add_parser("verify", help="verify a manifest/2 slot package (schema-guarded)")
    v.add_argument("--manifest", required=True)
    v.add_argument("--image", required=True)
    v.add_argument("--slot", required=True)
    v.add_argument("--pubkey", default=None)
    v.add_argument("--keyring", default=None)
    v.add_argument("--bcb", default=None)
    v.set_defaults(func=cmd_verify)

    args = p.parse_args(argv)
    try:
        return args.func(args)
    except Fail as exc:
        print("wozix-ota-bridge: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
