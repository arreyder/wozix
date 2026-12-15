#!/usr/bin/env python3
"""Structural check of the repo-root `.ci.yml` (A2-1140).

Stdlib only (no PyYAML), so it runs in any CI image. It asserts the
ci v3 wiring the ROCK gate needs, without touching the live
instance:

* the ROCK steps run in `apple2-lab:dev` and pass
  `--manifest-path tests/ephyra/Cargo.toml`,
* Tier 1 carries the ABI / `>=512 B` flat-reserve / stack gates, the
  explicit `tests/ephyra/campaign-manifest.json` check and the
  `cargo test` smoke with the `CARGO_HOME` cache,
* Tier 3 runs `a2-ephyra campaign --cases 300` on the nightly cron and
  leaves `--failure-ticket-dir` tickets,
* a `when: status: [failure]` step emits the A2-1111-schema ticket into
  `coordination/ci-failures/` via `tests/ephyra/scripts/ci-failure-ticket.py`,
* the stale `--emit-failure-ticket` flag (the A2-1111 pre-A2-1110 draft)
  never comes back.

Usage:
    python3 -I -B tests/ephyra/scripts/check-ci-pipeline.py [PATH]
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve()
DEFAULT = HERE.parent.parent.parent.parent / ".ci.yml"


def step_blocks(text):
    blocks = {}
    current = None
    for line in text.splitlines():
        m = re.match(r"^  - name: (\S+)\s*$", line)
        if m:
            current = m.group(1)
            blocks[current] = []
            continue
        if current is not None:
            blocks[current].append(line)
    return {name: "\n".join(lines) for name, lines in blocks.items()}


def check(path):
    text = Path(path).read_text(encoding="utf-8")
    blocks = step_blocks(text)
    errors = []

    def need(cond, msg):
        if not cond:
            errors.append(msg)

    def step(name):
        need(name in blocks, "step missing: %s" % name)
        return blocks.get(name, "")

    need("clone:" in text and "disable: true" in text,
         "clone.disable: true missing (agent must use the host checkout)")
    need("apple2-lab:dev" in text, "apple2-lab:dev image missing")

    abi = step("tier1-abi-gates")
    need("event: [push, pull_request]" in abi or "event: [push]" in abi,
         "tier1-abi-gates: push event missing")
    for script in ("check-banked-kernel-abi.py", "check-lc-map.py",
                   "check-tool-stack.py"):
        need(script in abi, "tier1-abi-gates: %s missing" % script)
    need("apple2-lab:dev" in abi, "tier1-abi-gates: image not apple2-lab:dev")

    smoke = step("tier1-rock-smoke")
    need("cargo test" in smoke, "tier1-rock-smoke: cargo test missing")
    need("--manifest-path tests/ephyra/Cargo.toml" in smoke,
         "tier1-rock-smoke: --manifest-path missing")
    need("CARGO_HOME" in smoke, "tier1-rock-smoke: Cargo cache missing")

    manifest = step("tier1-ephyra-manifest")
    need("campaign" in manifest and "--cases" in manifest,
         "tier1-ephyra-manifest: campaign smoke missing")
    need("tests/ephyra/campaign-manifest.json" in manifest,
         "tier1-ephyra-manifest: explicit manifest path missing")
    need("check-campaign-manifest.py" in manifest,
         "tier1-ephyra-manifest: explicit manifest check missing")

    nightly = step("tier3-nightly-rock-campaign")
    need("event: [cron]" in nightly, "tier3: cron event missing")
    need("campaign --cases 300" in nightly, "tier3: --cases 300 missing")
    need("--failure-ticket-dir" in nightly,
         "tier3: --failure-ticket-dir missing")

    failure = step("emit-failure-ticket")
    need("status: [failure]" in failure, "failure step: status missing")
    need("ci-failure-ticket.py" in failure,
         "failure step: emitter missing")
    need("coordination/ci-failures" in failure,
         "failure step: coordination/ci-failures missing")

    need("--emit-failure-ticket" not in text,
         "stale --emit-failure-ticket flag present (A2-1111 drift)")

    if errors:
        for e in errors:
            print("check-ci-pipeline: FAIL %s" % e)
        return 1
    print("check-ci-pipeline: PASS %s: %d steps (%s)"
          % (path, len(blocks), ", ".join(sorted(blocks))))
    return 0


if __name__ == "__main__":
    target = sys.argv[1] if len(sys.argv) > 1 else str(DEFAULT)
    sys.exit(check(target))
