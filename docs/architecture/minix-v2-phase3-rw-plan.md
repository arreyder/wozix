# M7 Phase 3: read-write Minix mount in maux — implementation plan (A2-606)

For Agent 3 to implement directly on `feat/a2-587-maux-minix-ro-mount`
(`df059e7`, patch 0018). Phase 2 ([A2-587](~/[internal-coordination]): HOST+EMU PASS, flat `$A7A8`/64 B free, VRES 689/768 B, VBOOT 510/512 B) proved the route; this plan adds writes. All byte counts are MODEL estimates calibrated from Phase 2's measured per-file deltas (`byte-cost.md`: fd-op arms 10–20 B, `procdev.s` glue +189 B for the whole boot/VFS_GO path). Anything marked "to measure" needs a MAME or link-map run, not a guess.

## 1. Scope: what becomes served

Map to `VFS_*` per the A2-605-corrected table (`vfs_disp.h` @ `803520c`: `MOUNT 01 OPEN 02 READ 03 WRITE 04 CLOSE 05 CREATE 06 MKDIR 07 UNLINK 08 RMDIR 09 RENAME 0A STAT 0B TRUNC 0C SYNC 0D SEEK 0E`):

| MLI call | VFS op | Notes |
|---|---|---|
| WRITE (`$CA/$CB`) | `VFS_WRITE` (`0x04`) | New arm in `PRC_FILE_WR` (procfile2.s area), mirroring the READ arm's tag routing + 512 B chunk loop; update the OFT mark/EOF cache after each chunk |
| CREATE (`$C0`) | `VFS_CREATE` (`0x06`) | Downcall via extended `vfs_path` (mailbox: path, mode, aux); pass MLI aux through to `gid` at create time (no SETATTR needed on this path) |
| DESTROY (`$C1`) | `VFS_UNLINK` (`0x08`) | Same shape as CREATE; dirs go through the same op (no separate RMDIR row — matches Phase 2) |
| RENAME (`$C2`) | `VFS_RENAME` (`0x0A`) | Old+new pathnames (same-dir enforced by caller, unchanged); largest new encode (~40 B VRES, MODEL) |
| SET_EOF (`$D0`) | `VFS_TRUNC` (`0x0C`) | Size only; update cached EOF on success |
| FLUSH (`$CD`) | `VFS_SYNC` (`0x0D`) | Scoped to the file's zones (correctness superset, as Phase 2) |
| SET_MARK/GET_MARK (`$CE/$CF`) | none (shim, as Phase 2) | Already correct: marks are the fd-table `pos` field; after writes the shim must also refresh the cached EOF |
| CLOSE | `VFS_CLOSE` (`0x05`, exists) | Add cache-sync before the existing CLOSE arm (see §3) |

Stays refused, unchanged: everything else under `/mnt/MINIX` still falls to `VR_XLATE` → `VR_MNTCK` `$45`; `SET_FILE_INFO` stays decomposed read-only (no size change through it); `VFS_SEEK`/`VFS_RMDIR`/`VFS_MOUNT` have no MLI row (documented absences, A2-605).

Write-intent OPEN — two options, no decision here: (a) keep Phase 2 (any intent opens; first WRITE returns `$2B` if the mount ever goes read-only) — minimal diff, matches ProDOS-on-R/O-media semantics; (b) refuse write-intent opens at OPEN time — fail-fast but observable behavior change vs ProDOS. Lean: (a).

## 2. Byte placement (MODEL estimates; flat 64 B + VRES 79 B free per `byte-cost.md` + A2-587 §Placement)

| Hook | Est. | Home |
|---|---|---|
| WRITE arm (`PRC_FILE_WR` tag branch + mark/EOF refresh) | ~15 B flat + ~15 B VRES encode | Flat arm as in Phase 2 (procfile2.s arms were 10–20 B); encode beside the READ downcall in VRES |
| OPEN write-intent check (only if option (b)) | ~8 B flat | Same OPEN hook |
| CREATE / UNLINK / TRUNC / SYNC downcalls | ~25–30 B each VRES | Extend `vfs_path` in VRES (it already does OPEN/GFI encodes) |
| RENAME downcall (two pathnames) | ~40 B VRES | Same |
| CLOSE cache-sync hook | ~10 B flat + VFS-side flush (already in core) | Flat CLOSE arm |

Totals ≈ 25 B flat (fits the 64 B) but ≈ 165 B VRES against 79 B free — **short by ~86 B, so a new or enlarged blob region is required** (flagged, not fitted). VBOOT (2 B free) is boot-only and unusable. What Agent 3 must measure first: the play-image link map for a ≥200 B free block reachable without bank switching, or headroom above `$12FF` to grow VRES (file:line evidence from the built map, same method as `byte-cost.md`). KSEG/LSEG were untouched by Phase 2 (3049/2045 B) but their free space is unmeasured — do not assume it.

## 3. Semantics (options, not decisions)

- **Mark/EOF caching:** keep Phase 2's slot-store mark bytes; after every successful WRITE chunk and TRUNC, refresh cached EOF (else `GET_EOF` lies until remount). Cost: included in the WRITE-arm estimate.
- **`VFS_SYNC` timing:** CLOSE and FLUSH issue SYNC (scoped to the file's zones); bye-path sync rides the existing `vfs_shutdown`. RamWorks LRU dirty blocks: write-back with these sync points vs write-through — write-back matches the core's cache design; the power-loss window (dirty blocks since last SYNC) is inherent and identical to ProDOS's cache window. No new guarantee is offered.
- **Refnum aliasing:** each OPEN takes its own VFS refnum into `OFT_REFNUM` (+`$80` tag), so RD+RW opens of one file are independent entries; CLOSE frees exactly its own refnum. No sharing, no last-close-wins rule needed.
- **Chunk loop:** writes reuse the `PRC_FILE_READ` loop shape via `PRC_FILE_WR` (kdevblk.s:379 documents the mirror convention): one 512 B lap per downcall, short/partial counts terminate the lap, error byte aborts the loop.
- **CREATE of executables + Q1/Q7:** MLI CREATE carries `aux_type`, so store it to `gid` verbatim at create time (A2-593 rule); natively created files without aux keep `gid` 0 and are refused at spawn exactly as aux 0 is today. Q1 (`VFS_SETATTR` carrying mode/mtime/gid) stays the only way to chmod or set gid post-creation — present scope needs no decision. Q7 is **owner decision pending** (A2-596 reconcile): implement the A2-593 refuse rule as specified; do not add a `$0800` substitution.

## 4. Stack/IRQ (blocked on A2-603)

Phase 2's open risk stands: 116 B deep (`$018C`), 12 B margin; worst-case 94 + 42 = 136 B over the 128 B budget (A2-587 §Stack). The write path adds downcall encode + cache-touch depth on top — **do not run Phase 3 MAME until A2-603 re-measures**. If A2-603 lands SP-upcall IRQ masking, budget the WRITE arm's extra depth against the new measured margin before wiring the remaining downcalls.

## 5. Test plan

- **HOST:** extend the VFS sim/disp suites with write/read-back round-trips on a scratch image, then `a2minix fsck` + `/sbin/fsck.minix -f` clean; manifest import of an x-bit file with explicit aux still lands `gid` verbatim (A2-595 gate).
- **EMU (target profile, single-card rig):** `echo hello > /mnt/MINIX/HELLO` + `cat` round-trip; `cp` a ProDOS file to Minix and back byte-identical; `rm`, `mv` (same-dir), `truncate` via SET_EOF + GET_EOF check; post-run unit-2 `fsck` clean both checkers; ProDOS volume reads/writes unaffected in the same session; `maux-minix` + `maux-tcp` + `contend_spawn` regressions still PASS.
- **MAME budget (MODEL):** A2-587 spent 12 runs incl. 2 voided; budget a similar envelope (~10–15 runs) with the first run reserved for the stack re-measurement from §4.
