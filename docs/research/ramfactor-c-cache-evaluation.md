# RamFactor C Slice 1 — cache-policy evaluation (GH #81 / #77)

A2-4072. HOST model only: 0 kernel, Makefile or guest bytes, 0 MAME boots, 0 hardware access.
Tool: `tools/rf8m_cache_eval.c`; tests: `tests/host/test_rf8m_cache_eval.c`;
gate: `python3 -I -B scripts/host-tests.d/test-a2-A2-4072-ramfactor-c.py`.

## Model

- **Workloads** (deterministic, Wozix-shaped): 1 KiB Minix zones (2 × 512 B blocks), inode-table
  zones, root and `/bin` directories, 30-directory tree, 40 `/bin` images of 8–46 KiB (`sh` 30, `ls` 12,
  `du` 14, `find` 20, `cat` 8 KiB), indirect zones for images > 7 zones, and a 2 MiB bulk file.
  The workloads are `shell-spawn` (20×), `ls-/bin` (10×), `ls-al-/` (10×), `du-/bin` (5×), `find` (5×),
  and `concurrent` (4 bulk passes with an interactive `sh`/`cat` spawn every 64 bulk zones).
- **RamWorks (existing cache):** 64-zone (64 KiB) write-through LRU, consulted first in every policy.
- **RamFactor:** log-structured ring in blocks `[2, 2+budget)`. Budgets are 256 KiB, 1 MiB, 4 MiB and
  7.99 MiB (16,382 blocks after the 1 KiB guard), identical across policies.
- **Policies:** `disabled`; `exec-only` (whole `/bin` image per entry, used only when the image is not
  already RamWorks-resident, loaded straight into the process bank); `clean-block-only` (clean 1 KiB zones);
  `combined` (unified ring; exec misses don't also fill zone entries).
- **Cycles @1.023 MHz:** SmartPort read 32,800 cyc/512 B, RamFactor read 6,747 and write 6,175 cyc/512 B
  (measured, A2-4049/A2-4058). RamWorks copy 1,100 cyc/512 B and validation 48 cyc/hit are modeled
  (Trusted). `net_cycles_saved` is the `disabled` baseline cycles minus the policy cycles, so fills and
  validation are included. `tail_*` is the cost of an interactive exec; the `ALL` rows show the maximum over workloads.

## Summary (measured by the tool; the gate checks these rows verbatim)

| budget | policy | workload | hits | misses | evictions | duplicate_copies | avoided_smartport_reads | saved_process_banks | fill_cycles | validation_cycles | net_cycles_saved | tail_p95 | tail_max | stale |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 256 KiB | disabled | ALL | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1968000 | 1968000 | 0 |
| 256 KiB | exec-only | ALL | 130 | 7 | 0 | 72 | 4948 | 130 | 1556100 | 6240 | 142310304 | 1559000 | 2338500 | 0 |
| 256 KiB | clean-block-only | ALL | 1724 | 9681 | 9216 | 256 | 3448 | 0 | 119560350 | 82752 | -29812358 | 2338500 | 2338500 | 0 |
| 256 KiB | combined | ALL | 260 | 9750 | 8071 | 256 | 2976 | 68 | 119560350 | 12480 | -27076702 | 2338500 | 2338500 | 0 |
| 1 MiB | disabled | ALL | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1968000 | 1968000 | 0 |
| 1 MiB | exec-only | ALL | 130 | 7 | 0 | 72 | 4948 | 130 | 1556100 | 6240 | 142310304 | 1559000 | 2338500 | 0 |
| 1 MiB | clean-block-only | ALL | 2684 | 8721 | 7488 | 256 | 5368 | 0 | 107704350 | 128832 | 32019322 | 2338500 | 2338500 | 0 |
| 1 MiB | combined | ALL | 356 | 8742 | 7207 | 256 | 4896 | 116 | 107704350 | 17088 | 34796450 | 2338500 | 2338500 | 0 |
| 4 MiB | disabled | ALL | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1968000 | 1968000 | 0 |
| 4 MiB | exec-only | ALL | 130 | 7 | 0 | 72 | 4948 | 130 | 1556100 | 6240 | 142310304 | 1559000 | 2338500 | 0 |
| 4 MiB | clean-block-only | ALL | 9108 | 2297 | 0 | 257 | 18216 | 0 | 28367950 | 437184 | 445776314 | 1559000 | 2338500 | 0 |
| 4 MiB | combined | ALL | 6528 | 2304 | 0 | 257 | 17744 | 130 | 28367950 | 313344 | 448565538 | 1559000 | 2338500 | 0 |
| 7.99 MiB | disabled | ALL | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1968000 | 1968000 | 0 |
| 7.99 MiB | exec-only | ALL | 130 | 7 | 0 | 72 | 4948 | 130 | 1556100 | 6240 | 142310304 | 1559000 | 2338500 | 0 |
| 7.99 MiB | clean-block-only | ALL | 9108 | 2297 | 0 | 257 | 18216 | 0 | 28367950 | 437184 | 445776314 | 1559000 | 2338500 | 0 |
| 7.99 MiB | combined | ALL | 6528 | 2304 | 0 | 257 | 17744 | 130 | 28367950 | 313344 | 448565538 | 1559000 | 2338500 | 0 |

## Per-workload at 1 MiB

| budget | policy | workload | hits | misses | evictions | duplicate_copies | avoided_smartport_reads | saved_process_banks | fill_cycles | validation_cycles | net_cycles_saved | tail_p95 | tail_max | stale |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 MiB | disabled | shell-spawn | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 66000 | 1968000 | 0 |
| 1 MiB | disabled | ls-/bin | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 787200 | 787200 | 0 |
| 1 MiB | disabled | ls-al-/ | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 787200 | 787200 | 0 |
| 1 MiB | disabled | du-/bin | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 918400 | 918400 | 0 |
| 1 MiB | disabled | find | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1312000 | 1312000 | 0 |
| 1 MiB | disabled | concurrent | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1968000 | 1968000 | 0 |
| 1 MiB | exec-only | shell-spawn | 0 | 1 | 0 | 30 | 0 | 0 | 370500 | 0 | -370500 | 66000 | 2338500 | 0 |
| 1 MiB | exec-only | ls-/bin | 0 | 1 | 0 | 12 | 0 | 0 | 148200 | 0 | -148200 | 935400 | 935400 | 0 |
| 1 MiB | exec-only | ls-al-/ | 0 | 1 | 0 | 12 | 0 | 0 | 148200 | 0 | -148200 | 935400 | 935400 | 0 |
| 1 MiB | exec-only | du-/bin | 0 | 1 | 0 | 14 | 0 | 0 | 172900 | 0 | -172900 | 1091300 | 1091300 | 0 |
| 1 MiB | exec-only | find | 4 | 1 | 0 | 4 | 160 | 4 | 247000 | 192 | 18883688 | 1559000 | 1559000 | 0 |
| 1 MiB | exec-only | concurrent | 126 | 2 | 0 | 0 | 4788 | 126 | 469300 | 6048 | 124266416 | 404868 | 2338500 | 0 |
| 1 MiB | clean-block-only | shell-spawn | 0 | 32 | 0 | 32 | 0 | 0 | 395200 | 0 | -395200 | 66000 | 2338500 | 0 |
| 1 MiB | clean-block-only | ls-/bin | 0 | 19 | 0 | 19 | 0 | 0 | 234650 | 0 | -234650 | 935400 | 935400 | 0 |
| 1 MiB | clean-block-only | ls-al-/ | 0 | 16 | 0 | 16 | 0 | 0 | 197600 | 0 | -197600 | 935400 | 935400 | 0 |
| 1 MiB | clean-block-only | du-/bin | 0 | 62 | 0 | 62 | 0 | 0 | 765700 | 0 | -765700 | 1091300 | 1091300 | 0 |
| 1 MiB | clean-block-only | find | 316 | 80 | 0 | 64 | 632 | 0 | 988000 | 15168 | 15462328 | 1559000 | 1559000 | 0 |
| 1 MiB | clean-block-only | concurrent | 2368 | 8512 | 7488 | 63 | 4736 | 0 | 105123200 | 113664 | 18150144 | 2338500 | 2338500 | 0 |
| 1 MiB | combined | shell-spawn | 0 | 33 | 0 | 32 | 0 | 0 | 395200 | 0 | -395200 | 66000 | 2338500 | 0 |
| 1 MiB | combined | ls-/bin | 0 | 20 | 0 | 19 | 0 | 0 | 234650 | 0 | -234650 | 935400 | 935400 | 0 |
| 1 MiB | combined | ls-al-/ | 0 | 17 | 0 | 16 | 0 | 0 | 197600 | 0 | -197600 | 935400 | 935400 | 0 |
| 1 MiB | combined | du-/bin | 0 | 63 | 0 | 62 | 0 | 0 | 765700 | 0 | -765700 | 1091300 | 1091300 | 0 |
| 1 MiB | combined | find | 4 | 81 | 0 | 64 | 160 | 4 | 988000 | 192 | 18142688 | 1559000 | 1559000 | 0 |
| 1 MiB | combined | concurrent | 352 | 8528 | 7207 | 63 | 4736 | 112 | 105123200 | 16896 | 18246912 | 2338500 | 2338500 | 0 |

## Findings

1. **`exec-only` is the only policy that's net-positive at every budget**: +142,310,304 cycles over the six
   workloads, using only 1,556,100 fill cycles and ≤ 72 KiB of RamFactor. It saves 130 process-bank staging copies.
   The gain shows up when bulk I/O evicts RamWorks (`concurrent`: +124,266,416, interactive exec p95 404,868 vs
   1,968,000 cycles disabled) and in `find`. When the image stays RamWorks-resident (`shell-spawn`, `ls`), its only cost is a single
   cold fill (−148,200 to −370,500).
2. **`clean-block-only` loses at 256 KiB (−29,812,358)**. Streaming 2 MiB of bulk data thrashes the ring (9,216 evictions).
   It is marginal at 1 MiB (+32,019,322) and wins only once the bulk working set fits (≥ 4 MiB: +445,776,314).
   Most of its fill cost buys RamWorks duplicates (`duplicate_copies` 256).
3. **`combined` (unified)** follows `clean-block-only`: the bulk stream evicts exec entries (256 KiB: −27,076,702).
   It is the best policy at ≥ 4 MiB (+448,565,538), but only with a partition or a bulk-bypass rule.
4. **Safety:** every row records 0 stale reads and 0 hardware rejects.

## go/no-go recommendation

- **GO: Slice 2 = `exec-only`** (GH #29 alignment). Use a small fixed partition (≤ 256 KiB), validate the generation on
  every hit, check RamWorks residency first, and stay drop-at-boot by default.
- **NO-GO for now: `clean-block-only` and unified `combined`** in `os/`. Revisit as a *partitioned* combined policy
  with a sequential-bulk bypass, which needs ≥ 4 MiB of evidence on real traces before any kernel bytes.
- Before kernel work, replace the synthetic traces with an EMU/PHYSICAL block trace capture.

## Authoritative-SD invalidation & boot-safety contract (fault-tested)

- Write, truncate, unlink+recreate and rename/replace invalidate every entry of the inode immediately, and
  hits re-validate the inode generation. Mount/media change and OS image update drop all entries. Negative controls
  prove the oracle detects stale reads when both layers are disabled, and that generation validation alone still catches them.
- An interrupted fill (`filling=1`) is never served. If persisted, it makes boot fail closed.
- **drop-at-boot** is the default. The opt-in restore needs the `RFC1` magic, matching image identity, a CRC-32 over the table,
  per-record bounds, and an SD generation equal to the current one. Any failure drops the whole cache. All single-bit
  flips, 2,000 random multi-byte corruptions and a zeroed SRAM (battery loss) give 0 false restores.
- Block addresses ≥ 16384 (bit-23 `$800000` alias) are rejected before access. Writes to blocks 0..1 are rejected
  (first-1 KiB guard). Forged records with a good CRC that point at either are rejected at boot.

## Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** the policy engine and invalidation logic as modeled, deterministic under plain and ASan+UBSan builds.
- **Tested:** the fault matrix above and the 4 budgets × 4 policies × 6 workloads replay.
- **Trusted:** the synthetic traces stand in for real Wozix access, the RamWorks copy/validation cycle constants, the 64 KiB RamWorks
  size, and the ring (FIFO) allocator in place of LRU.
- **Out of Scope:** kernel integration, real RamFactor hardware, the PR #175 driver, and SHA-256 metadata (CRC-32 modeled).
