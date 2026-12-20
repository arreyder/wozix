#!/usr/bin/env python3
"""Structural check of the repo-root `.ci.yml` (A2-1140).

Stdlib only (no PyYAML), so it runs in any CI image. It asserts the
ci v3 wiring the ROCK gate needs, without touching the live
instance:

* the main-push trunk runner uses `apple2-lab:dev`, the `CARGO_HOME`
  cache, ABI / flat-reserve / stack gates, the campaign manifest check
  and the ROCK `cargo test` gate,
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
    in_steps = False
    for line in text.splitlines():
        if line == "steps:":
            in_steps = True
            continue
        if not in_steps:
            continue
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

    need("disable: true" not in text,
         "invalid ci v2 clone.disable: true present (rejected by v3.21.0)")
    need("apple2-lab:dev" in text, "apple2-lab:dev image missing")

    trunk = step("trunk-ci")
    need("branch: main" in trunk and "event: [push]" in trunk,
         "trunk-ci: main push event missing")
    need("bash scripts/test-trunk-ci.sh --full" in trunk,
         "trunk-ci: full gate missing")
    need("CARGO_HOME" in trunk, "trunk-ci: Cargo cache missing")
    need("A2_CI_ARTIFACT_DIR" in trunk and "/cache/ci-artifacts" in trunk,
         "trunk-ci: A2_CI_ARTIFACT_DIR=/cache/ci-artifacts missing")
    runner = (Path(path).parent / "scripts/test-trunk-ci.sh").read_text()
    for script in ("check-banked-kernel-abi.py", "check-lc-map.py",
                   "check-bank1-map.py", "check-tool-stack.py",
                   "check-campaign-manifest.py", "publish-ci-artifact.py",
                   "cargo test"):
        need(script in runner, "trunk-ci runner: %s missing" % script)

    tier1 = step("tier1-ci-selfcheck")
    need("/opt/apple2-toolchains/.install" in tier1 and
         "toolchains/.install" in tier1,
         "tier1: toolchains/.install bootstrap missing")

    nightly = step("tier3-nightly-rock-campaign")
    need("event: [cron]" in nightly, "tier3: cron event missing")
    need("campaign --cases 300" in nightly, "tier3: --cases 300 missing")
    need("--failure-ticket-dir" in nightly,
         "tier3: --failure-ticket-dir missing")
    need("$${CARGO_TARGET_DIR:-tests/ephyra/target}/debug/a2-ephyra" in nightly,
         "tier3: CARGO_TARGET_DIR not escaped for ci")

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
