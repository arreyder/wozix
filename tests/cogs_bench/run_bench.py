#!/usr/bin/env python3
"""A2-4166 (gh#76): deterministic HOST + 65C02-BUILD CoGS concurrency bench.

Runs the shared-workload mock-transport benchmark for sync, Variant B direct
event loop, and cooperative fibers (shipped pthread.c + pthread_wait.c under
PTHREAD_HOST_SIM) in plain C and ASan+UBSan builds, 5 repeated trials per
scenario; then compiles the three standalone LLVM-MOS -Oz guest size fixtures
(sync, event_loop, fiber linking libmaux_wait.a) with maps and runs
scripts/check-tool-stack.py on each. Emits a combined machine-readable JSON
and human summary. HOST + 65C02 compile-only: no MAME, hardware, or card.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BENCH_DIR = ROOT / "tests/cogs_bench"
LIBS = ROOT / "build/sdk/maux"
VARIANT_MACRO = {"sync": 0, "event_loop": 1, "fiber": 2}
WAITLIB = LIBS / "libmaux_wait.a"


def run(cmd, *, cwd=ROOT, env=None, timeout=240):
    return subprocess.run([str(x) for x in cmd], cwd=str(cwd), env=env,
                          capture_output=True, text=True, timeout=timeout)


def ensure_sdk():
    missing = [p for p in (LIBS / "libmaux.a", LIBS / "crt0.o", WAITLIB)
               if not p.exists()]
    if not missing:
        return
    raw_jobs = os.environ.get("A2_MAKE_JOBS", "4")
    try:
        jobs = int(raw_jobs)
    except ValueError:
        jobs = 4
    if jobs < 1:
        jobs = 4
    jobs = str(jobs)
    r = run(["make", "-C", str(ROOT), f"-j{jobs}", f"A2_MAKE_JOBS={jobs}",
             "maux-sdk", WAITLIB], timeout=600)
    if r.returncode:
        sys.stderr.write(r.stdout[-2000:] + r.stderr[-2000:])
        raise SystemExit("SDK build failed")


def compile_host(out, asan):
    cc = os.environ.get("CC") or shutil.which("cc") or "gcc"
    flags = ["-std=gnu99", "-Wall", "-Wextra", "-Werror", "-DPTHREAD_HOST_SIM",
             "-I", ROOT / "sdk/maux/include", "-I", BENCH_DIR]
    if asan:
        flags += ["-O1", "-g", "-fsanitize=address,undefined",
                  "-fno-sanitize-recover=undefined"]
    else:
        flags += ["-O2"]
    srcs = [BENCH_DIR / "host_bench.c",
            ROOT / "sdk/maux/common/cogs_async.c",
            ROOT / "sdk/maux/common/pthread.c",
            ROOT / "sdk/maux/common/pthread_wait.c"]
    wraps = ["-Wl,--wrap=malloc", "-Wl,--wrap=calloc",
             "-Wl,--wrap=realloc", "-Wl,--wrap=free"]
    r = run([cc, *flags, *srcs, *wraps, "-o", out])
    if r.returncode:
        sys.stderr.write("HOST compile failed:\n" + r.stdout[-2000:] +
                         r.stderr[-4000:])
        raise SystemExit(1)


def run_host(exe, out_json, asan, log_path):
    env = os.environ.copy()
    if asan:
        env["ASAN_OPTIONS"] = "detect_leaks=1:detect_stack_use_after_return=0"
        env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    r = run([exe, "--json", out_json], env=env, timeout=120)
    log_path.write_text(r.stdout + "\n--- stderr ---\n" + r.stderr)
    if r.returncode:
        sys.stderr.write(f"HOST {'asan' if asan else 'plain'} run failed rc={r.returncode}\n")
        sys.stderr.write(r.stdout[-3000:] + "\n" + r.stderr[-3000:])
        raise SystemExit(1)
    try:
        data = json.loads(Path(out_json).read_text())
    except Exception as e:
        raise SystemExit(f"invalid host JSON: {e}")
    failures = data.get("summary", {}).get("failures")
    if failures != 0:
        raise SystemExit(f"host {'asan' if asan else 'plain'} reported failures={failures}")
    for scen in data["scenarios"]:
        for name, v in scen["variants"].items():
            if not v.get("functional_pass") or not v.get("deterministic"):
                raise SystemExit(f"host check failed: {scen['name']}/{name}")
    if asan:
        # The makecontext warning is expected on Linux; any sanitizer diagnostic
        # (AddressSanitizer/UBSan/LSan error/leak/runtime) fails the gate.
        bad = []
        for line in r.stderr.splitlines():
            if re.search(r"(AddressSanitizer|LeakSanitizer|runtime error:|SUMMARY:)", line):
                bad.append(line)
        if bad:
            raise SystemExit("ASan/UBSan diagnostics:\n" + "\n".join(bad))
        return data, bad
    if r.stderr.strip():
        raise SystemExit("plain host run wrote stderr:\n" + r.stderr[-2000:])
    return data, []


def parse_map_sections(map_path):
    want = {".maux_entry", ".text", ".rodata", ".data", ".bss", ".noinit"}
    sizes = {}
    pat = re.compile(r"^\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+(\d+)\s+(\.\S+)\s*$")
    for line in Path(map_path).read_text().splitlines():
        m = pat.match(line)
        if m and m.group(5) in want:
            sizes[m.group(5)[1:]] = int(m.group(3), 16)
    missing = want - {f".{k}" for k in sizes}
    if missing:
        raise SystemExit(f"{map_path}: missing sections {sorted(missing)}")
    return sizes


def parse_nm_symbols(elf):
    nm = ROOT / "toolchains/.install/llvm-mos-repaired/bin/llvm-nm"
    r = run([nm, elf])
    if r.returncode:
        raise SystemExit(f"llvm-nm failed for {elf}: {r.stderr}")
    syms = {}
    for line in r.stdout.splitlines():
        p = line.split()
        if len(p) == 3 and p[2] in ("__heap_start", "__bss_end", "__stack",
                                    "__maux_image_end", "__maux_data"):
            syms[p[2]] = int(p[0], 16)
    for need in ("__heap_start", "__stack"):
        if need not in syms:
            raise SystemExit(f"{elf}: missing {need}")
    return syms


def build_guest_artifacts(td):
    ensure_sdk()
    guest = {}
    for name, macro in VARIANT_MACRO.items():
        out_bin = td / f"{name}.bin"
        map_path = td / f"{name}.map"
        env = os.environ.copy()
        env["MAUX_NOSTDIO"] = "1"
        cmd = [ROOT / "sdk/maux/bin/mos-maux-clang", "-Oz",
               f"-DBENCH_VARIANT={macro}",
               f"-Wl,-Map={map_path}", "-o", out_bin,
               BENCH_DIR / "guest_bench.c"]
        if name == "fiber":
            cmd.append(WAITLIB)
        r = run(cmd, env=env, timeout=180)
        if r.returncode:
            sys.stderr.write(f"guest {name} compile failed:\n" + r.stdout[-2000:] +
                             r.stderr[-4000:])
            raise SystemExit(1)
        elf = Path(str(out_bin) + ".elf")
        sizes = parse_map_sections(map_path)
        syms = parse_nm_symbols(elf)
        stack = run(["python3", "-I", "-B",
                     ROOT / "scripts/check-tool-stack.py", elf])
        if stack.returncode:
            sys.stderr.write(f"guest {name} check-tool-stack failed:\n" +
                             stack.stdout + stack.stderr)
            raise SystemExit(1)
        m = re.search(r"tightest:\s+\S+\s+frame\s+(\d+)\s+\(([^)]+)\)\s+in room\s+(\d+),\s+(\d+) to spare", stack.stdout)
        if not m:
            raise SystemExit(f"guest {name}: cannot parse check-tool-stack output:\n{stack.stdout}")
        image_bytes = out_bin.stat().st_size
        guest[name] = {
            "variant": name,
            "compiler": "sdk/maux/bin/mos-maux-clang",
            "flags": "-Oz -mcpu=mos65c02" + (" (links libmaux_wait.a)" if name == "fiber" else ""),
            "guest_bin": out_bin.name,
            "image_size_bytes": image_bytes,
            "sections": {
                "text": sizes["text"],
                "rodata": sizes["rodata"],
                "data": sizes["data"],
                "bss": sizes["bss"],
                "noinit": sizes["noinit"],
                "maux_entry": sizes["maux_entry"],
            },
            "symbols": {
                "__heap_start": syms["__heap_start"],
                "__heap_start_hex": f"${syms['__heap_start']:04X}",
                "__bss_end": syms.get("__bss_end"),
                "__bss_end_hex": f"${syms['__bss_end']:04X}" if "__bss_end" in syms else None,
                "__maux_image_end": syms.get("__maux_image_end"),
                "__stack": syms["__stack"],
                "__stack_hex": f"${syms['__stack']:04X}",
            },
            "static_ram_end_bytes": syms["__heap_start"] - 0x0800,
            "be00_headroom_bytes": 0xBE00 - syms["__heap_start"],
            "stack": {
                "pass": True,
                "frame_bytes": int(m.group(1)),
                "frame_function": m.group(2),
                "room_bytes": int(m.group(3)),
                "spare_bytes": int(m.group(4)),
            },
        }
    ev = guest["event_loop"]
    fib = guest["fiber"]
    guest["delta_fiber_vs_event_loop"] = {
        "text": fib["sections"]["text"] - ev["sections"]["text"],
        "rodata": fib["sections"]["rodata"] - ev["sections"]["rodata"],
        "data": fib["sections"]["data"] - ev["sections"]["data"],
        "bss": fib["sections"]["bss"] - ev["sections"]["bss"],
        "image_size_bytes": fib["image_size_bytes"] - ev["image_size_bytes"],
        "static_ram_end_bytes": fib["static_ram_end_bytes"] - ev["static_ram_end_bytes"],
        "be00_headroom_bytes": fib["be00_headroom_bytes"] - ev["be00_headroom_bytes"],
        "frame_bytes": fib["stack"]["frame_bytes"] - ev["stack"]["frame_bytes"],
    }
    return guest


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", default="/tmp/wozix-4166-cogs-bench.json")
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="a2-4166-cogs-bench-") as td_s:
        td = Path(td_s)
        log_dir = td / "logs"
        log_dir.mkdir()
        plain_exe = td / "host_bench_plain"
        asan_exe = td / "host_bench_asan"
        compile_host(plain_exe, asan=False)
        compile_host(asan_exe, asan=True)
        plain_json = td / "host_plain.json"
        asan_json = td / "host_asan.json"
        plain, _ = run_host(plain_exe, plain_json, False,
                            log_dir / "plain.log")
        asan, asan_bad = run_host(asan_exe, asan_json, True,
                                  log_dir / "asan.log")
        deterministic_match = (plain == asan)
        if not deterministic_match:
            # Determinism must hold between plain and sanitized builds.
            raise SystemExit("plain vs ASan host JSON mismatch")
        guest = build_guest_artifacts(td)
        combined = {
            "schema": "a2-cogs-bench-v2",
            "task": "A2-4166",
            "issue": "gh#76",
            "payload_bytes": 4096,
            "chunk_bytes": 128,
            "trials": 5,
            "host": plain,
            "asan_ubsan": {
                "pass": True,
                "leak_sanitizer": "ASan+LSan detect_leaks=1 + UBSan halt_on_error=1",
                "diagnostics": asan_bad,
                "plain_asan_deterministic_match": True,
            },
            "guest_65c02": {
                "evidence_class": "65C02-BUILD (LLVM-MOS -Oz compile/map/check-tool-stack only; no MAME/hardware run)",
                "variants": guest,
            },
            "summary": {
                "host_scenarios": 9,
                "host_variants": 3,
                "host_trials_each": 5,
                "plain_pass": True,
                "asan_ubsan_pass": True,
                "leak_checks_pass": True,
                "guest_builds_pass": True,
                "recommended": "event_loop",
            },
        }
        Path(args.json).write_text(json.dumps(combined, indent=2) + "\n")

        # Human summary of key decision-table metrics.
        print("A2-4166 HOST 65C02-BUILD cogs concurrency bench: PASS")
        print("host plain + ASan/UBSan PASS (deterministic match; 5 trials/scenario; payload 4096 B, chunk 128 B)")
        print(f"{'scenario':<24} {'variant':<10} {'ticks':>5} {'xfer_Bps':>9} "
              f"{'ctl_n':>5} {'p50':>4} {'p95':>4} {'max':>4} {'blk':>4} {'outcome':<16}")
        for scen in plain["scenarios"]:
            for vname in ("sync", "event_loop", "fiber"):
                v = scen["variants"][vname]
                it = v["interactive"]
                print(f"{scen['name']:<24} {vname:<10} {v['sim_ticks']:>5} "
                      f"{v['throughput_bytes_per_sec']:>9.1f} {it['sample_count']:>5} "
                      f"{str(it['p50_ticks']):>4} {str(it['p95_ticks']):>4} "
                      f"{str(it['max_ticks']):>4} {str(it['blocks_interactive']):>4} "
                      f"{v['outcome']:<16} PASS")
        print("\n65C02-BUILD (LLVM-MOS -Oz, real 65C02 bytes; no /bin or kernel bytes):")
        print(f"{'variant':<10} {'image':>6} {'text':>6} {'rodata':>6} {'bss':>6} "
              f"{'heap_end':>8} {'BE00_free':>9} {'frame':>5} {'stack_spare':>11}")
        for name in ("sync", "event_loop", "fiber"):
            g = guest[name]
            print(f"{name:<10} {g['image_size_bytes']:>6} {g['sections']['text']:>6} "
                  f"{g['sections']['rodata']:>6} {g['sections']['bss']:>6} "
                  f"{g['symbols']['__heap_start_hex']:>8} {g['be00_headroom_bytes']:>9} "
                  f"{g['stack']['frame_bytes']:>5} {g['stack']['spare_bytes']:>11} PASS")
        d = guest["delta_fiber_vs_event_loop"]
        print(f"fiber vs event_loop: text{d['text']:+d} B, bss{d['bss']:+d} B, "
              f"image{d['image_size_bytes']:+d} B, BE00_headroom{d['be00_headroom_bytes']:+d} B, "
              f"frame{d['frame_bytes']:+d} B")
        print(f"JSON: {args.json}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
