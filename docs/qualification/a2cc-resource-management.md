# N18 — `a2cc` Compilation Service Resource Management & Cache Audit

**Date:** 2026-12-02  
**Branch:** `exp/a2cc-resource-mgmt` (branched cleanly from `integration/maux-system` @ `e90bd09`)  
**Scope:** Service-wide concurrency/queue limits, singleflight BuildID deduplication, peer-reset cancellation, and bounded LRU build cache for `a2cc` (`internal/ccsvc`, `cmd/a2cc`).  
**Constraints Preserved:** Zero changes to Apple IIe kernel, native SDK, A2CC v1 wire protocol, or `integration/maux-system`. No new RC2 dependencies; trusted-client scope preserved.

---

## 1. Baseline Audit (`e90bd09`): Per-Job vs. Service-Wide Limits

| Resource / Vector | Per-Job / Per-Request Limit (Pre-N18) | Service-Wide / Aggregate Limit (Pre-N18) | Post-N18 (`exp/a2cc-resource-mgmt`) |
|---|---|---|---|
| **Concurrent compiles** | `bwrap` + `prlimit` per job | `MaxJobs` semaphore (default `4`), **but** identical simultaneous BuildIDs could occupy multiple worker slots | **`MaxJobs` (default `4`) + singleflight deduplication** (`inflightBuild`): simultaneous identical BuildIDs share 1 worker slot and 1 compile |
| **Queued requests** | TCP connection deadline (`Timeout + 90s`) | **Unbounded:** `Serve()` spawned a goroutine per `Accept()` blocking indefinitely on `sem` | **Bounded:** `MaxQueue` (default `16`, `-max-queue`) + `MaxConns` (default `max(2*(MaxJobs+MaxQueue), 32)`, `-max-conns`); excess gets immediate A2CC v1 `ExitCode=75` (`error=busy`, uncached) |
| **Aggregate memory** | `RLIMIT_AS=768 MiB`, `/tmp` tmpfs `32 MiB` per sandbox | Indirect (`MaxJobs × 768 MiB` virtual AS) + **unbounded** queued request buffers (`N × 256 KiB`) | Bounded active sandboxes (`MaxJobs × 768 MiB`) + bounded Go heap (`<= MaxConns × 256 KiB` request buffers, `<= 10 MiB` at defaults). OS-level cgroupv2 aggregate cap documented as architectural follow-up (§5) |
| **Temp workspace disk** | `RLIMIT_FSIZE=16 MiB`, `/tmp` tmpfs `32 MiB`, `defer os.RemoveAll(jobDir)` | Active `jobDir`s bounded by `MaxJobs`; stale `a2cc-job-*` after `SIGKILL` **never swept** | Dedicated `TempDir` swept for stale `a2cc-job-*` on startup; graceful shutdown (`Serve`/`Close`) waits on `sync.WaitGroup` for all `jobDir` removals |
| **Max request size** | `MaxRequestBytes=256 KiB`, `MaxMetaBytes=8 KiB`, `MaxFiles=32`, `MaxFileBytes=64 KiB` | Unbounded concurrent requests | Bounded by `MaxConns` + `ReadTimeout` (default `15s`, `-read-timeout`) |
| **Build artifact size** | `MaxBinBytes=46,592 B` (`$B600`), wire `MaxDiagBytes=16 KiB`, `MaxMapBytes=16 KiB`, `MaxAsmBytes=32 KiB`, disk aux/symbol `4 MiB` | Bounded per build (~19 KiB LLVM-MOS, ~292 KiB cc65 incl. `.dbg`) | Unchanged per build; aggregate disk bounded by `MaxCacheBytes` |
| **Cache growth** | Successful complete builds only; atomic `.tmp-` + `os.Rename` | **Unbounded growth**; no eviction, no startup sweep of orphan `.tmp-*` or corrupt entries | **Bounded LRU cache (`buildCache`):** `MaxCacheBytes` (default `128 MiB`), `MaxCacheEntries` (default `512`), startup sweep + SHA-256 verification + pin-safe eviction |
| **Disconnected clients** | Coarse `SetDeadline(Timeout + 90s)` | **No peer disconnect detection:** abandoned compiles ran until `Timeout` (`30s`) | Linux `unix.Poll` watcher (`POLLERR\|POLLHUP`) detects TCP `RST` in ~15 ms without false-triggering on A2CC v1 `CloseWrite()` half-close; cancels job when last waiter detaches |
| **Abandoned jobs** | `SIGKILL` process group (`-pid`) + `bwrap --die-with-parent` + PID namespace | Only fired on `Timeout` or server shutdown | Fired immediately on client cancel, peer `RST` (when `waiters == 0`), timeout, or `SIGTERM` (`Serve` waits for full teardown) |

---

## 2. Configuration Options (`cmd/a2cc` & `ccsvc.Config`)

All defaults are backwards-compatible with existing `a2cc serve` and `a2cc exec` invocations:

| CLI Flag (`a2cc serve`) | `ccsvc.Config` Field | Default | Meaning |
|---|---|---|---|
| `-jobs` | `MaxJobs` | `4` | Maximum simultaneous sandboxed compilations |
| `-max-queue` | `MaxQueue` | `16` (`4 * MaxJobs`) | Max unique compile requests waiting behind `-jobs` (`-1` = zero queue slots) |
| `-max-conns` | `MaxConns` | `max(2*(MaxJobs+MaxQueue), 32)` | Max concurrent accepted TCP connections |
| `-timeout` | `Timeout` | `30s` | Per-job compile timeout |
| `-read-timeout` | `ReadTimeout` | `15s` | Max duration to read a client's A2CC v1 request stream |
| `-max-cache-bytes` | `MaxCacheBytes` | `134217728` (`128 MiB`) | Max on-disk cache bytes (`-1` = unbounded) |
| `-max-cache-entries` | `MaxCacheEntries` | `512` | Max cached BuildID directories (`-1` = unbounded) |

**Protocol compatibility:** Queue and connection overload return a standard A2CC v1 `REC_RESP_STAT` + `REC_RESP_DIAG` + `REC_RESP_END` frame with `ExitCode = 75` (`EX_TEMPFAIL`) and `Meta["error"] = "busy"`. Existing clients (`apps/maux/cc.c`) display the diagnostic and exit `75` without protocol changes. Busy, cancelled, timeout, and infrastructure errors are **never cached**.

---

## 3. Bounded LRU Cache Design (`internal/ccsvc/cache.go`)

No external database or background daemon is used:
- **Index & Persistence:** Content-addressed `<CacheDir>/<BuildID>/` directories remain unchanged (existing `a2cc list`, `a2cc inspect`, `a2cc compare`, and BuildID semantics are 100% preserved). On startup, `scanAndRecover()` sweeps stale `.tmp-*`/`.evict-*` directories, validates every `<BuildID>` (`meta.json` + `output.bin` length + SHA-256 + required `map`/`asm`), removes incomplete or corrupted directories, orders valid entries by directory `mtime`, and enforces caps immediately. Cache hits update `mtime` (`os.Chtimes`) so LRU order persists across restarts.
- **Concurrent Access & In-Flight Transfers:** `Get()` pins the entry (`ent.pins++`) under lock before reading files from disk; `evictLocked()` skips any pinned entry (`ent.pins > 0`). Once `Get()` returns `Response.Binary` (`<= 46,592 B`) and raw `metaBytes` in memory, slow Apple IIe serial transfers and shared-filesystem sidecar publication proceed from memory with zero race against subsequent evictions.
- **Atomic Publish & Eviction:** `Put()` writes all files to `.tmp-<BuildID>-*` in `CacheDir` and atomically `os.Rename`s into place. Eviction renames victim directories to `.evict-<BuildID>-<seq>` under lock before calling `os.RemoveAll` outside lock, eliminating lock contention and path races.

---

## 4. Qualification Results & Before/After Measurements

### 4.1 Host Unit & Race Qualification (`go test -race -v ./internal/ccsvc/...`)
All **18 test suites** pass with the Go race detector enabled (`34.8s`), covering:
- **Concurrency & Deduplication (`internal/ccsvc/concurrency_test.go`):** `TestSingleflightDuplicateBuildIDs`, `TestQueueSaturationAndBusyUncached`, `TestCancelOneDuplicateKeepsOtherAliveAndPeerResetCancels`, `TestConnectionLimit`.
- **Bounded Cache (`internal/ccsvc/cache_test.go`):** `TestCacheLRUEvictionByEntriesAndBytes`, `TestCachePersistenceAcrossRestartsAndCorruptionRecovery`, `TestCachePinnedReaderSurvivesConcurrentEviction`.
- **Existing Sandbox & Recovery Regression (`sandbox_test.go`, `service_test.go`):** All 11 pre-existing sandbox boundary, missing-mount recovery, timeout/fsize recovery, and protocol tests continue to pass unchanged.

### 4.2 Synthetic Workload Before vs. After

| Workload | Baseline (`e90bd09`) | Post-N18 (`e4c35fe`) |
|---|---|---|
| **8× simultaneous identical LLVM-MOS compiles** | Up to `4` (`MaxJobs`) redundant sandboxes launched concurrently | **`1` compile, `7` deduplicated** (`5.49s` wall, `19,332 B` cache, goroutines `2 -> 2`, `0` leaked workspaces) |
| **10 unique cc65 builds (unbounded vs. `1 MiB` cache cap)** | `10` entries, **`2,919,880 B` (`2.78 MiB`)**, `0` evictions (`408 ms`) | `3` entries, **`875,964 B` (`0.84 MiB <= 1 MiB`)** exact disk match, **`7` LRU evictions** (`407 ms`, zero overhead) |
| **Queue saturation (`MaxJobs=1, MaxQueue=1`)** | Unbounded goroutines wait until `Timeout + 90s` | Excess unique requests rejected in **`< 1 ms`** (`ExitCode=75`, `error=busy`, uncached); cache hits and duplicate BuildIDs still served |
| **TCP peer `RST` during active macro-bomb compile** | Runs until full `Timeout` (`15–30s`) | Detected and sandbox `SIGKILL`ed in **`15.5 ms`**, `0` leaked `a2cc-job-*` dirs; normal `CloseWrite()` half-close clients unaffected |
| **Corrupted/partial cache & restart recovery** | No startup sweep; corrupt `output.bin` could be served blindly | Startup sweeps `.tmp-*`/`.evict-*`/incomplete/bad-SHA256 entries (`CacheCorrupt=2`); live read corruption detected, swept, and cleanly rebuilt |
| **Active reader during concurrent eviction** | N/A (no eviction) | Pinned reader completes with byte-exact `CacheHit=true` while eviction skips pinned entry |

### 4.3 Sandboxed Native Development E2E (MAME 0.285)
- **`build/tools/a2test emu -only maux-dev-e2e`: `PASS`** — full 10-step native Apple IIe `msh` + `vi`/`evi` + `cc` -> SSC/`a2netgw` -> sandboxed `a2cc` (with bounded queue, singleflight, peer-reset watcher, and bounded LRU cache) -> ZX02-4K download -> execution -> cache hit -> compile-error check.
- `build/tools/a2cc list -cache build/a2cc-e2e-cache/maux-dev-e2e` verified all 3 successful builds persisted cleanly (`9cad6af05d12437c` cc65 `3,522 B`, `9f063a2684e72700` llvm-mos `6,853 B`, `a10806d612b35f00` cc65 `3,526 B`, cache hit `crc=8c70e70c`, syntax-error build uncached).
- **Physical Apple IIe hardware:** Not tested (no physical hardware access performed).

---

## 5. Remaining Limitations & Integration Recommendations

1. **TCP clean `Close()` without `RST`:** Because A2CC v1 clients (`apps/maux/cc.c`) intentionally send TCP `FIN` (`shutdown(SHUT_WR)`) right after `REC_REQ_END`, TCP cannot distinguish a half-closed waiting client from a client that closed cleanly without `RST` until the server writes a response. Peer aborts (`RST`) cancel immediately (~15 ms). Silent non-RST drops can wait in the queue before the per-job `Timeout` (`30s`) starts. At defaults, a tail request can wait approximately 120 s plus 30 s compiling, exceeding the connection write deadline (`Timeout + 90s`); there is no independent queue-wait deadline. Full mid-compile liveness for silent drops would require a protocol v2 heartbeat record (out of scope for N18).
2. **Aggregate OS-level memory/disk isolation:** The compile-job limits are not hard aggregate bounds: compiler version probes bypass job admission, responses and pinned cache entries consume additional resources, and shared-root storage is unbounded. Hard aggregate RSS/task limits need cgroup v2 (`MemoryMax=`, `TasksMax=`), with sized storage for cache, jobs and any shared-root. See A2-016.
3. **Cross-process cache coordination:** `buildCache`'s in-memory LRU assumes one long-lived `a2cc serve` process per `CacheDir`. Occasional concurrent `a2cc exec` sharing the same directory is tolerated safely (via atomic rename + on-demand validation), though each process enforces eviction independently.
4. **Integration recommendation for Agent 2:** The RC3-rebased implementation commits are `85fd2c5` (concurrency/queue/dedup/cancellation) and `b130a07` (bounded LRU cache), with hardening in `16c71e2`. The original `95dbc31` and `e4c35fe` references predate that rebase. RC4 adoption requires independent qualification; do not infer it from this historical report.

---

## 6. RC3 Rebase, Independent Audit Hardening & Canonical Handoff (2026-12-04)

Rebased cleanly onto qualified **`integ-rc3-docs` (`fa40f77`; `integ-rc3` = `4b8caec`)** on isolated branch **`exp/a2cc-resource-mgmt-rc3`** (100% independent of unqualified RC4 `exp/rc3-mem-opt` / `qual/rc4`).

### 6.1 Hardening Fixes Applied Following Independent Concurrency & Security Audit
1. **Singleflight join-after-cancel race (`internal/ccsvc/service.go`):** When the final waiter cancels (`fb.waiters == 0`), immediately detach `fb` from `s.inflight` under `inflightMu` (and guard `runInflight`'s deferred delete with `s.inflight[buildID] == fb`). Prevents an immediately arriving identical build from joining a cancelled entry and spuriously failing with `ExitCode=124`. Verified by `TestSingleflightFreshBuildAfterLastWaiterCancels`.
2. **Bounded busy-reject workers (`internal/ccsvc/service.go`):** Guard busy-reject writes behind `rejectSem` (`cap = max(4, maxConns)`) tracked in `connWG`; excess flood connections beyond `rejectSem` are closed immediately without spawning unbounded goroutines or outliving `Serve()`.
3. **Concurrent corrupt-cache self-healing & strict validation (`internal/ccsvc/cache.go`):** Detach corrupt entries from `c.entries`/`c.lru` on first `!valid` read and stage-rename to `.evict-*` (calling `os.RemoveAll` only once `pins == 0`); sweep unindexed corrupt on-disk dirs in `Get`/`Put` and retry publication once; require non-empty `meta.SHA256`, allowlist aux filenames (`output.map`/`output.s`) with `os.Lstat` regular-file checks, and read `diag.txt` via bounded `readRegularFile`. Verified by `TestCacheSelfHealsCorruptEntryUnderConcurrentReaders`.
4. **Atomic shared-root publication (`internal/ccsvc/service.go`):** Use `os.CreateTemp` + `os.Rename` (`writeFileAtomic`) for both binary and `.a2meta.json` sidecar so concurrent deduplicated waiters cannot collide on `.tmp.<BuildID>`.
5. **Production orphan-workspace sweep (`cmd/a2cc/main.go`):** Exposed `-temp-dir` on `a2cc serve` defaulting to `<cache>/.jobs` so `sweepOrphanJobDirs` actively cleans crash-orphaned `a2cc-job-*` workspaces on restart.

### 6.2 RC3 Verification Summary
- **`go vet ./cmd/a2cc/... ./internal/ccsvc/...`:** PASS.
- **Historical `go test -race`:** The reported 20/20 result has no retained log and does not bind to the frozen RC3 candidate's 22 test functions; see coordination report A2-016. A2-024 subsequently rebound 22/22, 0 skips to the clean RC3 candidate, not this RC4 port.
- **Historical RC3 MAME result:** the run passed, but its binary was built from `8fbbf45` with `vcs.modified=true`, so it does not bind to the frozen candidate; see A2-016. Physical Apple IIe hardware was not tested.
- **Security boundary note:** `a2cc serve` remains a trusted-client service (plaintext TCP, loopback default `127.0.0.1:7700`); do not expose on untrusted networks without an authenticated tunnel.
