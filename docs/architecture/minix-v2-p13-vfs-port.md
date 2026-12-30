# M7+ Phase 4: Porting P13 Suspend/Resume Cold-Load to the Minix VFS

- **Status:** design spec (HOST-only, no code). Answers A2-569's revalidation
  finding: P13 is real (`9c4a506` + `fc27c54`), and its suspend/resume
  bookkeeping keys on the MLI refnum + file mark — both of which disappear
  under the VFS cutover. This doc specifies the port.
- **Source pins:** patched kernel `7a1104d` (read-only); P13 = `9c4a506`
  ("restartable cold spawn on loader preemption", flat +253 B, BSS +12 B
  `LDR_SAVE/REF/OWN/BANK`) + `fc27c54` ("reuse the cold spawn metadata
  timestamp", +3 B); A2-543 §2 (K_NOSWITCH contract + corrected §2(c));
  A2-551 §3 (fd table), A2-565 §4–§5 (tagging, cutover order);
  A2-570 (engine ZP `$08–$12` safe only under `K_NOSWITCH`; copy_in/out,
  `RW_CHUNK=32`, 642-cycle worst window); A2-570 residual: ISR writes
  `$D0–$D3/$D6–$D8/$E0/$E1/$EC/$ED`, never `$08–$12`.
- Key terms: *suspend* = stop an in-flight load at a chunk boundary and yield
  the CPU; *resume* = continue it on re-entry; *owner* = the pid being loaded;
  *abandon* = the owner died mid-load.

## 1. What P13 does today (patched tree, cited)

State (all in `process.s` BSS unless noted):
`LDR_SAVE` 9 B = `PRC_USER_PTR..PRC_IOBUF_ID` (dest pointer, remaining,
done, chunk size, iobuf id); `LDR_REF` 1 B = the open MLI refnum (raw);
`LDR_OWN` 1 B = pid of the suspended load; `LDR_BANK` 1 B = child bank
(reap). Total +12 B BSS (commit message verified).

```
load chunk ──► RUNQ non-empty? ──no──► next chunk ──► ... ──► done: close ref,
                                                       free iobuf, tag bank
              │
              yes: SAVE 9 B → stash refnum+bank+owner → PRC_RWND_FRM
              → SCH_SWITCH (unwind to KRN_EXIT; K_CURPID is already the
                incoming process — nothing per-process may run after it)
 ...
re-entry (LDR_OWN != 0): restore 9 B → restore refnum into PML parms →
  continue read loop at the saved offset
owner death: refnum-checked deferred close, exactly once (A2-095 C1);
             IBF released only after close (C2); LZ_DROP drops the partial
             image so no bank is ever retained half-loaded
abort: same as owner death, via the same path
timestamp: pre-OPEN GET_FILE_INFO snapshots the raw mtime (fc27c54;
  A2-015: `LZ_TRY_WARM` freshness probe vs `LZ_MT0..3`, warm hit sets
  `LZ_WARM=1` and skips everything; `LZ_BEGIN` stamps `LZ_STGMT`/`LZ_STGOK`
  only for absolute, non-busy paths per A2-288's GFI sequencing);
  warm path skips OPEN/GET_EOF/read loop iff absolute-path + post-park
  busy-file guards still hold; trust reset on every cold load
```

The suspend point is *between* chunks (never mid-`READ`): `PRC_REMAIN==0`
falls through to the next stage instead. Timestamp handling (`LZ_WARM`,
`lazyfree.s:127,550,606`) gates the whole mechanism: a warm binary never
opens, so there is nothing to suspend.

## 2. What the VFS must provide: decision — VFS fd + `pos`, NOT pread

**Recommendation: the loader keeps one VFS fd and relies on the fd table's
`pos` cursor.** The alternative — a `pread`-style offset operand — is
rejected for this design (reasons below); if a future need overturns this,
it is flagged as an open item, not decided here.

- **Process death mid-load:** with fd+pos, death handling is identical to
  today with one substitution: the reaper matches `LDR_OWN` against the dead
  pid and closes the *VFS fd index* exactly once, then `LZ_DROP`s the bank.
  The "exactly once" comes free from the existing single-owner check — the
  fd table entry is single-owned by construction, same as the refnum was.
- **Another process using the same file:** separate `OPEN` → separate fd →
  separate `pos`. Isolation is structural, exactly as with separate refnums
  today. No shared-cursor hazard exists to manage.
- **fd-table exhaustion (32 slots):** the loader holds exactly one fd for the
  duration of one load. If allocation fails, the spawn fails cleanly with
  the existing `MX_ENOSPC` path — no new failure mode, no blocking, no
  queuing. (Contrast pread: it would need its own table or steal one anyway.)
- **Mailbox fit:** zero new bytes. `VFS_OPEN`/`VFS_READ` already carry
  everything; `pos` lives in the fd table, not the mailbox. A pread
  variant would need either a 15th opcode or a flag bit plus a duplicate
  read path that bypasses `pos` — two cursors for one file, i.e. a
  split-brain on shared opens. The 16-byte mailbox is untouched by the
  recommended design (this also answers A2-573's no-new-opcode constraint).
- **What changes vs today:** the 9-byte save area keeps dest/remaining/done/
  chunk/iobuf identically; `LDR_REF` stores a **VFS fd index** instead of an
  MLI refnum; the saved file position is the fd table's `pos` (no separate
  copy needed — it is already per-fd persistent state, unlike the MLI mark
  which had to be re-set after resume).

## 3. Preemption contract: chunk boundaries sit BETWEEN downcalls

Rule: **a VFS call runs to completion under `K_NOSWITCH` and is never
suspended mid-call; P13 suspends only between chunks, i.e. between
`VFS_READ` downcalls.** The loader loop becomes:

```
open (1 fd) ──► loop: VFS_READ next chunk (atomic; K_NOSWITCH held)
  ──► RUNQ non-empty? ──no──► next chunk
  ──yes──► suspend: save 9 B kernel state + VFS fd index (pos already in
    the fd table) + bank + timestamp → SCH_SWITCH (unwind)
  re-entry: restore 9 B kernel state (+ fd index; NO pos restore needed —
    the fd table kept it) → continue loop
```

What must be saved across a suspend: the 9-byte kernel loader state,
the VFS fd index, the child bank, the mtime snapshot. Explicitly **not**
saved: Bank-59 C state (the fd table entry and block cache persist on their
own — they are not per-call state); the staging buffer (consumed within its
downcall, empty at every boundary); the copy engine's ZP `$08–$12`.

On that last item: the engine holds `z_src/z_dst/z_len/z_mode` across
open-interrupt gaps, safe *only* while `K_NOSWITCH` is held, because a
context switch would run another process's `$08–$12` (A2-570 residual;
maux's ISR never touches `$08–$12`, but `SCH_SWITCH` to another process
does). This is compatible with the contract **iff no copy is ever in
flight at a chunk boundary** — which holds by construction, because every
chunk (≤ 32 B copy, ≤ 512 B SmartPort block, one `mx_read` call) completes
inside its downcall before the loader checks `RUNQ`. State this as an
enforced invariant, not an assumption: **any future split-phase VFS op must
re-establish "no in-flight copy at the boundary", or the ZP save set grows
by 11 bytes.** Today's op set satisfies it; record the rule so the next op
does not silently break it.

## 4. Lifecycle mapping (one row per P13 event)

| P13 event today (MLI) | Minix VFS equivalent | Notes |
|---|---|---|
| Suspend: save 9 B + refnum + bank + owner | Same, with **VFS fd index in place of the refnum**; `pos` needs no save (fd table) | state size unchanged (9+1+1+1 B) |
| Resume on re-entry (`LDR_OWN != 0`) | Identical gate on `LDR_OWN`; restore 9 B + fd index; continue `VFS_READ` loop at the fd's `pos` | no MLI-mark restore step (there is no mark; `pos` never left) |
| Owner death → deferred close, exactly once | Reaper matches `LDR_OWN`, closes the VFS fd once, `LZ_DROP`s the bank | same single-owner logic; the fd table makes double-close structurally impossible *if* the in-use flag is cleared atomically with the close (A2-565 §4 constraint (b) already requires this) |
| Abort → `LZ_DROP`, no retained image | Identical: close fd, `LZ_DROP`, free bank | no VFS-side change (the file itself is untouched; only the loader's bank image is dropped) |
| Timestamp freshness (mtime snapshot → warm skip) | `GET_FILE_INFO` → `vfs_stat` `mtime` compare; warm path skips open/read exactly as today | the comparison must use the *same* mtime source the image was built from (`a2minix` preserves `mtime`; verified in A2-544); freshness rule = A2-015 `LZ_TRY_WARM`/`LZ_MATCH`/`LZ_MT0..3` semantics ported verbatim, absolute-path + non-busy gating per A2-288 |
| Trust reset per cold load | Unchanged rule, unchanged place | a transient metadata error followed by successful open still leaves the bank untagged |

## 5. Cost

- **Kernel:** the suspend/resume bookkeeping is the same shape and nearly the
  same size as P13 today (9-byte save/restore loop, one fd-index stash vs one
  refnum stash, one owner check, one deferred close). Estimate: within ±20 B
  of P13's measured +253 B — i.e. **no new kernel-segment pressure beyond
  what P13 already paid**. The deferred-close and `LZ_DROP` paths are
  untouched (they already key off `LDR_OWN`).
- **Bank 59:** zero new bytes (reuses `VFS_OPEN`/`VFS_READ`/fd-`pos`; no new
  opcode — this is the point of the §2 decision).
- **Trampoline/LC:** zero new bytes (same downcall shape, same chunk size).
- **Marked pending (do not invent):** exact PCB fd-table entry layout
  (A2-565 Q5 still open — the tag bit's home decides whether this is truly
  zero-cost or costs a table widening); Bank-59 end after A2-568/A2-572
  changes the headroom figure the loader does not depend on.

## 6. Test plan (would prove the port; not run here)

- **Host (`mos-sim` differential, modeled suspend):** extend the sim op script
  with a forced yield between chunks (e.g. after every 2nd 512 B chunk of a
  20 KiB file, run a second interleaved load of another file, then resume);
  assert byte-identical images AND identical final `pos`/fd-table state vs an
  uninterrupted run. Assert owner-death mid-load closes exactly one fd (fd
  table has no leaked `in_use`) and drops the bank (`LZ_DROP` path).
  Follows the existing `VFS_READ 1 KiB` cycle harness; the yield point is
  *between* downcalls, so the sim needs no new machinery — only a scripted
  interleaving.
- **MAME (A2-397 `maux-tcp`/`contend_spawn` style):** two concurrent cold
  spawns of large binaries under load (the contending-spawn shape from
  A2-397), asserting both images land byte-identical, exactly one close per
  fd, no leaked banks, and no cross-talk between the two loads' file offsets.
  Reuse the A2-397 observation harness (close-count + bank-ledger checks);
  the new assertion is per-fd `pos` independence under preemption.
- Both tests fail today by construction (the loader keys off MLI refnums
  that do not exist post-cutover) and pass after the §2 port — that is what
  makes them acceptance tests rather than regression tests.

## 7. Open items (explicitly not decided here)

- **O1 (ABI):** if a future need overturns §2 (e.g. a shared-fd concurrent
  read that cannot tolerate a moving `pos`), the fallback is a 15th opcode
  carrying an explicit u32 offset (fits `MXM_D0`). Flagged for Agent 0 / the
  owner; do NOT add it speculatively.
- **O2 (PCB entry):** hard zero-cost claim depends on A2-565 Q5 (tag bit
  without table growth). If the entry must grow, re-measure BSS against the
  PCB budget before committing.
- **O3 (timestamp source):** the warm/cold compare assumes `a2minix`-written
  `mtime` values are the loader's freshness source; if images ever come from
  another writer, re-validate that the mtime semantic matches.
