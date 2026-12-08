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

## 2. Byte placement (MODEL estimates; flat 70 B + VRES 8 B free per A2-603 — was 64/79 B at A2-587)

A2-603 changed the board: patch 0019 grew VRES 689 → 760 of 768 B (**8 B free**), while the flat image gained 6 B (64 → **70 B** free). VRES-tail placement is dead — even one inline downcall encode (~15-20 B) no longer fits. All new encode logic therefore lives in **flat**, calling into VRES (`vfs_call`, `preq` helpers) by address, exactly as the existing flat hooks already do.

| Hook | Est. | Home |
|---|---|---|
| WRITE arm + mark/EOF refresh + encode | ~25 B flat | Flat `PRC_FILE_WR` arm (procfile2.s arms were 10-20 B in Phase 2) |
| OPEN write-intent check (only if option (b)) | ~6 B flat | Same OPEN hook (or drop it: option (a) costs 0) |
| CREATE / UNLINK / TRUNC / SYNC encodes | table-driven, see §6 | Flat shared loop + table (not VRES) |
| RENAME encode (two pathnames) | table + flag bit, see §6 | Flat shared loop + table, or deferred |
| CLOSE cache-sync hook | ~8 B flat + VFS-side flush (already in core) | Flat CLOSE arm |

VRES takes **zero new bytes**. VBOOT (2 B free) is boot-only and unusable. KSEG ends at `$DFE9` (~22 B max before the top, less the BSS arena — measured, ruled out); LSEG notes ~18 B free (measured, ruled out); `$BF10` is a transient swap window, not a home; above `$12FF` is LSEG (pinned by `check_lseg.py`), so VRES cannot grow. Details and fallbacks in §6.

## 3. Semantics (options, not decisions)

- **Mark/EOF caching:** keep Phase 2's slot-store mark bytes; after every successful WRITE chunk and TRUNC, refresh cached EOF (else `GET_EOF` lies until remount). Cost: included in the WRITE-arm estimate.
- **`VFS_SYNC` timing:** CLOSE and FLUSH issue SYNC (scoped to the file's zones); bye-path sync rides the existing `vfs_shutdown`. RamWorks LRU dirty blocks: write-back with these sync points vs write-through — write-back matches the core's cache design; the power-loss window (dirty blocks since last SYNC) is inherent and identical to ProDOS's cache window. No new guarantee is offered.
- **Refnum aliasing:** each OPEN takes its own VFS refnum into `OFT_REFNUM` (+`$80` tag), so RD+RW opens of one file are independent entries; CLOSE frees exactly its own refnum. No sharing, no last-close-wins rule needed.
- **Chunk loop:** writes reuse the `PRC_FILE_READ` loop shape via `PRC_FILE_WR` (kdevblk.s:379 documents the mirror convention): one 512 B lap per downcall, short/partial counts terminate the lap, error byte aborts the loop.
- **CREATE of executables + Q1/Q7:** MLI CREATE carries `aux_type`, so store it to `gid` verbatim at create time (A2-593 rule); natively created files without aux keep `gid` 0 and are refused at spawn exactly as aux 0 is today. Q1 (`VFS_SETATTR` carrying mode/mtime/gid) stays the only way to chmod or set gid post-creation — present scope needs no decision. Q7 is **owner decision pending** (A2-596 reconcile): implement the A2-593 refuse rule as specified; do not add a `$0800` substitution.

## 4. Stack/IRQ (A2-603 landed — gate lifted with a new budget)

A2-603 closed Phase 2's open risk by depth cut, not masking (masking the ~9,168-cycle firmware call would overrun the 6551 receive): deepest write now `$0194`, **20 B margin**, static bound within the 128 B budget (firmware `$01A9` → `$0180`). The write path still adds encode + cache-touch depth on top — budget each new hook against the 20 B margin as it is wired, and re-measure (same taps) before MAME. If any hook pushes the observed deepest write past `$0190`, stop and shrink before proceeding.

## 5. Test plan

- **HOST:** extend the VFS sim/disp suites with write/read-back round-trips on a scratch image, then `a2minix fsck` + `/sbin/fsck.minix -f` clean; manifest import of an x-bit file with explicit aux still lands `gid` verbatim (A2-595 gate).
- **EMU (target profile, single-card rig):** `echo hello > /mnt/MINIX/HELLO` + `cat` round-trip; `cp` a ProDOS file to Minix and back byte-identical; `rm`, `mv` (same-dir), `truncate` via SET_EOF + GET_EOF check; post-run unit-2 `fsck` clean both checkers; ProDOS volume reads/writes unaffected in the same session; `maux-minix` + `maux-tcp` + `contend_spawn` regressions still PASS.
- **MAME budget (MODEL):** A2-587 spent 12 runs incl. 2 voided; budget a similar envelope (~10–15 runs) with the first run reserved for the stack re-measurement from §4.

## 6. Measured placement (A2-608; HOST — supersedes the A2-607 revision: A2-603 grew VRES 689 → 760 of 768 B, so only 8 B are free and every VRES-resident option below is dead)

Per-op costs re-measured from the `vfsmaux.lst` @ `1dec5ef` (fresh scratch build; the OPEN encode is still ~14-15 B with the same shape — `lda #op`, `jsr preq0`, flags, `jsr VFS_GO` — shifted by 0019's additions; `preq`/`preq0` shared helpers unchanged): CREATE ~20 B, UNLINK ~15 B, TRUNC ~15 B, SYNC ~10 B, RENAME ~28 B (two pathnames), WRITE encode ~15 B. VRES map confirms CODE ends `$12D3`, DATA ends `$12F7` (8 B free). A2-607's table-driven-VRES-tail recommendation is **withdrawn** — a 50-65 B table + loop cannot fit in 8 B, and VRES cannot grow past `$12FF` (LSEG `$1300-$1FFF` pinned by `check_lseg.py`; KSEG ends `$DFE9`, ~22 B max, ruled out; LSEG notes ~18 B, ruled out; `$BF10` is a transient window).

The viable home is **flat only** (70 B free, end `$A7A2`): the new encode loop calls into VRES (`vfs_call`, shared `preq` helpers) and writes the VREQ at `$1009` by address, exactly as the existing flat hooks already do — no address-space constraint is violated.

Ranked options (Agent 3 decides; all sizes MODEL until assembled):

1. **Table-driven encode in flat (recommended).** One loop over an op table instead of five inline encodes: ~20-25 B table + ~25 B loop + WRITE arm/mark (~25 B) + CLOSE sync hook (~8 B) ≈ 65-70 B total — fits the 70 B, margin thin. Fails closed at assembly (ca65 errors on overflow). RENAME's second pathname rides one extra flag bit.
2. **Defer RENAME to Phase 3b as margin insurance.** Without RENAME the flat total is ~55-60 B (10+ B margin). Do this first if the full table does not assemble cleanly; fall back to option 1's shape minus one row.
3. **New blob region.** Only if 1 and 2 both fail: needs a ≥64 B main-RAM home reachable without bank switches. None identified — every candidate surveyed is taken (flat 70 B spoken for; page-1 windows reserved; bank `$3B` holds the C image; LC residency needs a bank-mapping audit). An EMU run must prove any new home.

### Flat reclaim candidates (A2-619; HOST-measured from the a2-609 play listing — new kernel patch required, propose; do not implement here)

The play image has two large families of byte-identical error tails, all calling the same `PRC_FAIL_A` (`jsr $902B`, verified by label in the listing):

| Family | Shape (bytes) | Sites | Files | Saving |
|---|---|---|---|---|
| `lda #imm; jsr PRC_FAIL_A; sec; rts` (7 B) | `A9 xx 20 2B 90 38 60` | 28 | 9 | 2 B x 28 minus 5 B stub = **51 B** |
| `lda #imm; jsr PRC_FAIL_A; rts` (6 B, no `sec`) | `A9 xx 20 2B 90 60` | 52 | 17 | 1 B x 52 minus 4 B stub = **48 B** |

Two stubs (`fail_sec: jsr FAIL_A / sec / rts`; `fail_nosec: jsr FAIL_A / rts`, 9 B total, resident in flat) reclaim **~99 B** for a new kernel patch (next number after 0019, not piggybacked on a qualified patch). Each call site becomes `lda #imm; jsr stub` (5 B). Semantics are byte-identical by construction (same instructions, same order; `jsr`/`rts` preserve A; flags identical; +2 transient stack depth on error paths only, against the 20 B margin). Counts are flat-image only: 13 further identical tails live in KSEG (`$D400-$DFFF`, LC-banked at execution) and are explicitly excluded — a flat stub is unreachable from banked code, and a KSEG-local stub would save KSEG bytes (no flat-budget benefit) for added bank complexity. With reclaimed space the flat budget becomes ~169 B free, and even the inline downcalls from section 2 (~143 B) fit with ~25 B margin — so the reclaim patch, if landed first, makes options 1 and 2 above comfortable instead of tight, and RENAME deferral unnecessary. Ranked first because it is the only candidate that is simultaneously large enough (~99 B is over 2x the ~40 B ask), low-risk (cold error paths only; fully machine-verifiable by diffing the listing before/after), and fail-closed (ca65 plus `check-kledger` plus `check-patched` plus `check-teeth-patterns` gate it; teeth pins on refactored regions get updated per the teeth workflow, as A2-587 did for K6).

Stretch (only if the ~99 B proves insufficient at assembly, or a second patch is wanted): BankCopy setup sharing — `sta K_BC_LEN / stz K_BC_LEN+1` (37 flat sites, 17 files, ~104 B net) and `sta $2AB9 / stz $2ABA` (23 flat sites, 11 files, ~62 B net) each fold into a 7 B `sta/stz/rts` stub (3 B saved per site; KSEG-resident twins excluded for the same banking reason as above). MEDIUM risk, unlike the above: these sit in hot per-block paths (measure, do not assume the +12 cycles are free), touch 17+ files, and will certainly trip teeth pins that must be re-pinned deliberately. Examine-and-reject list (no action): the 19x `procmli.s` IRQ bracket (inherent per-MLI-call shape; sharing costs more than it saves), VBOOT-resident code moves (VBOOT has 2 B free), string/table compression (no duplicated table found that beats the stub savings).

Unresolved / to measure (HOST-readable, no EMU needed): exact per-op bytes at assembly (ca65 reports overflows); flat byte-exact free after the table lands. Reclaim patch: exact reclaimed byte count at assembly (ca65 reports overflows; the KLEDGER table regenerates). Unresolved / EMU-only: nothing in placement — but each new hook must be budgeted against the §4 20 B stack margin with the same taps before MAME.
