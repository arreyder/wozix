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

Totals ≈ 25 B flat (fits the 64 B) but ≈ 165 B VRES against 79 B free — **short by ~86 B, so a new or enlarged blob region is required** (flagged, not fitted; recalibrated in §6 to a ~20-30 B gap with ranked options). VBOOT (2 B free) is boot-only and unusable. What Agent 3 must measure first: the play-image link map for a ≥200 B free block reachable without bank switching, or headroom above `$12FF` to grow VRES (file:line evidence from the built map, same method as `byte-cost.md`). KSEG/LSEG were untouched by Phase 2 (3049/2045 B) but their free space is unmeasured — do not assume it.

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

## 6. Measured placement (A2-607; HOST, from the df059e7 build artifacts)

Per-op VRES costs measured from `build/maux-vfs/vfsmaux.lst` (a2-587 tree @ `df059e7`, same commit): the OPEN downcall encode is 14 B (offsets `0xA8-0xB5`: opcode + `jsr preq0` + flags + `jsr VFS_GO`); the path-match prefix (`0x30-0x96`) is shared and already paid; GFI reply translation (~59 B) is GFI-specific and not a template for the new ops. Recalibrated new-op costs (MODEL, to confirm at assembly): CREATE ~20 B, UNLINK ~15 B, TRUNC ~15 B, SYNC ~10 B, RENAME ~28 B (two pathnames), WRITE VRES encode ~15 B. Flat parts unchanged from §2 (~25 B total, fits the 64 B).

Revised VRES total ≈ 100-110 B against ~80 B free (`$12AD-$12FF`; CODE ends `$128A`, DATA ends `$12AC` per the `vfsmaux.map` segment list; A2-587 reports 689 used / 79 free). The A2-606 shortfall estimate (~86 B) was conservative; the measured gap is **~20-30 B** — still does not fit, but the fix is smaller.

**VRES cannot grow past `$12FF`:** LSEG occupies `$1300-$1FFF` (8 pages code+cells `$1300-$1AFF`, then `LP_MAST`/`LP_IDX0`/`LP_SLOT`, `LSEG_TOP $2000`; layout pinned by `check_lseg.py` — `mm.lseg.equ` ruling 2026-10-10, cited from the play listing). The `$BF10` mailbox is a 16 B transient swap window, not a home. KSEG free space is unmeasured (see below).

Ranked options (Agent 3 decides; all sizes MODEL until assembled):

1. **Table-driven encode in the VRES tail (recommended).** One loop over an op table (`op, mode-flag, aux-flag`) instead of five inline encodes: ~20-30 B table + ~25 B loop ≈ 50-65 B VRES total with WRITE, vs ~110 B inline. Fits the ~80 B with margin, no layout change, fails closed at assembly time (ca65 errors on overflow). RENAME's second pathname rides one extra flag bit.
2. **Defer RENAME to Phase 3b.** Without RENAME the VRES total is ~75 B — fits, but with ~5 B of margin, which one instruction can erase. Safe to attempt only because overflow fails at build time, not at runtime; fall back to option 1 on overflow.
3. **New blob region.** Only if 1 and 2 both fail: needs a ≥64 B main-RAM home reachable without bank switches. None identified — every candidate surveyed is taken (flat 64 B spoken for by §2's hooks; page-1 windows are reserved; bank `$3B` holds the C image; LC residency needs a bank-mapping audit). An EMU run must prove any new home.
4. **KSEG home (ruled out by measurement).** KSEG ends at `$DFE9` (LC bank 2 `$D400-$DFFF`), leaving ~22 B before the top minus an unmeasured trailing BSS arena — effectively nothing. LSEG notes ~18 B free (`loopseg.s:915`, main RAM). Neither fits even the reduced overflow, before considering that LC-banked encode code would need its own bank-mapping audit. Do not pick.

Unresolved / to measure (HOST-readable, no EMU needed): exact per-op bytes at assembly (ca65 reports overflows); VRES tail byte-exact free after the table lands. Unresolved / EMU-only: nothing in placement — but the §4 stack re-measurement gates all of it.
