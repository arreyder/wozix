#!/usr/bin/env python3
"""A2-3767: deterministic dual-telnet interactive latency profiler (HOST).

Profiles the direct workstation card (maux-direct-workstation.hdv) under the
vrEmu6502 full-system simulator with the W5100 socket model.  The same card
image is also smoke-booted once in MAME with --mame-smoke (-nothrottle target
profile); MAME's apple2ee has no W5100 device, so the dual-telnet timing runs
in the cycle-exact sim of the exact same guest card.

Each condition reports nearest-rank min / median (p50) / p95 / max RTT in
guest milliseconds (1,020,484 cycles/s), N >= 30, with raw cycles in JSON:

  idle_keystroke_echo    typed character -> telnet echo (W5KEY)
  builtin_true           msh builtin `true` (W5CMD: CR -> prompt)
  external_true          /bin/true
  external_echo          echo (on msh this is /bin/echo, not a builtin)
  external_pwd           pwd (on msh this is /bin/pwd, not a builtin)
  concurrent_*           /bin/sha256sum or /bin/crc32 over the SAME 4 KiB
                         payload on both tmpfs (/tmp/...) and Minix2
                         (/root/...), with foreground `true` command RTT and
                         keystroke echo samples fully contained in a background
                         command window.

The two telnet typists are sim.c's --w5100-type sessions (W5100 model; port 23
inetd -> msh).  sim.c's A2-3767 W5CMD/W5KEY lines expose CR->prompt command
RTT and paired key-send/echo cycles.  No guest/kernel/firmware source is
changed and no absolute 65C02 kernel addresses are used.

usage:
  profile-dual-telnet-latency.py [--image CARD] [--out DIR] [--samples N]
      [--payload-bytes N] [--jobs N] [--sim SIM] [--sp SP.BIN]
      [--a2minix BIN] [--json FILE] [--plan-json FILE]
  profile-dual-telnet-latency.py --mame-smoke [--image CARD] [--out DIR]
      [--a2minix BIN] [--mame-frames N] [--mame-wall S] [--mame-key-delay N]

Exit 0 only when every requested condition is measured with N >= samples and
all guest responses/oracles pass.  Missing image/tools, incomplete typists,
timeouts, wrong digests or short overlap are setup/measurement errors (rc 2),
never a pass.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import a2_typist  # noqa: E402

ROOT = HERE.parent
TASK = "A2-3767"
DEFAULT_IMAGE = "build/disks/maux-direct-workstation.hdv"
DEFAULT_OUT = "build/a2-3767-profile"
PAYLOAD_PATH = "/root/a23767-payload.bin"
TMPFS_PATH = "/tmp/a23767-payload.bin"
PAYLOAD_MODE = "0644"
PROMPT_TIMEOUT_S = 120
BG_REPEATS = 5
FG_EXTRA = 15
IDLE_MAX_CYCLES = 160_000_000
CONCURRENT_MAX_CYCLES = 320_000_000
DEFAULT_SAMPLES = 30
DEFAULT_PAYLOAD_BYTES = 4096
VERIFY_MARKER = "A23767-VERIFY"
W5CMD_RE = re.compile(r"(?m)^W5CMD (\d+) (.*)$")
W5KEY_RE = re.compile(r"(?m)^W5KEY (\d+) (.*)$")


class ProfileError(RuntimeError):
    """Fail-closed profiler setup or measurement error (rc 2)."""


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def build_payload(nbytes: int) -> bytes:
    if nbytes <= 0:
        raise ProfileError("payload bytes must be positive")
    return bytes(((i * 37 + 11) & 0xFF) for i in range(nbytes))


def expected_sha_line(path: str, payload_sha: str) -> str:
    return "%s  %s" % (payload_sha, path)


def expected_crc_line(path: str, payload: bytes) -> str:
    return "%08x %d %s" % (zlib.crc32(payload) & 0xFFFFFFFF, len(payload), path)


def ms_from_cycles(cycles: int) -> float:
    return 1000.0 * cycles / float(a2_typist.CYCLES_PER_S)


def stats_from_cycles(cycles, required=None, timeouts=0):
    """Nearest-rank min/median/p95/max ms, consistent with a2_typist."""
    if timeouts:
        raise ProfileError("timed-out samples present (%d)" % timeouts)
    vals = []
    for c in cycles:
        if c is None:
            raise ProfileError("timeout marker in latency samples")
        vals.append(int(c))
    if required is not None and len(vals) < required:
        raise ProfileError("only %d samples, need >= %d" % (len(vals), required))
    if not vals:
        raise ProfileError("no latency samples")
    ms = [ms_from_cycles(c) for c in vals]
    return {
        "n": len(vals),
        "min_ms": round(min(ms), 1),
        "median_ms": round(a2_typist.percentile(ms, 50), 1),
        "p95_ms": round(a2_typist.percentile(ms, 95), 1),
        "max_ms": round(max(ms), 1),
        "min_cycles": min(vals),
        "median_cycles": a2_typist.percentile(vals, 50),
        "p95_cycles": a2_typist.percentile(vals, 95),
        "max_cycles": max(vals),
        "raw_cycles": vals,
    }


def parse_w5_pairs(log_text: str, kind: str):
    """Parse W5CMD/W5KEY lines -> {session: {n,timeouts,pairs[(start,lat|None)]}}."""
    rx = W5CMD_RE if kind == "W5CMD" else W5KEY_RE
    out = {}
    for m in rx.finditer(log_text):
        idx = int(m.group(1))
        kv = {}
        for tok in m.group(2).split():
            k, _, v = tok.partition("=")
            kv[k] = v
        pairs = []
        raw = kv.get("pairs", "")
        if raw:
            for item in raw.split(","):
                if not item:
                    continue
                a, sep, b = item.partition(":")
                if not sep:
                    raise ProfileError("%s %d malformed pair %r" % (kind, idx, item))
                pairs.append((int(a), None if b == "T" else int(b)))
        declared = int(kv.get("n", len(pairs)))
        if declared != len(pairs):
            raise ProfileError("%s %d n=%d but %d pairs" %
                               (kind, idx, declared, len(pairs)))
        out[idx] = {
            "port": int(kv.get("port", 0)),
            "n": declared,
            "timeouts": int(kv.get("timeouts", 0)),
            "pairs": pairs,
        }
    return out


def pairs_inside_windows(pairs, windows):
    """Samples fully contained in one background command window."""
    got = []
    for start, lat in pairs:
        if lat is None:
            continue
        end = start + lat
        if any(bs <= start and end <= be for bs, be in windows):
            got.append((start, lat))
    return got


def background_windows(bg_pairs):
    wins = []
    for start, lat in bg_pairs:
        if lat:
            wins.append((start, start + lat))
    return wins


def decode_guest(data: bytes) -> str:
    return data.decode("latin1")


def run_sim(run_dir: Path, sim: Path, boot: Path, sp: Path, card: Path,
            sessions, max_cycles: int, timeout: int = 180):
    """Run one sim boot with one or more --w5100-type sessions."""
    run_dir.mkdir(parents=True, exist_ok=True)
    cmd = [str(sim), str(boot), str(sp), str(card),
           "--mockingboard", "--w5100", "3", "03", "1234", "--w5100-net",
           "--w5100-prompt-timeout", str(PROMPT_TIMEOUT_S)]
    for s in sessions:
        cmd += ["--w5100-type", "23", str(s["keys"]), str(s["res"]), str(s["gap"])]
    cmd += ["--settle", "1000000", "--max", str(max_cycles)]
    log_path = run_dir / "sim.log"
    try:
        with log_path.open("w") as lg:
            p = subprocess.run(cmd, stdout=lg, stderr=subprocess.STDOUT,
                               timeout=timeout)
    except subprocess.TimeoutExpired as e:
        raise ProfileError("sim timeout (%s): %s" % (e, " ".join(cmd)))
    log = log_path.read_text(errors="replace")
    if p.returncode != 0:
        raise ProfileError("sim failed rc=%d: %s\n%s" %
                           (p.returncode, " ".join(cmd), log[-800:]))
    if "rebooted=1" in log:
        raise ProfileError("sim guest rebooted during profiling")
    return log, [s["res"].read_bytes() if s["res"].exists() else b""
                 for s in sessions]


def check_typist(log: str, session: int, keys: bytes):
    types = a2_typist.parse_w5type(log)
    typ = types.get(session)
    if not typ:
        raise ProfileError("no W5TYPE line for session %d" % session)
    want = len(a2_typist.timed_keys(keys))
    if typ["sent"] != typ["keys"] or len(typ["lat"]) != want:
        raise ProfileError("typist session %d incomplete (keys=%d sent=%d lat=%d want=%d)" %
                           (session, typ["keys"], typ["sent"], len(typ["lat"]), want))
    if typ["timeouts"]:
        raise ProfileError("typist session %d had %d timeouts" %
                           (session, typ["timeouts"]))
    return typ


def check_cmd_pairs(log: str, session: int, want_n: int):
    cmds = parse_w5_pairs(log, "W5CMD").get(session)
    if not cmds:
        raise ProfileError("no W5CMD line for session %d" % session)
    if cmds["timeouts"] or cmds["n"] != want_n:
        raise ProfileError("W5CMD session %d n=%d timeouts=%d want n=%d" %
                           (session, cmds["n"], cmds["timeouts"], want_n))
    if any(lat is None for _, lat in cmds["pairs"]):
        raise ProfileError("W5CMD session %d has a T sample" % session)
    return cmds


def make_keystroke_line(samples: int):
    target = max(samples, 32)
    body = "A23767-" + "0123456789abcdefghijklmnopqrstuvwxyz" * 8
    line = "echo " + body[:target - 5]
    if len(line) != target:
        raise ProfileError("bad keystroke line length")
    return line, body[:target - 5]


def condition_plan(samples: int, payload_bytes: int, payload: bytes):
    """The deterministic condition matrix (also emitted by --plan-json)."""
    line, token = make_keystroke_line(samples)
    fg_probes = samples + FG_EXTRA
    payload_sha = sha256_bytes(payload)
    return {
        "schema": "a2-dual-telnet-profile-plan-v1",
        "task": TASK,
        "cycles_per_s": a2_typist.CYCLES_PER_S,
        "percentile_method": "nearest-rank",
        "samples_required": samples,
        "payload": {
            "path": PAYLOAD_PATH,
            "tmpfs_path": TMPFS_PATH,
            "bytes": len(payload),
            "sha256": payload_sha,
            "crc32": "%08x" % (zlib.crc32(payload) & 0xFFFFFFFF),
            "mode": PAYLOAD_MODE,
        },
        "idle": {
            "keystroke_echo": {
                "kind": "keystroke_echo",
                "line": line,
                "token": token,
                "chars": len(line),
                "keys": line + "\\r",
            },
            "builtin_true": {
                "kind": "command", "command": "true",
                "note": "msh builtin (find_builtin in apps/maux/msh.c)",
            },
            "external_true": {"kind": "command", "command": "/bin/true"},
            "external_echo": {"kind": "command", "command": "echo A23767B"},
            "external_pwd": {"kind": "command", "command": "pwd"},
        },
        "concurrent": {
            "probe": "true",
            "foreground_probes": fg_probes,
            "quiet_cycles": "2 x 10 s (QUIET control bytes)",
            "background_repeats": BG_REPEATS,
            "max_cycles": CONCURRENT_MAX_CYCLES,
            "payload_verification": "sha256sum %s %s" % (PAYLOAD_PATH, TMPFS_PATH),
            "conditions": [
                {"id": "concurrent_%s_%s" % (tool, fs),
                 "tool": tool, "filesystem": fs,
                 "path": TMPFS_PATH if fs == "tmpfs" else PAYLOAD_PATH,
                 "background_command": "/bin/%s %s" %
                     (tool, TMPFS_PATH if fs == "tmpfs" else PAYLOAD_PATH)}
                for tool in ("sha256sum", "crc32")
                for fs in ("tmpfs", "minix2")
            ],
        },
    }


def profile_idle_keystroke(out: Path, sim: Path, boot: Path, sp: Path,
                           card: Path, samples: int):
    run_dir = out / "runs" / "idle_keystroke_echo"
    line, token = make_keystroke_line(samples)
    keys_bytes = (line + "\r").encode("ascii")
    keys_path = run_dir / "fg.keys"
    res_path = run_dir / "fg.res"
    run_dir.mkdir(parents=True, exist_ok=True)
    keys_path.write_bytes(keys_bytes)
    log, res = run_sim(run_dir, sim, boot, sp, card,
                       [{"keys": keys_path, "res": res_path, "gap": 0}],
                       IDLE_MAX_CYCLES)
    check_typist(log, 0, keys_bytes)
    check_cmd_pairs(log, 0, 1)
    text = decode_guest(res[0])
    if token not in text:
        raise ProfileError("idle keystroke echo response lacks token %r" % token)
    keys_info = parse_w5_pairs(log, "W5KEY").get(0)
    if not keys_info or keys_info["n"] != len(a2_typist.timed_keys(keys_bytes)):
        raise ProfileError("W5KEY session 0 missing or wrong count")
    timed = a2_typist.timed_keys(keys_bytes)
    char_lats = [lat for ch, (_, lat) in zip(timed, keys_info["pairs"])
                 if ch != 13]
    st = stats_from_cycles(char_lats, samples)
    return {
        "category": "idle_keystroke_echo",
        "probe": line,
        "samples": st,
        "response_token": token,
        "raw_log": str(run_dir / "sim.log"),
    }


def profile_idle_command(out: Path, run_id: str, command: str, samples: int,
                         expect_contains: str, sim: Path, boot: Path,
                         sp: Path, card: Path):
    run_dir = out / "runs" / run_id
    keys_bytes = ((command + "\r").encode("ascii")) * samples
    keys_path = run_dir / "fg.keys"
    res_path = run_dir / "fg.res"
    run_dir.mkdir(parents=True, exist_ok=True)
    keys_path.write_bytes(keys_bytes)
    log, res = run_sim(run_dir, sim, boot, sp, card,
                       [{"keys": keys_path, "res": res_path, "gap": 0}],
                       IDLE_MAX_CYCLES)
    check_typist(log, 0, keys_bytes)
    cmds = check_cmd_pairs(log, 0, samples)
    text = decode_guest(res[0])
    prompts = text.count("a2e0$ ")
    if prompts < samples + 1:
        raise ProfileError("%s response has %d prompts, want >= %d" %
                           (run_id, prompts, samples + 1))
    if text.count(expect_contains) < samples:
        raise ProfileError("%s response lacks %d x %r" %
                           (run_id, samples, expect_contains))
    lats = [lat for _, lat in cmds["pairs"]]
    st = stats_from_cycles(lats, samples)
    return {
        "category": run_id,
        "probe": command,
        "samples": st,
        "raw_log": str(run_dir / "sim.log"),
    }


def profile_concurrent(out: Path, run_id: str, tool: str, fs: str,
                       payload: bytes, samples: int, sim: Path, boot: Path,
                       sp: Path, card: Path):
    run_dir = out / "runs" / run_id
    run_dir.mkdir(parents=True, exist_ok=True)
    path = TMPFS_PATH if fs == "tmpfs" else PAYLOAD_PATH
    payload_sha = sha256_bytes(payload)
    bg_cmd = "/bin/%s %s" % (tool, path)
    bg_keys = ("cp %s %s\r" % (PAYLOAD_PATH, TMPFS_PATH))
    bg_keys += (bg_cmd + "\r") * BG_REPEATS
    bg_keys += ("echo %s; sha256sum %s %s\r" %
                (VERIFY_MARKER, PAYLOAD_PATH, TMPFS_PATH))
    bg_bytes = bg_keys.encode("ascii")
    fg_probes = samples + FG_EXTRA
    fg_bytes = a2_typist.QUIET * 2 + (b"true\r" * fg_probes)
    bg_keys_path = run_dir / "bg.keys"
    bg_res_path = run_dir / "bg.res"
    fg_keys_path = run_dir / "fg.keys"
    fg_res_path = run_dir / "fg.res"
    bg_keys_path.write_bytes(bg_bytes)
    fg_keys_path.write_bytes(fg_bytes)
    log, res = run_sim(run_dir, sim, boot, sp, card,
                       [{"keys": bg_keys_path, "res": bg_res_path, "gap": 0},
                        {"keys": fg_keys_path, "res": fg_res_path, "gap": 0}],
                       CONCURRENT_MAX_CYCLES)
    check_typist(log, 0, bg_bytes)
    check_typist(log, 1, fg_bytes)
    bg_cmds = check_cmd_pairs(log, 0, 2 + BG_REPEATS)
    fg_cmds = check_cmd_pairs(log, 1, fg_probes)
    text = decode_guest(res[0])
    fg_text = decode_guest(res[1])

    # Background workload oracles: every repeat produced the expected digest
    # for the identical payload on the requested filesystem.
    if tool == "sha256sum":
        want = expected_sha_line(path, payload_sha)
    else:
        want = expected_crc_line(path, payload)
    if text.count(want) < BG_REPEATS:
        raise ProfileError("%s: expected %d x %r in background response" %
                           (run_id, BG_REPEATS, want))
    if VERIFY_MARKER not in text:
        raise ProfileError("%s: final payload verification marker missing" % run_id)
    verify_tail = text.rsplit(VERIFY_MARKER, 1)[-1]
    for vpath in (PAYLOAD_PATH, TMPFS_PATH):
        line = expected_sha_line(vpath, payload_sha)
        if line not in verify_tail:
            raise ProfileError("%s: verification missing %r" % (run_id, line))

    bg_wins = background_windows(bg_cmds["pairs"][1:1 + BG_REPEATS])
    if len(bg_wins) != BG_REPEATS:
        raise ProfileError("%s: only %d background command windows" %
                           (run_id, len(bg_wins)))
    contained = pairs_inside_windows(fg_cmds["pairs"], bg_wins)
    if len(contained) < samples:
        raise ProfileError("%s: only %d/%d foreground probes overlap background" %
                           (run_id, len(contained), fg_probes))
    fg_stats = stats_from_cycles([lat for _, lat in contained], samples)

    fg_keys_info = parse_w5_pairs(log, "W5KEY").get(1)
    if not fg_keys_info:
        raise ProfileError("%s: no W5KEY line for foreground session" % run_id)
    timed = a2_typist.timed_keys(fg_bytes)
    if fg_keys_info["n"] != len(timed):
        raise ProfileError("%s: W5KEY count %d != timed keys %d" %
                           (run_id, fg_keys_info["n"], len(timed)))
    key_pairs = [(start, lat) for ch, (start, lat)
                 in zip(timed, fg_keys_info["pairs"]) if ch != 13]
    key_inside = pairs_inside_windows(key_pairs, bg_wins)
    key_stats = stats_from_cycles([lat for _, lat in key_inside], samples)

    if fg_text.count("a2e0$ ") < fg_probes + 1:
        raise ProfileError("%s: foreground response missing prompts" % run_id)
    return {
        "category": run_id,
        "probe": "true",
        "background_command": bg_cmd,
        "filesystem": fs,
        "payload_path": path,
        "payload_bytes": len(payload),
        "payload_sha256": payload_sha,
        "background_repeats": BG_REPEATS,
        "background_digest_oracle": "pass",
        "foreground_probes_generated": fg_probes,
        "foreground_samples_inside_background": len(contained),
        "samples": fg_stats,
        "keystroke_echo_inside_background": len(key_inside),
        "keystroke_echo": key_stats,
        "raw_log": str(run_dir / "sim.log"),
    }


def ensure_a2minix(root: Path, explicit):
    if explicit:
        p = Path(explicit)
        if not p.is_file():
            raise ProfileError("a2minix not found: %s" % p)
        return p
    p = root / "build" / "tools" / "a2minix"
    if p.is_file():
        return p
    p.parent.mkdir(parents=True, exist_ok=True)
    gocache = root / "build" / "gocache"
    gocache.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["GOFLAGS"] = env.get("GOFLAGS", "-buildvcs=false")
    env["GOCACHE"] = str(gocache)
    r = subprocess.run(["go", "build", "-o", str(p), "./cmd/a2minix"],
                       cwd=root, env=env, capture_output=True, text=True)
    if r.returncode != 0 or not p.is_file():
        raise ProfileError("cannot build build/tools/a2minix: %s" % (r.stderr[-400:]))
    return p


def ensure_sim(root: Path, out: Path, sim_explicit, sp_explicit):
    sim = Path(sim_explicit) if sim_explicit else out / "sim"
    sp = Path(sp_explicit) if sp_explicit else out / "sp.bin"
    if sim_explicit and not sim.is_file():
        raise ProfileError("sim not found: %s" % sim)
    if sp_explicit and not sp.is_file():
        raise ProfileError("sp.bin not found: %s" % sp)
    out.mkdir(parents=True, exist_ok=True)
    if not sim_explicit:
        src = root / "os" / "maux" / "a2boot" / "test" / "sim.c"
        vr = Path(os.environ.get("A2_VRCPU", str(root / "tools" / "vendor" /
                                                "vrEmu6502" / "src")))
        if not src.is_file() or not (vr / "vrEmu6502.c").is_file():
            raise ProfileError("missing sim.c or vrEmu6502 source under %s" % root)
        r = subprocess.run(
            ["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
             "-I", str(vr), "-o", str(sim), str(src), str(vr / "vrEmu6502.c")],
            capture_output=True, text=True)
        if r.returncode != 0 or not sim.is_file():
            raise ProfileError("sim build failed: %s" % (r.stderr[-800:]))
    if not sp_explicit:
        clang = root / "toolchains" / ".install" / "llvm-mos-repaired" / "bin" / "mos-common-clang"
        sp_ld = root / "os" / "maux" / "direct" / "test" / "sp.ld"
        sp_s = root / "os" / "maux" / "direct" / "test" / "sp.S"
        if not clang.is_file() or not sp_ld.is_file() or not sp_s.is_file():
            raise ProfileError("missing mos-common-clang or sp.S under %s" % root)
        r = subprocess.run(
            [str(clang), "-mcpu=mos65c02", "-nostdlib", "-T", str(sp_ld),
             "-o", str(sp), str(sp_s)], capture_output=True, text=True)
        if r.returncode != 0 or not sp.is_file():
            raise ProfileError("sp.bin build failed: %s" % (r.stderr[-800:]))
    return sim, sp


def stage_card(root: Path, out: Path, image: Path, payload: bytes,
               a2minix: Path):
    card = out / "card.hdv"
    shutil.copyfile(image, card)
    payload_path = out / "payload.bin"
    payload_path.write_bytes(payload)
    r = subprocess.run([str(a2minix), "put", str(card), str(payload_path),
                        PAYLOAD_PATH, "--mode", PAYLOAD_MODE],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise ProfileError("a2minix put failed: %s" % (r.stdout + r.stderr)[-600:])
    r = subprocess.run([str(a2minix), "cat", str(card), PAYLOAD_PATH],
                       capture_output=True)
    if r.returncode != 0 or sha256_bytes(r.stdout) != sha256_bytes(payload):
        raise ProfileError("staged payload readback mismatch")
    boot = out / "boot.bin"
    boot.write_bytes(card.read_bytes()[:512])
    release = b""
    r = subprocess.run([str(a2minix), "cat", str(card), "/etc/wozix-release"],
                       capture_output=True)
    if r.returncode == 0:
        release = r.stdout
    shipped = {}
    for name in ("sha256sum", "crc32", "true", "echo", "pwd"):
        r = subprocess.run([str(a2minix), "cat", str(card), "/bin/" + name],
                           capture_output=True)
        if r.returncode != 0 or not r.stdout:
            raise ProfileError("shipped /bin/%s missing from card" % name)
        shipped["/bin/" + name] = {
            "bytes": len(r.stdout), "sha256": sha256_bytes(r.stdout)}
    return card, boot, release.decode("latin1", "replace"), shipped


def write_json(path: Path, doc):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(doc, indent=2, sort_keys=True) + "\n")


def cmd_plan(args, payload: bytes):
    plan = condition_plan(args.samples, len(payload), payload)
    if args.plan_json:
        write_json(Path(args.plan_json), plan)
        print("profile-dual-telnet-latency: plan -> %s" % args.plan_json)
        return 0
    print(json.dumps(plan, indent=2, sort_keys=True))
    return 0


def run_profile(args):
    root = ROOT
    out = Path(args.out).resolve()
    image = Path(args.image)
    image = image if image.is_absolute() else (Path.cwd() / image)
    if not image.is_file():
        raise ProfileError("image not found: %s" % image)
    if args.samples < DEFAULT_SAMPLES:
        raise ProfileError("--samples must be >= %d" % DEFAULT_SAMPLES)
    if args.payload_bytes <= 0:
        raise ProfileError("--payload-bytes must be positive")
    if args.jobs < 1:
        raise ProfileError("--jobs must be >= 1")
    out.mkdir(parents=True, exist_ok=True)
    payload = build_payload(args.payload_bytes)
    payload_sha = sha256_bytes(payload)
    plan = condition_plan(args.samples, len(payload), payload)

    a2minix = ensure_a2minix(root, args.a2minix)
    sim, sp = ensure_sim(root, out, args.sim, args.sp)
    card, boot, release, shipped = stage_card(root, out, image, payload, a2minix)
    source_sha = sha256_file(image)
    staged_sha = sha256_file(card)

    results = []
    jobs = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
        # idle keystroke echo
        jobs.append((("idle_keystroke_echo",), ex.submit(
            profile_idle_keystroke, out, sim, boot, sp, card, args.samples)))
        for run_id, command, expect in (
                ("builtin_true", "true", "true"),
                ("external_true", "/bin/true", "/bin/true"),
                ("external_echo", "echo A23767B", "\r\nA23767B\r\n"),
                ("external_pwd", "pwd", "\r\n/\r\n")):
            jobs.append(((run_id,), ex.submit(
                profile_idle_command, out, run_id, command, args.samples,
                expect, sim, boot, sp, card)))
        for c in plan["concurrent"]["conditions"]:
            jobs.append(((c["id"],), ex.submit(
                profile_concurrent, out, c["id"], c["tool"], c["filesystem"],
                payload, args.samples, sim, boot, sp, card)))
        for key, fut in jobs:
            try:
                results.append(fut.result())
            except Exception as e:
                raise ProfileError("%s: %s" % (key[0], e))

    # Verify the staged card (and source pin) is untouched after runs.
    if sha256_file(card) != staged_sha:
        raise ProfileError("staged card changed during sim runs")
    if sha256_file(image) != source_sha:
        raise ProfileError("source image changed during profiling")

    results.sort(key=lambda r: r["category"])
    doc = {
        "schema": "a2-dual-telnet-profile-v1",
        "task": TASK,
        "host": "vrEmu6502 full-system sim + W5100 model (host, 0 MAME boots)",
        "cycles_per_s": a2_typist.CYCLES_PER_S,
        "percentile_method": "nearest-rank",
        "samples_required": args.samples,
        "image": {
            "path": str(image),
            "bytes": image.stat().st_size,
            "sha256": source_sha,
            "release": release.strip(),
        },
        "staged_card": {
            "path": str(card),
            "sha256": staged_sha,
            "payload_path": PAYLOAD_PATH,
            "payload_bytes": len(payload),
            "payload_sha256": payload_sha,
            "payload_crc32": "%08x" % (zlib.crc32(payload) & 0xFFFFFFFF),
            "shipped_binaries": shipped,
        },
        "sim": {"path": str(sim), "sha256": sha256_file(sim)},
        "sp": {"path": str(sp), "sha256": sha256_file(sp)},
        "plan": plan,
        "conditions": results,
    }
    json_path = Path(args.json) if args.json else (out / "results.json")
    write_json(json_path, doc)
    print("%-34s %4s %9s %9s %9s %9s" %
          ("condition", "N", "min_ms", "median_ms", "p95_ms", "max_ms"))
    for r in results:
        s = r["samples"]
        print("%-34s %4d %9.1f %9.1f %9.1f %9.1f" %
              (r["category"], s["n"], s["min_ms"], s["median_ms"],
               s["p95_ms"], s["max_ms"]))
        if "keystroke_echo" in r:
            k = r["keystroke_echo"]
            print("%-34s %4d %9.1f %9.1f %9.1f %9.1f" %
                  (r["category"] + "[key]", k["n"], k["min_ms"],
                   k["median_ms"], k["p95_ms"], k["max_ms"]))
    print("profile-dual-telnet-latency: PASS (%d conditions, N >= %d each), json=%s" %
          (len(results), args.samples, json_path))
    return 0


def decode_mame_log(path: Path) -> str:
    data = path.read_bytes()
    data = bytes(b & 0x7F for b in data)
    return data.replace(b"\r\n", b"\n").replace(b"\r", b"\n").decode("ascii", "replace")


def stage_mame_roms(root: Path, mdir: Path):
    candidates = [root / "roms" / "mame", root / "build" / "roms" / "mame",
                  root.parent / "wozix" / "roms" / "mame"]
    common = None
    r = subprocess.run(["git", "-C", str(root), "rev-parse",
                        "--path-format=absolute", "--git-common-dir"],
                       capture_output=True, text=True)
    if r.returncode == 0 and r.stdout.strip():
        common = Path(r.stdout.strip()).resolve().parent.parent
        candidates.append(common / "wozix" / "roms" / "mame")
    src = None
    for c in candidates:
        if (c / "apple2ee" / "342-0303-a.e8").is_file() and \
           (c / "apple2ee" / "342-0304-a.e10").is_file():
            src = c.resolve()
            break
    if src is None:
        raise ProfileError("no usable MAME apple2ee ROM set found")
    dst = mdir / "roms" / "mame"
    if dst.exists():
        shutil.rmtree(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src, dst)
    return dst


def run_mame_smoke(args, payload: bytes):
    root = ROOT
    out = Path(args.out).resolve()
    if not args.mame_smoke:
        raise ProfileError("internal: mame smoke called without --mame-smoke")
    try:
        out.relative_to(root)
    except ValueError:
        raise ProfileError("--out for --mame-smoke must be under %s" % root)
    image = Path(args.image)
    image = image if image.is_absolute() else (Path.cwd() / image)
    if not image.is_file():
        raise ProfileError("image not found: %s" % image)
    mdir = out / "mame"
    mdir.mkdir(parents=True, exist_ok=True)
    a2minix = ensure_a2minix(root, args.a2minix)
    card = mdir / "card.hdv"
    shutil.copyfile(image, card)
    payload_path = mdir / "payload.bin"
    payload_path.write_bytes(payload)
    for src, guest, mode in (
            (payload_path, PAYLOAD_PATH, PAYLOAD_MODE),):
        r = subprocess.run([str(a2minix), "put", str(card), str(src), guest,
                            "--mode", mode], capture_output=True, text=True)
        if r.returncode != 0:
            raise ProfileError("mame stage put failed: %s" % r.stderr[-400:])
    sha = sha256_bytes(payload)
    msh = mdir / "a23767-mame.msh"
    msh.write_text(
        "S=/root/a23767-mame.log\n"
        "true > $S\n"
        "uname -a >> $S 2>&1\n"
        "true\n"
        "echo BUILTIN_TRUE=$? >> $S\n"
        "/bin/true\n"
        "echo EXTERNAL_TRUE=$? >> $S\n"
        "sha256sum " + PAYLOAD_PATH + " >> $S 2>&1\n"
        "echo A23767-MAME-DONE >> $S\n"
        "sync\n"
        "bye\n")
    r = subprocess.run([str(a2minix), "put", str(card), str(msh),
                        "/root/a23767-mame.msh", "--mode", "0755"],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise ProfileError("mame stage script failed: %s" % r.stderr[-400:])
    romdst = stage_mame_roms(root, mdir)
    env = os.environ.copy()
    env["MAME_ROMPATH"] = os.path.relpath(romdst, root)
    run_dir = mdir / "run"
    cname = "a2-3767-mame-smoke"
    keys = "\r\rmsh /root/a23767-mame.msh\r"
    cmd = ["scripts/emu-run.sh", "-n", cname, "-i", str(card),
           "-o", str(run_dir), "-p", "target", "-d", "apple2ee",
           "-f", str(args.mame_frames), "-t", str(args.mame_wall),
           "-e", "A2_CAPS=off", "-e", "A2_KEY_DELAY=%d" % args.mame_key_delay,
           "-e", "A2_POST_FRAMES=2000", "-k", keys]
    try:
        p = subprocess.run(cmd, cwd=root, env=env, capture_output=True,
                           text=True, timeout=args.mame_wall + 90)
        emu_out = p.stdout + p.stderr
        (mdir / "emu-run.log").write_text(emu_out)
    finally:
        if shutil.which("docker"):
            subprocess.run(["docker", "rm", "-f", cname],
                           capture_output=True)
    if p.returncode != 0:
        raise ProfileError("MAME smoke failed rc=%d: %s" %
                           (p.returncode, emu_out[-800:]))
    result_json = run_dir / "result.json"
    if not result_json.is_file():
        raise ProfileError("MAME smoke produced no result.json")
    disk = run_dir / "disk.hdv"
    if not disk.is_file():
        raise ProfileError("MAME smoke produced no booted disk.hdv")
    r = subprocess.run([str(a2minix), "cat", str(disk), "/root/a23767-mame.log"],
                       capture_output=True)
    if r.returncode != 0:
        raise ProfileError("cannot extract /root/a23767-mame.log from MAME disk")
    log_path = mdir / "guest.log.raw"
    log_path.write_bytes(r.stdout)
    guest = decode_mame_log(log_path)
    (mdir / "guest.log").write_text(guest)
    if "A23767-MAME-DONE" not in guest:
        raise ProfileError("MAME guest script did not finish")
    if "BUILTIN_TRUE=0" not in guest or "EXTERNAL_TRUE=0" not in guest:
        raise ProfileError("MAME smoke true status missing/nonzero: %r" % guest)
    if expected_sha_line(PAYLOAD_PATH, sha) not in guest:
        raise ProfileError("MAME smoke sha256sum mismatch for payload")
    leftovers = []
    if shutil.which("docker"):
        p = subprocess.run(["docker", "ps", "-a", "--format", "{{.Names}}"],
                           capture_output=True, text=True)
        leftovers = [n for n in p.stdout.splitlines() if n.strip() == cname]
    if leftovers:
        raise ProfileError("MAME smoke left container %s" % leftovers)
    doc = {
        "schema": "a2-dual-telnet-mame-smoke-v1",
        "task": TASK,
        "command": cmd,
        "returncode": p.returncode,
        "container": cname,
        "containers_left": leftovers,
        "image": str(image),
        "source_sha256": sha256_file(image),
        "staged_card_sha256": sha256_file(card),
        "payload_bytes": len(payload),
        "payload_sha256": sha,
        "guest_log": guest,
        "result_json": str(result_json),
        "host": "MAME -nothrottle target apple2ee console smoke (no W5100)",
    }
    write_json(mdir / "mame-smoke.json", doc)
    print("profile-dual-telnet-latency: MAME smoke PASS, %s" %
          (mdir / "mame-smoke.json"))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3767 deterministic dual-telnet latency profiler and "
                    "bounded MAME smoke boot")
    ap.add_argument("--image", default=DEFAULT_IMAGE,
                    help="workstation card image (default %(default)s)")
    ap.add_argument("--out", default=DEFAULT_OUT,
                    help="scratch/evidence output dir (default %(default)s)")
    ap.add_argument("--samples", type=int, default=DEFAULT_SAMPLES,
                    help="minimum samples per condition (default %(default)s, >=30)")
    ap.add_argument("--payload-bytes", type=int, default=DEFAULT_PAYLOAD_BYTES)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--sim", default=None, help="prebuilt sim.c harness")
    ap.add_argument("--sp", default=None, help="prebuilt sp.bin loader")
    ap.add_argument("--a2minix", default=None,
                    help="a2minix tool (default build/tools/a2minix, built if missing)")
    ap.add_argument("--json", default=None,
                    help="results JSON path (default OUT/results.json)")
    ap.add_argument("--plan-json", default=None,
                    help="emit the condition plan and exit (0 boots)")
    ap.add_argument("--mame-smoke", action="store_true",
                    help="run one bounded -nothrottle MAME console smoke boot")
    ap.add_argument("--mame-frames", type=int, default=9000)
    ap.add_argument("--mame-wall", type=int, default=300)
    ap.add_argument("--mame-key-delay", type=int, default=4000)
    args = ap.parse_args(argv)

    try:
        if args.plan_json:
            if args.samples < DEFAULT_SAMPLES:
                raise ProfileError("--samples must be >= %d" % DEFAULT_SAMPLES)
            return cmd_plan(args, build_payload(args.payload_bytes))
        if args.mame_smoke:
            return run_mame_smoke(args, build_payload(args.payload_bytes))
        return run_profile(args)
    except ProfileError as e:
        print("profile-dual-telnet-latency: ERROR: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
