#!/usr/bin/env python3
"""Structural check of the repo-root `.ci.yml` (A2-1140, A2-2981).

Stdlib only (no PyYAML), so it runs in any CI image. It asserts the
ci v3 wiring the ROCK gate needs, without touching the live
instance:

* the main-push trunk runner uses `apple2-lab:dev`, the `CARGO_HOME`
  cache, ABI / flat-reserve / stack gates, the campaign manifest check
  and the ROCK `cargo test` gate,
* the A2-2981 trust boundary: `trunk-ci` is privileged and restricted
  to a push on `refs/heads/main` of `wozix-maintainer/apple2-lab`, with the
  in-step trust gate before repo commands and explicit
  `safe-directory` setup (no wildcard, no ambient secrets); the only
  other privileged step allowed is `pr-qualify`, the `queue/pr-*`
  landing gate whose refs only the integrator may create (its trust
  boundary is server-side — see docs/integration/ci-isolation-provenance.md),
* Tier 3 provisions `build/direct` DUT artifacts (`os/maux/build.sh patched`
  + `build-direct-minix-image.sh`), runs `rock-doctor.py` preflight, then
  runs `a2-ephyra campaign --cases 300` on the nightly cron and leaves
  `--failure-ticket-dir` tickets,
* a `when: status: [failure]` step emits the A2-1111-schema ticket into
  the mounted `ci-failures` volume (`/ci-failures`) via
  `tests/ephyra/scripts/ci-failure-ticket.py`, attributing the failing
  step from the pipeline event/branch (cron -> tier3, main push ->
  trunk-ci, queue/pr-* push -> pr-qualify, PR -> pr-preflight, other
  pushes -> tier1-ci-selfcheck, else unknown),
* the stale `--emit-failure-ticket` flag (the A2-1111 pre-A2-1110 draft)
  never comes back.

Usage:
    python3 -I -B tests/ephyra/scripts/check-ci-pipeline.py [PATH]

With no PATH (or a path whose parent holds a `.ci/` directory)
every `.ci/*.yaml` file is loaded and the privileged set is
pinned per file to exactly {trunk-ci.yaml: trunk-ci,
pr-qualify.yaml: pr-qualify} (A2-3290); a single explicit file is
checked on its own with the same per-file pin for its name.
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve()
REPO_ROOT = HERE.parents[3]
DEFAULT = REPO_ROOT / ".ci.yml"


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


def command_entries(block):
    lines = block.splitlines()
    try:
        start = next(i for i, line in enumerate(lines)
                     if line.strip() == "commands:")
    except StopIteration:
        return []
    entries, current = [], None
    for line in lines[start + 1:]:
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        indent = len(line) - len(line.lstrip())
        if indent <= 4 and current is not None:
            break
        if line.lstrip().startswith("- "):
            if current is not None:
                entries.append(current)
            current = line.lstrip()[2:].strip()
        elif current is not None:
            current += "\n" + line.strip()
    if current is not None:
        entries.append(current)
    return entries


def check(path):
    wp_dir = Path(path).parent / ".ci"
    if wp_dir.is_dir():
        files = {f.name: f.read_text(encoding="utf-8")
                 for f in sorted(wp_dir.glob("*.yaml"))}
    else:
        files = {Path(path).name: Path(path).read_text(encoding="utf-8")}
    text = "\n".join(files.values())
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
    # A2-2981: only trusted main pushes of the allowlisted repo may enter
    # the privileged step.
    need(re.search(r"^\s*(?:-\s*)?event:\s*\[push\]\s*$", trunk, re.M) is not None,
         "trunk-ci: event: [push] missing")
    need(re.search(r"^\s*(?:-\s*)?branch:\s*main\s*$", trunk, re.M) is not None,
         "trunk-ci: branch: main missing")
    need(re.search(r"^\s*(?:-\s*)?ref:\s*refs/heads/main\s*$", trunk, re.M) is not None,
         "trunk-ci: ref: refs/heads/main missing")
    need(re.search(r"^\s*(?:-\s*)?repo:\s*wozix-maintainer/apple2-lab\s*$", trunk, re.M) is not None,
         "trunk-ci: repo: wozix-maintainer/apple2-lab missing")
    need("bash scripts/test-trunk-ci.sh --full" in trunk,
         "trunk-ci: full gate missing")
    need("CARGO_HOME" in trunk, "trunk-ci: Cargo cache missing")
    need("A2_CI_ARTIFACT_DIR" in trunk and "/cache/ci-artifacts" in trunk,
         "trunk-ci: A2_CI_ARTIFACT_DIR=/cache/ci-artifacts missing")
    # A2-2804: bwrap in maux-dev-e2e* needs privileged trunk-ci (never
    # weaken ccsvc). A2-2981: gated to trusted revision + explicit paths.
    need(re.search(r"^\s*privileged:\s*true\s*$", trunk, re.M) is not None,
         "trunk-ci: privileged: true missing (A2-2804 bwrap)")
    need(len(re.findall(r"^\s*privileged\s*:", trunk, re.M)) == 1,
         "trunk-ci: exactly one privileged key required")
    gate_cmd = "python3 -I -B scripts/ci-trust-policy.py gate --mode privileged"
    safe_cmd = "python3 -I -B scripts/ci-trust-policy.py safe-directory"
    need(gate_cmd in trunk, "trunk-ci: A2-2981 trust gate command missing")
    need(safe_cmd in trunk, "trunk-ci: A2-2981 safe-directory command missing")
    need("git config --global --add safe.directory" not in text,
         "A2-2981: raw safe.directory config commands must be replaced by ci-trust-policy.py")
    need(re.search(r"safe\.directory\s+['\"]?\*", text) is None,
         "A2-2981: wildcard safe.directory entry forbidden")
    need("from_secret" not in text,
         "A2-2981: secrets must not be injected into CI steps")
    # A2-3290: pin the privileged set per pipeline file. In directory
    # mode every .ci/*.yaml is loaded and the privileged steps
    # must be exactly {trunk-ci.yaml: trunk-ci, pr-qualify.yaml:
    # pr-qualify} — a privileged step of any other name, in any file,
    # fails, as does losing either pinned step's privilege. The legacy
    # single-file (.ci.yml) mode pins {trunk-ci} in that file.
    expected_privileged = {
        "trunk-ci.yaml": {"trunk-ci"},
        ".ci.yml": {"trunk-ci"},
        "pr-qualify.yaml": {"pr-qualify"},
    }
    for fname, ftext in files.items():
        fblocks = step_blocks(ftext)
        privileged = sorted(
            name for name, block in fblocks.items()
            if re.search(r"^\s*privileged\s*:", block, re.M))
        want = expected_privileged.get(fname, set())
        need(set(privileged) == want,
             "%s: privileged steps must be exactly %s, got %s (A2-3290)"
             % (fname, sorted(want), privileged))
        for name in privileged:
            need(re.search(r"^\s*privileged:\s*true\s*$",
                           fblocks[name], re.M) is not None,
                 "%s:%s: privileged must be true (A2-3290)" % (fname, name))
        need("git config --global --add safe.directory" not in ftext,
             "%s: raw safe.directory config command forbidden (A2-3290)"
             % fname)
        need(re.search(r"safe\.directory\s+['\"]?\*", ftext) is None,
             "%s: wildcard safe.directory entry forbidden (A2-3290)" % fname)
    if wp_dir.is_dir():
        need("pr-qualify.yaml" in files,
             "pr-qualify.yaml missing: landing-gate pipeline is "
             "required (A2-3290)")
        need("pr-preflight.yaml" in files,
             "pr-preflight.yaml missing: preflight pipeline is "
             "required (A2-3290)")
    if "pr-qualify.yaml" in files:
        pq_text = files["pr-qualify.yaml"]
        pq_block = step_blocks(pq_text).get("pr-qualify", "")
        need(bool(pq_block), "pr-qualify.yaml: pr-qualify step missing (A2-3290)")
        need(re.search(r"^\s*(?:-\s*)?event:\s*\[push\]\s*$", pq_text, re.M)
             is not None,
             "pr-qualify.yaml: pipeline when event [push] missing (A2-3290)")
        need(re.search(r"^\s*(?:-\s*)?branch:\s*queue/pr-\*\s*$", pq_text, re.M)
             is not None,
             "pr-qualify.yaml: pipeline when branch queue/pr-* missing (A2-3290)")
        need("bash scripts/test-trunk-ci.sh --full" in pq_block,
             "pr-qualify.yaml: full qualification gate command missing (A2-3290)")
    for other, block in blocks.items():
        cmds = command_entries(block)
        if cmds:
            need(safe_cmd in cmds,
                 "%s: ci-trust-policy.py safe-directory missing (A2-2981)" % other)
    trunk_cmds = command_entries(trunk)
    if trunk_cmds:
        need(len(trunk_cmds) >= 3 and gate_cmd == trunk_cmds[1],
             "trunk-ci: trust gate must be the second command before repo work (A2-2981)")
        need(safe_cmd in trunk_cmds and trunk_cmds.index(gate_cmd) < trunk_cmds.index(
            "bash scripts/test-trunk-ci.sh --full"),
             "trunk-ci: trust gate must precede full gate (A2-2981)")
    policy_path = Path(path).parent / "scripts/ci-trust-policy.py"
    if policy_path.is_file():
        policy = policy_path.read_text(encoding="utf-8")
        for needle in ('TRUSTED_REPOS = ("wozix-maintainer/apple2-lab",)',
                       'TRUSTED_EVENTS = ("push",)',
                       'TRUSTED_REF = "refs/heads/main"',
                       'TRUSTED_MIRROR = "/cache/maux.git"',
                       'TRUSTED_WORKSPACE_ROOT = "/ci/src"',
                       "WILDCARD_RE", "AMBIENT_SECRET_ENV"):
            need(needle in policy,
                 "ci-trust-policy.py missing policy anchor: %s" % needle)
    else:
        need(False, "ci-trust-policy.py missing beside config")
    doc_path = REPO_ROOT / "docs/integration/ci-isolation-provenance.md"
    if doc_path.is_file():
        doc = doc_path.read_text(encoding="utf-8")
        for needle in ("trusted revision", "no ambient secrets",
                       "restricted mounts", "isolated network",
                       "safe.directory", "ci-provenance-manifest.py",
                       "source-to-installed-binary"):
            need(needle in doc,
                 "CI isolation doc missing required text: %s" % needle)
    else:
        need(False, "docs/integration/ci-isolation-provenance.md missing")
    runner = (Path(path).parent / "scripts/test-trunk-ci.sh").read_text()
    for script in ("check-banked-kernel-abi.py", "check-lc-map.py",
                   "check-bank1-map.py", "check-tool-stack.py",
                   "check-campaign-manifest.py", "publish-ci-artifact.py",
                   "test-ci-isolation-provenance.py", "cargo test"):
        need(script in runner, "trunk-ci runner: %s missing" % script)
    need("$(ulimit -c)" in runner,
         "trunk-ci runner: RLIMIT_CORE=0 readback missing")
    need("TMPDIR must be outside /tmp" in runner,
         "trunk-ci runner: TMPDIR /tmp guard missing")

    # A2-2358 (A2-2346 G1/G2): every step begins with RLIMIT_CORE=0 and
    # readback, and core-capable commands carry the guard inline so a fresh
    # shell per ci command cannot drop the limit.
    for name, block in blocks.items():
        if "commands:" not in block:
            continue
        cmds = command_entries(block)
        need(bool(cmds), "%s: commands missing" % name)
        if not cmds:
            continue
        first = cmds[0]
        need("ulimit -c 0" in first and "$(ulimit -c)" in first and
             re.search(r"(?:==|=|!=|-eq|-ne)\s*[\"']?0\b", first) is not None,
             "%s: first command lacks RLIMIT_CORE=0 guard/readback" % name)
        for cmd in cmds:
            risk = re.search(
                r"\bcargo\s+(?:build|test|run)\b|\ba2-ephyra\b.*\bcampaign\b",
                cmd)
            if not risk:
                continue
            guard_pos = cmd.find("ulimit -c 0")
            read_pos = cmd.find("$(ulimit -c)")
            need(guard_pos != -1 and read_pos != -1 and
                 guard_pos < risk.start() and read_pos < risk.start(),
                 "%s: core-capable command lacks inline RLIMIT_CORE=0 "
                 "guard/readback" % name)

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
    need("A2_MAUX_DEPS_CACHE" in nightly and "/cache/maux-deps" in nightly,
         "tier3: A2_MAUX_DEPS_CACHE=/cache/maux-deps missing")
    need("A2_THIRD_PARTY_CACHE" in nightly and "/cache/third-party-cache" in nightly,
         "tier3: A2_THIRD_PARTY_CACHE=/cache/third-party-cache missing")
    tier3_cmds = command_entries(nightly)

    def tier3_index(needle):
        return next((i for i, cmd in enumerate(tier3_cmds) if needle in cmd), -1)

    i_maux = tier3_index("bash os/maux/build.sh patched")
    i_direct = tier3_index(
        "bash scripts/build-direct-minix-image.sh --tmpfs --rebuild "
        "--out build/disks/maux-direct.hdv")
    i_doctor = tier3_index("tests/ephyra/scripts/rock-doctor.py")
    i_build = tier3_index("cargo build --manifest-path tests/ephyra/Cargo.toml")
    i_campaign = tier3_index("campaign --cases 300")
    need(min(i_maux, i_direct, i_doctor, i_build, i_campaign) >= 0,
         "tier3: build/direct provisioning or rock-doctor preflight missing")
    need(i_maux >= 0 and i_direct >= 0 and i_doctor >= 0 and
         i_build >= 0 and i_campaign >= 0 and
         i_maux < i_direct < i_doctor < i_build < i_campaign,
         "tier3: build/direct + rock-doctor preflight must precede cargo build/campaign")

    failure = step("emit-failure-ticket")
    need("status: [failure]" in failure, "failure step: status missing")
    need("ci-failure-ticket.py" in failure,
         "failure step: emitter missing")
    need("/ci-failures" in failure,
         "failure step: mounted /ci-failures output dir missing")
    need("coordination/ci-failures" not in failure,
         "failure step: ephemeral coordination/ci-failures path must not be used")
    need('--out-dir "${CI_FAILURE_DIR:-/ci-failures}"' in failure,
         "failure step: --out-dir must target mounted /ci-failures")
    need('CI_FAILURE_DIR: /ci-failures' in failure,
         "failure step: CI_FAILURE_DIR=/ci-failures missing")
    need("CI_PIPELINE_EVENT" in failure and "CI_COMMIT_BRANCH" in failure,
         "failure step: per-event/branch attribution context missing")
    need("$${CI_PIPELINE_EVENT:-" in failure and
         "$${CI_COMMIT_BRANCH:-" in failure,
         "failure step: pipeline context vars must be escaped from ci parse-time expansion")
    for pattern, want_step in (
            ("cron:*)", "tier3-nightly-rock-campaign"),
            ("push:main|push:refs/heads/main)", "trunk-ci"),
            ("push:queue/pr-*)", "pr-qualify"),
            ("pull_request:*)", "pr-preflight"),
            ("push:*)", "tier1-ci-selfcheck"),
            ("*)", "unknown")):
        needle = '%s failing_step="%s" ;;' % (pattern, want_step)
        need(needle in failure,
             "failure step: missing attribution mapping %s -> %s" %
             (pattern, want_step))
    need('--failing-step "$failing_step"' in failure,
         "failure step: --failing-step must use the derived failing_step")
    need('step $failing_step failed' in failure,
         "failure step: counterexample summary must use derived failing_step")
    need("CI_STEP_NAME" not in failure,
         "failure step: must not use per-step CI_STEP_NAME for attribution")
    need('${CI_STEP_NAME:-tier3-nightly-rock-campaign}' not in failure,
         "failure step: hardcoded nightly fallback must be removed")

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
