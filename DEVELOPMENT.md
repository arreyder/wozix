# Development and Project Status
<!--
SPDX-License-Identifier: CC-BY-4.0
-->

Wozix is an experimental development preview built with a hybrid human-and-AI engineering methodology. This document explains how the work is done, what has been verified where, what is still changing, and what the project is **not** asking for yet.

## 1. Current status

- **Experimental preview.** Interfaces, file formats, ABI layouts, bank placement, and hardware support can change at any time. There is no production release, no stable API/ABI promise, and no support obligation.
- **Physical hardware matters.** The reference Enhanced Apple //e has been used for serial, networking, WPU hashing, boot/usability, and low-resolution graphics baselines. Host/emulator results are labelled separately and never substituted for physical claims.
- **Graphics is in progress.** WozGL is an experimental fixed-point drawing facade, not OpenGL. A low-resolution spinning torus ran on real hardware; native HGR presentation and the portable WPU/WozGPU core exist, while native HGR/DHGR under live Wozix and a physical CRT demo are still being completed.
- **Licensing and branding are published.** Wozix software is MIT-licensed; original Wozix documentation is CC-BY-4.0 (code examples remain MIT); branding artwork is excluded from both and governed by [BRANDING.md](BRANDING.md) (`LicenseRef-Wozix-Branding`). See [LICENSING.md](LICENSING.md), [BRANDING.md](BRANDING.md), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## 2. Honest AI-assisted methodology

The project uses **AI coding assistants as engineering tools under direct human ownership**. AI assistance is real and significant: it helps draft code, tests, documentation, analysis scripts, and candidate optimizations, and it runs many deterministic host checks. It is not an autonomous release authority.

**Human owner responsibilities:**

- Set architecture, priorities, scope boundaries, and release/publication decisions.
- Own the physical hardware, ROM/disk/third-party licensing decisions, hardware safety (slot/card/firmware changes), and final approval of public claims.
- Perform and judge physical hardware validation; decide when a result is sufficient for a **PHYSICAL** claim.
- Retain final accountability for what is published, including license and privacy decisions.

**AI assistant responsibilities and boundaries:**

- Implement candidate code, tests, analysis, and documentation within approved scopes.
- Run deterministic host gates, host cycle models, and static/layout checks; inspect changes and report results with paths and evidence.
- Propose optimizations or fixes with explicit assumptions; preserve rejected experiments rather than hiding them.
- Never substitute emulator/host-model results for physical silicon claims, never publish without human approval, and never treat a passing local test as proof of universal correctness.

**Why this needs disclosure:**

1. AI-generated changes can be plausible and wrong; a compiler or model can also be wrong (the LLVM-MOS size-optimization miscompile was a concrete example). Independent witnesses — host oracles, cross-toolchain checks, emulator tests, and physical hardware — matter.
2. Every performance number in [PERFORMANCE.md](PERFORMANCE.md) carries an evidence label. Modeled ceilings and emulator timings are not physical frame rates, and different builds are not isolated single-patch experiments.
3. Rejected ideas (scheduler variants, unrolls, cache schemes, userland rewrites) are recorded in [HISTORY.md](HISTORY.md) so later work does not rediscover dead ends or polish a narrative at the expense of facts.
4. The curated public history is a sanitized extraction from a larger private engineering record (2,553 commits to 2,444 retained commits, with 109 empty commits dropped, 3,490 blobs scrubbed, and 3,555 kept paths). Rewritten commits are not the original signed objects. See the disclosure in [HISTORY.md](HISTORY.md).
5. Licensing, publication, and external-communication decisions are never inferred from AI activity; those remain human owner decisions.

**Licensing and AI-assisted work:** AI-assisted development is disclosed transparently; Wozix grants licenses only for rights it actually holds, does not manufacture authorship claims, does not represent AI agents as legal copyright holders, and does not assert that every generated line is independently copyrightable. Authentic commit metadata is preserved subject to privacy and publication gates. See [LICENSING.md](LICENSING.md) and [CONTRIBUTING.md](CONTRIBUTING.md).

## 3. Engineering workflow

1. **Frame the question and evidence class.** State what will be proven (host contract, emulator behavior, physical measurement, or resource model) and what is out of scope.
2. **Prefer deterministic host checks first.** Memory-map/ABI gates, unit tests, host oracle tests, cycle-emulator fixtures, and image-recipe checks run locally and can be repeated without ROMs or hardware.
3. **Use emulator qualification for system-level behavior.** MAME tests with a documented Apple //e/RamWorks/Mockingboard profile are useful, but labelled **EMU** and kept separate from physical results.
4. **Validate on physical hardware when the claim is physical.** Record hardware, firmware/build, card configuration, workload, warm/cold state, and caveats. Keep negative or ambiguous outcomes visible.
5. **Keep memory/cycle budgets explicit.** Kernel free-byte floors, segment maps, SRAM linked-image budgets, and no-malloc rules are checked mechanically; estimates are superseded when linked-image measurements are available.
6. **Preserve rejected experiments.** Document why an optimization or design lost, including measured/modeled margins, so decisions are auditable and repeatable.
7. **Scrub before publishing.** Public history and source are curated; private hosts, paths, internal task IDs, personal/infrastructure identifiers, proprietary/GPL test fixtures, and ROM/disk images are excluded. Do not commit secrets or private hardware identifiers even in tests.

## 4. What we are NOT doing yet

**We are not yet soliciting external contributions, accepting support obligations, or announcing a production release.**

- Please do **not** open pull requests, feature requests, or support tickets expecting review, merge, or maintenance commitments. The project is not running an external contributor program, CLA process, or support queue.
- Do not assume any issue tracker or discussion forum is monitored continuously. There is no guaranteed response time.
- **Security concerns:** use the private reporting posture in [SECURITY.md](SECURITY.md) rather than posting exploit details publicly.
- **License and contributions:** Wozix software is licensed under the MIT License (`LICENSE`, `LICENSES/MIT.txt`); original Wozix documentation is CC-BY-4.0 (`LICENSING.md`, `LICENSES/CC-BY-4.0.txt`); code examples in documentation remain MIT unless noted, and branding artwork is excluded from MIT and CC-BY-4.0 and governed by [BRANDING.md](BRANDING.md). Contribution terms are inbound=outbound (MIT for code, CC-BY-4.0 for documentation) with no mandatory CLA at this stage; the project is still not yet soliciting external contributions or accepting support obligations (see [CONTRIBUTING.md](CONTRIBUTING.md) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).
- **Upstream projects:** do not submit changes or bug reports to `maux`, LLVM-MOS, cc65, MAME, or hardware vendors on Wozix's behalf. Shared findings require separate owner authorization and coordination.

## 5. How the public tree was curated

The public tree is a curated source subset intended for reproducibility and review, not a complete dump of the private engineering lab:

- Public-safe OS, apps, SDK, firmware, decoders, patches, tools, tests, selected ROCK property tests, and documentation are kept.
- Excluded by rule: private CI/coordination/evidence/benchmark-result files, host-specific scripts/docs, ROM/disk images, GPL Dormann test programs, the MAME E9 patch package, and fetched toolchains/images.
- The extraction history is deterministic and preserves the existing public two commits and their README, artwork, and retrospective verbatim via non-destructive union. See [HISTORY.md](HISTORY.md) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## 6. Intentional test exclusions

Several private-only checks are intentionally absent from the public tree. `scripts/test-host-scripts.sh` keeps explicit `echo "SKIP: ..."` lines, rather than silent file-existence guards, for every such private-only harness so the omission is visible while the public host suite stays runnable. Each excluded item and its reason:

| Excluded test / harness | Exact `test-host-scripts.sh` SKIP line | Why excluded |
|---|---|---|
| Private SSHv2 gateway wire-oracle script | `echo "SKIP: private SSHv2 gateway oracle script (excluded from public repo: private lab infrastructure)"` | Depends on private gateway host/oracle fixtures outside the public tree. |
| Private SSHv2 gateway CLI/auth/PTY regressions | `echo "SKIP: private SSHv2 gateway CLI/auth/PTY regression script (excluded from public repo: private lab infrastructure)"` | Private gateway CLI/PTY harness; the public `scripts/test-a2sshgw.sh` and `tools/test-a2sshgw-hardening.py` cover the shipped public gateway. |
| `scripts/test-physical-slot-guards.sh` | `echo "SKIP: scripts/test-physical-slot-guards.sh (excluded from public repo: private lab infrastructure)"` | Physical-bench slot and serial guard harness for the private hardware lab. |
| `scripts/check-wozix-release-audit.py` | `echo "SKIP: scripts/check-wozix-release-audit.py (excluded from public repo: private lab infrastructure)"` | Private release-audit scanner whose literal patterns encode private lab tokens and paths. |
| `scripts/test_ci_failure_watcher.py` | `echo "SKIP: scripts/test_ci_failure_watcher.py (excluded from public repo: private lab infrastructure)"` | Private CI failure-watcher harness. |
| `scripts/test_woodpecker_pipeline.py` | `echo "SKIP: scripts/test_woodpecker_pipeline.py (excluded from public repo: private lab infrastructure)"` | Private Woodpecker CI pipeline definition test. |
| `scripts/test-ci-isolation-provenance.py` | `echo "SKIP: scripts/test-ci-isolation-provenance.py (excluded from public repo: private lab infrastructure)"` | Private CI isolation and provenance harness. |
| `scripts/ci-parity-check.sh` | `echo "SKIP: scripts/ci-parity-check.sh (excluded from public repo: private lab infrastructure)"` | Private CI parity wrapper. |
| `tools/test-a2tail-live.py` | `echo "SKIP: tools/test-a2tail-live.py (excluded from public repo: private lab infrastructure)"` | Live tail-latency harness tied to private bench and CI hosts. |
| `scripts/test-tail-latency.py` | `echo "SKIP: scripts/test-tail-latency.py (excluded from public repo: private lab infrastructure)"` | Tail-latency benchmark requiring private bench infrastructure. |
| `scripts/test-tail-latency-matrix.py` | `echo "SKIP: scripts/test-tail-latency-matrix.py (excluded from public repo: private lab infrastructure)"` | Tail-latency matrix harness requiring private bench infrastructure. |
| `scripts/test-workstation-tail-latency-host.py` | `echo "SKIP: scripts/test-workstation-tail-latency-host.py (excluded from public repo: private lab infrastructure)"` | Workstation tail-latency host harness requiring private bench infrastructure. |
| `scripts/test-workstation-tail-concurrency-host.py` | `echo "SKIP: scripts/test-workstation-tail-concurrency-host.py (excluded from public repo: private lab infrastructure)"` | Workstation tail-concurrency harness requiring private bench infrastructure. |
`scripts/test_check_bench_media.py` is **shipped and wired unconditionally** (`python3 -I -B scripts/test_check_bench_media.py` in `job_guards_media()`). It is a synthetic public subset: generated pins, profiles, firmware directories, and disk blobs replace the private fixtures. The private-data-dependent methods omitted or rewritten are: `TestReleasePin.test_frozen_rc6_release_passes` and `test_frozen_rc7_release_passes` (frozen `benchmarks/results/integ/rc6|rc7/inputs.sha256` pins and release images; rewritten onto generated pins/images), `TestReleasePin.test_stale_release_fails_closed` and `test_unpinned_release_fails_closed` (built/A2LAB_A327 images; rewritten onto synthetic blobs), `TestRecovery.test_slot2_a2mon_passes` (built `a2mon.po`; rewritten onto a synthetic Slot-2 blob), `TestDestructive.test_clean_release_has_no_ramtest` (frozen A2LAB_A327 image; rewritten onto a synthetic clean blob), `TestSlot2Fw.test_all_11_present` (built `build/bin/firmware` including the private slot-2 NMOS pin; rewritten to the synthetic slot-3 firmware dir, with the slot-2 missing-file failure mode retained), `TestCli.test_cli_pass_and_fail` (built/frozen images and firmware; rewritten onto synthetic fixtures), and the `machines/*.json` profile fixtures in `TestMachineProfile` (rewritten onto generated `_profile()` inputs). `test_default_inputs_is_rc7`, the fail-closed synthetic methods, and the CLI exit-2 method are retained unchanged in behavior.

Every shipped test previously called only by the dropped private `scripts/test-trunk-ci.sh` is accounted for below (verified on a bare public clone): 19 are wired unconditionally in `job_public_host_tests()`, 5 are wired behind their built-artifact guard with an explicit `SKIP:` line when the artifact is absent on a bare clone, and `tests/ephyra/scripts/check-ci-pipeline.py` is excluded with an explicit `SKIP:` line. Zero such tests are silently uncalled. Two of the 19 wired tests require cc65, which BUILDING.md section 3 installs (`scripts/bootstrap.sh cc65`); they are not expected to pass on a host without it. Inside `job_public_host_tests`, `scripts/test-wpuctl-host.sh` runs with `VERILATOR=` (empty) so its nested make cannot stall the parallel host-script pool on the Verilator build lock; standalone RTL coverage with a real Verilator runs via `make -C firmware/wpu-fpga test` (BUILDING.md section 4).

| Previously `test-trunk-ci.sh`-only shipped test | Disposition in `scripts/test-host-scripts.sh` |
|---|---|
| `tools/test-9p2000-host-protocol.py` | Wired unconditionally (`job_public_host_tests`) |
| `tools/test-dirty-mem.py` | Wired unconditionally (`job_public_host_tests`) |
| `tools/test-fujinet-tnfsd-host.py` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-a2tnfs.py` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-cogs6.sh` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-wpu-host.sh` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-wpu-svc-host.sh` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-wpuhil-host.sh` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-wpuctl-host.sh` | Wired unconditionally (`job_public_host_tests`, with `VERILATOR=` inside the parallel pool; standalone Verilator RTL via `make -C firmware/wpu-fpga test`) |
| `scripts/test-a21879-fw-predictor.sh` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-a2flash.py` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-a2flash-fast.py` | Wired unconditionally (`job_public_host_tests`) |
| `tools/test-a2cogs_slot6.py` | Wired unconditionally (`job_public_host_tests`) |
| `tools/test-a2forth.py` | Wired unconditionally (`job_public_host_tests`) |
| `tools/test-wozix-sysupdate.py` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-a21870-65c02-mod-exec.py` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-a21905-demo-device.sh` | Wired unconditionally (`job_public_host_tests`, `A2_SKIP_UF2_BUDGET=1`) |
| `scripts/test-tmp-guards-host.sh` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-wpu-replay-mock.sh` | Wired unconditionally (`job_public_host_tests`) |
| `scripts/test-65c02-code.sh` | Wired behind built-patched-tree guard; explicit `SKIP:` when `third_party/src/maux-patched/build/play.po` is absent |
| `scripts/test-a2-3559-csegxu-65c02.py` | Wired behind seeded-tree guard; explicit `SKIP:` when `third_party/src/maux-patched` is absent |
| `scripts/test-a21891-parity.sh` | Wired behind built-SDK guard; explicit `SKIP:` when `build/sdk/maux/libmaux.a` is absent |
| `scripts/test-cmdsim-echo-printf.py` | Wired behind built-card guard (`--card`); explicit `SKIP:` when `build/disks/maux-direct-workstation.hdv` is absent |
| `scripts/test-cmdsim-tr-comm.py` | Wired behind built-card guard (`--card`); explicit `SKIP:` when `build/disks/maux-direct-workstation.hdv` is absent |
| `tests/ephyra/scripts/check-ci-pipeline.py` | Explicit `SKIP:` only; requires the unshipped private repo-root `.ci.yml` |

Two further private-only exclusions are structural rather than SKIP lines:

| Excluded item | Why excluded |
|---|---|
| `scripts/test-trunk-ci.sh` and the private CI/trunk harness family | The private trunk-CI orchestrator is not shipped; retained public tests that referenced it guard the check with `if [ -f scripts/test-trunk-ci.sh ]`. The shipped host runner (`scripts/test-host-scripts.sh`) is the public host entry point. |
| `A2…GwTargetPolicyTests` class in `tools/test-a2sshgw-hardening.py` | The private target-policy test class was omitted from the renamed public hardening test; the public file keeps `A2SshGwValidationTests` and `A2SshGwBannerTests` and runs from `job_a2sshgw()` in `scripts/test-host-scripts.sh`. |

`tools/test-tnfs-protocol-ops.py` is shipped and invoked unconditionally by `scripts/test-host-scripts.sh` (no file-existence guard).

## 7. Known pre-existing test defects

The following failures reproduce identically on the private engineering trunk and public tree; they are recorded here rather than waived, hidden, or claimed fixed:

- **`ssc_hold_tx_dirty` (`APPLIED_SER_SHA` pin mismatch when `build/direct` exists).** The ROCK `ssc_hold_tx_dirty` slice and downstream `ticket_slice` campaign compare `APPLIED_SER_SHA` against the built `build/direct/maux/src/kernel/ser.s`; when a `build/direct` tree exists the pinned value (`96569cd2...`) does not match the built kernel source (`00ea59c7...`), failing the slice and campaign identically on both trees. This is pre-existing and **not waived** (no correctness waiver is implied).
- **`tools/a2lisp.py` under `LANG=en_US.UTF-8`.** In a UTF-8 host locale, Python decodes stdin before `tools/a2lisp.py` reads it, so binary stdin raises `UnicodeDecodeError` caught as `cannot read stdin: ...` instead of the `not valid UTF-8` diagnostic expected by `test_binary_stdin_is_clean_json_error` in `tools/test-a2forth-lisp-zork-regressions.py` (`job_host_refs`); this reproduces on both private and public trees. Running `LC_ALL=C bash scripts/test-host-scripts.sh` (as shown in `BUILDING.md`) avoids the locale mismatch.
- **`scripts/check-msh-alloc.py` hardcoded `.rc1` toolchain path.** `scripts/check-msh-alloc.py:26` looks up `toolchains/.install/llvm-mos-repaired.rc1/bin/llvm-objdump` instead of `toolchains/.install/llvm-mos-repaired/bin/llvm-objdump`. Fresh checkouts without that symlink hit `FileNotFoundError` in `job_msh`; `BUILDING.md` documents the `ln -sfn llvm-mos-repaired toolchains/.install/llvm-mos-repaired.rc1` compatibility symlink pending an upstream script fix.
- **`job_msh` is not disabled.** `job_msh` runs in the default `scripts/test-host-scripts.sh` suite. There is no disabled job and no `job_bench_media` job: the shipped synthetic `scripts/test_check_bench_media.py` now runs unconditionally in `job_guards_media()` (§6). File-descriptor numbering check failures observed under a lock wrapper were a harness artifact (an inherited descriptor shifting the first free fd), not a shipped `job_msh` defect, and are not recorded here as a product defect.
- **`tools/test-wozix-update.py` under an exported `SOURCE_DATE_EPOCH`.** `test_cli_epoch_version_and_bounded_diagnostics` expects `pack` without `--source-date-epoch` to fail; when `SOURCE_DATE_EPOCH` is exported in the environment, `pack` takes the env fallback and succeeds, failing the test identically on both trees. It passes when `SOURCE_DATE_EPOCH` is unset.

## 8. Practical guidance for readers

- **To understand the design:** read [ARCHITECTURE.md](ARCHITECTURE.md), then [LINEAGE.md](LINEAGE.md) for what came from `maux` and what is new.
- **To build and test locally:** follow [BUILDING.md](BUILDING.md); separate optional Apple ROMs/MAME from host-only builds.
- **To interpret numbers:** read [PERFORMANCE.md](PERFORMANCE.md) and check the PHYSICAL/EMU/SIM-HOST/MODEL-SYNTH label before comparing anything.
- **To run on hardware:** check [HARDWARE.md](HARDWARE.md) and keep recovery cards/firmware; experimental paths are not production-supported.
- **To report security issues:** follow [SECURITY.md](SECURITY.md) privately and responsibly.

Wozix's aim is a credible, honest, working Unix-like workstation on an Apple //e — with its lineage, failures, measurements, and limits stated plainly.
