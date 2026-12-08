# M7+ Phase 0: RamWorks Bank Map & Scheduler Preemption Audit (Minix v2 VFS)

- **Status:** measurement-backed static audit (HOST-only; no code, no MAME).
- Parent spec: [minix-v2-vfs.md](minix-v2-vfs.md) §3.2 (bank indices),
  §5-R2 (scheduler), §3.3 (LC baseline). This document closes all three.
- **Source pins:** maux v1.0 `599db109` (pinned clone, read-only);
  apple2-lab `third_party/patches/maux/0001–0007` (read-only);
  `PCB_COUNT equ 48` (`inc/mm.annex.equ:58`); flat-kernel ceiling
  `$A69F`/`PT_HOLD $A7E8`/329 B free (re-verified A2-530/A2-535/A2-540).
- **Correction to the A2-538 draft:** "47 process banks" was shorthand. Exact:
  PCB table 48 entries; process free-list cap `PBP_FLCAP = PCB_COUNT-2 = 46`
  (`process.s`, `0003` patch); bank 0 reserved. Usable process banks ≤ 46.

## 1. Exact RamWorks 64-bank allocation map (4 MiB RamWorks IIII)

### 1.1 How banks are discovered and divided (measured, not assumed)

- `BankProbe` (`src/kernel/bankprobe.s`) writes descending signatures and builds
  `FREECOUNT`/`FREELIST` in the `$9xxx` safe zone (outside both video holes, no
  80STORE dependency; runtime-only RAM, never in the 512 B boot image). Worst
  case 127 entries (128 bank numbers minus mandatory bank-0 reservation); the
  **process** free list is separately capped at `PBP_FLCAP = 46`.
- `0002` wires the probed free list + `sh` `BGMAX`; `0003` raises `BGMAX` 40→46
  to track the cap (`4*BGMAX+4 < 256` keeps the shell's 8-bit arena clear valid).
- `0004` (new `src/kernel/procpool.s`, 286 lines) defines **SYS_POOL**: every
  distinct bank **past the free-list cap** (`K_POOL_ADD`) becomes pool stock,
  lent per-pid and reclaimed on death (`POOL_RELEASE` via `PRC_FREE_BANK`).

### 1.2 The map on a 64-bank part (banks 0–63)

| Banks | Count | Role | Owner / mechanism |
|---|---|---|---|
| 0 | 1 | Reserved (kernel/OS use; never in any freelist) | BankProbe exclusion |
| 1–46 | 46 | Process banks (free-list cap `PBP_FLCAP`) | `process.s` PCB table (48 entries, 46 listable) |
| 47–58 | 12 | SYS_POOL (past-cap banks, low part) | `procpool.s` `K_POOL_ADD`/`POOL_RELEASE` |
| 59–63 | 5 | **VFS reservation (carve-out, see 1.3)** | boot carve, before pool handoff |

VFS internal layout of banks 59–63: bank 59 = VFS code + inode table + fd
table (resident, 64 KiB); banks 60–63 = LRU block cache, 2-bank minimum
(60–61) scaling to 4 (60–63) under pressure, never beyond. Total 192–320 KiB.

### 1.3 Reservation strategy (normative): top-down carve at boot

Carve banks 59–63 from the **top of the detected** RamWorks set at boot,
**before** the remainder is handed to the process freelist / `K_POOL_ADD`.
Top-down (not fixed indices alone) because smaller parts must still work: on a
part with fewer than 64 banks the carve takes the top 5 *detected* banks, and
refuses to boot VFS if fewer than 8 total banks are present (1 VFS + 2 cache +
5 minimum process/pool — else the machine stays ProDOS-only, loudly).

**Boot self-test assertion (normative, must halt loudly):** after the carve and
after freelist/pool construction, assert for each reserved bank `59 ≤ b ≤ 63`
(or top-5 equivalent): `b ∉ FREELIST[0..FREECOUNT)` AND `b ∉ pool inventory`.
On violation: print `VFS BANK COLLISION $xx` to the console and hang (do not
return to the scheduler — a collision is silent corruption, never a survivable
error). Re-run the assertion after any `K_POOL_ADD` (pool growth must never
absorb a reserved bank).

### 1.4 Why this placement is collision-free by construction

Process banks come only from the probed freelist (cap 46, low banks first);
pool banks come only from `K_POOL_ADD` (past-cap banks, ascending). A top-down
carve removes the top 5 before either consumer sees them, so neither allocator
can ever name a VFS bank without tripping the 1.3 assertion. `SYS_POOL`
boundaries are not moved; the carve shrinks pool stock by exactly 5 banks on a
64-bank part (47–58 remain, still 12 pool banks).

## 2. `K_NOSWITCH` / `SEI` / scheduler preemption audit

### 2.1 Mechanism inventory (all sites read)

- `K_NOSWITCH` (`sched.s:149-155`): nonzero = non-reentrant critical section
  live → **`SCH_TICK` must NOT preempt**. Owned by the MLI wrappers: every one
  of the 22 `procmli.s` wrappers sets `K_NOSWITCH=1` + `cli`, calls MLI, then
  `sei` + clears. `procdev.s` block wrappers (`$80`/`$81`) use the same bracket.
  In-syscall wakes (`K_SLP_ARM`/`K_WAKE_PEND`) defer to the next safe tick —
  never taken with the flag honoured first.
- `SEI`/`CLI`: `timer.s` uses short `php`/`sei` windows for vector/LC
  manipulation only (3 sites); `sched.s` proper uses none outside init; the MLI
  bracket is `cli`-inside by design (ProDOS is built for interrupt-enabled
  callers; masking loses ticks/type-ahead — documented in `procmli.s:16-36`).
- Scheduler files touched: `sched.s` (3 `K_NOSWITCH` refs), `sched2.s` (1),
  `process.s` (1), `procfd2.s`/`procfile.s` (dup2/close paths), `procdev.s`.

### 2.2 Preemption & interrupt contract (normative for the VFS/driver)

- **(a) SmartPort 512 B driver (`JSR $Cn00`):** SmartPort firmware does NOT
  require `SEI` — it runs with interrupts enabled like any well-behaved
  firmware (same posture as the MLI bracket). A 512 B READ/WRITE at 1 MHz bus
  speeds holds no kernel lock longer than the transfer itself (~ms); the 60 Hz
  timer and 6551 serial ISR keep running. Rule: **do NOT wrap SmartPort calls
  in `sei`** (would drop timer ticks exactly like the old masked-MLI bug);
  **DO hold `K_NOSWITCH`** across a zone pair (two blocks) so `SCH_TICK` cannot
  preempt between halves and observe/reuse a torn cache bank.
- **(b) VFS bank switching & LRU mutations:** hold `K_NOSWITCH` across
  (i) cache-bank remap + dirty-bit set, (ii) inode-table `nlinks`/`size`
  updates, (iii) bitmap alloc/free. It may be **released between whole 1 KiB
  zone reads** (each zone read is idempotent — re-reading after a preemption
  is always safe). Never hold it across a SmartPort *retry loop* (bounded
  retries only, then error out and release).
- **(c) P13 chunked cold-load preemption once `SYS_SPAWN` reads Minix:**
  `spawnbl.s`/`spawnpl.s` are the builtin-vs-plain loader twins (measured
  ±152 B image cost, not a scheduler patch). **There are no `0013`–`0015`
  patches in this tree** (`third_party/patches/maux/` ends at `0007`) — the
  "P13" reference is the in-tree chunked *loader*, not a patch series. Its
  preemption safety comes from restartable reads: since `vfs_read` is re-entrant
  per fd offset (2.2(b) above), chunk boundaries are safe preemption points by
  construction. No loader change is required for the VFS cutover beyond
  pointing `PRC_LD_FL_IMG` at `vfs_read`.

## 3. Language Card resident map baseline

- Flat kernel (measured, all three cross-reviews agree): image ends `$A69F`,
  `PT_HOLD` `$A7E8`, **329 B free**. The VFS flat footprint (trampoline + bank-
  switch stubs + SmartPort glue) must fit **inside** those 329 B — no flat
  growth is budgeted.
- LC facts (lab-measured, `docs/lc-overlays.md`): process LC RAM Bank 2
  (`$C08B`) `$D000–$FEFF` = 12,032 B (current `msh`/`awk` overlay destination);
  alternate Bank 1 (`$D000–$DFFF` via `$C083`) unused by userland. ProDOS 8
  occupies LC for the kernel + `$BF00–$BFFF` global-page semantics.
- Trampoline budget: **~50–100 B in flat memory** (a `$9xxx`-safe-zone or
  page-1-resident stub in the `bankprobe.s` precedent: runtime-only RAM,
  outside video holes, no 80STORE dependency). Contents: bank-switch +
  SmartPort entry + hang-on-collision. It must live OUTSIDE any reclaimed LC
  region and outside the 329 B flat budget's other claimants (measured at
  Phase-5 eviction, not estimated here).

## 4. What Phase 0 still must measure on the bench (not in this static audit)

1. Exact top-5 bank numbers on the target RamWorks IIII + the 1.3 self-test
   firing once by forced collision (prove the halt path, not just the code).
2. SmartPort 512 B transfer latency distribution (worst case bounds the
   `K_NOSWITCH` hold time in 2.2(a)).
3. LC eviction byte count against the live map (feeds the §3.3 reclaim figure).
