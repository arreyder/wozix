#!/usr/bin/env python3
"""A2-3020: deterministic shipped-65C02 option/error suite for /bin/{mkdir,rmdir,rm,chmod}.

No host GNU mock is used. The suite runs the actual 65C02 binaries shipped on
`build/disks/maux-direct-workstation.hdv`:

  1. a2emu65 + a resident $F800 maux syscall gate (`scripts/maux-3020-sim-gate.s`)
     for argv-only CLI / usage / help / invalid-option / invalid-mode paths of
     all four tools, with exact stdout, stderr, status and overflow checks; and
  2. a real direct-boot msh matrix in the kernel simulator
     (`os/maux/a2boot/test/sim.c`) over a staged copy of the same card, covering
     mkdir -p/plain, rmdir -p/plain, rm -r/-f/-i/clusters, chmod octal/symbolic/
     -h/--help/--/-R/invalid modes, multiple operands, missing/non-empty/regular-
     file targets, stderr separation, exit codes and the final filesystem state
     (compared with an independent Python filesystem/mode oracle).

A card-present checkout checks the card `/bin` tools against the built
`build/bin/maux-llvm/chmod.bin` (C app) and seeded
`third_party/src/maux-patched/build/{mkdir,rmdir,rm}.bin` (classic asm) when
those artifacts exist. On a build-independent `--host-only` checkout without a
card (tier1 CI), it runs a fail-closed model/coverage self-check plus the
a2emu65 CLI stage for the built pinned LLVM-MOS chmod binary (and any present
classic tool binaries); 0 host GNU utilities, 0 MAME boots, 0 Docker.
"""
import hashlib
import os
import posixpath
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GATE_S = ROOT / "scripts" / "maux-3020-sim-gate.s"
GATE_CFG = ROOT / "scripts" / "maux-3020-sim-gate.cfg"
TOOLS = ("mkdir", "rmdir", "rm", "chmod")
CANDIDATE_CARDS = (
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
    ROOT / "build" / "workstation-test" / "ws.hdv",
)
MKDIR_USAGE = b"usage: mkdir [-p] DIR...\n"
RMDIR_USAGE = b"usage: rmdir [-p] DIR...\n"
RM_USAGE = b"usage: rm [-irf] FILE...\n"
CHMOD_USAGE = b"usage: chmod mode file...\n"
RM_PROMPT = b"rm: remove? \n"

# Known shipped defects (A2-3367; PR #32 judge finding ORA-01, false-oracle.
# A2-3371; PR #32 judge finding ORA-02, false-oracle -- the mirror case).
# These cases are NOT passes. The Model below deliberately reproduces the
# current shipped /bin/rmdir and /bin/rm behaviour so the direct-boot stage
# can detect it, but each such case is reported as KNOWN-DEFECT, excluded
# from the pass count, and FAILS if the shipped behaviour changes (for
# example when rmdir/rm are fixed), so the expectation can then be updated
# to the correct one.
#   rmdir/regular-file: correct behaviour is rc 1 with the regular file
#   retained; shipped /bin/rmdir deletes the file and returns rc 0
#   (data loss). Tracking ticket: A2-3367.
#   rm/plain-empty-dir: correct behaviour is rc 1 diagnosing the directory
#   and retaining it (POSIX rm; the RM_USAGE string offers no -d option);
#   shipped /bin/rm without -r deletes the empty directory and returns
#   rc 0. Tracking ticket: A2-3371. Guest-fix ticket for shipped /bin/rm
#   to be filed by Agent 0 citing A2-3371/ORA-02.
# The guest fixes are out of scope for this test-only PR; do not "fix" the
# oracle to bless the deletions.
KNOWN_DEFECT_NOTES = {
    "rmdir/regular-file": "A2-3367/ORA-01: shipped rmdir deletes a regular "
                          "file; correct is rc 1, file retained",
    "rm/plain-empty-dir": "A2-3371/ORA-02: shipped rm (no -r) deletes an "
                          "empty directory; correct is rc 1, dir retained",
}
KNOWN_DEFECT_CASES = frozenset(KNOWN_DEFECT_NOTES)


def _run(cmd, *, cwd=None, env=None, timeout=900, allow_fail=False):
    r = subprocess.run([str(x) for x in cmd], cwd=None if cwd is None else str(cwd),
                       env=env, capture_output=True, timeout=timeout)
    if r.returncode != 0 and not allow_fail:
        tail = (r.stderr + r.stdout)[-2400:].decode("utf-8", "replace")
        raise RuntimeError("command failed (%d): %s\n%s" % (
            r.returncode, " ".join(str(x) for x in cmd), tail))
    return r


def _jobs():
    try:
        v = int(os.environ.get("A2_MAKE_JOBS", ""))
        if v > 0:
            return min(v, 8)
    except ValueError:
        pass
    return 8


def _env(root):
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(root / "build" / "gocache"))
    env.setdefault("GOPATH", str(root / "build" / "gopath"))
    env.setdefault("SOURCE_DATE_EPOCH", "1767225600")
    env["A2_MAKE_JOBS"] = str(_jobs())
    env["MAKEFLAGS"] = "-j%d" % _jobs()
    return env


def _find_card(root):
    override = os.environ.get("A2_WORKSTATION_HDV")
    if override:
        p = Path(override)
        if not p.is_file() or p.stat().st_size == 0:
            raise RuntimeError("A2_WORKSTATION_HDV is not a non-empty file: %s" % p)
        return p.resolve()
    for p in CANDIDATE_CARDS:
        if p.is_file() and p.stat().st_size > 0:
            return p.resolve()
    return None


def _ensure_a2minix(root):
    exe = root / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    _run(["go", "build", "-o", str(exe), "./cmd/a2minix"], cwd=str(root), env=_env(root))
    if not os.access(str(exe), os.X_OK):
        raise RuntimeError("a2minix build did not produce %s" % exe)
    return exe


def _toolchain(root):
    tc = root / "toolchains" / ".install"
    if not (tc / "cc65" / "bin" / "ca65").exists():
        _run(["bash", "-c",
              '. "$1/scripts/lib/stage-preflight.sh"; stage_preflight_link_toolchain "$1"',
              "_", str(root)])
    ca65 = tc / "cc65" / "bin" / "ca65"
    ld65 = tc / "cc65" / "bin" / "ld65"
    mos = tc / "llvm-mos-repaired" / "bin" / "mos-common-clang"
    for p in (ca65, ld65, mos):
        if not os.access(str(p), os.X_OK):
            raise RuntimeError("missing pinned toolchain executable: %s" % p)
    return ca65, ld65, mos


def _find_emu(root):
    for cand in (os.environ.get("A2EMU65"), shutil.which("a2emu65"),
                 str(root / "tools" / "a2emu65")):
        if cand and os.access(cand, os.X_OK):
            return cand
    r = _run(["make", "-s", "-j%d" % _jobs(), "-C", str(root / "tools"), "a2emu65"],
             env=_env(root), allow_fail=True)
    if r.returncode != 0 or not os.access(str(root / "tools" / "a2emu65"), os.X_OK):
        tail = (r.stderr + r.stdout)[-2000:].decode("utf-8", "replace")
        raise RuntimeError("cannot find or build a2emu65\n%s" % tail)
    return str(root / "tools" / "a2emu65")


def _build_gate(ca65, ld65, tmp):
    obj = tmp / "gate.o"
    out = tmp / "gate.bin"
    _run([str(ca65), "--cpu", "65C02", "-o", str(obj), str(GATE_S)])
    _run([str(ld65), "-C", str(GATE_CFG), "-o", str(out), str(obj)])
    data = out.read_bytes()
    if len(data) != 0x703 or data[0x700:0x703] != b"\x4c\x00\xf8":
        raise RuntimeError("unexpected gate layout: %d bytes entry=%r" % (
            len(data), data[0x700:0x703]))
    return data


def _guest_norm(raw):
    d = bytes(b & 0x7F for b in raw)
    return d.replace(b"\r\n", b"\n").replace(b"\r", b"\n")


# ------------------------------------------------------- independent oracle --
def _class_bits(who, perm3):
    b = 0
    if who & 1:
        b |= perm3 << 6
    if who & 2:
        b |= perm3 << 3
    if who & 4:
        b |= perm3
    return b


def mode_apply(cur, is_dir, spec):
    """Pure-Python model of apps/maux/chmod_core.h. None = invalid spec."""
    if spec is None or spec == "":
        return None
    if len(spec) <= 4 and all(c in "01234567" for c in spec):
        v = int(spec, 8)
        return v if v <= 0o7777 else None
    mode = cur & 0o7777
    orig = mode
    p = 0
    n = len(spec)
    while p < n:
        who = 0
        seen_who = False
        while p < n and spec[p] in "ugoa":
            seen_who = True
            c = spec[p]
            if c == "u":
                who |= 1
            elif c == "g":
                who |= 2
            elif c == "o":
                who |= 4
            else:
                who |= 7
            p += 1
        if not seen_who:
            who = 7
        if p >= n or spec[p] not in "+-=":
            return None
        while p < n and spec[p] in "+-=":
            op = spec[p]
            p += 1
            perm3 = 0
            special = 0
            any_perm = False
            while p < n and spec[p] not in "+-=,":
                c = spec[p]
                p += 1
                any_perm = True
                if c == "r":
                    perm3 |= 4
                elif c == "w":
                    perm3 |= 2
                elif c == "x":
                    perm3 |= 1
                elif c == "X":
                    if is_dir or (orig & 0o111):
                        perm3 |= 1
                elif c == "s":
                    if who & 1:
                        special |= 0o4000
                    if who & 2:
                        special |= 0o2000
                elif c == "t":
                    if (who & 4) or not seen_who:
                        special |= 0o1000
                else:
                    return None
            if op == "=" and not any_perm:
                perm3 = 0
                special = 0
            bits = _class_bits(who, perm3) | special
            clear = _class_bits(who, 7)
            if who & 1:
                clear |= 0o4000
            if who & 2:
                clear |= 0o2000
            if who & 4:
                clear |= 0o1000
            if op == "+":
                mode |= bits
            elif op == "-":
                mode &= ~bits
            else:
                mode = (mode & ~clear) | bits
        if p < n and spec[p] == ",":
            p += 1
            if p >= n:
                return None
            continue
        if p < n:
            return None
    return mode & 0o7777


class Model:
    """Independent filesystem model for mkdir/rmdir/rm/chmod on the lab card."""

    def __init__(self, nodes):
        # path -> ("dir", mode) or ("file", mode, bytes)
        self.nodes = dict(nodes)

    @staticmethod
    def _norm(raw):
        if not raw.startswith("/"):
            return None
        q = posixpath.normpath(raw)
        return q

    def _stat(self, raw):
        p = self._norm(raw)
        if p is None:
            return None, None, 2
        if p == "/":
            node = self.nodes.get("/")
            return p, node, 0 if node else 2
        parts = p.split("/")[1:]
        cur = ""
        for i, comp in enumerate(parts):
            cur += "/" + comp
            node = self.nodes.get(cur)
            if i == len(parts) - 1:
                if node is None:
                    return p, None, 2
                return p, node, 0
            if node is None:
                return p, None, 2
            if node[0] != "dir":
                return p, None, 20
        return p, None, 2

    def _children(self, path):
        return [k for k in self.nodes
                if k != path and posixpath.dirname(k) == path]

    def _mkdir_one(self, path):
        if path in self.nodes:
            return False
        _, node, err = self._stat(posixpath.dirname(path))
        if node is None or node[0] != "dir":
            return False
        self.nodes[path] = ("dir", 0o755)
        return True

    def _mkdir_p(self, raw):
        p = self._norm(raw)
        if p is None:
            return False
        prefixes = []
        if p.startswith("/"):
            rest = p[1:]
            if "/" in rest:
                vol_end = 1 + rest.index("/")
                j = vol_end + 1
                while j < len(p):
                    if p[j] == "/":
                        prefixes.append(p[:j])
                    j += 1
        for pre in prefixes:
            if pre in self.nodes:
                continue
            if not self._mkdir_one(pre):
                return False
        if p in self.nodes:
            return self.nodes[p][0] == "dir"
        return self._mkdir_one(p)

    def _rmdir_p(self, raw):
        p = self._norm(raw)
        if p is None:
            return False, raw
        cur = p
        while True:
            node = self.nodes.get(cur)
            if node is None:
                return False, cur
            if node[0] == "dir" and self._children(cur):
                return False, cur
            # KNOWN DEFECT (A2-3367/ORA-01): a regular-file leaf is deleted
            # here too, mirroring shipped /bin/rmdir; correct behaviour is
            # rc 1 with the file retained. No current case drives -p at a
            # regular file; keep this branch in step with _cmd_rmdir.
            del self.nodes[cur]
            parent = posixpath.dirname(cur)
            if cur == "/root" or parent in ("/", "/root") or not cur.startswith("/root/"):
                return True, None
            cur = parent

    def _cmd_mkdir(self, argv):
        pflag = False
        i = 1
        while i < len(argv):
            a = argv[i]
            if a.startswith("-") and a != "-":
                if a == "--":
                    i += 1
                    break
                for ch in a[1:]:
                    if ch == "p":
                        pflag = True
                    else:
                        return 2, b"", MKDIR_USAGE
                i += 1
                continue
            break
        operands = argv[i:]
        if not operands:
            return 2, b"", MKDIR_USAGE
        errs = bytearray()
        rc = 0
        for arg in operands:
            if pflag:
                ok = self._mkdir_p(arg)
            else:
                p = self._norm(arg)
                ok = p is not None and self._mkdir_one(p)
            if not ok:
                errs.extend(b"mkdir: cannot create " + arg.encode() + b"\n")
                rc = 1
        return rc, b"", bytes(errs)

    def _cmd_rmdir(self, argv):
        pflag = False
        i = 1
        while i < len(argv):
            a = argv[i]
            if a.startswith("-") and a != "-":
                if a == "--":
                    i += 1
                    break
                for ch in a[1:]:
                    if ch == "p":
                        pflag = True
                    else:
                        return 2, b"", RMDIR_USAGE
                i += 1
                continue
            break
        operands = argv[i:]
        if not operands:
            return 2, b"", RMDIR_USAGE
        errs = bytearray()
        rc = 0
        for arg in operands:
            if pflag:
                ok, fail_path = self._rmdir_p(arg)
            else:
                p = self._norm(arg)
                ok = False
                fail_path = arg
                if p is not None and p in self.nodes:
                    node = self.nodes[p]
                    if node[0] == "file":
                        # KNOWN DEFECT (A2-3367/ORA-01): shipped /bin/rmdir
                        # deletes a regular file and returns success. The
                        # correct oracle is rc 1 with the file retained;
                        # this branch models the shipped defect only so the
                        # rmdir/regular-file case detects it (see
                        # KNOWN_DEFECT_CASES). Delete branch must go when
                        # the guest rmdir is fixed.
                        del self.nodes[p]
                        ok = True
                    elif node[0] == "dir" and not self._children(p):
                        del self.nodes[p]
                        ok = True
            if not ok:
                errs.extend(b"rmdir: cannot remove " + fail_path.encode() + b"\n")
                rc = 1
        return rc, b"", bytes(errs)

    def _rm_remove(self, p, recursive):
        node = self.nodes[p]
        if node[0] == "file":
            del self.nodes[p]
            return True
        if recursive:
            keys = [k for k in self.nodes
                    if k == p or k.startswith(p + "/")]
            for k in sorted(keys, key=lambda x: x.count("/"), reverse=True):
                del self.nodes[k]
            return True
        if self._children(p):
            return False
        # KNOWN DEFECT (A2-3371/ORA-02): shipped /bin/rm without -r
        # deletes an empty directory and returns success. The correct
        # oracle is rc 1 diagnosing the directory and retaining it (POSIX
        # rm; RM_USAGE offers no -d option); this branch models the
        # shipped defect only so the rm/plain-empty-dir case detects it
        # (see KNOWN_DEFECT_CASES). Delete branch must go when the guest
        # rm is fixed (guest-fix ticket to be filed citing A2-3371).
        del self.nodes[p]
        return True

    def _cmd_rm(self, argv, stdin=b""):
        rflag = fflag = iflag = False
        i = 1
        while i < len(argv):
            a = argv[i]
            if a.startswith("-") and a != "-":
                if a == "--":
                    i += 1
                    break
                for ch in a[1:]:
                    if ch == "r":
                        rflag = True
                    elif ch == "f":
                        fflag = True
                    elif ch == "i":
                        iflag = True
                    else:
                        return 2, b"", RM_USAGE
                i += 1
                continue
            break
        operands = argv[i:]
        if not operands:
            return 2, b"", RM_USAGE
        errs = bytearray()
        rc = 0
        inpos = 0
        for arg in operands:
            if iflag:
                errs.extend(RM_PROMPT)
                if inpos < len(stdin):
                    b = stdin[inpos]
                    inpos += 1
                    confirmed = (b & 0xDF) == 0xD9
                else:
                    confirmed = False
                if not confirmed:
                    continue
            p = self._norm(arg)
            err = None
            if p is None or p not in self.nodes:
                err = "missing"
            else:
                node = self.nodes[p]
                if rflag:
                    self._rm_remove(p, True)
                else:
                    if node[0] == "file":
                        del self.nodes[p]
                    elif not self._rm_remove(p, False):
                        err = "nonempty"
            if err is not None:
                if fflag and err == "missing":
                    continue
                errs.extend(b"rm: cannot unlink " + arg.encode() + b"\n")
                rc = 1
        return rc, b"", bytes(errs)

    def _cmd_chmod(self, argv):
        # cli_help: scan until first operand or --; -h/--help anywhere before
        help_flag = False
        for a in argv[1:]:
            if not a.startswith("-"):
                break
            if a == "--":
                break
            if a == "--help" or a == "-h":
                help_flag = True
                break
        if help_flag:
            return 0, b"", CHMOD_USAGE
        seen_dd = False
        mode_spec = None
        mode_idx = -1
        for idx in range(1, len(argv)):
            a = argv[idx]
            if not seen_dd and a == "--":
                seen_dd = True
                continue
            if not seen_dd and a.startswith("-") and len(a) > 1:
                return 2, b"", CHMOD_USAGE
            mode_spec = a
            mode_idx = idx
            break
        if mode_spec is None or mode_idx + 1 >= len(argv):
            return 2, b"", CHMOD_USAGE
        if mode_apply(0o644, False, mode_spec) is None:
            return 2, b"", b"chmod: invalid mode '" + mode_spec.encode() + b"'\n"
        errs = bytearray()
        rc = 0
        for arg in argv[mode_idx + 1:]:
            p, node, err = self._stat(arg)
            if node is None:
                errs.extend(b"chmod: cannot stat '" + arg.encode() + b"': " +
                            str(err).encode() + b"\n")
                rc = 1
                continue
            is_dir = node[0] == "dir"
            want = mode_apply(node[1], is_dir, mode_spec)
            if want is None:
                return 2, b"", b"chmod: invalid mode '" + mode_spec.encode() + b"'\n"
            if node[0] == "dir":
                self.nodes[p] = ("dir", want)
            else:
                self.nodes[p] = ("file", want, node[2])
        return rc, b"", bytes(errs)

    def run(self, tool, argv, stdin=b""):
        if tool == "mkdir":
            return self._cmd_mkdir(argv)
        if tool == "rmdir":
            return self._cmd_rmdir(argv)
        if tool == "rm":
            return self._cmd_rm(argv, stdin)
        if tool == "chmod":
            return self._cmd_chmod(argv)
        raise ValueError(tool)


# --------------------------------------------------------------- fixtures ---
class Fixtures:
    def __init__(self):
        self.dirs = {}
        self.files = {}

    def _parents(self, path):
        parent = posixpath.dirname(path)
        missing = []
        while parent not in ("/", "/root", ""):
            if parent not in self.dirs and parent not in self.files:
                missing.append(parent)
            parent = posixpath.dirname(parent)
        for p in reversed(missing):
            self.dirs[p] = 0o755

    def dir(self, path, mode=0o755):
        self._parents(path)
        self.dirs[path] = mode

    def file(self, path, data, mode=0o644):
        self._parents(path)
        self.files[path] = (bytes(data), mode)


def build_fixtures():
    fx = Fixtures()
    # mkdir / rmdir basics
    fx.dir("/root/a2t", 0o755)
    fx.dir("/root/a2t/dir", 0o755)
    fx.dir("/root/a2t/empty", 0o755)
    fx.dir("/root/a2t/empty2", 0o755)
    fx.dir("/root/a2t/nonempty", 0o755)
    fx.file("/root/a2t/nonempty/n", b"nested\n")
    fx.dir("/root/a2t/rmdirbad", 0o755)
    fx.dir("/root/a2t/rmdir_ok2", 0o755)
    fx.dir("/root/a2t/traildir", 0o755)
    fx.dir("/root/a2t/trailparent", 0o755)
    fx.file("/root/a2t/file", b"file\n")
    fx.file("/root/a2t/rmdirfile", b"regular\n")
    # rmdir -p top-level fixtures
    fx.dir("/root/rp1/a/b/c")
    fx.dir("/root/rp2/a/b")
    fx.dir("/root/rp3/a/b")
    fx.file("/root/rp3/keep", b"keep\n")
    fx.dir("/root/rp4/a")
    fx.dir("/root/rp5/a")
    fx.dir("/root/rp6/a")
    fx.dir("/root/rp7")
    # rm fixtures
    fx.dir("/root/a2t/rm_empty")
    fx.dir("/root/a2t/rm_empty_r")
    fx.dir("/root/a2t/rm_empty_rf")
    fx.dir("/root/a2t/rm_tree/sub")
    fx.file("/root/a2t/rm_tree/f1", b"one\n")
    fx.file("/root/a2t/rm_tree/sub/f2", b"two\n")
    fx.dir("/root/a2t/rm_tree2")
    fx.file("/root/a2t/rm_tree2/f", b"t2\n")
    fx.dir("/root/a2t/rm_tree3")
    fx.file("/root/a2t/rm_tree3/f", b"t3\n")
    fx.dir("/root/a2t/rm_tree4")
    fx.file("/root/a2t/rm_tree4/f", b"t4\n")
    fx.dir("/root/a2t/rm_nonempty")
    fx.file("/root/a2t/rm_nonempty/n", b"keep\n")
    fx.dir("/root/a2t/rm_nonempty2")
    fx.file("/root/a2t/rm_nonempty2/n", b"keep2\n")
    fx.dir("/root/a2t/rm_ri_yes/sub")
    fx.file("/root/a2t/rm_ri_yes/sub/f", b"riy\n")
    fx.dir("/root/a2t/rm_ri_no/sub")
    fx.file("/root/a2t/rm_ri_no/sub/f", b"rin\n")
    fx.dir("/root/a2t/rm_ir_yes/sub")
    fx.file("/root/a2t/rm_ir_yes/sub/f", b"iry\n")
    for name, data in [
        ("rm1", b"rm1\n"), ("rm2", b"rm2\n"), ("rm_m1", b"m1\n"),
        ("rm_m2", b"m2\n"), ("rm_dd", b"dd\n"), ("rm_fdd", b"fdd\n"),
        ("rm_r_file", b"rf\n"), ("rm_i_ascii", b"ia\n"),
        ("rm_i_yes", b"iy\n"), ("rm_i_no", b"in\n"),
        ("rm_i_eof", b"ie\n"), ("rm_i_multi1", b"im1\n"),
        ("rm_i_multi2", b"im2\n"),
    ]:
        fx.file("/root/a2t/" + name, data)
    fx.file("/root/a2t/in_y", b"y\r")
    fx.file("/root/a2t/in_Y", bytes([0xD9, 0x8D]))
    fx.file("/root/a2t/in_n", bytes([0xEE, 0x8D]))
    fx.file("/root/a2t/in_empty", b"")
    fx.file("/root/a2t/in_yy", bytes([0xF9, 0xF9]))
    # chmod fixtures: directories and octal targets
    fx.dir("/root/a2t/sdir", 0o644)
    fx.dir("/root/a2t/dirx", 0o755)
    fx.dir("/root/a2t/dsetgid", 0o755)
    for name, mode in [
        ("co1", 0o644), ("co2", 0o644), ("co3", 0o644), ("co4", 0o644),
        ("co5", 0o644), ("co6", 0o644), ("co7", 0o644), ("co8", 0o644),
        ("co9", 0o755), ("co10", 0o600),
    ]:
        fx.file("/root/a2t/" + name, (name + "\n").encode(), mode)
    # chmod symbolic targets
    sym_modes = {
        "sym1": 0o644, "sym2": 0o644, "sym3": 0o666, "sym4": 0o644,
        "sym5": 0o755, "sym6": 0o644, "sym7": 0o644, "sym8": 0o644,
        "sym9": 0o744, "sym10": 0o644, "sym11": 0o644, "sym12": 0o644,
        "sym13": 0o644, "sym14": 0o644, "sym15": 0o6755, "sym16": 0o6755,
        "sym17": 0o644, "sym18": 0o644, "sym19": 0o644, "sym20": 0o644,
        "sym21": 0o644, "sym22": 0o644, "sym23": 0o644, "sym24": 0o644,
        "sym25": 0o644, "sym26": 0o644,
    }
    for name, mode in sym_modes.items():
        fx.file("/root/a2t/" + name, (name + "\n").encode(), mode)
    for name in ("cm1", "cm2", "cm3", "cm4", "cm5", "cm_dd", "cm_mdd",
                 "cm_h", "cm_hh", "inv"):
        fx.file("/root/a2t/" + name, (name + "\n").encode(), 0o644)
    return fx


# ------------------------------------------------------------------ cases ---
class Case:
    __slots__ = ("name", "tool", "argv", "stdin_path")

    def __init__(self, tool, label, args, stdin_path=None):
        self.name = tool + "/" + label
        self.tool = tool
        self.argv = [tool] + list(args)
        self.stdin_path = stdin_path


def build_cases():
    C = []
    def add(tool, label, args, stdin_path=None):
        C.append(Case(tool, label, args, stdin_path))

    # ---- mkdir
    add("mkdir", "noargs", [])
    add("mkdir", "invalid-opt", ["-z", "/root/a2t/bad"])
    add("mkdir", "invalid-opt-upper", ["-P", "/root/a2t/bad"])
    add("mkdir", "invalid-cluster", ["-pz", "/root/a2t/bad"])
    add("mkdir", "help-unsupported", ["--help"])
    add("mkdir", "p-noargs", ["-p"])
    add("mkdir", "endopts-noargs", ["--"])
    add("mkdir", "plain", ["/root/a2t/new2"])
    add("mkdir", "plain-dup-dir", ["/root/a2t/new2"])
    add("mkdir", "plain-dup-file", ["/root/a2t/file"])
    add("mkdir", "plain-missing-parent", ["/root/a2t/no-parent/x"])
    add("mkdir", "p-nested", ["-p", "/root/a2t/new/a/b"])
    add("mkdir", "p-idempotent", ["-p", "/root/a2t/new/a/b"])
    add("mkdir", "p-existing-dir", ["-p", "/root/a2t/new"])
    add("mkdir", "p-existing-file", ["-p", "/root/a2t/file"])
    add("mkdir", "p-through-file", ["-p", "/root/a2t/file/sub"])
    add("mkdir", "p-cluster", ["-pp", "/root/a2t/cluster"])
    add("mkdir", "p-separate", ["-p", "-p", "/root/a2t/separate"])
    add("mkdir", "endopts", ["--", "/root/a2t/dd"])
    add("mkdir", "p-endopts", ["-p", "--", "/root/a2t/pdd/x"])
    add("mkdir", "p-trailing-slash", ["-p", "/root/a2t/trailp/x/"])
    add("mkdir", "plain-trailing-slash", ["/root/a2t/trail/"])
    add("mkdir", "multi-continue", ["/root/a2t/multi1", "/root/a2t/file", "/root/a2t/multi2"])
    add("mkdir", "multi-p-continue", ["-p", "/root/a2t/mp1", "/root/a2t/file/sub", "/root/a2t/mp2"])

    # ---- rmdir
    add("rmdir", "noargs", [])
    add("rmdir", "invalid-opt", ["-z", "/root/a2t/rmdirbad"])
    add("rmdir", "invalid-opt-upper", ["-P", "/root/a2t/rmdirbad"])
    add("rmdir", "invalid-cluster", ["-pz", "/root/a2t/rmdirbad"])
    add("rmdir", "help-unsupported", ["--help"])
    add("rmdir", "empty", ["/root/a2t/empty"])
    add("rmdir", "empty-again-missing", ["/root/a2t/empty"])
    add("rmdir", "missing", ["/root/a2t/rmdir-missing"])
    add("rmdir", "nonempty", ["/root/a2t/nonempty"])
    add("rmdir", "regular-file", ["/root/a2t/rmdirfile"])
    add("rmdir", "trailing-slash", ["/root/a2t/traildir/"])
    add("rmdir", "multi-continue", ["/root/a2t/rmdir_ok2", "/root/a2t/nonempty", "/root/a2t/empty2"])
    add("rmdir", "p-missing-leaf", ["-p", "/root/rp2/no/x"])
    add("rmdir", "p-success-chain", ["-p", "/root/rp1/a/b/c"])
    add("rmdir", "p-stop-nonempty-parent", ["-p", "/root/rp3/a/b"])
    add("rmdir", "p-success-second", ["-p", "/root/rp2/a/b"])
    add("rmdir", "p-cluster", ["-pp", "/root/rp4/a"])
    add("rmdir", "p-endopts", ["-p", "--", "/root/rp5/a"])
    add("rmdir", "p-multi-continue", ["-p", "/root/rp6/a", "/root/rp7/missing"])
    add("rmdir", "p-noargs", ["-p"])
    add("rmdir", "endopts-noargs", ["--"])

    # ---- rm
    add("rm", "noargs", [])
    add("rm", "invalid-opt", ["-z", "/root/a2t/rm1"])
    add("rm", "invalid-opt-upper", ["-R", "/root/a2t/rm1"])
    add("rm", "invalid-cluster", ["-rz", "/root/a2t/rm1"])
    add("rm", "help-unsupported", ["--help"])
    add("rm", "flag-f-noargs", ["-f"])
    add("rm", "flag-i-noargs", ["-i"])
    add("rm", "flag-r-noargs", ["-r"])
    add("rm", "plain-file", ["/root/a2t/rm1"])
    add("rm", "plain-missing", ["/root/a2t/rm1"])
    add("rm", "missing", ["/root/a2t/rm-missing"])
    add("rm", "f-missing", ["-f", "/root/a2t/rm-missing"])
    add("rm", "f-file", ["-f", "/root/a2t/rm2"])
    add("rm", "f-nonempty-dir", ["-f", "/root/a2t/rm_nonempty"])
    add("rm", "plain-empty-dir", ["/root/a2t/rm_empty"])
    add("rm", "nonempty-dir", ["/root/a2t/rm_nonempty"])
    add("rm", "r-file", ["-r", "/root/a2t/rm_r_file"])
    add("rm", "r-tree", ["-r", "/root/a2t/rm_tree"])
    add("rm", "r-missing", ["-r", "/root/a2t/rm-missing-r"])
    add("rm", "r-empty-dir", ["-r", "/root/a2t/rm_empty_r"])
    add("rm", "rf-empty-dir", ["-rf", "/root/a2t/rm_empty_rf"])
    add("rm", "rf-missing", ["-rf", "/root/a2t/rm-missing-rf"])
    add("rm", "fr-tree", ["-fr", "/root/a2t/rm_tree2"])
    add("rm", "rf-multi", ["-rf", "/root/a2t/rm_tree3", "/root/a2t/rm-missing"])
    add("rm", "multi-continue", ["/root/a2t/rm_m1", "/root/a2t/rm-missing-m", "/root/a2t/rm_m2"])
    add("rm", "r-missing-then-tree", ["-r", "/root/a2t/rm-missing-r2", "/root/a2t/rm_tree4"])
    add("rm", "rf-nonempty-dir", ["-rf", "/root/a2t/rm_nonempty2"])
    add("rm", "endopts", ["--", "/root/a2t/rm_dd"])
    add("rm", "f-endopts", ["-f", "--", "/root/a2t/rm_fdd"])
    add("rm", "i-ascii-decline", ["-i", "/root/a2t/rm_i_ascii"], "/root/a2t/in_y")
    add("rm", "i-highbit-accept", ["-i", "/root/a2t/rm_i_yes"], "/root/a2t/in_Y")
    add("rm", "i-highbit-decline", ["-i", "/root/a2t/rm_i_no"], "/root/a2t/in_n")
    add("rm", "i-eof-decline", ["-i", "/root/a2t/rm_i_eof"], "/root/a2t/in_empty")
    add("rm", "i-missing-accept", ["-i", "/root/a2t/rm-i-missing1"], "/root/a2t/in_Y")
    add("rm", "i-missing-decline", ["-i", "/root/a2t/rm-i-missing2"], "/root/a2t/in_n")
    add("rm", "if-missing-accept", ["-if", "/root/a2t/rm-i-missing3"], "/root/a2t/in_Y")
    add("rm", "i-multi-accept", ["-i", "/root/a2t/rm_i_multi1", "/root/a2t/rm_i_multi2"], "/root/a2t/in_yy")
    add("rm", "ri-accept", ["-ri", "/root/a2t/rm_ri_yes"], "/root/a2t/in_Y")
    add("rm", "ri-decline", ["-ri", "/root/a2t/rm_ri_no"], "/root/a2t/in_n")
    add("rm", "ir-accept", ["-ir", "/root/a2t/rm_ir_yes"], "/root/a2t/in_Y")

    # ---- chmod: usage / help / options
    add("chmod", "noargs", [])
    add("chmod", "mode-only", ["644"])
    add("chmod", "help-short", ["-h"])
    add("chmod", "help-long", ["--help"])
    add("chmod", "help-short-extra", ["-h", "644", "/root/a2t/cm_h"])
    add("chmod", "help-long-extra", ["--help", "644", "/root/a2t/cm_hh"])
    add("chmod", "unsupported-R", ["-R", "644", "/root/a2t/inv"])
    add("chmod", "invalid-option-x", ["-x", "/root/a2t/inv"])
    add("chmod", "invalid-option-z", ["-z", "/root/a2t/inv"])
    add("chmod", "invalid-option-long", ["--reference=/root/a2t/inv", "/root/a2t/inv"])
    add("chmod", "endopts-only", ["--"])
    add("chmod", "endopts-mode", ["--", "0640", "/root/a2t/cm_dd"])
    add("chmod", "endopts-minus-mode", ["--", "-x", "/root/a2t/sym25"])
    add("chmod", "mode-then-endopts", ["0640", "--", "/root/a2t/cm_mdd"])
    # invalid modes (must not touch target)
    add("chmod", "invalid-octal-8", ["888", "/root/a2t/inv"])
    add("chmod", "invalid-octal-5digit", ["77777", "/root/a2t/inv"])
    add("chmod", "invalid-octal-leading0-5digit", ["07777", "/root/a2t/inv"])
    add("chmod", "invalid-octal-12345", ["12345", "/root/a2t/inv"])
    add("chmod", "invalid-symbolic-no-op", ["u", "/root/a2t/inv"])
    add("chmod", "invalid-symbolic-perm", ["u+q", "/root/a2t/inv"])
    add("chmod", "invalid-symbolic-trailing-comma", ["u+x,", "/root/a2t/inv"])
    add("chmod", "invalid-symbolic-leading-comma", [",u+x", "/root/a2t/inv"])
    add("chmod", "invalid-symbolic-double-comma", ["u+x,,g+r", "/root/a2t/inv"])
    add("chmod", "invalid-symbolic-who-perm", ["go=u", "/root/a2t/inv"])
    add("chmod", "invalid-symbolic-upper-who", ["U+x", "/root/a2t/inv"])
    # octal modes and errors
    add("chmod", "octal-600", ["600", "/root/a2t/co1"])
    add("chmod", "octal-0640", ["0640", "/root/a2t/co2"])
    add("chmod", "octal-setuid-4755", ["4755", "/root/a2t/co3"])
    add("chmod", "octal-setgid-2755", ["2755", "/root/a2t/co4"])
    add("chmod", "octal-sticky-1755", ["1755", "/root/a2t/co5"])
    add("chmod", "octal-all-7777", ["7777", "/root/a2t/co6"])
    add("chmod", "octal-zero-0000", ["0000", "/root/a2t/co7"])
    add("chmod", "octal-short-7", ["7", "/root/a2t/co8"])
    add("chmod", "octal-0", ["0", "/root/a2t/co9"])
    add("chmod", "octal-644-file", ["644", "/root/a2t/co10"])
    add("chmod", "missing", ["644", "/root/a2t/chmod-missing"])
    add("chmod", "notdir", ["644", "/root/a2t/file/child"])
    add("chmod", "multi-ok", ["0640", "/root/a2t/cm1", "/root/a2t/cm2"])
    add("chmod", "missing-then-ok", ["0600", "/root/a2t/chmod-missing", "/root/a2t/cm3"])
    add("chmod", "ok-then-missing", ["0601", "/root/a2t/cm4", "/root/a2t/chmod-missing"])
    add("chmod", "dir-octal-0700", ["0700", "/root/a2t/dirx"])
    add("chmod", "dir-setgid-2755", ["2755", "/root/a2t/dsetgid"])
    # symbolic modes
    for name, spec in [
        ("sym1", "u+x"), ("sym2", "go-w"), ("sym3", "a=r"),
        ("sym4", "u=rwx,go=rx"), ("sym5", "u+r-x"), ("sym6", "+x"),
        ("sym7", "="), ("sym8", "g+X"), ("sym9", "g+X"),
        ("sym10", "u+s"), ("sym11", "g+s"), ("sym12", "+t"),
        ("sym13", "a+s"), ("sym14", "o+s"), ("sym15", "u="),
        ("sym16", "u=rwx"), ("sym17", "u+x,g+X"), ("sym18", "u="),
        ("sym19", "u+"), ("sym20", "a=rw"), ("sym21", "ugo=r"),
        ("sym22", "u+x,u-x"), ("sym23", "u+r-w+x"),
    ]:
        add("chmod", "sym-" + name, [spec, "/root/a2t/" + name])
    add("chmod", "sym-dir-X", ["g+X", "/root/a2t/sdir"])
    add("chmod", "sym-dash-noop", ["-", "/root/a2t/sym24"])
    add("chmod", "endopts-minus-x", ["--", "-x", "/root/a2t/sym26"])
    add("chmod", "minus-option-before-mode", ["-x", "/root/a2t/sym26"])
    return C


# ----------------------------------------------- a2emu65 CLI-only stage -----
CLI_CASES = [
    ("mkdir", ["mkdir"]),
    ("mkdir", ["mkdir", "-z"]),
    ("mkdir", ["mkdir", "-Z", "/root/x"]),
    ("mkdir", ["mkdir", "--help"]),
    ("mkdir", ["mkdir", "-pz", "/root/x"]),
    ("mkdir", ["mkdir", "-p"]),
    ("mkdir", ["mkdir", "--"]),
    ("rmdir", ["rmdir"]),
    ("rmdir", ["rmdir", "-z"]),
    ("rmdir", ["rmdir", "-pz", "/root/x"]),
    ("rmdir", ["rmdir", "-p"]),
    ("rmdir", ["rmdir", "--help"]),
    ("rmdir", ["rmdir", "-P", "/root/x"]),
    ("rmdir", ["rmdir", "--"]),
    ("rm", ["rm"]),
    ("rm", ["rm", "-z"]),
    ("rm", ["rm", "-R", "/root/x"]),
    ("rm", ["rm", "--help"]),
    ("rm", ["rm", "-f"]),
    ("rm", ["rm", "-rf"]),
    ("rm", ["rm", "-i"]),
    ("rm", ["rm", "-rz", "/root/x"]),
    ("chmod", ["chmod"]),
    ("chmod", ["chmod", "644"]),
    ("chmod", ["chmod", "-h"]),
    ("chmod", ["chmod", "--help"]),
    ("chmod", ["chmod", "-h", "644", "/root/x"]),
    ("chmod", ["chmod", "--help", "644", "/root/x"]),
    ("chmod", ["chmod", "-R", "644", "/root/x"]),
    ("chmod", ["chmod", "-x", "/root/x"]),
    ("chmod", ["chmod", "--reference=/root/x", "/root/x"]),
    ("chmod", ["chmod", "--"]),
    ("chmod", ["chmod", "888", "/root/x"]),
    ("chmod", ["chmod", "77777", "/root/x"]),
    ("chmod", ["chmod", "u+q", "/root/x"]),
    ("chmod", ["chmod", "u+x,", "/root/x"]),
    ("chmod", ["chmod", ",u+x", "/root/x"]),
    ("chmod", ["chmod", "u+x,,g+r", "/root/x"]),
    ("chmod", ["chmod", "go=u", "/root/x"]),
    ("chmod", ["chmod", "U+x", "/root/x"]),
]


def _run_cli_tool(emu, gate, binary, argv, work, max_cycles=50000000):
    strings = bytearray()
    ptrs = []
    for a in argv:
        ptrs.append(0x0300 + len(strings))
        raw = a.encode("ascii")
        strings.extend((c | 0x80) for c in raw)
        strings.append(0)
    block = bytearray([len(argv)])
    for p in ptrs:
        block.extend(p.to_bytes(2, "little"))
    block.append(0)
    if len(block) > 0x0100 or len(strings) > 0x0500:
        raise ValueError("argv layout overflow")
    state = bytearray(0x180)
    w = Path(work)
    (w / "tool.bin").write_bytes(binary)
    (w / "argv.bin").write_bytes(block)
    (w / "str.bin").write_bytes(strings)
    (w / "state.bin").write_bytes(state)
    (w / "gate.bin").write_bytes(gate)
    args = [
        emu,
        "--load", "main:0x0800:" + str(w / "tool.bin"),
        "--load", "main:0x0200:" + str(w / "argv.bin"),
        "--load", "main:0x0300:" + str(w / "str.bin"),
        "--load", "main:0xC100:" + str(w / "state.bin"),
        "--load", "rom:0xF800:" + str(w / "gate.bin"),
        "--load", "lchi:0xF800:" + str(w / "gate.bin"),
        "--dump", "main:0xC100:16",
        "--dump", "main:0xA000:4096",
        "--dump", "main:0xB000:1792",
        "--pc", "0x0800", "--max-cycles", str(max_cycles),
    ]
    r = _run(args, timeout=30)
    text = r.stdout.decode("utf-8", "replace")
    m = re.search(r"(?m)^HALT=(\S+) cycles=(\d+) PC=\$([0-9A-F]{4})", text)
    if not m:
        raise RuntimeError("a2emu65 produced no HALT line for %r" % (argv,))
    dumps = {}
    for line in text.lower().splitlines():
        m2 = re.match(r"^main:\$([0-9a-f]{4}):((?: [0-9a-f]{2})+)", line)
        if m2:
            dumps[int(m2.group(1), 16)] = bytes.fromhex(m2.group(2).replace(" ", ""))
    if 0xC100 not in dumps or 0xA000 not in dumps or 0xB000 not in dumps:
        raise RuntimeError("a2emu65 dump missing for %r" % (argv,))
    st = dumps[0xC100]
    out = dumps[0xA000]
    err = dumps[0xB000]
    olen = st[4] | (st[5] << 8)
    elen = st[6] | (st[7] << 8)
    return {
        "halt": m.group(1), "cycles": int(m.group(2)), "pc": m.group(3),
        "status": st[2], "mark": st[3], "overflow": st[8],
        "out": _guest_norm(out[:olen]), "err": _guest_norm(err[:elen]),
    }


def run_cli_stage(emu, gate, binaries, tmp):
    work = tmp / "cli"
    work.mkdir()
    model_cases = []
    # Expected values come from the independent model on an empty FS; every
    # CLI case fails before any filesystem operation.
    for tool, argv in CLI_CASES:
        model = Model({"/root": ("dir", 0o700)})
        rc, out, err = model.run(tool, argv)
        if out:
            raise RuntimeError("CLI oracle unexpectedly produced stdout for %r" % (argv,))
        model_cases.append((tool, argv, rc, err))
    fails = 0
    ran = 0
    missing = sorted(set(t for t, _ in CLI_CASES if t not in binaries))
    for tool, argv, want_rc, want_err in model_cases:
        if tool not in binaries:
            continue
        ran += 1
        try:
            got = _run_cli_tool(emu, gate, binaries[tool], argv, work)
        except Exception as e:
            fails += 1
            print("FAIL [a2emu65] %r: %s" % (argv, e))
            continue
        if (got["halt"] != "BRK" or got["mark"] != 0xEE or
                got["overflow"] != 0 or got["status"] != (want_rc & 0xFF) or
                got["out"] != b"" or got["err"] != want_err):
            fails += 1
            print("FAIL [a2emu65] %r" % (argv,))
            print("  halt=%s status=%s want=%s mark=%#x overflow=%s" % (
                got["halt"], got["status"], want_rc, got["mark"], got["overflow"]))
            print("  out got=%r want=b''" % (got["out"],))
            print("  err got=%r want=%r" % (got["err"], want_err))
        else:
            print("ok   [a2emu65] %-45s cycles %6d rc %d" % (
                " ".join(argv), got["cycles"], want_rc))
    if missing:
        print("note: a2emu65 CLI stage unavailable tools in this checkout: %s" % (
            ", ".join(missing)))
    print("a2emu65 CLI matrix: %d cases, %d passed, %d failed" % (
        ran, ran - fails, fails))
    if fails:
        return fails, ran
    return 0, ran


# ---------------------------------------------- direct-boot guest msh stage
MAX_CHUNK = 2500


def _script_for_chunk(chunk, idx):
    L = "/root/a3020-log-%d" % idx
    O = "/root/a3020-out-%d" % idx
    lines = ["L=%s" % L, "O=%s" % O, "true > $L", "true > $O"]
    for c in chunk:
        cmd = " ".join(c.argv)
        if c.stdin_path:
            cmd += " < " + c.stdin_path
        lines.append("echo X:%s >> $L" % c.name)
        lines.append("%s >> $O 2>> $L" % cmd)
        lines.append("echo R:%s=$? >> $L" % c.name)
    lines.append("sync")
    return ("\n".join(lines) + "\n").encode("ascii")


def _chunk_cases(cases):
    chunks = []
    cur = []
    for c in cases:
        trial = cur + [c]
        script = _script_for_chunk(trial, len(chunks))
        if cur and len(script) > MAX_CHUNK:
            chunks.append(cur)
            cur = [c]
        else:
            cur = trial
    if cur:
        chunks.append(cur)
    for i, ch in enumerate(chunks):
        s = _script_for_chunk(ch, i)
        if len(s) >= 3000 or len(s) > MAX_CHUNK:
            raise RuntimeError("guest msh script chunk %d exceeds safe size: %d B" % (i, len(s)))
    return chunks


def _stage_fixtures(a2m, card, fixtures, tmp):
    for path in sorted(fixtures.dirs, key=lambda p: (p.count("/"), p)):
        if path == "/root":
            continue
        _run([a2m, "mkdir", card, path, "--mode", "%04o" % fixtures.dirs[path]])
    for i, path in enumerate(sorted(fixtures.files)):
        data, mode = fixtures.files[path]
        src = tmp / ("fix-%03d" % i)
        src.write_bytes(data)
        _run([a2m, "put", card, src, path, "--mode", "%04o" % mode])


def _existing_root_nodes(a2m, card):
    """Read the original /root entries so the final comparison also proves
    the suite did not disturb them."""
    out = {}
    stat = _run([a2m, "stat", card, "/root"]).stdout.decode()
    m = re.search(r"mode:\s*([0-7]+)", stat)
    if not m:
        raise RuntimeError("cannot parse /root stat")
    out["/root"] = ("dir", int(m.group(1), 8))
    ls = _run([a2m, "ls", "-l", card, "/root"]).stdout.decode()
    for line in ls.splitlines():
        parts = line.split()
        if len(parts) < 4:
            continue
        kind = parts[0][0]
        mode = int(parts[0][1:], 8)
        name = parts[-1]
        if name.startswith("a3020-"):
            continue
        path = "/root/" + name
        if kind == "d":
            out[path] = ("dir", mode)
        else:
            data = _run([a2m, "cat", card, path]).stdout
            out[path] = ("file", mode, data)
    return out


def _snapshot_from_export(a2m, card, export_dir, manifest, tmp):
    _run([a2m, "export", card, export_dir, "--manifest", manifest])
    entries = {}
    for line in manifest.read_text().splitlines():
        if not line.strip():
            continue
        if line.startswith("# dir "):
            parts = line.split()
            if len(parts) != 4:
                raise RuntimeError("unexpected dir manifest line: %r" % line)
            entries[parts[2]] = ("dir", int(parts[3], 8))
        elif line.startswith("# symlink "):
            raise RuntimeError("unexpected symlink in export: %r" % line)
        elif line.startswith("#"):
            continue
        else:
            parts = line.split()
            if len(parts) != 4:
                raise RuntimeError("unexpected file manifest line: %r" % line)
            host, minix_path, mode_s, _aux = parts
            host_path = Path(host)
            try:
                data = host_path.read_bytes()
            except PermissionError:
                # export preserves the guest mode; owner-unreadable fixtures
                # (chmod 0000 / 0044 etc.) are transiently opened for oracle
                # comparison in the host temp tree only.
                os.chmod(host_path, 0o600)
                data = host_path.read_bytes()
            entries[minix_path] = ("file", int(mode_s, 8), data)
    return entries


def _diff_snapshots(exp, got):
    diffs = []
    for p in sorted(set(exp) | set(got)):
        if p not in exp:
            diffs.append("unexpected %s = %r" % (p, got[p]))
        elif p not in got:
            diffs.append("missing    %s = %r" % (p, exp[p]))
        elif exp[p] != got[p]:
            a = exp[p]
            b = got[p]
            if a[0] != b[0]:
                diffs.append("type       %s: want %s got %s" % (p, a[0], b[0]))
            elif a[1] != b[1]:
                diffs.append("mode       %s: want %04o got %04o" % (p, a[1], b[1]))
            elif a[0] == "file" and a[2] != b[2]:
                diffs.append("content    %s: want %r got %r" % (
                    p, a[2][:40], b[2][:40]))
            else:
                diffs.append("value      %s: want %r got %r" % (p, a, b))
    return diffs


def run_sim_stage(root, card, binaries, toolchain, tmp):
    if card is None:
        return 0, 0, 0
    ca65, ld65, mos = toolchain
    sim_dir = tmp / "sim"
    sim_dir.mkdir()
    vr = root / "tools" / "vendor" / "vrEmu6502" / "src"
    sim = sim_dir / "sim"
    sp = sim_dir / "sp.bin"
    _run(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC", "-I", str(vr),
          "-o", str(sim), str(root / "os" / "maux" / "a2boot" / "test" / "sim.c"),
          str(vr / "vrEmu6502.c")])
    _run([str(mos), "-mcpu=mos65c02", "-nostdlib", "-T",
          str(root / "os" / "maux" / "direct" / "test" / "sp.ld"), "-o", str(sp),
          str(root / "os" / "maux" / "direct" / "test" / "sp.S")])
    a2m = _ensure_a2minix(root)
    fixtures = build_fixtures()
    cases = build_cases()
    chunks = _chunk_cases(cases)
    # Independent oracle run in exact sequential case order.
    existing = _existing_root_nodes(a2m, card)
    model = Model(existing)
    for path, mode in fixtures.dirs.items():
        model.nodes[path] = ("dir", mode)
    for path, (data, mode) in fixtures.files.items():
        model.nodes[path] = ("file", mode, data)
    want = {}
    for c in cases:
        stdin = fixtures.files[c.stdin_path][0] if c.stdin_path else b""
        want[c.name] = model.run(c.tool, c.argv, stdin=stdin)
    expected_snapshot = {
        p: ((n[0], n[1]) if n[0] == "dir" else (n[0], n[1], n[2]))
        for p, n in model.nodes.items()
    }

    base = sim_dir / "base.hdv"
    shutil.copyfile(str(card), str(base))
    _stage_fixtures(a2m, base, fixtures, sim_dir)
    # Inventory check on the staged card for the tools used.
    for tool in TOOLS:
        got = _run([a2m, "cat", str(base), "/bin/%s" % tool]).stdout
        if got != binaries[tool]:
            raise RuntimeError("staged card /bin/%s drifted from extracted binary" % tool)

    run_card = sim_dir / "run.hdv"
    shutil.copyfile(str(base), str(run_card))
    boot = sim_dir / "boot.bin"
    boot.write_bytes(card.read_bytes()[:512])
    script_paths = []
    for ci, chunk in enumerate(chunks):
        script = _script_for_chunk(chunk, ci)
        script_path = sim_dir / ("s%d.msh" % ci)
        script_path.write_bytes(script)
        _run([a2m, "put", str(run_card), str(script_path),
              "/root/a3020-s%d.msh" % ci, "--mode", "0755"])
        script_paths.append("/root/a3020-s%d.msh" % ci)
    master = sim_dir / "master.msh"
    master_bytes = ("\n".join("msh %s" % p for p in script_paths) + "\nsync\n").encode("ascii")
    if len(master_bytes) >= 3000:
        raise RuntimeError("master msh script exceeds safe size: %d B" % len(master_bytes))
    master.write_bytes(master_bytes)
    _run([a2m, "put", str(run_card), str(master), "/root/a3020-master.msh",
          "--mode", "0755"])
    saved = sim_dir / "after.hdv"
    r = _run([
        str(sim), str(boot), str(sp), str(run_card), "--mockingboard",
        "--settle", "12000000", "--max", "1500000000", "--save", str(saved),
        "--on", "a2e0$", 'msh /root/a3020-master.msh; echo A""3020DONE\\r',
        "--until", "A3020DONE",
    ], timeout=900)
    if b"A3020DONE" not in r.stdout:
        raise RuntimeError("sim run did not reach A3020DONE")
    os.replace(str(saved), str(run_card))
    fails = 0
    ran = 0
    for ci, chunk in enumerate(chunks):
        raw_log = _run([a2m, "cat", str(run_card), "/root/a3020-log-%d" % ci]).stdout
        raw_out = _run([a2m, "cat", str(run_card), "/root/a3020-out-%d" % ci]).stdout
        log = _guest_norm(raw_log)
        if raw_out != b"":
            fails += 1
            print("FAIL [os-sim] chunk %d wrote %d stdout bytes: %r" % (
                ci, len(raw_out), _guest_norm(raw_out)[:160]))
        pos = 0
        chunk_ok = True
        for c in chunk:
            ran += 1
            orc, oout, oerr = want[c.name]
            if oout != b"":
                raise RuntimeError("model produced stdout for %s" % c.name)
            hdr = ("X:%s\n" % c.name).encode()
            if not log.startswith(hdr, pos):
                fails += 1
                chunk_ok = False
                print("FAIL [os-sim] %s: missing header at log offset %d: %r" % (
                    c.name, pos, log[pos:pos + 120]))
                break
            pos += len(hdr)
            marker = ("R:%s=" % c.name).encode()
            idx = log.find(marker, pos)
            if idx < 0:
                fails += 1
                chunk_ok = False
                print("FAIL [os-sim] %s: missing rc marker %r" % (c.name, marker))
                break
            eol = log.find(b"\n", idx)
            if eol < 0:
                fails += 1
                chunk_ok = False
                print("FAIL [os-sim] %s: unterminated rc marker" % c.name)
                break
            got_rc_s = log[idx + len(marker):eol]
            got_err = log[pos:idx]
            if got_rc_s != str(orc).encode():
                fails += 1
                chunk_ok = False
                print("FAIL [os-sim] %s: rc got %r want %d" % (
                    c.name, got_rc_s, orc))
            if got_err != oerr:
                fails += 1
                chunk_ok = False
                print("FAIL [os-sim] %s: stderr mismatch (%d B != %d B)" % (
                    c.name, len(got_err), len(oerr)))
                print("  got  %r" % (got_err[:240],))
                print("  want %r" % (oerr[:240],))
            if (got_rc_s != str(orc).encode()
                    or got_err != oerr) and c.name in KNOWN_DEFECT_CASES:
                print("KNOWN-DEFECT-CHANGED [os-sim] %s: shipped behaviour "
                      "changed (%s); update the expectation to the correct "
                      "behaviour and remove the case from "
                      "KNOWN_DEFECT_CASES" % (
                          c.name, KNOWN_DEFECT_NOTES.get(c.name, "known defect")))
            if chunk_ok and got_rc_s == str(orc).encode() and got_err == oerr:
                if c.name in KNOWN_DEFECT_CASES:
                    # Shipped defect reproduced exactly as modelled. This
                    # is NOT a pass: report distinctly and exclude from
                    # the pass count in main(). If the shipped tool is
                    # fixed (correct rc 1, operand retained) the mismatch
                    # branches above FAIL this case so the expectation
                    # gets updated.
                    print("KNOWN-DEFECT [os-sim] %-37s rc %d stderr %3d B "
                          "(%s)" % (
                              c.name, orc, len(oerr),
                              KNOWN_DEFECT_NOTES.get(c.name, "known defect")))
                else:
                    print("ok   [os-sim] %-44s rc %d stderr %3d B" % (
                        c.name, orc, len(oerr)))
            pos = eol + 1
        if chunk_ok and pos != len(log):
            fails += 1
            print("FAIL [os-sim] chunk %d trailing log bytes at %d: %r" % (
                ci, pos, log[pos:pos + 160]))
        print("msh chunk %d: %d cases, log %d B, script %d B" % (
            ci, len(chunk), len(log), len(_script_for_chunk(chunk, ci))))

    # Final filesystem-state oracle comparison.
    final_exp = sim_dir / "final-export"
    final_manifest = sim_dir / "final.manifest"
    actual = _snapshot_from_export(a2m, run_card, final_exp, final_manifest, sim_dir)
    actual_root = {
        p: v for p, v in actual.items()
        if (p == "/root" or p.startswith("/root/"))
        and not (p.startswith("/root/a3020-"))
    }
    if actual_root != expected_snapshot:
        fails += 1
        print("FAIL [os-sim] final /root filesystem state differs from oracle")
        for line in _diff_snapshots(expected_snapshot, actual_root)[:40]:
            print("  " + line)
    else:
        print("ok   [os-sim] final /root state matches oracle (%d nodes)" % len(actual_root))
    fsck = _run([a2m, "fsck", str(run_card)], allow_fail=True)
    if fsck.returncode != 0 or b"clean" not in fsck.stdout:
        fails += 1
        print("FAIL [os-sim] final card fsck rc=%d out=%r" % (
            fsck.returncode, fsck.stdout[:200]))
    else:
        print("ok   [os-sim] final card fsck clean")
    # Verify the shipped tool images did not change on the card.
    for tool in TOOLS:
        now = _run([a2m, "cat", str(run_card), "/bin/%s" % tool]).stdout
        if now != binaries[tool]:
            fails += 1
            print("FAIL [os-sim] /bin/%s changed during test run" % tool)
    if fails == 0:
        print("ok   [os-sim] /bin tools unchanged; %d chunks, %d cases, final state verified" % (
            len(chunks), len(cases)))
    return fails, len(cases), len(chunks)


# ------------------------------------------------------------- provenance ---
def _load_tools(root, card, a2m, *, build_chmod=False):
    binaries = {}
    lines = []
    if card is not None:
        for tool in TOOLS:
            data = _run([a2m, "cat", str(card), "/bin/%s" % tool]).stdout
            if not data:
                raise RuntimeError("empty /bin/%s extracted from %s" % (tool, card))
            st = _run([a2m, "stat", str(card), "/bin/%s" % tool]).stdout.decode("utf-8", "replace")
            if "type: file" not in st or "aux: $0800" not in st:
                raise RuntimeError("unexpected card stat for /bin/%s: %s" % (tool, st.strip()))
            built = None
            if tool == "chmod":
                built = root / "build" / "bin" / "maux-llvm" / "chmod.bin"
            else:
                built = root / "third_party" / "src" / "maux-patched" / "build" / ("%s.bin" % tool)
            if built.is_file():
                if built.read_bytes() != data:
                    raise RuntimeError("card /bin/%s differs from %s (provenance drift)" % (
                        tool, built))
                src = "card /bin/%s == %s" % (
                    tool, built.relative_to(root))
            else:
                src = "card /bin/%s" % tool
            binaries[tool] = data
            lines.append("ok   shipped  %-44s %6d B  sha256 %s" % (
                src, len(data), hashlib.sha256(data).hexdigest()))
        return binaries, lines

    # Build-independent checkout: build pinned chmod from tracked source and
    # include any present classic binaries from the seeded maux tree.
    env = _env(root)
    if build_chmod:
        _run(["make", "-s", "-j%d" % _jobs(), "maux-sdk",
              str(root / "build" / "bin" / "maux-llvm" / "chmod.bin")],
             cwd=str(root), env=env, timeout=900)
    chmod_bin = root / "build" / "bin" / "maux-llvm" / "chmod.bin"
    if chmod_bin.is_file() and chmod_bin.stat().st_size > 0:
        data = chmod_bin.read_bytes()
        binaries["chmod"] = data
        lines.append("ok   built    %-44s %6d B  sha256 %s" % (
            "build/bin/maux-llvm/chmod.bin", len(data), hashlib.sha256(data).hexdigest()))
    for tool in ("mkdir", "rmdir", "rm"):
        p = root / "third_party" / "src" / "maux-patched" / "build" / ("%s.bin" % tool)
        if p.is_file() and p.stat().st_size > 0:
            data = p.read_bytes()
            binaries[tool] = data
            lines.append("ok   seeded   %-44s %6d B  sha256 %s" % (
                "third_party/src/maux-patched/build/%s.bin" % tool,
                len(data), hashlib.sha256(data).hexdigest()))
    return binaries, lines


def _coverage_selfcheck(cases):
    names = {c.name for c in cases}
    if len(names) != len(cases):
        raise RuntimeError("duplicate case names")
    required = {
        "mkdir": ["mkdir/p-nested", "mkdir/plain", "mkdir/p-existing-file",
                  "mkdir/plain-dup-dir", "mkdir/multi-continue", "mkdir/invalid-opt"],
        "rmdir": ["rmdir/p-success-chain", "rmdir/empty", "rmdir/nonempty",
                  "rmdir/regular-file", "rmdir/multi-continue", "rmdir/invalid-opt"],
        "rm": ["rm/r-tree", "rm/rf-missing", "rm/i-highbit-accept",
               "rm/i-highbit-decline", "rm/f-missing", "rm/plain-empty-dir",
               "rm/r-empty-dir", "rm/rf-empty-dir",
               "rm/r-missing-then-tree", "rm/invalid-opt"],
        "chmod": ["chmod/help-short", "chmod/help-long", "chmod/unsupported-R",
                  "chmod/endopts-mode", "chmod/octal-600", "chmod/octal-setuid-4755",
                  "chmod/octal-zero-0000", "chmod/sym-sym1", "chmod/sym-sym15",
                  "chmod/sym-dir-X", "chmod/invalid-octal-8",
                  "chmod/missing-then-ok", "chmod/ok-then-missing"],
    }
    for tool, needed in required.items():
        for n in needed:
            if n not in names:
                raise RuntimeError("missing required coverage case %s" % n)
    unknown_kd = KNOWN_DEFECT_CASES - names
    if unknown_kd:
        raise RuntimeError("KNOWN_DEFECT_CASES not in case list: %s" % (
            ", ".join(sorted(unknown_kd))))
    # Run the independent model across the whole matrix; also prove every
    # configured fixture and case executes deterministically.
    fixtures = build_fixtures()
    model = Model({"/root": ("dir", 0o700)})
    for p, m in fixtures.dirs.items():
        model.nodes[p] = ("dir", m)
    for p, (d, m) in fixtures.files.items():
        model.nodes[p] = ("file", m, d)
    counts = {}
    for c in cases:
        stdin = fixtures.files[c.stdin_path][0] if c.stdin_path else b""
        rc, out, err = model.run(c.tool, c.argv, stdin=stdin)
        if out != b"":
            raise RuntimeError("model stdout non-empty for %s" % c.name)
        if rc not in (0, 1, 2):
            raise RuntimeError("unexpected model rc %r for %s" % (rc, c.name))
        counts[c.tool] = counts.get(c.tool, 0) + 1
    return counts


def main():
    print("== A2-3020 shipped 65C02 mkdir/rmdir/rm/chmod suite ==")
    fixtures = build_fixtures()
    cases = build_cases()
    counts = _coverage_selfcheck(cases)
    print("ok   model self-check: %d cases (%s); %d fixture dirs, %d fixture files" % (
        len(cases),
        ", ".join("%s=%d" % (t, counts[t]) for t in TOOLS),
        len(fixtures.dirs), len(fixtures.files)))
    card = _find_card(ROOT)
    a2m = _ensure_a2minix(ROOT)
    ca65, ld65, mos = _toolchain(ROOT)
    toolchain = (ca65, ld65, mos)
    binaries, inv_lines = _load_tools(ROOT, card, a2m, build_chmod=(card is None))
    for line in inv_lines:
        print(line)
    emu = _find_emu(ROOT)
    print("ok   emulator %s" % emu)
    with tempfile.TemporaryDirectory(prefix="a2-3020-") as td:
        tmp = Path(td)
        gate = _build_gate(ca65, ld65, tmp)
        print("ok   syscall gate %d B at $F800 (entry $FF00 JMP $F800)" % len(gate))
        cli_fails, cli_ran = run_cli_stage(emu, gate, binaries, tmp)
        sim_fails = 0
        sim_cases = 0
        sim_chunks = 0
        if card is not None:
            sim_fails, sim_cases, sim_chunks = run_sim_stage(
                ROOT, card, binaries, toolchain, tmp)
        else:
            print("note: workstation card absent in this checkout; full direct-boot "
                  "shipped-binary stage requires build/disks/maux-direct-workstation.hdv "
                  "(no host GNU mock used; model/CLI stages above still ran)")
        total_fails = cli_fails + sim_fails
        if total_fails:
            print("A2-3020 FAILED: %d failures" % total_fails)
            return 1
        if card is not None:
            kd_ran = len([c for c in cases if c.name in KNOWN_DEFECT_CASES])
            print("A2-3020 PASS: %d CLI + %d direct-boot cases passed "
                  "(+%d KNOWN-DEFECT reproduced, not counted as passes: %s; "
                  "A2-3367/ORA-01, A2-3371/ORA-02) across 4 shipped "
                  "65C02 binaries (%s; %d chunks; card=%s)" % (
                      cli_ran, sim_cases - kd_ran, kd_ran,
                      ", ".join(sorted(KNOWN_DEFECT_CASES & {c.name for c in cases})),
                      ", ".join("%s=%d" % (t, counts[t]) for t in TOOLS),
                      sim_chunks, card))
        else:
            print("A2-3020 PASS: %d CLI cases passed (available 65C02 targets=%s; "
                  "card absent fallback)" % (
                      cli_ran, ",".join(t for t in TOOLS if t in binaries)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
