# Kernel Memory Ledger and Legacy ProDOS Tier Evaluation (base 1bd7a3c2)

- **Base SHA:** `1bd7a3c2cdd54980904dad249d5146d6c1d8fd1d` (`main`, `wozix-maintainer/apple2-lab`)
- **Task:** A2-3475 — Machine-Derived Direct-Boot vs Legacy ProDOS Kernel Memory Ledger & Legacy Tier Evaluation
- **Guest bytes changed:** `0` (tooling, tests, and this host-only evaluation document only)
- **Machine-derived tool:** `scripts/check-kernel-memory-ledger.py` (schema `a2-kernel-memory-ledger-v1`)
- **Deterministic invocation:** `python3 -I -B scripts/check-kernel-memory-ledger.py --json build/reports/kernel-memory-ledger-1bd7a3c2.json --markdown build/reports/kernel-memory-ledger-1bd7a3c2.md`

## Scope and provenance

The ledger in this dated snapshot is derived from the real build artifacts at base `1bd7a3c2`:
the direct-boot `--tmpfs` variant (`build/direct/maux/build/MAUXPLAY.SYSTEM*` listing and split
segments, `build/direct/obj/` maps/binaries/A2K1 container/drivers, Bank-58 tmpfs page pool), and
the legacy ProDOS tree `third_party/src/maux-patched`
(`e654e8a31aeeb5dc65980258a340809d3c1f5d63`) listing, split segments, `play.po` (whose
`/MAUX.SYSTEM` member is extracted and compared byte-for-byte), and the separately rebuilt hosted
VFS glue (`build/maux-vfs/`). The direct ledger labels its variant explicitly: plain-card
(non-`--tmpfs`) flat/Bank-59 headroom and externally pinned Bank-59 VFS image contents are out of
scope. The tool itself takes no base SHA and formats figures/notes from parsed values; the
snapshot's base coordinate is provenance for this document only. End addresses are exclusive. Each
row separates:

1. **Resident bytes** (code/data/storage derived from listing rows or map sections),
2. **Padding bytes** (fixed alignment/slot padding),
3. **Runtime-reserved bytes** (fixed ABI/scratch bytes carved out of free space),
4. **Reclaimable bytes** (proven unused host/build/artifact bytes; direct CSEG only at this base),
5. **Protected headroom** (free bytes below the hard ceiling/floor).

The direct and legacy trees are intentionally separate ledgers: the legacy hosted
`split_kseg.py` has no LSEG2, its LC common `$E000-$FEFF` is CSEG/ProDOS rather than
COPYIN_LC/driver arena, and its Bank-59 VFS image is externally pinned rather than rebuilt locally.
The shared direct `kledger.py` verifier currently expects `ceil256` segment files and has no
LSEG2 marker handling; the direct build intentionally pads `MAUXPLAY_KSEG` to 12 pages (3,072 B)
and `MAUXPLAY_LSEG` to `$1B00-$1300` (2,048 B) so the merged LSEG+LSEG2 A2K1 record stages at
`$1B00`. This is a host-tooling mismatch, not guest corruption: `check-kernel-memory-ledger.py`
derives emitted bytes from the listing and validates the padded files/A2K1 staging without
changing any guest byte.

## Machine-derived ledger output

Schema `a2-kernel-memory-ledger-v1`. End addresses are exclusive. Resident = code+data+storage; Padding = fixed alignment/slot fill; Runtime-reserved = fixed ABI/scratch bytes carved from headroom; Reclaimable = proven unused host/build/artifact bytes; Protected headroom = hard free bytes below ceiling/floor.

### Direct-Boot Wozix (`build/direct`)

Variant: direct-minix --tmpfs card

| Region | Range | Window | Resident (code/data/storage) | Padding | Runtime-reserved | Reclaimable | Protected headroom | Floor | Status |
|---|---|---:|---|---:|---:|---:|---:|---:|---|
| flat $2000..PT_HOLD | $2000..$A3CA | 34792 | 33545 (30264/982/2299) | 193 | 0 | 0 | 1054 | 512 | present |
| CSEG | $E000..$E300 | 768 | 0 (0/0/0) | 0 | 0 | 768 | 0 | 0 | artifact_only |
| KSEG | $D400..$DE15 | 3072 | 2581 (2529/0/52) | 0 | 0 | 0 | 491 | 1 | present |
| LSEG | $1300..$1A84 | 2048 | 1924 (1844/42/38) | 0 | 0 | 0 | 124 | 67 | present |
| LSEG2 | $D000..$D307 | 1024 | 775 (759/16/0) | 0 | 0 | 0 | 249 | 249 | present |
| COPYIN_LC | $E000..$E100 | 256 | 189 (189/0/0) | 3 | 64 | 0 | 0 | 0 | present |
| COPYIN bulk I/O | $E100..$E200 | 256 | 255 (255/0/0) | 1 | 0 | 0 | 0 | 0 | present |
| LC Driver Arena $E200-$FEFF | $E200..$F900 | 7424 | 5688 (5640/48/0) | 200 | 0 | 0 | 1536 | 0 | present |
| Bank 59 b59.bin | $0200..$BB8A | 47568 | 47493 (43849/220/3424) | 5 | 0 | 0 | 70 | 16 | present |
| Bank 58 tmpfs | $0200..$3A00 | 47616 | 14324 (11719/107/2498) | 12 | 0 | 0 | 33280 | 0 | present |
| direct.res | $1000..$12FD | 768 | 765 (704/61/0) | 0 | 0 | 0 | 3 | 0 | present |
| direct.init | $A800..$B3E3 | 3072 | 3043 (2267/776/0) | 0 | 0 | 0 | 29 | 3 | present |
| LC bank 1 island | $D000..$D8E0 | 4096 | 2272 (2272/0/0) | 0 | 0 | 0 | 1824 | 0 | present |
| VFS Main-RAM reservations | $0140..$1300 | 1344 | 829 (760/69/0) | 0 | 512 | 0 | 3 | 0 | present |

#### Notes

- Variant: direct-minix --tmpfs card (includes the Bank 58 tmpfs page pool); plain-card flat/Bank-59 headroom without tmpfs and externally pinned Bank-59 VFS image contents are outside this ledger.
- SPBOOT ($7000-$7073, 116 B, direct.map) is not in direct.res, direct.init, or maux.a2k; excluded from resident RAM.
- The $A800-$BFFF direct init/staging overlap is transient: direct.init is $A800-$B3E2 (29 B free), KSEG is staged across $B400-$BFFF, then IBSS/IBUF/global-page reuse it. Only direct.init and its 29 B headroom are protected as the init ceiling.
- Direct CSEG file ($E000-$E2FF artifact) is assembled by the shared manifest but not staged; its 768 B are reclaimable from the direct link/split output, not resident RAM.
- Direct Bank 59 resident extends through zero-initialized .bss/.noinit to $BB89; file bytes and A2K1 payload stop at .data end $AE29.
- Direct Bank 58 tmpfs page pool ($3A00-$BBFF, 130 pages) is protected storage capacity, shown as headroom rather than kernel flat growth.
- Kernel high ZP $D0-$FF is protected by check-banked-kernel-abi.py; Bank-59 ZP uses $A0-$C9 (42 B) with 6 B usable below $D0.

#### Source artifacts

| Artifact | Bytes | SHA-256 |
|---|---:|---|
| `build/direct/maux/build/MAUXPLAY.SYSTEM` | 33738 | `95460d4399325282672f75c2e10bc2f5a3b917c8bcd72d67d42ccba5b15cdfe5` |
| `build/direct/maux/build/MAUXPLAY_KSEG` | 3072 | `886b1b6b71195c49281b73c8074ed8141ded15d88366e0c05accc76156b03df3` |
| `build/direct/maux/build/MAUXPLAY_CSEG` | 768 | `87ee6c5c50f2585ec35b40dfeb842b93e89fe3074901ff5161fd4b971893d784` |
| `build/direct/maux/build/MAUXPLAY_LSEG` | 2048 | `d0a7fe15fb3c748980248aae7803eceb3b8f04d531094b161e8ee59c28a9eb34` |
| `build/direct/maux/build/MAUXPLAY_LSEG2` | 1024 | `fc17e314ff9ab3c8a8ab41ee423136e51cc68123bda7700f2e5f1b8701db46a5` |
| `build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt` | 5473252 | `9ce86cd99e6c4a30f0e0f0d2027f04922dd2b5be247c09ee71b7d9628fb2a1cb` |
| `build/direct/obj/direct.map` | 4701 | `b77f36527d052db0c0a16b190b9f57ae7b752d257cdbe9499fe5005e4cb7ecc5` |
| `build/direct/obj/direct.lbl` | 4142 | `fe3cc138df13cd94e2f3b1347251f008f369076e01eb853d228ef5d60b012f07` |
| `build/direct/obj/direct.res` | 768 | `a6bd494754e45c01850798408971f5f0bacdf4f84af8853a8309a1bc50f5a381` |
| `build/direct/obj/direct.init` | 3072 | `1956026cdeaf8f300e653eae4a2dbfd32057772cc8f0e3d5bd371d1791d97dda` |
| `build/direct/obj/b59.map` | 25526 | `4446cfe586f51da666ce77a42c2bd2a348c334419e5b385d02d83932fef9208a` |
| `build/direct/obj/b59.bin` | 44074 | `e19cb65b15e80f3e91467c62c26144efb4c678252ee834c0ed65cfec895aeff3` |
| `build/direct/obj/b58.map` | 10619 | `5c9b5f3a3a590428b4d4366ab5d1b25fb3d94e553c1639123a45c125fb6f4a76` |
| `build/direct/obj/b58.bin` | 14324 | `ed5523eebbc398d8c6a04ed3b396e9b1b14ed86bf9da78a48f7136b4d2263267` |
| `build/direct/obj/bank1.map` | 545 | `172f0bf24cbf951718e790f1cabc876659cd784d60848b10dcef7b17d36488bc` |
| `build/direct/obj/bank1.bin` | 2272 | `69e632c633f683a88e76981f5657c4240b20de2fe298bd611a1780f1e518afff` |
| `build/direct/obj/copyin.lc` | 189 | `625e33dc812c5333f824b54781e0896b10f63d777d7e0205347dc0bdf2b4f608` |
| `build/direct/obj/copyin.page` | 512 | `3a9cacd0b744305263252c05e24b5ff398ec280c68114f46f25e25db904d8dfa` |
| `build/direct/obj/bulkio.lc` | 255 | `3f89f4716b03db62f05d3d78c0d74fcf64fd6853cb39a0935e300ff103cc2899` |
| `build/direct/obj/p1code.bin` | 56 | `da2a052cb5480ca618f8c4e5bb1d8330273c1f6b1c84ce38d0915713be380194` |
| `build/direct/obj/maux.a2k` | 106496 | `812297f5272f2e6d4b9dc9c35732a3b29c462b7ebceef4e3e5b6558114856621` |
| `os/maux/direct/tmpfs/pages.inc` | 2525 | `1646f7c10fa6f61f0f249b20a18dbf3b40a31d37a51b8576e11a7f0e1f91d033` |
| `build/direct/drv/cogs.drv` | 2107 | `c47ae7361f3e085a29bfe89635e2f4211e12a9dd23d09b38bfa5c71c968279f2` |
| `build/direct/drv/nsc.drv` | 956 | `adfe2daa64eb8f117752b5d9f700e555ea04c9196f55ec5d17a7f61c20e01472` |
| `build/direct/drv/w5100.drv` | 3581 | `fbbb88d3d36afd22cfd9e5f32632914d8eeaa6f4eda1e33cc9cdb6a5471af8e0` |

### Legacy ProDOS play.po (`third_party/src/maux-patched`)

Variant: legacy ProDOS play.po (hosted VFS glue)

| Region | Range | Window | Resident (code/data/storage) | Padding | Runtime-reserved | Reclaimable | Protected headroom | Floor | Status |
|---|---|---:|---|---:|---:|---:|---:|---:|---|
| flat $2000..PT_HOLD | $2000..$A7E7 | 34792 | 34598 (31638/1050/1910) | 193 | 0 | 0 | 1 | 0 | present |
| CSEG | $E000..$E300 | 7936 | 768 (752/16/0) | 0 | 0 | 0 | 7168 | 0 | present |
| KSEG | $D400..$DFFF | 3072 | 3071 (2942/16/113) | 0 | 1 | 0 | 0 | 0 | present |
| LSEG | $1300..$1AFE | 2048 | 2046 (1970/22/54) | 0 | 0 | 0 | 2 | 0 | present |
| LSEG2 | - | 0 | - | 0 | 0 | 0 | 0 | 0 | absent |
| COPYIN_LC | - | 0 | - | 0 | 0 | 0 | 0 | 0 | absent |
| COPYIN bulk I/O | - | 0 | - | 0 | 0 | 0 | 0 | 0 | absent |
| LC Driver Arena $E200-$FEFF | - | 0 | - | 0 | 0 | 0 | 0 | 0 | absent |
| Bank 59 b59.bin | - | 0 | - | 0 | 0 | 0 | 0 | 0 | absent |
| Bank 58 tmpfs | - | 0 | - | 0 | 0 | 0 | 0 | 0 | absent |
| direct.res | - | 0 | - | 0 | 0 | 0 | 0 | 0 | absent |
| direct.init | - | 0 | - | 0 | 0 | 0 | 0 | 0 | absent |
| LC bank 1 island | - | 0 | - | 0 | 0 | 0 | 0 | 0 | absent |
| VFS Main-RAM reservations | $0140..$1300 | 1344 | 774 (730/44/0) | 8 | 512 | 0 | 50 | 0 | present |

#### Notes

- Variant: legacy ProDOS play.po (hosted VFS glue); it does not use direct-only LSEG2/COPYIN_LC/driver arena/Bank 58 tmpfs.
- Legacy flat has 1 B free below PT_HOLD $A7E8 and no enforced headroom floor; check-kernel-budget.py is the only end-bound gate.
- Legacy KSEG is full: the trailing file byte $DFFF is the runtime IPCELL_RW snapshot cell referenced by resident CSEG cutseg code, so it has 0 B protected headroom.
- Legacy CSEG has 7168 B expansion room to $FF00 (31-page cap) but is lazy-loaded on first SYS_CUTOVER: its 768 B are resident only after cutover, not at boot; code moved there must obey CSEG common rules and cannot be called pre-cutover.
- Legacy absent rows are deliberate: direct-boot-only regions (CSEG staging artifact aside, LSEG2, COPYIN_LC, driver arena, direct.res/init, Bank 1 island, Bank 58 tmpfs) and the externally pinned hosted VFS Bank-59 image are not built from third_party/src/maux-patched.
- Legacy page-1 P1_LEN includes the vector table (vfsp1.inc: "vector table + code"); the direct profile counts template code plus the 8 B vector table separately. Both profiles count boot-only/transient bounce-window bytes as runtime-reserved, not resident runtime.
- play.po bytes/hash are recorded as the legacy release image; its /MAUX.SYSTEM member is extracted and compared byte-for-byte with build/MAUXPLAY.SYSTEM, and flat/segments are attributed from that system file and its listing.

#### Source artifacts

| Artifact | Bytes | SHA-256 |
|---|---:|---|
| `third_party/src/maux-patched/build/MAUXPLAY.SYSTEM` | 34791 | `e745a029bea9b2e11e5ab7116d3c7f4a2fb2595232687230d16f8977dc39bcd5` |
| `third_party/src/maux-patched/build/MAUXPLAY_KSEG` | 3072 | `3391ebc0944143747e1cd1a0b9c326bdcc491411f0b499f0b024ff0f8a27fdb2` |
| `third_party/src/maux-patched/build/MAUXPLAY_CSEG` | 768 | `3b119ab2c2f1c1143230969fc9ed12b35b7cb83b232a247a63a2d00ff95c81e1` |
| `third_party/src/maux-patched/build/MAUXPLAY_LSEG` | 2048 | `c8a2dd533d7c542d94081ebabf791bac5610f645424b9fb71325546f0bc48787` |
| `third_party/src/maux-patched/build/MAUXPLAY.SYSTEM_Output.txt` | 5674884 | `66ebaaf9ca938017f209288f7fa2ccfe40f26c4b82b0b3d88bba41dddc74d8d6` |
| `third_party/src/maux-patched/build/play.po` | 4194304 | `fea49f59840d8edaf5018552effcf3c2e227fd9212d36d0a19560c63971a452b` |
| `os/maux/vfs/b59-patches/bank59_vfs.sha256` | 65 | `42d02e2cfc5743146c9812c523e45b95189b17b2b33f1314b45e759e723e1083` |
| `build/maux-vfs/vfsmaux.map` | 3656 | `4c267399070814f09a426544abdeaba5cdc34929afee16e00c0821b6dca49410` |
| `build/maux-vfs/vfsmaux.lst` | 37083 | `c8b76f466a004febc6718027cc187bd451ae8770bfcd791f488f9e58500b01c9` |
| `build/maux-vfs/VRES` | 768 | `ca19dac434b5624c27761afb4de98d3703bc4ae3be3552b2bade0773000eeda9` |
| `build/maux-vfs/VBOOT` | 512 | `e97e6b086fe70d46ec112c949c9106dcdc0f9cbfddfaa2cb71f38fdd8af5b2a7` |


## Legacy ProDOS compatibility tier evaluation (stock-ROM Enhanced //e)

Both tiers perform their supported execution on a **stock-ROM Enhanced //e**. The distinction is
the boot/operating contract, not the ROM requirement: the legacy tier boots `play.po` under ProDOS 8
and preserves ProDOS MLI/QUIT/bye and the ProDOS Language Card layout, while direct-boot Wozix
starts without ProDOS and uses the direct-only LSEG2, COPYIN_LC, driver arena, tmpfs, and relocated
bank-1 island. Policy must therefore not conflate "legacy ProDOS compatibility" with "stock-ROM
support": direct-boot remains a stock-ROM Enhanced //e target.

### Measured pressure points

- **Legacy ProDOS `play.po` flat:** 34,791 B image, ends `$A7E7`, `PT_HOLD $A7E8`: **1 B free**.
  There is no enforced flat floor in the legacy gate (`check-kernel-budget.py` only checks the end).
- **Legacy KSEG:** 3,071 B emitted in a 3,072 B fixed 12-page window; the remaining `$DFFF` byte is
  the runtime `IPCELL_RW` snapshot cell referenced by resident CSEG cutover code. Protected
  headroom is **0 B** (the 1 B file slot fill is not free code space).
- **Legacy LSEG:** 2,046 B emitted of 2,048 B: **2 B free**.
- **Legacy LSEG2:** **absent** in the hosted build.
- **Legacy CSEG:** 768 B linked of the 31-page `$E000-$FEFF` cap (7,936 B): **7,168 B protected
  headroom**; it is lazy-loaded on the first `SYS_CUTOVER` (resident only after cutover, not at
  boot), and code in it must obey the LC-common CSEG rules and cannot run before cutover.
- **Legacy VFS reservations:** page-1 `$0140-$017F` holds the vector table plus 48 B page-1
  code template (`P1_LEN=56` includes both, per `vfsp1.inc`; 8 B spare); the direct patched VFS
  tree counts its 56 B template plus the 8 B vector table separately (full 64 B). VBOOT
  `$0800-$09FF` is a 511 B boot-only image with 1 B spare and becomes the 512 B bounce buffer;
  both profiles count the full bounce window as runtime-reserved (0 resident runtime), not
  resident. VRES `$1000-$12FF` holds 718 B resident glue with 50 B free.
- **Direct-boot flat:** 33,738 B image, ends `$A3CA`, `PT_HOLD $A7E8`: **1,054 B free** (floor 512
  => 542 B above the enforced floor), with 193 B fixed `ffpage.s` alignment padding inside the image.
  Direct also has KSEG 491 B free (floor 1), LSEG 124 B free (floor 67), LSEG2 249 B free (exactly
  the 249 B floor), direct.init 29 B free (floor 3), Bank-59 70 B free above its 16 B ceiling margin,
  Bank-1 island 1,824 B free, driver arena 1,536 B free, and the 33,280 B Bank-58 tmpfs page pool.

### Options evaluated

1. **Reclaim dead ProDOS/flat code (reject as the primary policy).**
   `scripts/check-dead-code.py --root .` passes on the base build: 3,859 labels, 3,050 live, 739
   dead labels below the 16 B threshold, 0 allowlisted dead, and no unreachable routine >= 16 B.
   The flat 193 B pad is fixed `ffpage.s` alignment (`FFP_SYSC_ENT` 3 B + `FFP_RST_STUB` 190 B),
   not unused filler. There is no proven bulk of safe dead code to reclaim without code/table
   surgery, and sub-16 B label cleanup would not reliably fund meaningful flat fixes. Reclaiming
   dead code is a last-resort micro-optimization, not a compatibility-tier budget strategy.

2. **Freeze the legacy ProDOS tier to maintenance-only (adopt as governance baseline, paired with
   an escape hatch).**
   Treat direct-boot as the active feature/release lane and legacy `play.po` as a compatibility
   maintenance tier: only correctness/compatibility fixes required for ProDOS-hosted stock-ROM
   Enhanced //e behavior are accepted. This protects the 1 B legacy flat margin from feature
   creep while preserving stock-ROM support through both boot paths. It is insufficient by itself:
   a required shared flat bug fix (the A2-3470 constraint) must still either reclaim at least its
   added flat bytes or move post-cutover code off flat.

3. **Move non-flat shared routines to LSEG2 (reject for the legacy tier).**
   LSEG2 is direct-boot-only in the current architecture. Hosted
   `third_party/src/maux-patched/scripts/split_kseg.py` does not assemble or split LSEG2, and the
   LC bank-2 `$D000-$D3FF` range is not free under ProDOS: `$D000-$D0FF` is ProDOS's bank-ID byte
   and `$D100-$D3FF` is the QUIT window / `bye` resident; the CSEG rules forbid touching bank 2
   `$D000-$D3FF`. Writing shared routines there would break the ProDOS-hosted compatibility tier
   and its stock-ROM quit/bye behavior. Direct-only routines may use direct LSEG2; shared legacy
   routines cannot.

4. **Move post-cutover/ProDOS-independent legacy routines to CSEG (adopt as the bounded shared
   escape hatch).**
   CSEG is the legacy LC-common non-flat segment and has 7,168 B of measured room below `$FF00`.
   Moving only ProDOS-independent/post-cutover cold bodies out of flat into CSEG already has a
   precedent: the Phase 4b VFS wrapper relocation lifted legacy flat headroom from 2 B to 21 B.
   Requirements are strict: pre-cutover callers must keep refusal/stub or trampoline behavior;
   CSEG code must use flat exits/entries, no `$C08x` bank selects, no ALTZP flips, no writes to
   bank-2 `$D000-$D3FF` or `$FF00-$FFFF`, and no IRQ reachability before the cutover patch. This
   is the only viable shared non-flat relocation valve for a legacy flat fix that cannot fit in
   the 1 B margin.

5. **Keep both tiers on stock-ROM Enhanced //e and do not retire ProDOS compatibility without an
   owner decision.**
   Direct-boot does not require ProDOS, but it is still a stock-ROM Enhanced //e target. Freezing
   legacy is a maintenance posture, not a claim that ProDOS hardware/ROM support is absent.
   Any future legacy retirement should be an explicit owner decision after evidence that no
   ProDOS-hosted workflows depend on it.

### Recommended tier policy

- **Active tier:** Direct-Boot Wozix is the primary feature/release target on stock-ROM Enhanced //e;
  it carries the 1,054 B flat margin, explicit floors, LSEG2, and direct-only bank/LC features.
- **Compatibility tier:** ProDOS-hosted `play.po` is maintenance-only for stock-ROM Enhanced //e;
  its flat ceiling `$A7E8` is frozen with 1 B measured headroom and no floor.
- **Shared-fix rule:** Any fix touching shared flat assembly must satisfy the A2-3470 rule: reclaim
  at least the added flat bytes, or move post-cutover-only code to CSEG with pre-cutover behavior
  preserved. Do not target legacy LSEG2; it does not exist in the ProDOS-hosted layout.
- **Gate rule:** Every guest-affecting change must keep both ledgers complete, pass
  `check-kernel-budget.py` for both trees, `check-lc-map.py`, and all banked ABI/floor gates;
  legacy flat growth without an equal/offsetting reclaim is rejected.

## Measured documentation reconciliations

- `docs/architecture/rc1-memory-map.md` is a stale pinned ledger (re-measured at `25847e4`: flat
  1,518 B free); current machine-derived direct flat headroom is **1,054 B** and legacy hosted
  **1 B**.
- `docs/architecture/banked-kernel-abi.md` prose says the bank-1 island is 2,115 B loaded with
  1,976 B free; measured `bank1.bin`/map is **2,272 B at `$D000-$D8DF` with 1,824 B free**
  (`check-bank1-map.py` PASS).
- `os/maux/direct/README.md` describes COPYIN at `$0A00-$0ABF`; the staged A2K1 record is the
  512 B `copyin.page` at `$0A00-$0BFF` containing 189 B `copyin.lc` + 3 B zero tail + 255 B
  `bulkio.lc` + 1 B final zero. Direct `direct.init` map end `$B3E2` and 29 B free match the
  ledger; the file's last nonzero byte is `$B3D3` because the final 15 B of IDATA are explicit
  allocated `p_gfi .res 15` zero storage, not headroom.

## Verification summary

- `python3 -I -B scripts/check-kernel-memory-ledger.py --self-test` -> PASS (132 checks, including
  fixture parsing, computed COPYIN_LC/stack/note cases, conservation and comment-only reference
  checks, cross-profile bounce/P1_LEN rules, play.po member validation, fail-closed
  floor/segment/symbol/A2K1/check-lc failures, deterministic JSON and Markdown).
- `python3 -I -B scripts/test_check_kernel_memory_ledger.py` -> 2 tests PASS (fixture; built
  `--tmpfs` direct + legacy artifacts variant).
- `python3 -I -B scripts/check-kernel-memory-ledger.py` on the built base tree -> exit 0, separate
  Direct-Boot and Legacy ProDOS ledgers + source artifact SHA-256 inventory.
- `scripts/check-kernel-budget.py` (legacy and direct) -> PASS (1 B legacy, 1,054 B direct; VFS
  reservation windows clear).
- `scripts/check-lc-map.py --obj-dir build/direct/obj` -> PASS (COPYIN tail/socket ABI clear).
- `scripts/check-banked-kernel-abi.py build/direct/maux/build` -> PASS (all floors met; LSEG2 249 B
  exactly; bank1 2,272 B island; B59 checks).
- `scripts/check-bank1-map.py build/direct/obj/bank1.map` -> PASS (2,272 B at `$D000-$D8DF`).
- `scripts/check-b59-stack.py build/direct/obj/b59.bin.elf <llvm-objdump>` -> PASS (worst chain
  669 B, limit 800 of 1024 B).
- `scripts/check-dead-code.py --root .` -> PASS (3,859 labels, 3,050 live, 0 allowlisted dead).
- `git diff --stat 1bd7a3c2..HEAD -- os/ sdk/ apps/ third_party/ ports/` -> empty (0 guest bytes).
