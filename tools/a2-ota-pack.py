#!/usr/bin/env python3
"""a2-ota-pack -- signed A/B OTA bundle pack/verify (A2-2106).

Thin HOST entry point over the canonical implementation in
``wozix-sysupdate.py`` (manifest/2, Ed25519 via ``openssl pkeyutl
-rawin``, everything else Python stdlib).  This wrapper adds only the
*bundle* concept: a directory holding ``manifest.json`` plus the
payload as ``image.hdv``.  All signing, hashing, schema, slot-binding
and rollback rules live in ``wozix-sysupdate.py`` and in
``docs/architecture/wozix-ota-ab.md`` / ``wozix-sysupdate-ab.md``;
nothing cryptographic is reimplemented here, so the two tools can
never disagree about what is valid.

    a2-ota-pack.py keygen     --out-key release.pem --out-pub release.pub
    a2-ota-pack.py keyring-init|keyring-add|keyring-rotate|keyring-revoke|keyring-show ...
    a2-ota-pack.py pack       --image wozix.hdv --slot B --commit <40-hex>
                              --source-date-epoch N --rollback-index N
                              --signing-key release.pem [--version V]
                              [--keyring keyring.json]
                              --out m.json [--bundle-dir DIR]
    a2-ota-pack.py verify     (--manifest m.json --image wozix.hdv
                               | --bundle-dir DIR)
                              --slot B (--pubkey release.pub | --keyring keyring.json)
                              [--bcb bcb.bin]
    a2-ota-pack.py bcb-init|bcb-show|bcb-validate|bcb-stage|bcb-boot|bcb-commit ...
    # mutating bcb-* commands accept --dry-run (validated preview, no BCB write)

All commands accept the canonical ``wozix-sysupdate.py`` ``--json`` flag and
pass it through unchanged; with ``pack --json --bundle-dir`` the bundle note
moves to stderr so stdout stays one JSON result object.

Exit: 0 ok, 1 refused / verification failed, 2 usage (see sysupdate).
HOST only: never opens a card, serial device or emulator.
A2-2484: ``--bundle-dir`` is prevalidated before the canonical pack runs
(non-empty path, required ``--out``/``--image``, no symlink entries or
same-file destinations), and confined copies refuse self-aliasing.
"""
import json
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "wozix-sysupdate.py")
BUNDLE_MANIFEST = "manifest.json"
BUNDLE_IMAGE = "image.hdv"
PASSTHROUGH = {"keygen", "keyring-init", "keyring-add", "keyring-rotate",
               "keyring-revoke", "keyring-show", "bcb-init", "bcb-show",
               "bcb-validate", "bcb-stage", "bcb-boot", "bcb-commit"}


def _fail(msg, json_mode, rc=1):
    if json_mode:
        err = {"error": msg, "error_type": "RefusedError"}
        print(json.dumps(err, sort_keys=True, separators=(",", ":")), file=sys.stderr)
    else:
        print("a2-ota-pack: %s" % msg, file=sys.stderr)
    return rc


def _same_path(a, b):
    if not a or not b:
        return False
    try:
        if os.path.exists(a) and os.path.exists(b) and os.path.samefile(a, b):
            return True
    except OSError:
        pass
    return os.path.realpath(os.path.abspath(a)) == os.path.realpath(os.path.abspath(b))


def _copy_confined(src, dst):
    """Copy src onto dst without aliasing src or following a dst symlink."""
    if _same_path(src, dst):
        raise OSError("source and destination are the same file")
    flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC
    if hasattr(os, "O_NOFOLLOW"):
        flags |= os.O_NOFOLLOW
    with open(src, "rb") as inp:
        fd = os.open(dst, flags, 0o644)
        with os.fdopen(fd, "wb") as out:
            shutil.copyfileobj(inp, out)


def _symlink_refusal(bundle, names):
    """Return a refusal message if bundle or a named entry is a symlink."""
    if os.path.islink(bundle):
        return "bundle dir %s is a symlink; refusing" % bundle
    for name in names:
        if os.path.islink(os.path.join(bundle, name)):
            return "bundle entry %s is a symlink; refusing" % name
    return None


def run_sysupdate(args):
    """Run the canonical tool with *args*; return its exit code."""
    p = subprocess.run([sys.executable, TOOL] + args)
    return p.returncode


def _pop_value(args, flag):
    """Remove ``flag value`` or ``flag=value`` from args; return value or None."""
    prefix = flag + "="
    for i, arg in enumerate(args):
        if arg.startswith(prefix):
            value = arg[len(prefix):]
            del args[i]
            return value
    if flag in args:
        i = args.index(flag)
        if i + 1 >= len(args):
            print("a2-ota-pack: %s needs a value" % flag, file=sys.stderr)
            raise SystemExit(2)
        value = args[i + 1]
        del args[i:i + 2]
        return value
    return None


def _peek_value(args, flag):
    """Return the value of ``flag value`` or ``flag=value`` without mutating."""
    prefix = flag + "="
    for arg in args:
        if arg.startswith(prefix):
            return arg[len(prefix):]
    if flag in args:
        i = args.index(flag)
        if i + 1 < len(args):
            return args[i + 1]
    return None


def _has_flag(args, flag):
    return _peek_value(args, flag) is not None or flag in args


def do_pack(args):
    json_mode = "--json" in args
    bundle = _pop_value(args, "--bundle-dir")
    if bundle is not None:
        if not bundle:
            return _fail("--bundle-dir must be a non-empty path", json_mode, rc=2)
        out = _peek_value(args, "--out")
        image = _peek_value(args, "--image")
        if not out:
            return _fail("--bundle-dir requires --out MANIFEST", json_mode, rc=2)
        if not image:
            return _fail("--bundle-dir requires --image IMAGE", json_mode, rc=2)
        if os.path.lexists(bundle) and not os.path.isdir(bundle):
            return _fail("bundle path %s is not a directory; refusing" % bundle,
                         json_mode)
        refusal = _symlink_refusal(bundle, (BUNDLE_MANIFEST, BUNDLE_IMAGE))
        if refusal:
            return _fail(refusal, json_mode)
        for src, dst, name in (
                (out, os.path.join(bundle, BUNDLE_MANIFEST), BUNDLE_MANIFEST),
                (image, os.path.join(bundle, BUNDLE_IMAGE), BUNDLE_IMAGE)):
            if _same_path(src, dst):
                return _fail("bundle destination %s would overwrite its source" % name,
                             json_mode)
    rc = run_sysupdate(["pack"] + args)
    if rc != 0:
        return rc
    if bundle is not None:
        try:
            os.makedirs(bundle, exist_ok=True)
        except OSError as exc:
            return _fail("cannot create bundle dir %s: %s" % (bundle, exc), json_mode)
        refusal = _symlink_refusal(bundle, (BUNDLE_MANIFEST, BUNDLE_IMAGE))
        if refusal:
            return _fail(refusal, json_mode)
        try:
            _copy_confined(out, os.path.join(bundle, BUNDLE_MANIFEST))
            _copy_confined(image, os.path.join(bundle, BUNDLE_IMAGE))
        except OSError as exc:
            return _fail("bundle copy refused: %s" % exc, json_mode)
        print("bundle: %s (%s + %s)" % (bundle, BUNDLE_MANIFEST, BUNDLE_IMAGE),
              file=sys.stderr if json_mode else sys.stdout)
    return 0


def do_verify(args):
    bundle = _pop_value(args, "--bundle-dir")
    if bundle is not None:
        if not bundle:
            return _fail("--bundle-dir must be a non-empty path", "--json" in args, rc=2)
        if _has_flag(args, "--manifest") or _has_flag(args, "--image"):
            return _fail("--bundle-dir replaces --manifest/--image",
                         "--json" in args, rc=2)
        refusal = _symlink_refusal(bundle, (BUNDLE_MANIFEST, BUNDLE_IMAGE))
        if refusal:
            return _fail(refusal, "--json" in args)
        args += ["--manifest", os.path.join(bundle, BUNDLE_MANIFEST),
                 "--image", os.path.join(bundle, BUNDLE_IMAGE)]
    return run_sysupdate(["verify"] + args)


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 0 if argv else 2
    cmd, args = argv[0], argv[1:]
    if cmd == "pack":
        return do_pack(args)
    if cmd == "verify":
        return do_verify(args)
    if cmd in PASSTHROUGH:
        return run_sysupdate([cmd] + args)
    print("a2-ota-pack: unknown command %r (pack|verify|keygen|keyring-*|bcb-*)" % cmd,
          file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
