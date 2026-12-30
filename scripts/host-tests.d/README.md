# Drop-In Host & Command-Option Test Suites (`scripts/host-tests.d/`)

Place standalone command-option or host regression test scripts here (`*.py` or `*.sh`) so new test PRs do **not** have to edit `scripts/test-host-scripts.sh` or `scripts/test-trunk-ci.sh`.

## Contract
- `scripts/test-host-scripts.sh` (`job_command_options`) automatically discovers and runs every `*.py` (via `python3 -I -B`) and `*.sh` (via `bash`) file in this directory in sorted lexical order.
- Every drop-in exits `0` iff all assertions pass; any non-zero exit fails the gate immediately (`SKIP != PASS` still applies).
- Drop-ins that only need pure host tooling (no workstation card) may include `# a2-host-only: yes` in the first 10 lines so `scripts/test-trunk-ci.sh --host-only` runs them on fresh checkouts too.
- Pure drop-in test PRs avoid merge conflicts on shared gate scripts and qualify through `pr-qualify`'s `cmd-opt-fast` path (or batch 3-at-a-time when files are disjoint).
- A drop-in that compares shipped binaries against local provenance targets (`build/bin/maux-llvm/...`, `build/bin/ports/...`, or `third_party/src/maux-patched/build/...`) should use only targets provisioned by `prepare_reused_card()`; `scripts/test-pr-qualify-fastpath-provenance.py` checks the local-target list stays complete.
