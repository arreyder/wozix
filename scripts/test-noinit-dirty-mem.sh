#!/usr/bin/env bash
# test-noinit-dirty-mem.sh -- A2-2120/A2-2202 dirty-memory target tests for
# .noinit, generalized to recycled process banks, repeated execs and
# cross-process memory isolation (host/sim contracts).
#
# HOST only (vrEmu6502 sim.c typing harness; 0 MAME, 0 Docker):
#   1. scan apps/maux and sdk/maux for .noinit sources and validate the
#      shared scripts/dirty-mem-contracts.json contract;
#   2. build the dirty-memory simulator, the flat .noinit negative-control
#      fixture, the process-bank isolation fixture /dp, plus ls.bin and
#      lsx.bin (all real 65C02 maux targets);
#   3. boot a direct-minix card under --dirty-fill 0x00, 0xAA, 0x55, alt and
#      lfsr.  The negative control must PASS under 0x00 and FAIL loudly with
#      '.noinit dirty' under every poison fill, while its >256-byte .bss
#      guard proves crt0 cleared .bss in all runs;
#   4. run ls / lsx across seven option/operand combinations, one fresh boot
#      per fill, and require byte-identical stdout, stderr and exit status
#      across all fills;
#   5. A2-2207 (folded from main): one boot per fill runs command sequences
#      -- repeated execs, a cross-program interleave, neg after a sibling
#      and neg twice -- proving recycled banks stay isolated;
#   6. A2-2202: under the 0x00/0xAA/0x55 poison fills in one boot each,
#      (a) verify the boot poison in a fresh process, have it write the
#          other marker into .noinit and dirty .bss, then respawn the same
#          absolute path and require the recycled process bank to retain
#          that marker while crt0 clears .bss;
#      (b) repeat the same spawns to prove repeated execs keep the recycled
#          bank contract and .bss stays clean every time;
#      (c) spawn two concurrent children carrying 0xAA and 0x55 markers and
#          require both validate their own .noinit/.bss over 128 loops while
#          the parent's own .noinit/.bss stays untouched (isolation);
#      (d) repeat /bin/ls and /bin/lsx four times each per fill (including
#          alternating output sizes that reuse/dirty the bank) and require
#          byte-identical repeated output across fills.
#
# Missing prerequisites fail nonzero (SKIP never counts as PASS);
# A2_ALLOW_SKIP=1 permits an explicit local diagnostic skip only.
#
# usage: scripts/test-noinit-dirty-mem.sh
set -euo pipefail
ulimit -c 0
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
. "$ROOT/scripts/lib/skip-guard.sh"
if [ ! -f third_party/src/maux-patched/build/play.po ] ||
   [ ! -f "$VR/vrEmu6502.c" ]; then
    skip_or_fail "test-noinit-dirty-mem: needs os/maux/build.sh patched and $VR"
fi

# A2-2080 /tmp trap + core-limit guard pattern: every temp byte lives under
# this one trapped root, and TMPDIR is rebound so children cannot leak.
W=$(mktemp -d "${TMPDIR:-/tmp}/a2-noinit-dirty-mem.XXXXXX")
trap 'rm -rf "$W"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP
TMPDIR=$W
export TMPDIR
export PYTHONDONTWRITEBYTECODE=1
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1767225600}"
export A2_MAKE_JOBS="${A2_MAKE_JOBS:-8}"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
L="$ROOT/toolchains/.install/llvm-mos-repaired/bin"

echo "== noinit-dirty-mem: scan .noinit sources =="
python3 -I -B - <<'PY'
import os

scan = []
data_sources = []
for base in ("apps/maux", "sdk/maux"):
    for dirpath, dirs, files in os.walk(base):
        dirs.sort()
        for name in sorted(files):
            path = os.path.join(dirpath, name)
            with open(path, encoding="utf-8", errors="replace") as f:
                text = f.read()
            if ".noinit" not in text:
                continue
            lines = [i for i, line in enumerate(text.splitlines(), 1)
                     if ".noinit" in line]
            scan.append((path, lines))
            if ('section(".noinit"' in text or "section('.noinit'" in text):
                data_sources.append(path)
for path, lines in scan:
    print("  .noinit %s (lines %s)" %
          (path, ",".join(str(n) for n in lines[:8]) +
           ("..." if len(lines) > 8 else "")))
print("  .noinit data sources: %s" %
      (", ".join(data_sources) if data_sources else "(none)"))
if "apps/maux/lsx.c" not in data_sources:
    raise SystemExit("test-noinit-dirty-mem: apps/maux/lsx.c .noinit source missing")
PY

echo "== noinit-dirty-mem: host/sim dirty-memory contracts =="
python3 -I -B - "$ROOT/scripts/dirty-mem-contracts.json" <<'PY'
import json
import sys

path = sys.argv[1]
with open(path, encoding="utf-8") as f:
    c = json.load(f)


def want(cond, msg):
    if not cond:
        raise SystemExit("dirty-mem-contracts: FAIL %s" % msg)


want(c.get("schema") == "a2-dirty-mem-contracts-v1", "schema")
want(c.get("task") == "A2-2202", "task")
want(c.get("poison_fills") == ["0x00", "0xAA", "0x55"], "poison_fills")
want(c.get("fill_bytes") == {"0x00": "00", "0xAA": "AA", "0x55": "55"},
     "fill_bytes")
rb = c.get("recycled_bank", {})
want(rb.get("fixture") == "/dp", "recycled fixture")
want(rb.get("marker_bytes") == ["0xAA", "0x55"], "recycled markers")
want(rb.get("noinit_bytes") == 256 and rb.get("bss_bytes") == 512,
     "recycled probe sizes")
want(rb.get("bss_cleared_each_exec") is True and
     rb.get("same_bank_reuse_required") is True, "recycled invariants")
want(rb.get("sequence") == ["expect_boot", "fill_marker",
                            "expect_prev_marker", "repeat_expect"],
     "recycled sequence")
cp = c.get("cross_process_isolation", {})
want(cp.get("parent_mode") == "/dp iso2", "isolation parent mode")
want(cp.get("workers") == 2 and cp.get("worker_markers") == ["0xAA", "0x55"],
     "isolation workers")
want(cp.get("validate_loops") == 128 and cp.get("parent_marker_preserved") is True
     and cp.get("bss_and_noinit_isolated") is True, "isolation invariants")
rg = c.get("repeated_exec_green", {})
want(rg.get("programs") == ["/bin/ls", "/bin/lsx"], "green programs")
want(rg.get("commands") == ["-al /", "/bin"] and rg.get("repetitions") == 4,
     "green commands/repetitions")
want(rg.get("outputs_identical") is True, "green invariants")
want("SKIP never counts as PASS" in c.get("skip_policy", ""), "skip policy")
print("  contract %s: fills=%s recycled(n=%d/bss=%d) isolation(workers=%d markers=%s) green=%s x%d" %
      (c["schema"], ",".join(c["poison_fills"]), rb["noinit_bytes"],
       rb["bss_bytes"], cp["workers"], ",".join(cp["worker_markers"]),
       ",".join(rg["programs"]), rg["repetitions"]))
PY

echo "== noinit-dirty-mem: build dirty sim + sp =="
gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" \
    -o "$W/sim" os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c" \
    >"$W/sim-gcc.log" 2>&1 || { cat "$W/sim-gcc.log"; exit 1; }
"$L/mos-common-clang" -mcpu=mos65c02 -nostdlib \
    -T os/maux/direct/test/sp.ld -o "$W/sp.bin" os/maux/direct/test/sp.S

echo "== noinit-dirty-mem: build lsx.bin + ls.bin =="
make -C "$ROOT" -j"$(stage_jobs)" \
    "$ROOT/build/bin/maux-llvm/lsx.bin" \
    "$ROOT/build/bin/maux-llvm/ls.bin" >"$W/make-ls.log" 2>&1 ||
    { tail -40 "$W/make-ls.log"; exit 1; }
for b in ls lsx; do
    printf '  %s.bin %s B sha256=%s\n' "$b" \
        "$(stat -c %s "$ROOT/build/bin/maux-llvm/$b.bin")" \
        "$(sha256sum "$ROOT/build/bin/maux-llvm/$b.bin" | cut -d' ' -f1)"
    awk '$NF == ".noinit" {print "  map: " $0; exit}' \
        "$ROOT/build/bin/maux-llvm/$b.map"
done

echo "== noinit-dirty-mem: build negative-control fixture =="
MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Os \
    -Wl,-Map="$W/neg.map" -o "$W/neg.bin" \
    scripts/fixtures/noinit-dirty-mem/neg.c
printf '  neg.bin %s B sha256=%s\n' \
    "$(stat -c %s "$W/neg.bin")" \
    "$(sha256sum "$W/neg.bin" | cut -d' ' -f1)"
awk '$NF == ".bss" || $NF == ".noinit" || $NF == "bss_probe" ||
     $NF == "bug_counter" {print "  map: " $0}' "$W/neg.map"

MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Os \
    -Wl,-Map="$W/dp.map" -o "$W/dp.bin" \
    scripts/fixtures/noinit-dirty-mem/proc.c
printf '  dp.bin %s B sha256=%s\n' \
    "$(stat -c %s "$W/dp.bin")" \
    "$(sha256sum "$W/dp.bin" | cut -d' ' -f1)"
awk '$NF == ".bss" || $NF == ".noinit" || $NF == "bss_probe" ||
     $NF == "noinit_probe" {print "  map: " $0}' "$W/dp.map"

echo "== noinit-dirty-mem: stage direct card =="
BASE_IMG=""
for cand in "$ROOT/build/direct-test/direct.hdv" \
            "$ROOT/build/workstation-test/ws.hdv"; do
    if [ -f "$cand" ]; then BASE_IMG=$cand; break; fi
done
if [ -z "$BASE_IMG" ]; then
    scripts/build-direct-minix-image.sh --out "$W/base.hdv" \
        >"$W/build-image.log" 2>&1 ||
        { tail -30 "$W/build-image.log"; exit 1; }
    BASE_IMG="$W/base.hdv"
fi
echo "  base image: ${BASE_IMG#"$ROOT"/} ($(stat -c %s "$BASE_IMG") B)"
go build -o "$W/a2minix" ./cmd/a2minix
A2M="$W/a2minix"
cp "$BASE_IMG" "$W/card.hdv"
head -c 512 "$W/card.hdv" > "$W/boot.bin"
if ! "$A2M" ls "$W/card.hdv" /root >/dev/null 2>&1; then
    "$A2M" mkdir "$W/card.hdv" /root --mode 0755 >/dev/null
fi
for p in /bin/ls /bin/lsx /root/neg /dp; do
    "$A2M" rm "$W/card.hdv" "$p" >/dev/null 2>&1 || true
done
"$A2M" put "$W/card.hdv" "$ROOT/build/bin/maux-llvm/ls.bin" /bin/ls \
    --mode 0755 --gid 0x800 >/dev/null
"$A2M" put "$W/card.hdv" "$ROOT/build/bin/maux-llvm/lsx.bin" /bin/lsx \
    --mode 0755 --gid 0x800 >/dev/null
"$A2M" put "$W/card.hdv" "$W/neg.bin" /root/neg \
    --mode 0755 --gid 0x800 >/dev/null
"$A2M" put "$W/card.hdv" "$W/dp.bin" /dp \
    --mode 0755 --gid 0x800 >/dev/null

echo "== noinit-dirty-mem: run target matrix =="
python3 -I -B - "$W/sim" "$W/boot.bin" "$W/sp.bin" "$W/card.hdv" \
    "$A2M" "$W" "$ROOT/scripts/dirty-mem-contracts.json" <<'PY'
import concurrent.futures
import hashlib
import json
import os
import subprocess
import sys

SIM, BOOT, SP, CARD, A2M, W, CONTRACT = sys.argv[1:8]
FILLS = os.environ.get("A2_2207_FILLS",
                       "0x00,0xAA,0x55,alt,lfsr").split(",")
with open(CONTRACT, encoding="utf-8") as f:
    CONTRACTS = json.load(f)
PROC_FILLS = CONTRACTS["poison_fills"]
FILL_BYTES = CONTRACTS["fill_bytes"]
assert CONTRACTS["schema"] == "a2-dirty-mem-contracts-v1"
assert PROC_FILLS == ["0x00", "0xAA", "0x55"]
assert CONTRACTS["recycled_bank"]["fixture"] == "/dp"
assert CONTRACTS["recycled_bank"]["noinit_bytes"] == 256
assert CONTRACTS["recycled_bank"]["bss_bytes"] == 512
assert CONTRACTS["cross_process_isolation"]["workers"] == 2
assert CONTRACTS["cross_process_isolation"]["validate_loops"] == 128
assert CONTRACTS["repeated_exec_green"]["programs"] == ["/bin/ls", "/bin/lsx"]
CASES = [
    ("root", "/"),
    ("al-root", "-al /"),
    ("an-root", "-an /"),
    ("bin", "/bin"),
    ("one-bin", "-1 /bin"),
    ("dir-etc", "-d /etc"),
    ("missing", "/no/such/path"),
]
NEG_CMD = "/root/neg"


def norm(b):
    out = bytearray()
    for x in b:
        v = x & 0x7F
        if v == 0x0D:
            out.append(0x0A)
        elif 0x20 <= v < 0x7F or v in (0x09, 0x0A):
            out.append(v)
    return bytes(out)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def run_case(tag, fill, lines, extras=()):
    save = os.path.join(W, "save-%s-%s.hdv" % (tag, fill))
    args = [SIM, BOOT, SP, CARD, "--mockingboard", "--dirty-fill", fill,
            "--max", "500000000"]
    for i, line in enumerate(lines):
        # First line at the boot prompt; each later line a fixed 20M cycles
        # after the previous keys were typed, so one command runs to
        # completion before the next is queued (deterministic pacing).
        args += ["--on", "$" if i == 0 else "+20000000", line]
    args += ["--until", "END1", "--save", save]
    try:
        r = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=90)
        if r.returncode != 0:
            return {"error": "sim rc=%d: %s" %
                    (r.returncode, r.stderr.decode("latin-1")[-300:])}

        def cat(path):
            rr = subprocess.run([A2M, "cat", save, path],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                timeout=30)
            if rr.returncode != 0:
                raise RuntimeError("a2minix cat %s failed: %s" %
                                   (path, rr.stderr.decode("latin-1")[-200:]))
            return rr.stdout

        out = cat("/root/out")
        err = cat("/root/err")
        rcb = cat("/root/rc")
        extra = {name: cat("/root/" + name) for name in extras}
    except Exception as exc:
        lines_scr = [ln for ln in r.stdout.decode("latin-1").splitlines()
                     if ln.startswith("SCREEN") and ln[9:].strip()]
        return {"error": "%s; screen: %s" %
                (exc, " | ".join(lines_scr[-6:]))}
    finally:
        try:
            os.unlink(save)
        except OSError:
            pass
    try:
        rc = int(norm(rcb).decode("ascii").strip())
    except Exception:
        return {"error": "bad /root/rc bytes %r" % (rcb,)}
    return {"out": out, "err": err, "rc": rc, "extra": extra}


def single_lines(cmd):
    return [cmd + ' > /root/out 2> /root/err; echo $? > /root/rc\r',
            'echo E""ND1\r']


def run_raw(tag, fill, full, paths):
    save = os.path.join(W, "save-%s-%s.hdv" % (tag, fill))
    args = [SIM, BOOT, SP, CARD, "--mockingboard", "--dirty-fill", fill,
            "--max", "500000000", "--on", "$", full,
            "--until", "END1", "--save", save]
    stdout = b""
    files = {}
    try:
        r = subprocess.run(args, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=90)
        stdout = r.stdout
        if r.returncode != 0:
            return {"error": "sim rc=%d: %s" %
                    (r.returncode, r.stderr.decode("latin-1")[-300:])}
        for path in paths:
            rr = subprocess.run([A2M, "cat", save, path],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                timeout=30)
            if rr.returncode != 0:
                raise RuntimeError("a2minix cat %s failed: %s" %
                                   (path, rr.stderr.decode("latin-1")[-200:]))
            files[path] = rr.stdout
    except Exception as exc:
        lines = [ln for ln in stdout.decode("latin-1").splitlines()
                 if ln.startswith("SCREEN") and ln[9:].strip()]
        return {"error": "%s; screen: %s" %
                (exc, " | ".join(lines[-6:]))}
    finally:
        try:
            os.unlink(save)
        except OSError:
            pass
    return {"files": files}


tasks = [("neg", NEG_CMD)]
for prog in ("ls", "lsx"):
    for cid, arg in CASES:
        tasks.append(("%s-%s" % (prog, cid), "/bin/%s %s" % (prog, arg)))

# A2-2207: recycled process banks, repeated execs, cross-process isolation.
# A sequence is one boot with one --on line per step (the console line buffer
# stays far below its limit); every step but the last writes oN/eN/rN and the
# last writes the standard out/err/rc, so earlier steps stay comparable with
# single-run baselines and with each other byte for byte.
def seq_lines(*steps):
    lines = []
    for i, step in enumerate(steps):
        n = i + 1
        if n == len(steps):
            red = "> /root/out 2> /root/err; echo $? > /root/rc"
        else:
            red = "> /root/o%d 2> /root/e%d; echo $? > /root/r%d" % (n, n, n)
        lines.append("%s %s\r" % (step, red))
    lines.append('echo E""ND1\r')
    return lines


SEQ_TASKS = [
    ("seq-repeat-ls", ("/bin/ls -al /", "/bin/ls -al /", "/bin/ls -al /"),
     ("o1", "e1", "r1", "o2", "e2", "r2")),
    ("seq-cross-lsx-ls", ("/bin/lsx -al /", "/bin/ls -1 /bin",
                          "/bin/lsx -al /"),
     ("o1", "e1", "r1", "o2", "e2", "r2")),
    ("seq-recycle-neg", ("/bin/lsx -1 /bin", "/root/neg"),
     ("o1", "e1", "r1")),
    ("seq-neg-neg", ("/root/neg", "/root/neg"), ("o1", "e1", "r1")),
]
key_cmd = dict(tasks)
key_cmd.update({tag: " | ".join(steps) for tag, steps, _ in SEQ_TASKS})
key_lines = {tag: single_lines(cmd) for tag, cmd in tasks}
key_lines.update({tag: seq_lines(*steps) for tag, steps, _ in SEQ_TASKS})
key_extras = {tag: extras for tag, _, extras in SEQ_TASKS}
all_tags = [tag for tag, _ in tasks] + [tag for tag, _, _ in SEQ_TASKS]
ONLY = os.environ.get("A2_2207_ONLY", "")
if ONLY:
    all_tags = [t for t in all_tags if t in ONLY.split(",")]
    FILLS[:] = [f for f in FILLS if f in os.environ.get("A2_2207_FILLS", "").split(",")] or FILLS
work = [(tag, fill) for tag in all_tags for fill in FILLS]
results = {}
workers = min(8, os.cpu_count() or 1)
with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
    futs = {ex.submit(run_case, tag, fill, key_lines[tag],
                      key_extras.get(tag, ())): (tag, fill)
            for tag, fill in work}
    for fut in concurrent.futures.as_completed(futs):
        results[futs[fut]] = fut.result()

checks = 0
failures = []


def check(ok, what):
    global checks
    checks += 1
    if ok:
        print("  ok   %s" % what)
    else:
        failures.append(what)
        print("  FAIL %s" % what)


print("  commands (fills=%s):" % ",".join(FILLS))
for tag in all_tags:
    print("    %-16s %s" % (tag, key_cmd[tag]))
print("  %-10s %-5s %-4s %6s %-16s %6s %-16s" %
      ("tag", "fill", "exit", "outB", "out_sha256", "errB", "err_sha256"))
for tag in all_tags:
    for fill in FILLS:
        r = results[(tag, fill)]
        if "error" in r:
            print("  %-10s %-5s ERROR %s" % (tag, fill, r["error"]))
            check(False, "%s fill=%s: %s" % (tag, fill, r["error"]))
            continue
        print("  %-10s %-5s %-4d %6d %s %6d %s" %
              (tag, fill, r["rc"], len(r["out"]), sha(r["out"]),
               len(r["err"]), sha(r["err"])))

neg = {} if ONLY else {f: results[("neg", f)] for f in FILLS}
if neg and all("error" not in r for r in neg.values()):
    check(neg["0x00"]["rc"] == 0 and norm(neg["0x00"]["out"]) ==
          b"NOINIT-NEG PASS\n" and norm(neg["0x00"]["err"]) == b"",
          "negative control passes under 0x00 fill")
    for fill in ("0xAA", "0x55", "alt", "lfsr"):
        r = neg[fill]
        en = norm(r["err"])
        check(r["rc"] == 1 and r["out"] == b"" and
              b"NOINIT-NEG FAIL: .noinit dirty 0x" in en and
              b"0x0000" not in en and b".bss not cleared" not in en,
              "negative control fails loudly under %s (.noinit dirty, .bss clean)"
              % fill)
    check(b"0xAAAA" in norm(neg["0xAA"]["err"]),
          "negative control reports exact 0xAA poison (0xAAAA)")
    check(b"0x5555" in norm(neg["0x55"]["err"]),
          "negative control reports exact 0x55 poison (0x5555)")

for prog in (() if ONLY else ("ls", "lsx")):
    for cid, arg in CASES:
        tag = "%s-%s" % (prog, cid)
        rows = {f: results[(tag, f)] for f in FILLS}
        if any("error" in r for r in rows.values()):
            continue
        base = rows["0x00"]
        same = all(r["out"] == base["out"] and r["err"] == base["err"] and
                   r["rc"] == base["rc"] for r in rows.values())
        check(same, "%s %s: stdout/stderr/exit byte-identical across %d fills"
              % (prog, arg, len(FILLS)))
        if cid == "missing":
            check(base["rc"] == 1 and base["out"] == b"" and
                  base["err"] != b"",
                  "%s missing path: exit=1, empty stdout, stderr diagnostic"
                  % prog)
        else:
            check(base["rc"] == 0 and base["out"] != b"",
                  "%s %s: green (exit=0, non-empty stdout)" % (prog, arg))

# A2-2207: recycled banks / repeated execs / cross-process isolation.
def trio(r, n):
    try:
        rc = int(norm(r["extra"]["r%d" % n]).decode("ascii").strip())
    except Exception:
        rc = None
    return (r["extra"]["o%d" % n], r["extra"]["e%d" % n], rc)


def last_trio(r):
    return (r["out"], r["err"], r["rc"])


def neg_ok(out, err, rc):
    en = norm(err)
    if rc == 2 or b".bss not cleared" in en:
        return False
    if rc == 1:
        return out == b"" and b"NOINIT-NEG FAIL: .noinit dirty 0x" in en
    if rc == 0:
        return norm(out) == b"NOINIT-NEG PASS\n" and en == b""
    return False


def single_trio(tag, fill):
    r = results.get((tag, fill))
    if r is None or "error" in r:
        return None
    return (r["out"], r["err"], r["rc"])


for tag, _, _ in SEQ_TASKS:
    if tag not in all_tags:
        continue
    rows = {f: results[(tag, f)] for f in FILLS}
    errs = [f for f in FILLS if "error" in rows[f]]
    for f in errs:
        check(False, "%s fill=%s: %s" % (tag, f, rows[f]["error"]))
    if errs:
        continue
    if tag == "seq-repeat-ls":
        for f in FILLS:
            r = rows[f]
            check(trio(r, 1) == trio(r, 2) == last_trio(r),
                  "seq-repeat-ls fill=%s: three repeated execs byte-identical"
                  % f)
        t1 = {f: trio(rows[f], 1) for f in FILLS}
        check(all(t1[f] == t1["0x00"] for f in FILLS),
              "seq-repeat-ls: recycled ls output stable across %d fills"
              % len(FILLS))
        base = single_trio("ls-al-root", "0x00")
        check(base is None or t1["0x00"] == base,
              "seq-repeat-ls: recycled runs match the single-run ls -al / "
              "baseline")
    elif tag == "seq-cross-lsx-ls":
        for f in FILLS:
            r = rows[f]
            check(trio(r, 1) == last_trio(r),
                  "seq-cross fill=%s: lsx run before/after ls byte-identical"
                  % f)
        for n, what in ((1, "lsx"), (2, "ls")):
            check(all(trio(rows[f], n) == trio(rows["0x00"], n)
                      for f in FILLS),
                  "seq-cross: interleaved %s output stable across %d fills"
                  % (what, len(FILLS)))
        b1 = single_trio("lsx-al-root", "0x00")
        b2 = single_trio("ls-one-bin", "0x00")
        check(b1 is None or trio(rows["0x00"], 1) == b1,
              "seq-cross: interleaved lsx matches its single-run baseline")
        check(b2 is None or trio(rows["0x00"], 2) == b2,
              "seq-cross: interleaved ls matches its single-run baseline")
    elif tag == "seq-recycle-neg":
        b = single_trio("lsx-one-bin", "0x00")
        for f in FILLS:
            r = rows[f]
            check(b is None or trio(r, 1) == b,
                  "seq-recycle-neg fill=%s: lsx step matches single-run "
                  "baseline" % f)
            check(neg_ok(r["out"], r["err"], r["rc"]),
                  "seq-recycle-neg fill=%s: neg after a sibling is well-formed "
                  "(rc=%d, .bss clean)" % (f, r["rc"]))
    elif tag == "seq-neg-neg":
        for f, pat in (("0xAA", b"0xAAAA"), ("0x55", b"0x5555")):
            if f not in FILLS:
                continue
            r = rows[f]
            try:
                rc1 = int(norm(r["extra"]["r1"]).decode("ascii").strip())
            except Exception:
                rc1 = -1
            check(rc1 == 1 and pat in norm(r["extra"]["e1"]),
                  "seq-neg-neg %s: first neg sees the fresh %s poison "
                  "(rc=%d err=%r)" % (f, pat.decode("ascii"), rc1,
                                      norm(r["extra"]["e1"])[:44]))
        for f in FILLS:
            r = rows[f]
            try:
                rc1 = int(norm(r["extra"]["r1"]).decode("ascii").strip())
            except Exception:
                rc1 = -1
            check(neg_ok(r["extra"]["o1"], r["extra"]["e1"], rc1),
                  "seq-neg-neg fill=%s: first neg run well-formed (rc=%d)"
                  % (f, rc1))
            check(neg_ok(r["out"], r["err"], r["rc"]),
                  "seq-neg-neg fill=%s: repeated neg run well-formed (rc=%d)"
                  % (f, r["rc"]))

for tag in all_tags:
    print("  summary %-16s %s" % (tag, "ERROR" if any(
        "error" in results[(tag, f)] for f in FILLS) else "ok"))


def other_marker(fill):
    return "55" if FILL_BYTES[fill] != "55" else "AA"


proc_tasks = []
for fill in PROC_FILLS:
    fm = FILL_BYTES[fill]
    om = other_marker(fill)
    recycle = ("%s expect %s; echo $? >/r1; %s fill %s %s; "
               "echo $? >/r2; %s expect %s; echo $? >/r3; "
               "echo E\"\"ND1\r") % ("/dp", fm, "/dp", fm, om, "/dp", om)
    proc_tasks.append(("recycle", fill, recycle,
                       ["/r1", "/r2", "/r3"]))
    repeat = ("%s fill %s %s; echo $? >/r1; %s expect %s; "
              "echo $? >/r2; %s expect %s; echo $? >/r3; "
              "echo E\"\"ND1\r") % ("/dp", fm, om, "/dp", om, "/dp", om)
    proc_tasks.append(("repeat", fill, repeat,
                       ["/r1", "/r2", "/r3"]))
    iso2 = ("%s iso2 %s >/root/out 2>/root/err; echo $? >/root/rc; "
            "echo E\"\"ND1\r") % ("/dp", fm)
    proc_tasks.append(("iso2", fill, iso2,
                       ["/root/out", "/root/err", "/root/rc"]))
    for prog, ptag in (("/bin/ls", "ls-repeat"), ("/bin/lsx", "lsx-repeat")):
        green = ("%s -al / >/root/o1; %s -al / >/root/o2; %s /bin >/root/o3; "
                 "%s -al / >/root/o4; echo E\"\"ND1\r") % (
                     prog, prog, prog, prog)
        proc_tasks.append((ptag, fill, green,
                           ["/root/o1", "/root/o2", "/root/o3", "/root/o4"]))
for tag, fill, full, _ in proc_tasks:
    if len(full) > 127:
        raise SystemExit("proc task %s/%s too long (%d bytes)" %
                         (tag, fill, len(full)))

proc_results = {}
with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
    futs = {ex.submit(run_raw, tag, fill, full, paths): (tag, fill)
            for tag, fill, full, paths in proc_tasks}
    for fut in concurrent.futures.as_completed(futs):
        proc_results[futs[fut]] = fut.result()

print("  extended dirty-memory contracts (poison fills=%s):" %
      ",".join(PROC_FILLS))
for fill in PROC_FILLS:
    for tag in ("recycle", "repeat", "iso2", "ls-repeat", "lsx-repeat"):
        r = proc_results[(tag, fill)]
        if "error" in r:
            print("    %-10s %-4s ERROR %s" % (tag, fill, r["error"]))
        elif tag in ("recycle", "repeat"):
            print("    %-10s %-4s rcs=%s" % (
                tag, fill, [norm(r["files"][p]).decode("ascii").strip()
                            for p in ("/r1", "/r2", "/r3")]))
        elif tag == "iso2":
            print("    %-10s %-4s rc=%s out=%r err=%r" % (
                tag, fill, norm(r["files"]["/root/rc"]).decode("ascii").strip(),
                r["files"]["/root/out"], r["files"]["/root/err"]))
        else:
            print("    %-10s %-4s sizes=%s" % (
                tag, fill, [len(r["files"][p]) for p in
                            ("/root/o1", "/root/o2", "/root/o3", "/root/o4")]))

for fill in PROC_FILLS:
    fm = FILL_BYTES[fill]
    om = other_marker(fill)
    r = proc_results[("recycle", fill)]
    if "error" in r:
        check(False, "recycle fill=%s: %s" % (fill, r["error"]))
    else:
        rcs = [int(norm(r["files"][p]).decode("ascii").strip())
               for p in ("/r1", "/r2", "/r3")]
        check(rcs[0] == 0, "dp boot poison %s: fresh process sees initial "
              ".noinit marker" % fill)
        check(rcs[1] == 0, "dp fill %s->%s succeeds with clean .bss"
              % (fm, om))
        check(rcs[2] == 0, "dp recycled process bank retains previous "
              "marker %s (fill=%s)" % (om, fill))
    r = proc_results[("repeat", fill)]
    if "error" in r:
        check(False, "repeat fill=%s: %s" % (fill, r["error"]))
    else:
        rcs = [int(norm(r["files"][p]).decode("ascii").strip())
               for p in ("/r1", "/r2", "/r3")]
        check(rcs[0] == 0 and rcs[1] == 0 and rcs[2] == 0,
              "dp repeated execs reuse recycled bank and clear .bss "
              "(fill=%s, rcs=%s)" % (fill, rcs))
    r = proc_results[("iso2", fill)]
    if "error" in r:
        check(False, "iso2 fill=%s: %s" % (fill, r["error"]))
    else:
        rc = int(norm(r["files"]["/root/rc"]).decode("ascii").strip())
        out = r["files"]["/root/out"]
        err = r["files"]["/root/err"]
        check(rc == 0 and err == b"" and norm(out) ==
              b"DIRTYPROC ISO2 PASS\n",
              "cross-process isolation: 0xAA and 0x55 children isolated; "
              "parent bank preserved (fill=%s rc=%d)" % (fill, rc))

iso_outputs = [proc_results[("iso2", fill)].get("files", {}).get(
    "/root/out") for fill in PROC_FILLS]
if all(x is not None for x in iso_outputs):
    check(len(set(iso_outputs)) == 1,
          "iso2 stdout byte-identical across poison fills")

for prog, ptag in (("/bin/ls", "ls-repeat"), ("/bin/lsx", "lsx-repeat")):
    per_fill = {}
    for fill in PROC_FILLS:
        r = proc_results[(ptag, fill)]
        if "error" in r:
            check(False, "%s fill=%s: %s" % (ptag, fill, r["error"]))
            continue
        o1, o2, o3, o4 = [r["files"][p] for p in
                          ("/root/o1", "/root/o2", "/root/o3", "/root/o4")]
        check(len(o1) > 0 and o1 == o2 == o4,
              "%s -al / repeated execs byte-identical after /bin reuse "
              "(fill=%s)" % (prog, fill))
        check(len(o3) > 0, "%s /bin green during repeated execs (fill=%s)"
              % (prog, fill))
        per_fill[fill] = (o1, o3)
    if len(per_fill) == len(PROC_FILLS):
        base = per_fill[PROC_FILLS[0]]
        check(all(v == base for v in per_fill.values()),
              "%s repeated outputs byte-identical across poison fills"
              % prog)

if failures:
    print("test-noinit-dirty-mem: FAIL (checks=%d failures=%d)" %
          (checks, len(failures)))
    for f in failures:
        print("  - %s" % f)
    sys.exit(1)
print("test-noinit-dirty-mem: PASS (checks=%d runs=%d fills=%d)" %
      (checks, len(work) + len(proc_tasks), len(FILLS)))
PY
