# WozGPU CRT-First Architecture & Optimization Research Record (`gh#118` / `gh#110`)

- **Status:** Permanent engineering record (docs-only synthesis; zero code, kernel, firmware or RTL bytes changed).
- **Review window:** 2026-12-29 independent Round-1 reviews and Round-2 research deep dives.
- **Related architecture:** [`docs/hardware/wpu/rp2350-portable-gpu-architecture.md`](../hardware/wpu/rp2350-portable-gpu-architecture.md) (portable RP2350 graphics core), [`docs/architecture/wozix-native-dhgr-phase1.md`](wozix-native-dhgr-phase1.md) (native DHGR Phase 1 ADR).
- **Purpose:** Preserve the complete source-verified findings, contract defects, license boundaries, measured comparisons and rejected approaches so future work does not repeat rejected dead ends, regress a caught wire-contract defect, or violate upstream license terms.

## 1. Executive Decision & Evidence Provenance

### 1.1 Decision

1. **CRT-first local presentation stays the primary graphics target.** Separate compute (RP2350 WozGPU / CPU reference) from presentation (65C02 writing Apple //e Main RAM and the HGR/DHGR page flip). Do not freeze the Option C PR3 kernel decoder ABI or integrate Slice C3 until the B0 wire-contract fixes and the discriminating benchmark below are settled.
2. **Fix the producer/consumer contract before any decoder micro-optimization.** The C1 producer and the existing 65C02 consumers do not agree on the `row` coordinate; HAL completion was treated as guest commit; and the stream lacked a self-describing terminator. The control path (`woz_hgr.h` + Slot-1 `0x30..0x38` + canonical scanline spans + kernel span presentation) comes ahead of B1/B2.
3. **Page-grouped `PG` (`RUN` + `PAIRS`) is the leading decoder candidate, not yet frozen.** Independent HOST/a2emu65 modelling measured a **−41% mean cycle reduction** over scanline B1 (`19,450` vs `32,869`, wire torus `12,811` vs `18,191`) with a ~670 B table-free, intrinsically page-confined decoder; a tiny 82 B `PS` variant fits the 448 B Profile-1 flat headroom needed by DHGR Main/Aux-0 where the 813 B scanline decoder cannot. Final adoption depends on the pending A2-4310 discriminating benchmark (IRQ injection, FIFO stall sweep, fuzzing, KEXT/flat placement).
4. **No new hardware authority.** This record authorizes no flashing, FPGA/Slot-4 access, ROM changes or new bench permissions. `#119` (Open CoGS network framebuffer) stays parked until local CRT-first (`#110`/`#118`) is qualified.

### 1.2 Evidence provenance and anchors

Evidence labels used throughout:

| Label | Meaning |
|---|---|
| **Proven** | Verified directly in anchored Git source or read-only reference mirrors. |
| **Tested** | Executed on HOST (`a2emu65`, host C/Python harnesses, assembly/ca65/ld65, sanitizers) with recorded results. |
| **Modelled** | Cycle arithmetic or a linear model extrapolated from measured fits; not silicon-measured. |
| **Unresolved** | Requires real RP2350/Apple //e hardware measurement or the pending discriminating benchmark. |

Anchors on `git-host/main` (full SHAs):

| Anchor | Meaning |
|---|---|
| `31a804d2982f5cfa41a8c020a0c9b36ea2ad78e4` | PR #211 — portable RP2350 WozGPU core (`wpu-gfx`), dual `N-2` HGR shadows, `wpu_gfx_flush_page()`. |
| `b7061eb2c940b363ab3b4b4196b9537a389727e8` | PR #212 — decoupled native 280×192 HGR presentation (`woz_hgr.h`, `hgrtest`), CPU-ref `torus32`. |
| `380459fb63863f5fb3eb0362c49802fcf1fe62a8` | PR #213 — native DHGR Phase-1 ADR + `a2emu65 --video-mmu` / `--irq-latch-at` IRQ proof. |
| `51c4d48b21150b534c318873effd11c60dd0d942` | PR #214 — Slot-1 `A2Pico2` `wpu-gfx` HAL/`.uf2`, real linked SRAM accounting. |
| `0bd957213d44f3c4d8b01ab12dcd90a8b882da6d` | PR #215 — 65C02 `a2emu65` dirty-span HGR blitter + FIFO cycle oracle/page clamp (current `main` anchor for this record). |

Staged/in-flight work referenced but **not merged** at this record: A2-4305 B0-fix (staged WIP commit `d79e4b2b8fd20e151b5810fa928b634a51cbab81`, partial) and A2-4310 discriminating benchmark (pending). Both are called out in §5.

## 2. Contract Defects Caught Before Integration (and Control Baseline)

### 2.1 Producer/consumer `row` coordinate mismatch

- **Proven (flat C1 producer):** `wpu_gfx_encode_hgr()` emits an interleaved 8,192 B HGR page. `wpu_gfx_flush_page()` then calls `wpu_gfx_diff_spans_gap(hgr_cur, hgr_shadow[page], 8192, 40, ...)`, whose `row = offset / 40` runs `0..204` over the flat image. A full resync is **205 spans / 9,012 B** (8,192 B payload + 205 × 4 B headers), including all **512 screen-hole bytes**.
- **Proven (65C02 consumer contract):** `woz_hgr.h` and `woz_hgr_span.s` decode `row` as a **logical scanline `y = 0..191`** via `hgrrow_lo/hgrrow_hi`, 40 visible bytes per row, `192 × 44 = 8,448 B` full resync with **0 screen holes**. `woz_hgr.h` rejects `row >= 192`; the assembly consumer would read past `hgrrow_lo[192]` and double-interleave every scanline.
- **Why tests masked it:** `bench-dirty-spans-65c02.py` never called `wpu_gfx_flush_page()`; it encoded spans itself in Python from the interleaved image. Producer tests decoded with the producer's own `wpu_gfx_apply_spans` helper, and the PR #214 header claimed both formats were identical. No closed loop existed between producer and guest decoder.
- **Tested reproducer:** a single dirty byte at scanline 1, column 0 (page offset 1024) is emitted as `row=25, off=24, len=1` and decoded at page offset 1432. A full C1 resync (n=9,012, 205 spans, 13 with `row >= 192`) produces **1,387 wrong bytes** through the 65C02 decoder and **-EINVAL + 1,377 wrong bytes** through `woz_hgr_blit_spans_ram`; an incremental 1,785 B frame produces **-EINVAL + 1,420 wrong bytes**.
- **Fix direction:** emit scanline rows directly from the Pico over `y = 0..191` at `hgr_row_off[y]` (40 visible bytes, skipping all screen holes). Scanline resync is cheaper: **6,146,316 cycles at gap 4** on the `98+20k` model (**−3.5%**, ceilings 35.95 / 42.46 / 15.12 / 12.08 FPS). The A2-4305 staged WIP adds canonical scanline emission with a 4-byte EOF record, so its full resync is **8,452 B** (`192 × 44 + 4`).

### 2.2 HAL completion and premature shadow commit

- **Proven (C1/C2 HAL):** `gfx_hal_submit()` returns `WPU_GFX_SUBMIT_OK` before the 65C02 reads a single byte, and `wpu_gfx_flush_page()` immediately copies `hgr_cur -> hgr_shadow[page]` and sets `hgr_shadow_valid[page] = 1`. `poll(seq)` returns DONE because submit already sets `seq == last_seq`; a second submit over an undrained batch returns OK instead of BUSY.
- **Tested failure modes:** draining 300 of 1,972 B then stopping leaves **718 wrong bytes** with `shadow_valid=1`; re-flushing the same frame returns `OUT_LEN=0` with the same 718 wrong bytes; the next fully drained frame leaves 106 wrong bytes, and nine more clean frames still leave 14. A busy `CTRL.CANCEL` after Core 0 finishes FLUSH but before publication leaves STATUS `$2F`, delivers 0 bytes, has already advanced the shadow, and the next FLUSH returns `OUT_LEN=0` with **837 wrong bytes**. A foreign CRC32 START mid-drain is accepted and returns `C2 41 24 35` (CRC of `"abc"`), which the guest parses as a span header.
- **Required contract:** advance the shadow only on a positive **guest `APPLIED(page, seq)`** acknowledgement; hold a mailbox lease from FLUSH through APPLIED; invalidate the page on `CANCEL`, `CLEAR`, any foreign `START`, a dead owner, or an undrained new FLUSH. Unchanged frames must not flip pages or desync alternation.
- **A2-4305 staged WIP (not merged):** adds wire opcode `GFX_COMMIT = 0x39` (`[page, seq u32le]`), deferred `pending` state in `wpu_gfx_ctx_t` (+8 B, 219,728 -> 219,736 B), `poll()` PENDING until commit, submit BUSY while pending, abort on cancel, and monotonic invalidation generations on `CTRL.CANCEL` / `CTRL.CLEAR` / foreign START / owner teardown. Its closed-loop and fault-injection completion is still required before acceptance.

### 2.3 Missing stream terminator and `$6000` Profile-1 kernel overwrite risk

- **Proven:** the PR #215 decoder stops only on an out-of-band `nspans`, while `GFX_FLUSH_HGR` returns only a byte count. A drained or reset FIFO returns 0, which parses as `row=0, off=0, len=0`; `len=0` in an unchecked loop writes 256 bytes. `WPU_GFX_MAX_SPANS` / `SPAN_BUF` bounds do not exist in either firmware tree at the anchor.
- **Tested:** one phantom span on a drained FIFO zeroes **256 bytes** of the page; `nspans=287` on a drained FIFO runs **1,497,279 cycles (1.46 s)**. Unchecked decoder with malformed headers on page 2: `row 191, off 39, len 0` writes **247 bytes to `$6000-$60F6`**; `len 255` writes **246 bytes to `$6000-$60F5`**; `row_hi=1, row_lo=5` is accepted as row 5; `row=200` (valid in flat C1) reads past the row table and writes 40 bytes at the page start. On Profile 1, `$6000` is the relocated kernel start, so **one shifted header byte can overwrite the kernel**.
- **Fix direction:** an explicit **`0xFFFF` EOF sentinel** (`row=0xFFFF, boff=0, len=0` 4-byte record) plus mandatory per-span bounds checks (`row < 192`, `row_hi == 0`, `1 <= len <= 40 - boff`). Page-grouped formats are intrinsically page-confined (`page & $1F`, `Y` wraps inside 256 B) even on corrupted streams, with the producer responsible for skipping screen holes. A2-4305 staged WIP implements the EOF record and checks; fuzzed/truncated stream proof remains part of A2-4310/A2-4305 completion.

### 2.4 Wozix aux-bank isolation

- **Proven (`EXIT_TAIL` `$FF22`):** the IRQ return path unconditionally sets `RAMRDAUX` / `RAMWRTAUX`. A userland decoder needs `RAMRD=aux, RAMWRT=main`; one IRQ mid-copy flips it back. Tested 256-byte copy from aux bank 7: no IRQ -> 256 bytes on Main `$20xx`, 0 own bytes overwritten; IRQ with I=0 -> **87 bytes on Main, 169 own-process bytes overwritten**; IRQ pending with an `SEI` bracket -> 256 bytes correct, 0 overwritten.
- **Proven/Tested (DHGR bracket):** the active bracket is `80STORE=1, HIRES=1, PAGE2=1, $C073=0`, and the tick handler stores one byte at `$0400`. An unguarded IRQ door puts 256 pixels in Aux-0 (wrong) and the tick byte lands in Aux-0; adding the proposed sanitizer to the IRQ door keeps only 88 Aux-0 pixels and leaks **168 stray Main pixels**, landing the tick byte in Main. The sanitizer protects kernel state but **corrupts the picture**; `SEI`-bounded chunks are mandatory. The sanitizer also currently covers only `KRN_ENTRY`, not `KRN_IRQ_ENTRY` (`$FF14`), and the main-branch `0064` patch is the flat-headroom `bra` change, not the sanitizer.
- **Proven (Aux-0 writer placement):** userland cannot select Aux-0 (`stz $C073` from aux 7 fetched its next opcode from Aux-0 and hit BRK). KEXT runs with `RAMRD=aux` and `$C073=banks-4`; setting `$C073=0` swaps the bank out from under the PC, so a KEXT-resident decoder **cannot write Aux-0**. The Aux-0 DHGR writer must live in flat Main or the Language Card. DHGR must use bank-grouped batches: all Main spans, then all Aux-0 spans, never per-row Main/Aux alternation. `VCS_C0..C3` relocation to KEXT `$8000-$BFFF` is still ADR design only until implemented; until then Aux-0 `$2000-$3FFF` holds live consoles C0/C1.

### 2.5 RP2350 real linked SRAM headroom

- **Proven (linked `.uf2`, anchor `51c4d48b`/`0993fab1`):** real linked `wpu-rp2350-a2pico2-slot1.uf2` = **146,944 B**, using **476,464 / 532,480 B** SRAM including `copy_to_ram` `.text` (**64,176 B**), `wpu_gfx_arena` (**219,728 B**), `wpu_gfx_slot1_out` (**20,480 B**), heap (**2,048 B**) and both stacks (**8,192 B**). Real headroom is **56,016 B (54.70 KiB)**, **15,056 B above the 40,960 B floor**. The earlier 81,805 B figure was stale.
- **Modelled consequence:** a second 20,480 B wire buffer consumes 20,480 B and leaves **35,536 B**, below the 40,960 B floor. Overlapped/async double-buffering at the wire level is therefore blocked; one frame in flight with explicit guest commit is the viable synchronous contract. Greedy page-grouped encoding needs under ~1 KB scratch, inside the 15,056 B margin.
- **Kernel/65C02 budgets:** Profile-1 flat space is tight — **448 B usable headroom above the 512 B policy floor** (the pre-PR2 ABI table reports 1,027 B free; DHGR ADR reports 960 B at the staged PR2 base). KEXT has **6,628 B** spare below `$7E00` (25,628 B used). `hgrtest.bin` is 22,600 B with 5,592 B (later 5,668 B) stack spare under `$BE00`. The scanline B1 decoder is 813 B including a 384 B row table and cannot fit flat; the 82 B `PS` DHGR decoder does.

## 3. License & Clean-Room Boundary Table

Direct read-only inspection of the local reference mirror (outside Git; repository working trees clean). No reference code, tables or generated outputs were copied into this repository, and all lab experiments were written from scratch.

| Reference | Exact commit / mirror artifact | Terms found | Policy for Wozix |
|---|---|---|---|
| `KrisKennaway/ii-vision` | `cb35ead5f3f75c98b6359fe8b7fe30932117b8ad` | **All Rights Reserved** — no `LICENSE` file; source header `Copyright © 2019 Kris Kennaway. All rights reserved.`; W5100 code notes a D. Finnigan demo. | **Ideas only** — zero code/table import; clean-room reimplementation only. |
| `fadden/fdraw` | `a1657e8e4d4b19f62497228d070c699c19e96cde` | **Apache-2.0** (`LICENSE`, `README.md`). | Permissive; clean-room preferred. Any import would require Apache-2.0 text, notices and change marking. **None imported.** |
| `blondie7575/HiSprite` | `e8514416688b2f1c28ae09b6a84f2989c479e356` | **All Rights Reserved** — no `LICENSE` file; headers `Copyright (c) 2015 One Girl, One Laptop Productions. All rights reserved.` | **Ideas only** — zero code/table import. |
| `robmcmullen/asmgen` | `3398ae6b2a2146f47f66e73c8ff659b8b932ac2d` | Generator **MPL-2.0**; generated code **CC-BY-4.0** (`LICENSE`, `LICENSE.generated_code`, `README.rst`). Self-described fork of unlicensed HiSprite -> unclear chain of title. | **Avoid import** — do not check CC-BY-4.0 generated code into Wozix. Ideas only. |
| Apple II Elite `LSPUT` page (`bbcelite`) | `elite-lsput.html` (no Git SHA; mirror SHA-256 `c17328825887bc19a78d80c39427925a34a38cede6ec79fad55b8ac96d5e19e8`) | **All Rights Reserved** — footer: Apple II Elite © D. Braben & I. Bell 1986; commentary © Mark Moxon 2020; All Rights Reserved. | **Ideas only** — zero code/table import. |
| `RP2040-Doom` development overview | `rp2040-doom-dev_overview.html` (no Git SHA; mirror SHA-256 `bf3e60bd00c0d5ee96a7d8759e1016234afc9f223a387f63a62778970407c362`) | Engineering blog page; no license text in the mirror and code is not mirrored. | **Concepts only** — defer; check upstream license before any code use. |

**Standing rule:** clean-room concepts only; **zero imported code or tables** from any external reference. Engine architectures, register constants and Apple //e hardware facts come from in-tree lab source and public hardware documentation.

## 4. Measured Comparison & Rejected Approaches Ledger

### 4.1 Scanline B1 vs Page-Grouped `PG` / `PS` (HGR, mean cycles per frame)

All results **Tested** on HOST/a2emu65 with a zero-wait `$C096` FIFO model and N−2 same-page diffs over 30–120 frames, byte-exact output. Columns are wireframe torus / solid torus / cube / maze.

| Decoder | Wire | Code / tables | Wire torus | Solid torus | Cube | Maze | Mean | vs B1 |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| C1 flat rows today (`98+20k` model) | 9,012 B resync | — | 28,453 | 24,094 | 67,677 | 84,653 | 51,219 | +56% |
| **Scanline B1** (optimal gaps) | 8,448 B resync | **813 B** (384 B row LUT) | 18,191 | 15,578 | 43,456 | 54,249 | 32,869 | — |
| Page-grouped **PS** rolled loop | — | **33 B**, no tables | 16,592 | 13,013 | 39,482 | 40,351 | 27,359 | −17% |
| Page-grouped **PG** RUN only | — | ~670 B family, no LUT | 13,686 | 10,987 | 30,912 | 36,451 | 23,009 | −30% |
| **Page-grouped PG RUN + PAIRS** | — | **~670 B**, no LUT | **12,811** | **10,242** | **29,441** | **25,305** | **19,450** | **−41%** |
| PG RUN + PAIRS + FILL | — | — | 12,791 | 10,198 | 27,171 | 25,305 | 18,866 | −43% |

- **Why PG wins:** fixing the page high byte once per group, then sending low offsets with `RUN` (unrolled jump-tail) and `PAIRS` (same-page scattered values), drops per-run cost toward `18+12k` and removes the row LUT/header cost. Page-confined addressing (`page & $1F`, `Y` wraps inside 256 B) is intrinsically memory-safe; the producer skips the 512 screen holes. Greedy encoding (run ≥ 9 bytes -> RUN, else PAIRS) gives **19,474** vs **19,450** optimal, so the Pico does not need the B2 dynamic program. Full-frame worst case is 8,161 B on the wire; full 7,680 B frame costs **96,658** (PG) vs **105,581** (B1); alternating bytes cost **59,154** vs **103,277**. Slower motion (2 angle units/frame) grows PG's lead to **−50%**. Torus wire traffic rises **1,332 -> 1,526 B** (+194 B), the main stall risk.
- **Fairness bounds:** fitted B1 is ~`70+12k`; against the quoted `66+12k` model (32,122), PG still wins by 39%. Even a hypothetical 22-cycle B1 header still loses (23,274 vs 19,450). B1's `.align 256` row tables remove the rows 47–191 page-cross penalty (uniform `65+12k`); the existing PR #215 loop is `89+18k` in hardware form (5,555,502 cycles; 39.75 / 46.90 / 16.73 / 13.38 FPS), a tidied rolled loop is `48+17k` (4,408,977), and the checked unrolled-40 tail is `66+12k` at gap 5 (3,862,371; 57.26 / 67.07 / 24.06 / 19.26 FPS). IRQ-safe bracket cost is +17 cycles per span; unrolled still saves 28.6% with at most ~563 cycles masked.
- **PS role:** 33 B (HGR) has cube p95 64,994 vs B1 57,737 (+13%), breaking the 5% regression rule, so it is not the HGR default. The **82 B** bank-bit version drives DHGR Main + Aux-0 and fits the 448 B flat headroom where 813 B scanline B1 cannot. DHGR 560×192 single-page N−1 torus (32 frames, Aux under `SEI`): 40 B slices -> 28,213 mean / 671-cycle longest window; **24 B slices -> 29,122 mean / 449-cycle longest window**; 12 B -> 31,518 / 255. Scanline B1 on the same frames, with no bracket cost, is 35,160.
- **Buffer capacity:** 20,480 B holds every worst case: gap 0 **19,443 B**, gap 1 13,542 B, gap 2 10,329 B, gap 3–6 8,652 B, flat full resync 9,012 B. A full 192-row scanline resync is 8,448 B (+4 B EOF in the staged A2-4305 WIP).

### 4.2 Rejected / deferred approaches

| Approach | Measured / source facts | Disposition |
|---|---|---|
| **B2 exact row DP** | **0.0%** improvement over greedy on real frames (exact DP optimality for independent literals). | **Rejected.** |
| **B2 `FILL` op** | **−0.8%** on B1, **−3%** on PG (about −8% cube, +204 B code). | **Deferred Phase 2** / opt-in capability only if traces justify. |
| **Same-value Scatter** | At most **≤5%** further mean gain on top of PG (2.6% on wire torus); earlier unrolled-B1 comparison showed −26.9% mean / −48% maze but nothing on either torus. | **Deferred Phase 2**; evaluate only after PG and real-scene traces. |
| **`ii-vision` fat opcodes / SMC / lossy convergence** | 1,024 speaker/page-specialised opcodes (`32×32`), **1,167 B/page = 37,344 B total**; self-modifying `JMP` and `$C0xx` store; 9 cycles/B per 4-store opcode (measured apparent bug: loop stops at 3 unique stores, ~24.3 cyc each); lossy priority queue deliberately writes wrong bytes and requeues; never switches Main/Aux per row. | **Rejected** for self-modifying/stream-controlled jumps, 37 KB explosion and non-byte-exact output. **Concepts extracted clean-room:** fix high byte per 256 B page, coarse bank-grouped DHGR batches, immutable page-local scatter. |
| **`Elite LSPUT` XOR line heap** | Draw-new-then-XOR-erase heap: 64-edge torus ~**180,742 cycles** vs **100,279** bounding-box clear + draw (`125,369` full clear + draw, `162,297` re-walk + draw); break-even ~677 px vs torus ~1,301 px; XOR crossings/shared vertices corrupt **108 of 1,113** pixels/frame. | **Rejected** on double-buffered HGR. Keep 4-byte bounding box per page; LSPUT flicker-free single-page DHGR wireframe concept remains deferred. |
| **Compiled sprites / `HiSprite` / `asmgen` codegen** | HiSprite 10 cycles and 5 B per byte for fixed shifted art; asmgen adds masks/backing store/SMC; FastClear 192 stores, InsaneClear 7,680 absolute stores ~23 KB; asmgen cycle comments undercount `STA (zp),Y` (5 vs 6) and `LDY zp` (2 vs 3). | **Deferred Phase 2 optional** for fixed glyph/HUD art, not rotating 3D geometry. asmgen import avoided (license chain). |
| **`RP2040-Doom` interpolators / column display-lists** | Development diary page, no DMA/RP2350/M33 detail; author abandoned ahead-of-beam rendering for double framebuffers (validates our shadow design); interpolators were for textured 60 FPS spans. | **Deferred / rejected for now** until RP2350 silicon profiling shows render time limits frames. |
| **Unchecked decoder streams / per-row scanline writes without EOF** | Phantom span zeroes 256 bytes; 287 phantom spans = 1.46 s; malformed header writes to `$6000` kernel on Profile 1; unsanitized IRQ returns corrupt Main/Aux routing. | **Rejected** — EOF sentinel, bounds checks, page confinement and `SEI`-bracketed chunks mandatory. |

### 4.3 CPU-only fallback and scheduled optimization PR

Clean-room `FDraw`-style W65C02 line drawing and clear (no SMC, pixel-exact) were **Tested** on HOST:

- **Lines:** 64 torus lines (~1,301 px) **876,391 -> 85,379 cycles** (65.6 cyc/px). The `(major-1)/2` WozGL tie-break fix removes **673 / 4,096** reversed-line torus edge mismatches (0 mismatches across 8,281 vectors). Line code is ~370 B + tables and fits `hgrtest`'s 5.6 KiB.
- **Clear:** the existing full clear is **118,296 cycles** (and the quoted 131,747 cycles is a full 8,192 B page copy, not a hole-safe clear). Immutable hole-safe full clear is **39,990 cycles** (original unrolled form 40,002; compact variant 41,416 overwrites half the holes). A **4-byte bounding-box clear is 14,900 cycles** (118,296 -> 14,900). Placement: pixel reads/modifies mean KEXT cannot draw Main directly; it needs a user-bank shadow or flat/LC code.
- **CPU-only impact:** 2.09M -> 1.46M (without checksum) -> **~568k cycles / ~1.8 FPS**; geometry (~470k) then dominates. Pico vertices + local lines ~100k ceiling near 10 FPS before presentation — ~8× worse than PG's 12.8k full Pico raster, so this lane is **fallback only**.
- **`hgrtest` checksum gating:** `hgrtest` checksums every frame even without `--verify`, costing **~628,005 of 2,090,611 cycles** (~30%); the 0.49 FPS figure included it, and render-only is ~1.46M cycles (0.70 FPS). Gating the checksum behind `--verify` is **scheduled as an independent optimization PR**, not bundled with this record.

## 5. Pre-Freeze Gate & Remaining Unresolved Risks

Before freezing the Option C PR3 / B1/PG decoder ABI:

1. **Pending discriminating benchmark (A2-4310, `agent-7`, in flight):** link B1 and PG at real KEXT addresses (`RAMRD=aux, RAMWRT=main`) and PS-DHGR in flat Main/LC; replay all four real `wpu_gfx_core` scenes across the 256-angle sweep (or 64 frames, N−2, both pages) plus full-frame and alternating-byte worst cases; require 100% bit-exact 8,192 B output with all 512 hole sentinels untouched; inject latched IRQs via `a2emu65 --irq-latch-at`; sweep **0, 2, 4, 8 FIFO stall cycles per byte**; fuzz truncated/malformed/random streams with zero out-of-page writes and bounded termination; record B1/PG/PS code bytes, table bytes, wire bytes, mean/p95 cycles, max masked IRQ cycles. **Decision rule:** adopt PG only if it stays **≥10% better on mean cycles** with **no scene p95 >5% worse** and remains clean under stall/fuzz; otherwise keep scanline B1 but still fix the `row` contract. Do not freeze before this report.
2. **Hardware `$C096` dequeue/stall rate (Unresolved):** `wpu_a2pico2_slot1_gfx.c` still sets `bytes_per_us_x1000 = 0` ("unknown until measured on silicon"). Whether `$C096` at 12-cycle spacing, or header reads as close as 4 cycles, are lossless with a minimum gap is unmeasured. PG carries +194 B on wire torus, so per-byte stalls could narrow its lead. A lost FIFO read is silent (`wpu_slot1_drop_late` neither replies nor advances the cursor): the guest reads floating-bus bytes and every later byte shifts, with no checksum or guest-visible drop count. Needs real Slot-1 `A2Pico2` measurement.
3. **RP2350 Cortex-M33 render + encode + diff wall time (Unresolved):** all FPS ceilings are apply-only and exclude Pico render, BUSY polling, command setup and IRQ brackets, assuming Core 0 finishes in `<5–10 ms`. Never timed on real RP2350 silicon. Measure `ms/frame` on the spare Slot-1 card before claiming FPS on CRT.
4. **Concurrent SSC / W5100 IRQ responsiveness (Unresolved):** how many bytes per `SEI/CLI` window keep Mockingboard 60 Hz VIA ticks and 19.2k/115.2k serial RX clean on the real //e. Model: one `php/sei/$C004..$C005/plp` bracket per span adds 17 cycles, unrolled max ~563 cycles masked; DHGR 24 B Aux slice max 449 cycles. Prior target is ≤~150–300 cycles masked per guest presentation slice; verify under real IRQ load.
5. **Versioned capability negotiation WGX1/WGX2 (Unresolved/design):** probe by verified firmware capability (`0x30 GFX_INFO`, `"WGX1"` + ABI version + flags such as HGR/DUAL_N2/ZBUF16), never by card name or slot. Any post-freeze extension (`FILL`/scatter/DHGR) must be opt-in `WGX2` negotiation; unsupported capabilities fail closed (`-WOZ_HGR_EOPNOTSUPP`) with CPU/Pico-geometry fallback. `WGX2` format is not defined yet.
6. **Prerequisite integration work still open:** Profile-1 boot closure to `/bin/sh` (A2-4298: remaining `$C073`/softswitch sites in KEXT and flat-door/`SYS_CUTOVER` routing), Option C PR2 multi-bank collision sweep and 5-dimension benchmarks, Option C PR3 minimal kernel `SYS_GFX_HGR` (lease + bounded IRQ-safe `present_spans` + flip + exit/kill console restore), DHGR Phase-2 `VCS_C0..C3` -> KEXT `$8000-$BFFF` relocation with `KRN_IRQ_ENTRY` (`$FF14`) sanitizer, and A2-4305's closed-loop/fault-injection and `pico-slot1` SRAM verification. **No new hardware authority is granted by this record.**
