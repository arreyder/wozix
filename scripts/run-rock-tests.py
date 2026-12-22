#!/usr/bin/env python3
"""Parallel runner for the pre-built ROCK/Ephyra test binaries (A2-3167).

`scripts/test-trunk-ci.sh` builds every test binary uncapped with:

    cargo test --locked --offline --manifest-path tests/ephyra/Cargo.toml \
        --no-run --message-format=json > rock-test-binaries.jsonl

That cargo invocation is the only compilation; this helper reads the JSON
artifact stream and executes every `profile.test` executable concurrently
(one subprocess per binary, each inheriting the shell's `ulimit -v 4194304`
and `A2_EPHYRA_FORCE_GIT_FALLBACK=1` environment).  Per-binary stdout/stderr
is captured and emitted atomically as each binary finishes so parallel runs
never interleave lines, and a single failure makes the whole run exit 1.

This preserves cargo's semantics: no test arguments/filters are added, doc
tests are run separately by `cargo test --doc`, and every discovered test
binary must exit zero.  No test result is treated as a pass unless cargo
actually emitted an executable for the target and the binary exited 0.
"""
import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

RESULT_RE = re.compile(
    r"test result: (?P<status>\w+)\. (?P<passed>\d+) passed; "
    r"(?P<failed>\d+) failed; (?P<ignored>\d+) ignored;"
)


def load_binaries(artifacts_file):
    """Return the ordered, de-duplicated test executables from cargo JSON."""
    binaries = []
    seen = set()
    with open(artifacts_file, encoding="utf-8") as fh:
        for lineno, line in enumerate(fh, 1):
            if not line.strip():
                continue
            try:
                msg = json.loads(line)
            except json.JSONDecodeError as exc:
                sys.stderr.write(
                    "run-rock-tests: invalid cargo JSON at %s:%d: %s\n"
                    % (artifacts_file, lineno, exc)
                )
                raise SystemExit(2)
            if msg.get("reason") != "compiler-artifact":
                continue
            profile = msg.get("profile") or {}
            if profile.get("test") is not True:
                continue
            exe = msg.get("executable")
            if not exe:
                continue
            exe = os.path.realpath(exe)
            if exe in seen:
                continue
            seen.add(exe)
            target = msg.get("target") or {}
            binaries.append(
                {
                    "name": target.get("name") or Path(exe).name,
                    "kind": ",".join(target.get("kind") or []),
                    "src": target.get("src_path") or "",
                    "exe": exe,
                }
            )
    return binaries


def run_binary(item, manifest_dir):
    t0 = time.monotonic()
    proc = subprocess.run(
        [item["exe"]],
        cwd=manifest_dir,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        errors="replace",
    )
    wall = time.monotonic() - t0
    passed = failed = ignored = 0
    statuses = []
    for match in RESULT_RE.finditer(proc.stdout):
        statuses.append(match.group("status"))
        passed += int(match.group("passed"))
        failed += int(match.group("failed"))
        ignored += int(match.group("ignored"))
    bad = proc.returncode != 0 or failed != 0 or any(
        status != "ok" for status in statuses
    )
    return {
        **item,
        "rc": proc.returncode,
        "output": proc.stdout,
        "passed": passed,
        "failed": failed,
        "ignored": ignored,
        "bad": bad,
        "wall": wall,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--manifest-path", required=True,
                        help="path to tests/ephyra/Cargo.toml")
    parser.add_argument("--artifacts-file", required=True,
                        help="cargo --message-format=json output from --no-run")
    parser.add_argument("--jobs", required=True, type=int,
                        help="parallel test binaries (must be >= 1)")
    args = parser.parse_args(argv)
    if args.jobs < 1:
        parser.error("--jobs must be >= 1")

    manifest = Path(args.manifest_path).resolve()
    if manifest.is_file():
        manifest_dir = manifest.parent
    else:
        manifest_dir = manifest
    if not (manifest_dir / "Cargo.toml").is_file():
        print("run-rock-tests: no Cargo.toml at %s" % manifest_dir,
              file=sys.stderr)
        return 2

    binaries = load_binaries(args.artifacts_file)
    if not binaries:
        print("run-rock-tests: no test binaries found in %s"
              % args.artifacts_file, file=sys.stderr)
        return 2

    print(
        "rock-parallel: running %d pre-built test binaries with %d jobs"
        % (len(binaries), args.jobs),
        flush=True,
    )
    t0 = time.monotonic()
    totals = {"passed": 0, "failed": 0, "ignored": 0, "bad": 0}
    failures = []
    with concurrent.futures.ThreadPoolExecutor(
        max_workers=args.jobs
    ) as pool:
        futures = [
            pool.submit(run_binary, item, str(manifest_dir))
            for item in binaries
        ]
        for future in concurrent.futures.as_completed(futures):
            result = future.result()
            print(
                "Running %s (%s) [rc=%d, %.2fs]"
                % (result["name"], result["src"] or result["kind"],
                   result["rc"], result["wall"]),
                flush=True,
            )
            if result["output"]:
                sys.stdout.write(result["output"])
                if not result["output"].endswith("\n"):
                    sys.stdout.write("\n")
                sys.stdout.flush()
            totals["passed"] += result["passed"]
            totals["failed"] += result["failed"]
            totals["ignored"] += result["ignored"]
            if result["bad"]:
                totals["bad"] += 1
                failures.append(result["name"])

    wall = time.monotonic() - t0
    print(
        "rock-parallel: binaries=%d passed=%d failed=%d ignored=%d "
        "bad_binaries=%d jobs=%d wall=%.1fs"
        % (len(binaries), totals["passed"], totals["failed"],
           totals["ignored"], totals["bad"], args.jobs, wall)
    )
    if failures:
        print("rock-parallel: FAIL (%s)" % ", ".join(sorted(failures)),
              file=sys.stderr)
        return 1
    print("rock-parallel: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
