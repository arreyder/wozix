# M7+ Phase 4: `PMLI_*` → VFS Opcode Translation & Dual-Mount Routing

- **Status:** design spec (HOST-only, no code). New file; existing spec files
  untouched (avoids conflict with the unmerged a2-560 amendment).
- **Source pins:** maux v1.0 `599db109` (kernel sources, read-only);
  `vfs_disp.h` mailbox offsets (`MXM_OP 0` … `MXM_FLAGS 15`,
  `a2-561`); `bank59_abi.h` fixed addresses; A2-538 §1 (MLI inventory),
  §1.4 (metadata table); A2-551 §2–§3 (trampoline, refnums, errno table);
  A2-543 (bank map, `K_NOSWITCH`); A2-552/A2-559 (copy hooks, LC residency).
- **Conventions:** `MX_OK` = 0 with negative `MX_E*` codes translated by
  `mx_vfs_err` to the §3.2 byte table (`$00/$46/$47/$48/$27/$53` +
  `$EC–$EF`); `__osmaperrno` needs no changes (A2-554 added the 4 lines).
- **Revalidation (A2-569, against the patched tree `7a1104d`):** the
  22+2+1+1 wrapper inventory is unchanged (identical sorted wrapper list;
  the only `procmli.s`/`procmli3.s` deltas are KSTAT telemetry calls and the
  N19 atomic-write check — no MLI semantic change); `LOAD_BASE $0800`,
  `FD_STDIN 0`, `FD_DEV_BASE $80` all identical; no wrapper added, removed,
  or re-semanticised. No correction to §1 required.

## 1. Wrapper-by-wrapper translation table

Reading guide: "Params" lists the ProDOS parameter-list fields the kernel
actually passes (sizes in bytes; counts per the ProDOS 8 TRM — the two marked
(*) should be re-verified against the TRM at implementation time, as they do
not affect the translation). "Mailbox" cites `MXM_*` offsets from
`vfs_disp.h`. "Reply" is what the shim writes back into the parameter list
(and `A`/carry: carry set + translated byte on error, mirroring the MLI
convention the wrappers already propagate). Dual-mount routing (§5) decides
per call whether this table or the legacy `jsr MLI` path runs; the table
below is the VFS leg.

<!-- VFS-OPCODE-TABLE (A2-605): opcode numbers in this table are verified
     against os/maux/vfs/vfs_disp.h VFS_* by scripts/check-vfs-opcodes.py.
     Edit numbers here and in the header together. -->

| # | MLI call / wrapper(s) | Params used | VFS opcode + mailbox | Reply mapping | No-VFS-equivalent handling |
|---|---|---|---|---|---|
| $C0 | CREATE / `PMLI_CRT_CALL` | pathname; access; file_type; aux_type; storage_type (`$0F` dir / file); blocks (ignored, grown); create date/time | `VFS_CREATE` (`0x06`); `MXM_PTR1` = path; `MXM_MODE` = mode (from §3 table); returns ino at `MXM_PTR2` | success → ino recorded for the fd table; error byte → `A` | — (mkdir variant below) |
| $C0 dir | CREATE dir / same wrapper, `storage_type=$0F` | as above with dir type | `VFS_MKDIR` (`0x07`); same encoding | same | — |
| $C1 | DESTROY / `PML_DSTRY_CLL` | pathname | `VFS_UNLINK` (`0x08`); `MXM_PTR1` = path | `MX_ENOENT`→`$46` etc. | — |
| $C2 | RENAME / `PMLI_RNM_CALL` | pathname, new_pathname (same dir enforced by caller) | `VFS_RENAME` (`0x0A`); `MXM_PTR1` = old, `MXM_PTR2` = new | `MX_EEXIST`→`$47` on target | cross-dir rename stays `EINVAL` (matches the MLI same-dir restriction) |
| $C3 | SET_FILE_INFO / `PMLI_SFI_CALL` | pathname + the §3 field subset the kernel sets (access, file_type, aux, dates) | **no single opcode** — decomposed: `VFS_STAT` (read), modify in shim, `VFS_TRUNC` only if size changed (it cannot be via this call — size is read-only here) + a `VFS_SETATTR` **deferred to Phase 4b** (see below) | see deferred note |Tabled for Phase 4b: the 14-opcode set has no setattr; minimal fix is a 15th opcode carrying mode+mtime (4 B fit in `MXM_D0`). Until then SET_FILE_INFO on Minix mounts returns the ProDOS-unsupported equivalent the gateway uses for unimplemented calls (`$53`/`EINVAL`), exactly as unimplemented MLI calls behave today. Do NOT fake success. |
| $C4 | GET_FILE_INFO / `PMLI_GTF_CALL`, `PMLI_GFI_CALL` | pathname | `VFS_STAT` (`0x0B`); `MXM_PTR1` = path; out: size `MXM_D0`, mode `MXM_MODE`, ino `MXM_PTR2`, nlinks `MXM_NLINK`, is_dir `MXM_REF` | shim maps mode/nlinks/size/mtime back into the GFI fields per §3 (reverse of the §1.4 table) | — |
| $C5 | ON_LINE / `PMLI_ONLN_CL`, `mli.s:79` | unit_num, data_buffer (volume list for unit 0, single-unit query otherwise) | **none** — volume presence is a mount-time `STATUS $00` on the SmartPort unit, answered once at mount, not per call | shim answers from the mount table (unit → volume name, device count) | Deleted with ProDOS; the boot-time VCB clear in `mli.s` goes away (A2-538 §1.2) |
| $C6/$C7 | SET_PREFIX / GET_PREFIX | pathname (prefix) | **none** — prefixes do not exist on Minix; replaced by per-process cwd (§2: `vfs_chdir`/`vfs_getcwd`) | SET_PREFIX → chdir (validates absolute, directory); GET_PREFIX → getcwd string | ProDOS's single global prefix has no twin; the per-process cwd is strictly more expressive, and single-process guests cannot tell the difference |
| $C8 | OPEN / `PMLI_OPEN_USR`, `PMLI_OPN_CALL`, `PMLI_UNPK_CL` | pathname, access byte, (io_buffer — VFS ignores it; no MLI buffers) | `VFS_OPEN` (`0x02`); `MXM_PTR1` = path, `MXM_FLAGS` = RD/WR from the access byte; returns refnum at `MXM_REF` | refnum = VFS fd index + `MX_VFS_FD_BASE` (§4); error bytes map 1:1 | UNPK variant opens with the same path (no separate unpack on Minix — files are stored unpacked) |
| $CA/$CB | READ / WRITE / `PMLI_RD_CALL`, `PMLI_WR_CALL` (via `procmli3.s` brokers) | refnum, data_buffer (guest Main address), request_count | `VFS_READ` (`0x03`) / `VFS_WRITE` (`0x04`); `MXM_REF` = refnum, `MXM_BUF` = guest address (copied, never dereferenced — A2-557), `MXM_D0` = in: wanted, out: transferred | transferred count → trans_count; short reads at EOF are normal (not errors), matching both stacks | guest buffer address/length pass through the copy hooks; the 512 B chunking is invisible above the dispatcher |
| $CC | CLOSE / `PMLI_CLS_CALL` | refnum | `VFS_CLOSE` (`0x05`); `MXM_REF` | idempotent close of unknown/closed refnum returns `$43` (matches the dispatcher's existing contract; MLI CLOSE of a free refnum is likewise an error, so no behaviour change) | — |
| $CD | FLUSH / `PMLI_FLSH_CL` | refnum | `VFS_SYNC` (`0x0D`) scoped to the file's zones (dispatcher may sync the whole fs; correctness superset) | OK / `MX_EIO`→`$27` | — |
| $CE/$CF | SET_MARK / GET_MARK | refnum, position (24-bit) | **none** — marks are the fd-table `pos` field, updated inline by the shim with 24-bit wrap rejected (`position > $FFFFFF` → `$53`) | GET returns `pos`; SET validates then stores | no I/O involved on either stack; keep it in the shim, never a dispatcher op |
| $D0/$D1 | SET_EOF / GET_EOF | refnum, eof (24-bit) | `VFS_TRUNC` (`0x0C`); `MXM_REF` + `MXM_D0` = size | size echo | 24-bit ProDOS sizes always fit the u32 field |
| $80/$81 | READ_BLOCK / WRITE_BLOCK / `PMLI_RDBLK_CL`, `PMLI_WRBLK_CL` (`procdev.s`) | unit_num, data_buffer, block_num | **none — deliberately bypasses the dispatcher**: these go straight to the SmartPort driver (`STATUS`/`READ`/`WRITE`), which is the VFS bottom half per A2-538 §1.3 | driver status → MLI-style byte | the block layer moves last (A2-538 §4); until then these calls keep working unchanged |
| $65 | QUIT (synthesized `byeres.s` trampoline, no `jsr MLI`) | quit_type=0, no return | **none** — `vfs_shutdown`: sync all dirty cache banks, write `s_state = 1` (clean), then hang per the never-returns contract (A2-538 §1.3) | no return by design | the `$0100` trigger mechanism is replaced by a jump to the LC-resident shutdown stub (A2-560 §2.2); the "QUIT copies `$D100–$D3FF`" step has no Minix equivalent and is deleted |

## 2. Name and path rules

ProDOS pathnames are length-prefixed byte strings, conventionally uppercase,
always rooted at a volume (`/VOL/DIR/FILE`, 15 chars per component). Minix
names are NUL-terminated, case-sensitive, up to 30 chars. (`.` is a legal
ProDOS name character, which is why `..` needs no special casing on the
ProDOS side — the Minix hole closed in A2-552 applies only to Minix lookups.)

- **Conversion (kernel shim, O(n), no allocation):** the shim walks the
  caller path component by component into a fixed 31-byte stack buffer (the
  same bound the C core enforces in `mx_lookup`): copy bytes verbatim (case
  preserved — never case-fold, or `Makefile` and `makefile` collide), reject
  components > 30 chars with the same `MX_EINVAL` the core returns, and pass
  `..` through as an ordinary lookup (the core resolves it against real
  `..` entries). Rationale for shim-side (not Bank-59-side): the 6502 already
  walks the path for the ProDOS leg; doing it once in the shim keeps Bank-59
  code free of a second parser, and the fixed buffer lives in Main RAM the
  shim already owns.
- **GET/SET_PREFIX:** there is no global prefix on Minix. `SET_PREFIX` becomes
  `vfs_chdir` (validate absolute + directory first); `GET_PREFIX` becomes
  `vfs_getcwd` (walk `..` to the root, join with `/`, fit the caller's
  64-byte ProDOS prefix buffer or return the MLI buffer-too-small error —
  deep Minix paths can exceed it, and that error already exists for deep
  ProDOS paths).
- **The 15-char limit:** ProDOS creation paths keep enforcing it (on-disk
  format requirement). Minix files with longer names (16–30 chars, legal on
  Minix, possible after `a2minix import` of odd trees) are addressable from
  Minix programs but return `MX_ENOENT`-equivalents on ProDOS opens — never
  silently truncated, never aliased. Import warns per file when it creates
  one (extends the aux-type drop log, same channel).

## 3. Metadata (`GET/SET_FILE_INFO` vs the v2 inode)

| ProDOS field | Size | Minix v2 home | Notes |
|---|---|---|---|
| `file_type` | u8 | `mode` file-type bits + x-bit rule | extends A2-538 §1.4 (as corrected by A2-585): BIN `$06` → `0100755`; TXT `$04` → `0100644`; SYS `$FF` → `0100755` uid 0; DIR `$0F` → `0040755`. x-bit = executable; it does not encode the load address |
| `aux_type` | u16 | stored verbatim in `gid` | no longer dropped: the loader needs it (see load-address rule below); still logged by `import -v` |
| `access` (locked bit + r/w/destroy/rename bits) | u8 | `mode` permission bits | locked → clear all write bits; destroy/rename bits have no Unix twin and are dropped (documented, logged) |
| `storage_type` | nibble | implied by `mode` (`S_ISDIR` etc.) + `nlinks` | seedling/sapling/tree distinction vanishes (a feature: no storage-type errors ever again) |
| `blocks_used` | u16 | computed, never stored | derived from `size` at `GET` time |
| create/mod dates | ProDOS packed | `ctime`/`mtime` (`atime` = import/mount time) | same conversion as §1.4 |
| `header_pointer` | u16 | — (internal) | never exposed; Minix has no per-file header indirection |

**The load-address convention (`SYS_SPAWN` needs it — corrected by A2-585;
the fixed-`$0800` recommendation below is withdrawn):** the patched kernel
honors per-file load addresses today (`procspawn3.s` S9 L3b: BIN `$06`/SYS
`$FF` accepted, aux → `PRC_LOADADR`, `PRC_CHK_BASE` window
`LOAD_BASE` ≤ addr < `PRC_BRK_LIM`, warm path reuses the parked address).
A fixed-`$0800` rule would regress every image whose aux is not `$0800` —
on the reference disk alone that is all 4 SYS files (aux `$2000`:
`/PRODOS`, `/MAUX.SYSTEM`, `/DELTEN.SYSTEM`, `/TENANT.SYSTEM`) plus BIN
files with non-default addresses (`/KSEG` `$D400`, `/LSEG` `$1300`).
**Recommendation: carry the 16-bit aux verbatim in the inode `gid` field
(option (a)).** Rationale: uid/gid are pinned to 0 per A2-538 Q3
(single-user builds), so the field is free; no format change; both
`a2minix fsck` and real `fsck.minix` ignore gid values (verified:
fresh-mkfs images already carry gid `$FFFE`, and `$2000`-gid test images
pass both checkers clean — **correction (A2-590/A2-592):** the Go mkfs
already wrote gid 0; the `$FFFE` bytes at offset 2048 are zone-bitmap
padding, and the raw root inode at `(2+imap+zmap)*1024` is `gid $0000`);
byte-exactness untouched (only metadata changes).
Rejected: (b) exec header — breaks `a2minix cat` byte-exactness and every
existing binary; (c) sidecar — doubles the files and reintroduces the
split-brain §3.4 was written to avoid; (d) fixed `$0800` with rejection —
drops working programs (the 4 SYS + 2 BIN above) for no benefit.
The loader reads `gid` as the address and applies the same `PRC_CHK_BASE`
window the kernel applies today — with **no** `0` → `$0800` substitution
(A2-593, overturning the default stated here in A2-585/A2-592):
`gid == 0` is refused `ERR_INVAL`, exactly as aux 0 is refused today
(`procspawn3.s` lines 92–99 copy aux verbatim to `PRC_LOADADR` and check;
the only `$0800` fallback is the GFI-unreadable path, lines 76–84).
Concrete case: `/BYERES` and `/DEMO/BYTES` (BIN, aux 0) do not load today
and do not load on Minix. Impact on `a2minix import`: write aux verbatim
to `gid` (replacing the old drop rule); Go-side fresh-inode gids were
already 0, not the `$FFFE` unset-value previously assumed here —
**correction (A2-590/A2-592, retained):** no normalization was needed,
A2-590 made the zero explicit and covered it (`TestMkfsFreshInodeGidZero`);
zero format change. `GET_FILE_INFO` reports `gid` verbatim as the aux type,
including 0; neither layer substitutes. Until `VFS_SETATTR` exists (Q1),
natively created files keep `gid` 0 and are not spawnable.

## 4. Refnum / fd namespaces (citing `sc.fd.equ`, `sc.devfd.equ`)

- User fds today: `0/1/2` tty (reserved via indirection, never raw), disk fds
  in `3..$7F`, devices at `>= $80` (`FD_DEV_BASE`). The kernel maps each disk
  fd to an MLI refnum through a per-process fd→refnum table in the PCB.
- **Tagging rule (normative):** each fd-table entry gains a backend tag bit
  alongside the refnum (ProDOS refnum vs VFS open-file index into the
  32-entry Bank-59 table, A2-551 §3). The tag is set once at `OPEN` by the
  routing decision (§5) and consulted on every fd-indexed op (`READ`/`WRITE`/
  `CLOSE`/`GET_MARK`/`SET_MARK`/`GET_EOF`/`SET_EOF`/`FLUSH`); `0/1/2` and
  `>= $80` entries never carry the VFS tag. Exact PCB byte layout is a
  Phase-4 implementation detail with two hard constraints: (a) user-visible
  fd numbers do not change; (b) the tag update is atomic with the table
  update under `K_NOSWITCH` (a half-tagged fd is the one corruption this
  design must never produce).
- `VFS fds` in A2-551 §3 (`3..$7F`, refnums `3..34` on the wire) already
  respect this: the wire refnum is an index into the Bank-59 table, and the
  kernel-side fd keeps its own number — the two namespaces never meet, so
  they cannot collide by construction.

## 5. Dual-mount routing

**Decision: by fd backend tag after open (not by volume name, not by mount
point at call time).** Rationale: volume-name routing breaks the moment two
volumes hold the same path, and per-call mount-point matching re-walks the
mount table on every `READ`; a tag set once at `OPEN` makes every later op a
single branch. Concretely:

1. `OPEN` (and `CREATE`/`MKDIR`, which open implicitly) resolves the full
   path once, consulting `VR_TAB` (`vroot.s`): kind-3 (`VK_MNT`) rows name
   the mount points, including new rows for Minix mounts. First match wins;
   no Minix match → legacy ProDOS path (all existing behaviour preserved by
   default — nothing moves until its row exists).
2. The resolver records which backend served the lookup; `OPEN` stores the
   tag in the fd-table entry (§4).
3. All fd-indexed ops dispatch on the tag. `DUP`/`dup2` copies the tag with
   the ref (the existing `procmli2.s` three-step dance is unchanged, just
   one more field to carry).
4. Canonical Phase-4 layout: the Minix volume becomes the root (its `/`
   served by Bank 59), with ProDOS legacy volumes mounted under
   `/mnt/PRODOSx` via kind-3 rows. Boot still comes from ProDOS (the kernel
   and `QUIT` path are untouched until Phase 5).
5. Cutover order (A2-538 §4, unchanged): file ops first (OPEN/RD/WR/CLOSE +
   marks/EOF), then directory ops (CREATE/MKDIR/UNLINK/RMDIR/RENAME/STAT +
   prefix-as-chdir), then the block layer last (`$80`/`$81` keep working
   throughout — they never go through the dispatcher).

## 6. Kernel byte cost (estimate, not a budget)

- Per-wrapper shim: param translate (length-prefix → NUL, uppercase preserved
  as-is, see §2) + mailbox fill (≤16 B) + `JSR` trampoline + reply map-back.
  Estimate **~30–60 B of `ca65` per wrapper** × 22 wrappers ≈ **0.7–1.3 KiB**,
  resident in kernel code segments (NOT flat RAM — shims live with the code
  they replace, and dual-mount keeps both paths during Phase 4).
- Downcall trampoline + mailbox copy + chunk pump: LC-resident per A2-560
  (0 B flat; measured A2-550 components: spblk 287+24 B, RWCODE 579 B).
- The 329 B flat-kernel ceiling is therefore **untouched by this design**
  (0 B claimed against it). The binding constraint is kernel-*segment*
  headroom for the shims, which must be measured with a kledger-style
  per-section accounting at implementation time — flagged here rather than
  guessed, exactly as the bank numbers were in A2-538.
- Anything executing with `RAMRD` = aux is LC-only per the A2-560 §2.2
  correction (no exceptions, no flat-RAM fallback).

## 7. Open questions for the owner (each with a recommendation)

- **Q1 (SETATTR opcode):** add a 15th `VFS_SETATTR` (mode+mtime in `MXM_D0`,
  4 B fit) in Phase 4b, or live with `EINVAL` on Minix `SET_FILE_INFO`
  forever? *Recommend: add it* — chmod -w is load-bearing for real workloads
  (and `import` already needs the reverse direction). **A2-593 consequence:**
  without it, no natively created file can be made spawnable on Minix —
  `gid` stays 0 and spawn refuses `ERR_INVAL` (fail-closed, matching aux 0
  today). The opcode should therefore also carry `gid` (2 B still fit in
  `MXM_D0` alongside mode+mtime), so a future native toolchain / `pkg`
  install can set the load address explicitly (`$0800` conventional).
- **Q2 (cross-directory rename):** keep the MLI same-dir restriction (zero
  new code) or implement full rename? *Recommend: keep the restriction
  through M7* (matches A2-538 Q1; revisit post-eviction).
- **Q3 (ProDOS `access` destroy/rename bits):** drop with log (recommended —
  no Unix twin, and logging matches the aux-type precedent) or map to
  extension attributes nobody reads? *Recommend: drop with log.*
- **Q4 (dual-mount default):** Minix-root-with-`/mnt/PRODOSx` from the first
  cutover build, or ProDOS-root until the last family moves? *Recommend:
  Minix root early* — it forces every path through the new resolver from day
  one instead of discovering routing gaps at the end.
- **Q5 (PCB fd-table entry format):** grow the entry or steal a spare bit?
  *Recommend: decide at implementation with the kledger-style segment
  accounting from §6* — the constraint (size-neutral or measured) matters
  more than the choice.
- **Q6 (prefix buffer overflow):** deep Minix paths exceed the 64-byte ProDOS
  prefix buffer — return the existing buffer-too-small error (recommended;
  the error already exists for deep ProDOS paths, so no new failure mode).
