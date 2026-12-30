# Wozix Native DHGR Phase 1 — Aux-0 VCS Re-homing, Bank/IRQ Safety, Capability Probe, and Single-Page Emulator Spec

- **Status:** Phase-1 engineering ADR + HOST `a2emu65` proof (A2-4277, `gh#110`).
- **Evidence labels:** **Proven** = read from source / deterministic host test; **Tested** = executed in `a2emu65` on this host (0 MAME, 0 Docker); **Trusted** = hardware/MAME behavior cited from repository docs or prior qualification, not re-run here; **Out of Scope** = implementation or MAME execution assigned to the next DHGR task.
- **Scope:** single-page Double Hi-Res **page 1**: Main `$2000-$3FFF` + Aux Bank 0 `$2000-$3FFF`, 560x192 monochrome / 140x192 16-color. Dual-page DHGR and dual-page HGR are explicitly **not** this phase.

## 1. Decision Summary

1. **Adopt Option C profile 1 as the memory substrate for DHGR.** Profile 1 relocates the flat kernel to `$6000-$A21F` (reported `1,480 B` free at commit `7bc1e70c`) and moves cold modules into the dedicated KEXT bank at `$0200` (`25,628 B`, ending `$661C`), leaving Main `$2000-$5FFF` **0 B occupied**. Profile 0 (flat kernel at `$2000`) must fail closed for DHGR.
2. **Reserve the top 16 KiB of the KEXT bank (`banks-4`) for the four console stores `VCS_C0..C3`.** On 9+-bank profile-1 systems, `TTY_INIT` relocates `VCS_C0..C3` from Aux Bank 0 `$2000-$5FFF` to `aux[banks-4] $8000-$BFFF` **before any console store is used**. KEXT code is constrained to `$0200-$7FFF` by linker config and ABI gate; `$8000-$BFFF` is the store bank window. On 4-8-bank or unverified systems, legacy stores stay in Aux Bank 0 and DHGR is unavailable (fail closed).
3. **Single `$C073` + IRQ discipline.** The display scanner always reads Main and **Aux Bank 0**; CPU aux accesses go to the `$C073`-selected bank. All `80STORE`/`PAGE2` and `$C073=0` brackets execute in kernel context with interrupts masked. Canonical active DHGR keeps `80STORE=0`, `PAGE2=0`, `$C073` = current process bank; leaked-switch sanitization must cover the IRQ/BRK door as well as syscall entry (patch 0064 currently covers only `KRN_ENTRY`).
4. **Prove the contract on HOST now.** `tools/a2emu65.c` gains opt-in `--video-mmu`, `--irq-latch-at`, and `--dump-switch-state`; `scripts/test-dhgr-softswitch-a2emu65.py` executes Aux-0/Main writes, mid-bracket masked IRQ, two-pass Main-RAM bounce, bank canaries, patch-0064 paths, background-console isolation, and clean/SIGINT/SIGKILL console restore. MAME D1/D2 pixel verification is the next task.

## 2. Exact Aux Bank 0 Byte Map and VCS Overlap

Source audit: `third_party/src/maux-patched/inc/mm.annex.equ`, `inc/tty.equ`, `inc/sched.equ`, `inc/proc.const.equ`, `src/kernel/tty4.s`, `docs/CONSOLE.md` §11, `docs/VIDMODE.md` §3.

| Aux Bank 0 range | Size | Current occupant | Disposition for DHGR Phase 1 |
|---|---:|---|---|
| `$0000-$01FF` | 512 B | Annex ZP / stack (bank 0 never scheduled) | Untouched |
| `$0200-$03FF` | 512 B | `ANNEX_GLOBALS` | Untouched |
| `$0400-$07FF` | 1,024 B | `ANNEX_TEXT80` hard video reserve (80-col aux half / DLORES companion) | Untouched; only glass text writes use it |
| `$0800-$0AFF` | 768 B | `ANNEX_STRCT_A` / PCB array (`PCB_COUNT=48`, `PCB_ENT_SIZE=16`) | Untouched; first 1 KiB overlaps soft reserve `ANNEX_TEXT2` |
| `$0C00-$13FF` | 2,048 B | 8 PPP pipe rings (`PPP_RNG_BASE`, 256 B each) | Untouched |
| `$2000-$3FFF` | 8,192 B | `VCS_C0` (`$2000`) + `VCS_C1` (`$3000`), 4,096 B each | **Evicted on 9+-bank profile-1**; required by DHGR page 1 |
| `$4000-$5FFF` | 8,192 B | `VCS_C2` (`$4000`) + `VCS_C3` (`$5000`) | **Evicted with C0/C1** (all four stores move together) |
| `$6000-$6BFF` | 3,072 B | `CWD_TBL_ADDR` (`ANNEX_STRCT_C`) | Untouched |
| `$6C00-$6F8D` | 910 B | `LZ_PTH_ADDR`, 14 × 65 B lazy-free paths | Untouched |
| `$7000-$74FF` | 1,280 B | `VC_SLOT_ADDR`, 4 × 320 B per-console TTY slots | Untouched; **zero slack** — next byte moves `SIG_TBL_ADDR` |
| `$7500-$767F` | 384 B | `SIG_TBL_ADDR`, 48 × 8 B signal state | Untouched |
| `$7680-$768F` | 16 B | `VC_FGJOB_ADDR` | Untouched |
| `$7700-$8600` | 3,840 B | `VCA_STR_A` alt-screen pair (`$7700`/`$7E80`, 2 × 1,920 B) | Stays in Aux Bank 0 |
| `$9300-$A4FF` | 4,608 B | `VC_HIST_ADDR`, 4 × 1,152 B history/edit rings | Untouched; stays in Aux Bank 0 |
| `$A500-$B400` | 3,840 B | `VCA_STR_B` alt-screen pair (`$A500`/`$AC80`, 2 × 1,920 B) | Stays in Aux Bank 0 |

- `VCS_C0..C3` are four 4,096 B page-aligned slots (`VC_STR_ADDR=$2000`, `VC_STR_SIZE=4096`, `VC_STR_RESV=16384`) even though the live 24x80 text extent is 1,920 B; `tty4.s` defines `VCS_C4..C7` as `VCA_STR_A/B` (+1,920 B pairs). The documented debt in `mm.annex.equ` is explicit: *"temporary text-only V1 reclaim; the graphics future evicts this claim."*
- **Why `$6000-$BFFF` cannot absorb the stores:** per feasibility study, only 6,626 B is free there against 16,384 B of stores (page-1 pair alone needs 8,192 B and overflows by 1,566 B). The dedicated kernel bank is the only verified location with 16 KiB of aligned room.

## 3. VCS Re-homing Contract (Zero Store Loss, Clean Console Restore)

### 3.1 Reserved KEXT-bank layout

| `aux[banks-4]` range | Use |
|---|---|
| `$0200-$7FFF` | KEXT code/data. Profile-1 PR2 image currently occupies `$0200-$661C` (25,628 B), leaving 6,628 B before `$8000`. |
| `$8000-$BFFF` | Relocated `VCS_C0..C3` (4 × 4,096 B, same geometry as legacy `$2000-$5FFF`). Not loaded by a2boot. |

Gates required when this design is implemented:

- `os/maux/direct/kext.cfg`: `KEXT: start = $0200, size = $7E00` (instead of `$BE00`), so the linker itself refuses code/data at `$8000+`.
- `scripts/check-banked-kernel-abi.py`: tighten the KEXT blob bound from `0xBE00` to `0x7E00`; keep the existing frozen ping (`4c 03 02 a9 4b 60`), 16 fail-closed gate slots, and exact version-4 KEXT record checks.
- `a2boot` (v4) must reject/refuse a KEXT blob larger than `$7E00`, and must never write payload bytes into `$8000-$BFFF`.

### 3.2 Boot-time relocation (chosen; no runtime migration window)

On a verified profile-1 + 9+-bank boot, before `TTY_INIT` exposes any console store:

1. Verify KEXT bank identity: a2boot A2K version >= 4, placement byte `$55` (`A2K_ZP_KEXT`) valid and distinct from `$FF`, tmpfs `$53`, VFS `$54`, annex bank 0 and shell bank 1; KEXT ping at `$0200` returns magic `$4B`; system bank count >= 9. Otherwise take the legacy path.
2. Initialize the runtime VCS pointer and bank tables:
   - `VCS_CLO/HI[0..3]` = `$8000/$9000/$A000/$B000`; `VCS_SBANK[0..3]` = KEXT bank (`banks-4`).
   - `VCS_CLO/HI[4..7]` = existing `VCA_STR_A/B` addresses in Bank 0; `VCS_SBANK[4..7]` = 0.
   - Legacy systems: `VCS_CLO/HI[0..3]` remain `$2000..$5000`, `VCS_SBANK[0..3]=0`.
3. Stores are initialized lazily by the existing `VC_RESET`/clear path **through the relocated tables**; no assumption is made that `$8000-$BFFF` in the KEXT bank was zero at boot. No store data exists before `TTY_INIT`, so there is nothing to migrate and no window in which background consoles can lose content.

**Why boot-time over runtime re-home:** a runtime move requires stopping display, invalidating all `TTY_DSTBASE`/`TTY_WR_BUSY` redirects and in-flight N8/UT windows, copying 16 KiB between banks under SEI, swapping tables, and handling SIGKILL mid-move. Boot-time relocation makes `VCS_C0..C3` absent from `$2000-$5FFF` from the first console instruction onward; DHGR ownership never has to suspend or move stores, and virtual consoles retain their contents for the whole graphics session.

### 3.3 Store-path changes (source-gated inventory)

Existing store movers hardcode bank 0 in many places. Implementation must convert every `VCS_C0..C3` endpoint and every store-side `K_BC_SRCBANK`/`K_BC_DSTBANK`/`BANKSEL` use to the runtime tables, leaving non-store annex buffers (console history at `$9300`, alt stores C4..C7, PCB/pipe/cwd/slots) in Bank 0:

- `tty4.s`: `VCS_CLO/HI` become boot-initialized mutable 8-byte tables; add `VCS_SBANK` (8 B). `TTY_STORE_Y` selects `TTY_DSTBANK` instead of literal `#0`; `TTY_ROW_DST_A`/`VCS_BLIT_I`/`VCS_SCROLL`/`VCS_SCRL_REV`/`VCS_BCROW` take the store bank from the table (for `VCS_BLIT_I`/`VCS_BCROW`, the indexed console, not `TTY_DSTBANK`, which is zero during glass blits).
- `tty5.s`: `VCA_CP_XY` uses `VCS_SBANK,x/y` for alt-store moves (C4..C7 remain 0).
- `tty4/5/6/8/9.s`: every store row/scroll/alt/N8/UT `K_BC_SRCBANK`/`K_BC_DSTBANK` pair uses `VCS_SBANK` of the console/store involved; non-store copies keep Bank 0.
- `tty.s`/`tty8.s`: add `TTY_DSTBANK`, set in `TTY_SET_DSTB` with `TTY_DSTBASE`; clear/restore with the redirect. `TTY_SVBANK` continues to save/restore the caller's process bank.
- `N8_AUX_ON/OFF` and the 80STORE bracket are needed only for the **glass** `$0400-$07FF`; relocated store accesses at `$8000-$BFFF` need `RAMWRT=aux` (or `RAMRD=aux`) + `$C073=VCS_SBANK`, **without** setting 80STORE. This removes the current per-even-column 80STORE bracket from stored-console writes and removes any Page-2 scanout-snap risk from background shell output.
- Add a source gate (e.g. `scripts/check-vcs-store-bank.py`) that fails on any store-side literal `stz K_BC_*BANK`/`lda #0; sta BANKSEL` and verifies `VCS_C0..C3` symbols are not used as absolute endpoints in bank-aware code.

`BankCopy` already restores incoming RD80STORE/RDHIRES/RDPAGE2 exactly (`K_BC_SAVE80/SAVEHI/SAVEP2`) and masks each `$C073` window with `php/sei`; it does not restore `$C073` by design, so callers perform `PRC_SEL_CRBNK` as today.

### 3.4 Clean console restore on exit / SIGINT / SIGKILL

- Stores live in the KEXT bank for the entire boot, so killing a graphics owner cannot lose or corrupt any background shell or virtual console store.
- The graphics lease (`GFX_OWNER_PID`, `GFX_OWNER_BANK`, `GFX_MODE`, `GFX_FLAGS`, `GFX_SHADOW_BANK`) is released by normal `SYS_GFX_RELEASE`, process exit, signal death, or the reaper. Release/reap always runs the fixed restore sequence under SEI:
  1. `$C054` (`PAGE2OFF`) **before** `$C000` (`CLR80STORE`).
  2. `$C05F` (`AN3` high / ordinary HGR setting).
  3. `$C051` (`TXT SET`), `$C052` (`MIXEDOFF`), `$C056` (`HIRESOFF`).
  4. Restore saved 40/80-column width (`$C00C`/`$C00D`) and `$C073` to the interrupted/current process bank.
  5. Re-enable tty1 foreground output and repaint the glass from tty1's store (now in KEXT bank) or from its shadow/VC state; do not assume HGR bytes are valid text.
- If the owner is killed asynchronously, the reaper owns the restore; a userland process never owns final hardware cleanup. The proof script tests the dirty-state restore path for both 40- and 80-column initial width.

## 4. Single-Page DHGR Softswitch and Bank-Selection Contract

### 4.1 Canonical activation (page 1, full-screen, 560x192 / 140x192)

Executed in kernel context with interrupts masked (whole-syscall `sei` plus `php/sei` bracket), while `$C073` is explicitly controlled:

```asm
; enter with display owner lease; save incoming 40/80COL width and bank
sta PAGE2OFF     ; $C054 — clear stale PAGE2 before CLR80STORE
sta CLR80STORE   ; $C000 — canonical steady state before HIRES/display mode
sta HIRESON      ; $C057
sta $C00D        ; 80COL on (80VID)
sta $C05E        ; AN3 low -> DHGR when 80COL+HIRES and TEXT off
sta $C050        ; TXTCLR: graphics
sta $C052        ; MIXCLR: full-screen (no bottom text lines)
```

- Scanner page: `PAGE2=0` and `80STORE=0` selects **page 1**; scanner fetches Main `$2000-$3FFF` and Aux Bank 0 `$2000-$3FFF` directly, regardless of RAMRD/RAMWRT and `$C073`.
- `AN3` is write-only (`$C05E` low = DHGR, `$C05F` high = ordinary HGR); `$C01E` readback is not modeled/relied on. `a2.inc` names `$C05E` `SETAN3` with comment "AN3 low: enables DHGR"; `dhgrtest.s` names it `AN3DHGR`.
- Readback checks in the model: `$C018` RD80STORE bit7, `$C01A` RDTEXT (1=text), `$C01B` RDMIX, `$C01C` RDPAGE2, `$C01D` RDHIRES, `$C01F` RD80COL.

### 4.2 Writing Main vs Aux Bank 0 (`$2000-$3FFF`)

**Main page 1:** with `80STORE=0` and `RAMWRT=main`, direct stores to `$2000-$3FFF` hit Main regardless of `$C073`; even with `80STORE=1, HIRES=1, PAGE2=0`, the aperture resolves to Main regardless of `RAMWRT` (proven with `RAMWRT=aux` in §6.2) and `$C073`. No bank switch is needed to draw Main pixels.

**Aux Bank 0 page 1:** because `$C073` is a single write-only bank register and `80STORE+PAGE2` aux accesses still select `$C073`, reaching physical Aux Bank 0 requires **both** `80STORE`/`PAGE2` routing and `$C073=0`. Two safe forms:

1. **Masked aperture bracket (small kernel/ioctl writes):**
   ```asm
   php / sei
   lda #0 / sta BANKSEL       ; $C073 = 0 (physical aux bank 0)
   sta SET80STORE             ; $C001
   sta PAGE2ON                ; $C055 -> aux aperture
   ... store $2000-$3FFF ...
   sta PAGE2OFF               ; $C054 FIRST
   sta CLR80STORE             ; $C000 SECOND
   restore process bank in $C073
   plp
   ```
   Ordering is mandatory: never `CLR80STORE` while `PAGE2=1`, or scanout snaps back to page 1 / leaves a Page-2 hazard; with DHGR page 1 the bracket keeps scanout on page 1. No ROM/firmware call, `CLI`, or stack operation across a bank flip is allowed inside the bracket.

2. **Two-pass Main-RAM bounce (bulk updates from a process/shadow bank):** single `$C073` cannot read `aux[owner]` and write `aux[0]` in one pass. Pass 1 copies `aux[owner]` (or Main shadow) into a Main bounce buffer under `$C073=owner`; pass 2 writes Main bounce -> `aux[0]` with `$C073=0`, `RAMWRT=aux`, `RAMRD=main`. The executable proof uses `aux7 $1000 -> Main $0800 -> Main/Aux0 $2400` with `$C073=7`/`$C073=0` and verifies that nothing outside the intended destinations changes.

80STORE with HIRES affects only `$0400-$07FF` and `$2000-$3FFF`; it never redirects `$4000-$BFFF` fetch nor ZP/stack/LC. Keep `$C073=proc_bank` in canonical steady state; only the masked window writes 0 and restores before return.

### 4.3 IRQ safety: active DHGR, leaked brackets, and patch 0064

**While DHGR is active with canonical switches** (`80STORE=0, PAGE2=0, HIRES=1, 80COL=1, TEXT=0, MIX=0, AN3 low`, `$C073=proc_bank`):

- Hardware IRQ enters the process `$FF14` stub (`FFP_IRQ_ENTRY`): saves A/X/Y on the process's aux stack, writes `RAMRDMAIN`/`RAMWRTMAIN`, jumps `KRN_IRQ_ENTRY`.
- `KRN_IRQ_ENTRY` captures `K_CALLER_SP` and LC bank from process aux memory, flips `ALTZP=main`, resets SP, runs timer/serial ISR and `SCH_TICK` in Main/LC (profile-1 kernel is at `$6000+`, outside 80STORE apertures), then returns through `$FF22` (`RAMRDAUX`/`RAMWRTAUX`, restore regs, `RTI`).
- The IRQ path does not write HIRES/80COL/TEXT/MIX/AN3/PAGE2, so the display mode survives ticks. Scheduler/ISR code must not perform 80STORE brackets or assume `$C073=0`; any annex bank-0 access is explicitly banked/SEI-bracketed as today. No writable live data in Main `$2000-$3FFF` may be assumed by IRQ code (profile 1 makes that region video-owned).

**Leaked userland bracket (`80STORE=1, PAGE2=1, $C073=0`):**

- Patch `0064` (`KRN_ENTRY`: `php / bit RD80STORE / bpl :ok80 / sta $C054 / sta CLR80STORE / :ok80 plp`) is the right sanitizer: clean path performs no store (so a legitimate Page-2 `PAGE2=1` survives); dirty path clears `PAGE2` while 80STORE is still set, then clears 80STORE; flags restored, A/X/Y/stack untouched. Proof tests both clean and dirty paths.
- **Identified gap:** patch 0064 sits in `KRN_ENTRY` (syscall/BRK door), not in `KRN_IRQ_ENTRY`; the hardware IRQ path `$FF14 -> KRN_IRQ_ENTRY` bypasses it. Land a shared sanitize macro in `KRN_IRQ_ENTRY` (and assert postcondition at `KRN_EXIT`) so an async timer/serial IRQ cannot service with leaked `80STORE=1`/`PAGE2=1`/`$C073=0`. Preserve A/X/Y/flags/stack and touch switches only when RD80STORE bit7 is set.
- **Contract, not transparent recovery:** userland MUST NOT execute raw unmasked 80STORE/PAGE2/`$C073` brackets. If a violating process loses its CPU mid-bracket, sanitization contains kernel/display damage but cannot resume that raw bracket unchanged; add a leak detector/source gate on `SET80STORE` users and kill/quarantine policy is a follow-up. The kernel's own brackets are safe because `FFP_SYSC_ENT` (`ffpage.s`) executes `php` then `sei` for the entire syscall, and N8/BankCopy windows are bracketed; the documented AppleMouse `ServeMouse` re-enable caveat means no firmware/ROM call may occur inside a bracket.
- **Proof coverage:** `scripts/test-dhgr-softswitch-a2emu65.py` latches a level IRQ mid-bracket while I=1, confirms the handler does not run until after restoration, then delivers the latched IRQ once into the vector (`--irq-latch-at`), verifies the handler sees canonical state and runs the patch-0064 sequence, and confirms no re-entry after `RTI`.

## 5. Machine Capability Detection and Fail-Closed Fallback

Discovery uses `apps/ramworks/hwprobe.s` semantics (save/restore caller ZP `$06-$1B` and RD80STORE/RDPAGE2/RDHIRES) plus the new kernel requirements:

| Capability bit | Requirement / probe | Fail-closed result |
|---|---|---|
| CMOS 65C02 | CPU probe (`hwprobe` / 65C02 behavior) | Text-only 40/80; no GFX APIs or switch writes |
| Enhanced IIe ROM | `$FBB3=$06` and `$FBC0=$E0` (`hwprobe` `MAUX_READY`) | Text-only |
| Aux RAM / 80-col path | `$C073` bank probe (pattern `$EA/$A5` at `$0400/$0401`, descending restore so bank 0 wins), >= 4 aux banks | Text-only |
| Profile-1 kernel | Build/profile stamp (`MAUX_HGR_PROFILE=1`); profile 0 keeps kernel at `$2000` and cannot expose `$2000-$3FFF` | `GFX_QUERY` reports DHGR unsupported; `GFX_ACQUIRE` fails |
| Dedicated KEXT bank | a2boot A2K v4, `$55` placement byte valid (`banks-4`, >=9 banks), KEXT ping `$4B` at `$0200`, blob <= `$7E00`, distinct from annex/shell/tmpfs/VFS | Legacy VCS stores stay aux 0; DHGR unsupported |
| Store relocation | `VCS_SBANK[0..3] == KEXT bank` and `VCS_CLO/HI[0..3]` = `$8000..$B000` | `GFX_CAP_VCS_REHOMED=0`; DHGR unsupported |
| Rev B / AN3 DHGR path | AN3 is write-only and no readable motherboard Rev ID exists; software probing cannot reliably distinguish Rev A. Require explicit profile (`apple2ee` Rev B) or commissioning `dhgrtest` oracle before advertising DHGR. | Unknown/Rev A: fall back to text; never toggle AN3/HIRES in a failed probe |
| Single-page DHGR | All of the above + `GFX_CAP_HGR_P1` | `GFX_ACQUIRE(GFX_MODE_DHGR_P1)` returns `-ENODEV`/`ERR_NOSYS`; no display state changed |

The probe is non-destructive: all temporary bank/switch changes are restored before returning, and unsupported hardware never leaves the text console garbled. `GFX_QUERY` exposes the flags and current owner/mode; `GFX_ACQUIRE/RELEASE/IOCTL` are additive syscalls whose stubs fail closed when the feature/profile is absent.

## 6. `a2emu65` Video/MMU Model and Executable HOST Verification

### 6.1 Model specification (`tools/a2emu65.c`)

`--video-mmu` is **opt-in** so all existing tests that preload `$C0xx` status bytes as RAM (e.g. `scripts/check-mem-access.py` preloading `$C018`) keep bit-exact behavior; `make test`'s byte-identical rebuild check is unaffected.

State: `80STORE`, `PAGE2`, `HIRES`, `AN3HIGH` (reset true / DHGR off), `80COL`, `TEXT` (reset true), `MIX`, `BANKSEL` (existing). Effective routing for `$0200-$BFFF` when enabled:

- `80STORE && $0400 <= addr < $0800` -> `PAGE2` selects aux/main.
- `80STORE && HIRES && $2000 <= addr < $4000` -> `PAGE2` selects aux/main.
- Otherwise existing `is_write ? RAMWRT : RAMRD`; aux side is `aux_ram[sw_banksel]`.
- `ALTZP`, `$0000-$01FF`, LC `$D000-$FFFF`, and code fetch at `$4000-$BFFF` are unaffected by 80STORE.
- Readback bit 7: `$C018` 80STORE, `$C01A` TEXT (1=text), `$C01B` MIX, `$C01C` PAGE2, `$C01D` HIRES, `$C01F` 80COL.
- Switches: `$C000/$C001` 80STORE, `$C00C/$C00D` 80COL are write-only; `$C050/$C051` TEXT, `$C052/$C053` MIX, `$C054/$C055` PAGE2, `$C056/$C057` HIRES, `$C05E` AN3 low, `$C05F` AN3 high trigger on BOTH reads and writes (`BIT/LDA $C05x` included; debug/disassembly reads do not trigger).
- `--dump-switch-state` emits `VIDEO_MMU`, `80STORE`, `PAGE2`, `DISPLAY_PAGE2 = PAGE2 && !80STORE`, `HIRES`, `TEXT`, `MIX`, `COL80`, `AN3HIGH`, `RAMRD`, `RAMWRT`, `ALTZP`, `BANKSEL`.
- `--irq-latch-at <cycles>` asserts a level IRQ held pending while I=1; release happens once when `PC` reaches the active IRQ vector resolved through the current memory map at acceptance time (so runtime ALTZP/LC-bank switches are honored), then the latch clears so RTI does not re-enter. This models the VIA/serial IRQ-during-bracket case without a full device model.

The model validates CPU/softswitch/memory routing and IRQ ordering, not pixels; pixel geometry/color is checked by MAME in D1/D2.

### 6.2 Executable proof (`scripts/test-dhgr-softswitch-a2emu65.py`, **Tested**)

The script emits a deterministic 65C02 program (Main `$4000`, IRQ handler `$5000`, LC pass at `$E000`) and drives it through `a2emu65 --video-mmu --irq-latch-at ... --dump-switch-state` for both initial 40-col and 80-col variants:

- Canonical page-1 activation order `PAGE2OFF -> CLR80STORE -> HIRESON -> 80COL -> AN3 low -> TXTCLR -> MIXCLR` with readback assertions and trace ordering.
- Masked Aux-0 `$2000-$3FFF` write bracket (`$C073=0 -> SET80STORE -> PAGE2ON -> writes -> PAGE2OFF -> CLR80STORE -> $C073=7`) with mid-bracket IRQ latch; handler delayed until `CLI`; handler sees canonical state and executes patch-0064 sequence.
- Main `$2000-$3FFF` writes with `HIRES=1, PAGE2=0, $C073=7`, `RAMWRT=aux`, proving Main ignores RAMWRT and the selected bank while Aux-7 `$2300` remains untouched.
- Two-pass bounce `aux7 $1000 -> Main $0800 -> Main/Aux0 $2400` with Aux-7 `$1040` and page-tail canaries unchanged.
- Patch-0064 clean (`80STORE=0, PAGE2=1` -> BIT takes branch, PAGE2 survives) and dirty (`80STORE=1` -> `$C054` then `$C000`) paths.
- Background shell/CBANK aux-5 `$8000`/`$9000` writes during DHGR remain isolated.
- Clean-exit and simulated SIGINT/SIGKILL dirty-state `GFX_REAP` restore sequence; final `--dump-switch-state` asserts `BANKSEL $07` and canonical text state.
- Read-triggered `BIT $C05x` switches and the Apple //e reset AN3-high state are checked, plus a runtime IRQ-vector change (write LC vector after latching) to validate dynamic vector resolution.
- Trace assertions verify ordering and absence of `CLI` inside brackets.

Observed PASS output:

```text
check-dhgr-softswitch: initial_col80=0 latch_at=327 trace_cycles=3689 final=BANKSEL $07
check-dhgr-softswitch: initial_col80=1 latch_at=329 trace_cycles=3695 final=BANKSEL $07
check-dhgr-softswitch: PASS (40/80-col variants, Aux0/Main writes, mid-bracket IRQ, 2-pass bounce, canaries, patch-0064, console restore, read-triggered switches, dynamic IRQ vector)
```

Host tool regression: `python3 tools/test-local-tools.py` PASS (two clean `a2emu65` builds byte-identical `[6bdcd4e487ddbef8]`). Zero MAME / Docker boots in this task.

### 6.3 Next-task MAME D1/D2 verification spec (**Out of Scope here**)

- Target: MAME 0.285 `apple2ee` (Rev B, Enhanced ROMs) with `ramworks3` >= 9 banks (per `docs/architecture/emulator-fidelity.md` and prior A2-4150 qualification); screenshot renderer produces `560x192` frames.
- D1 560x192 monochrome: write alternating Aux-0/Main bit patterns yielding 7-pixel vertical stripes; verify all 560 columns toggle, Main/Aux interleave order is `4g+0 aux, 4g+1 main, 4g+2 aux, 4g+3 main` per `docs/hardware/dhgr-rev-a-b.md`, and canaries at Aux-0 `$1F00-$1FFF`, `$4000-$40FF`, and user banks are intact. Exit/kill and verify text console restores.
- D2 140x192 16-color: write canonical 16-color nibble bars spanning Main/Aux boundaries and verify all 16 colors in canonical order, checking artifact colors separately. Repeat background-shell responsiveness while displaying DHGR.
- D3: WozGL viewport `<=560x192` rotating wireframe mesh (`wozgl`/`wozcube` geometry headers already bound to 560x192) with shell responsiveness; only after D1/D2 are green consider dual-page DHGR (Page 1 + Page 2, Main + Aux-0 `$2000-$5FFF`, 32 KiB video).

## 7. Phased Implementation Plan and Risks

1. **Land Option C profile 1** (PR2 branch `feat/a2-A2-4262-option-c-pr2-hgr-relocation` @ `7bc1e70c`) and make profile 1 the DHGR-enabled build; add KEXT `$7E00` bound/linker reservation and a2boot runtime refusal of oversized KEXT blobs.
2. **Relocate VCS stores at boot** (runtime tables + `TTY_DSTBANK` + source gate) with 9+-bank profile-1 detection; keep legacy path fail-closed on 4-8 banks/profile 0.
3. **Add graphics lease/syscall layer** (`GFX_ACQUIRE/RELEASE/IOCTL/QUERY`, 7 hot cells + 24 B row bitmap, reaper restore, tty1 suppression/snapshot), plus shared patch-0064 sanitizer on `KRN_IRQ_ENTRY`.
4. **D1/D2/D3 MAME milestones** as in §6.3; add source/emulator regressions for every invariant above.

**Risks / open items:**

- KEXT bank total budget: 25,628 B current + 6,628 B headroom before stores; relocating additional cold modules can collide with `$8000`, so the tightened `$7E00` ABI gate is mandatory.
- Patch 0064 gap on IRQ/BRK entry must be closed before DHGR is enabled on real/MAME systems; the emulator proof currently exercises the masked bracket path and the syscall sanitizer.
- Rev A vs Rev B cannot be distinguished by readable switches; fail-closed profile/commissioning flag is required.
- `$7000-$7500` per-console slots have zero slack; any new per-console field must move `SIG_TBL_ADDR` and re-run the memory-ledger gate.
- Emulator model is not a pixel renderer; D1/D2 MAME captures remain mandatory acceptance evidence.
