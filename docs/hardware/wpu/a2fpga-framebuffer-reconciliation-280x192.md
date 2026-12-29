# A2FPGA Framebuffer Reconciliation — `128x120` Published RTL vs `280x192` Capability and Expanded Framebuffer Configs

**Status: RESEARCH / OFFLINE-SYNTHESIS ONLY — NON-DEPLOYABLE.** A2-4205,
owner-commissioned 2026-12-29. Base `f75bb5c85b479cc537500ec71c37f68a8991adc3`
(`git-host/main`). **No RTL, guest, kernel or firmware bytes changed; zero
hardware access; zero MAME; zero flashing; no git-host PR; no `.fs` committed.**
This study inspects staged A2-4196 (`69a55d3a`) and read-only upstream
`a2fpga_core` @ `8f5a1f2963e851771ae8e0fb652aec7f9f9a93ce` without modifying
either. Scratch copies under `/tmp` were deleted before handback.

## 0. Executive verdict

1. **Published RTL is `128x120` 1-bpp monochrome double-buffered, not
   `280x192`.** `a2fpga_raster.v` hard-codes `CAPS=0x07`, rejects
   `x>=128`/`y>=120`, uses 7-bit scan coordinates and a 4096x8 `fb`
   (2 BSRAM total). No `280x192` claim exists in `docs/hardware/wpu/` or
   `firmware/wpu-fpga/rtl/README.md` at base; the `280x192` capability is a
   **target profile**, not published RTL.
2. **`160x96` is an overlay-parameterisation simulation fixture, not an
   integrated raster geometry.** The overlay mapper supports `SRC_W=160`,
   `SRC_H=96`, but the raster/top scan bus is `[6:0]` and `sin_q` gates
   `scan_y<120`; `a2fpga_coproc_top` truncates overlay `scan_x` to `[6:0]`.
   The README/full-card-doc wording "rasterizer scanout ... optional 160x96"
   is overstated and should say "overlay mapper profile tested standalone
   with mock raster inputs".
3. **Stripped MB4's 29 BSRAMs are its practical floor:** 28 Apple II video
   memory (`text_vram` 4 + 3 hires banks x 8) + 1 font pROM (`viderom`).
   The reclaimed 11 = SuperSprite/F18A 10 (`inst_ram` 8 + `inst_sprites` 2,
   `DPB8+DPX9B2`) + SuperSerial `rom` 1 pROM; disabling debug overlay saves
   0 BSRAM; Mockingboard uses 0 BSRAM.
4. **Headroom:** fixed non-framebuffer BSRAM = 31 (AW9) / 33 (AW10); free for
   framebuffer = **15 / 13**; full-card with current 2-BSRAM raster =
   **33/46 (AW9) / 35/46 (AW10)** on real Gowin `gw_sh`, matching A2-4196.
5. **Recommended A2N20v2 profile: Config 2 — 280x192 1-bpp double-buffered,
   36 B/row padded (raw 35 B), 4 SDPB blocks/buffer = 8 BSRAM; total
   41/46 with MB4+RING_AW=10, 5 free.** A `/tmp` feasibility variant mapped
   to exactly **8 DPB/8 BSRAM**, 612 LUT1-4 / 177 DFF* / 169 ALU / 0 DSP in
   Yosys 0.52 standalone (vs current 398 LUT / 165 DFF / 2 DPB) and passed a
   single-seed standalone nextpnr probe at 183.89 MHz (not full-card).
6. **Corrections to the task's preliminary block hints (exact Gowin SDPB
   math, 16 Kbit user = 2,048 B/block):**
   - Config 2 = **8 BSRAM** (4/buffer, not 7): raw minimum 6.5625 blocks,
     per-buffer `ceil(6720/2048)=4`, total 8.
   - Config 3 (280x192 2-bpp) and Config 6 (560x192 1-bpp) have **identical
     bit/byte footprint**: 13,440 B/buffer = **7 blocks/buffer = 14 total**,
     not 16. Under exact 7-bank split they **fit MB4+RING_AW=9 at 45/46
     (1 free)** and miss AW10 by 1 at 47/46. The 8/buffer = 16 figure only
     arises if each buffer is padded to a 16 KiB power-of-two depth
     (`16,384x8`), which would also make Config 6 16, not 14.
   - Config 5 = **5 blocks/buffer = 10 total**, not 12; fits AW10 at
     43/46 (3 free). A flat 9,600-entry inferred array would round to
     16,384 depth = 8/buffer (16 total), so an explicit 5-bank split is
     required to realise 10.
   - Config 7a (560x192 4-bpp double) = **27 blocks/buffer = 54 total**
     (raw floor 53), exceeding GW5AT-60's 42 free blocks and fitting
     GW5AST-138 (250+54=304/340, 36 free). 640x480 4-bpp double = 150
     blocks, BSRAM-infeasible on both A2Mega dies — use the 108 MHz PSRAM.

## 1. Exact Reconciliation — Published RTL (`128x120`)

### 1.1 Register file, bus window, coordinates and memory

Cited against `firmware/wpu-fpga/rtl/a2fpga_raster.v`,
`a2fpga_coproc_top.v`, and `a2fpga_hdmi_overlay.v` at base `f75bb5c8`.

| Property | Exact published implementation | Citation |
|---|---|---|
| Bus | Single Slot-4 window `$C0C0-$C0CF`, `off[3:0]` only; no IOSEL `$C400-$C4FF`; bank 2 selected by `$C0CF <- 0x02`; offsets `0x9-0xF` fail closed | `a2fpga_raster.v:12-17,29,105-106`; `a2fpga_coproc_top.v:34-47,130-167` |
| Registers | `0x0 CTRL` (b0 CLEAR, b1 DRAW_LINE, b2 SWAP, b3 OVERLAY_ENABLE, b7 RESET; R b3), `0x1 STATUS`, `0x2 ID=0x52`, `0x3 CAPS=0x07` (1 bpp, double-buf, 128x120), `0x4-0x7 X0/Y0/X1/Y1`, `0x8 COLOR` (b0 pixel, b7:4 palette), `0x9-0xF` unmapped | `a2fpga_raster.v:19-29,83-84,109-125`; `tb_a2fpga_coproc_top.v:494-496` |
| Coordinate registers | `x0,y0,x1,y1` are **8-bit full bytes**; `bad_coords` rejects `x>=128` or `y>=120` (incl. bit 7); engine coords `cx,cy,ex,ey` are **7-bit**; deltas 11-bit signed | `a2fpga_raster.v:93-98,195-200,269` |
| Framebuffer | `reg [7:0] fb [0:4095]` = 4,096 B = 32,768 bits total; address `{buf, y[6:0], x[6:3]}`, bit `x[2:0]`; 2 x 128x120 1-bpp = 1,920 B (15,360 bits) used per buffer, 2,048 B allocated per buffer (rows 120..127 unused) | `a2fpga_raster.v:40-44,88,136-138` |
| BSRAM mapping | 2 blocks total (Yosys standalone 2 DPB; real full-card delta = +2; 2 x 16 Kbit user = 32,768 bits = exactly the allocated 4,096x8) | `a2fpga_raster.v:129-135`; `rtl/README.md:144,250`; A2-4196 real `gw_sh` |
| Clear | 16 B/row x 120 rows = 1,920 byte writes = 1,920 cycles = **35.56 us at 54 MHz** | `a2fpga_raster.v:45,136,295-299` |
| DRAW_LINE | All-octant integer Bresenham, one byte RMW/pixel at 2 clk/pixel; port A write-only, port B shared read (engine priority, scanout coherently repeats pixel on stolen cycle); soft reset priority | `a2fpga_raster.v:45-48,129-164,290-315` |
| Scanout | Front buffer only; `scan_x[6:0]`, `scan_y[6:0]`; `scan_addr={front_buf,scan_y,scan_x[6:3]}`; `sin_q <= overlay_en && !scan_vblank && (scan_y < 120)`; registered active/pixel/color | `a2fpga_raster.v:50-58,73-78,138,166-193` |
| Top scan ports | `a2fpga_coproc_top` exposes `scan_x[6:0]`, `scan_y[6:0]` and passes them only to `u_raster`; disabled raster ties all scanout/status low | `a2fpga_coproc_top.v:71-78,117-118,261-290` |

The task's per-buffer arithmetic (`128*120=15,360 bits=1,920 B`) is correct.
One Gowin 18 Kbit physical block provides 16 Kbit (2,048 B) **user** storage
in byte-wide modes; 1,920 B fits one block. The RTL's `y[6:0]` addressing
allocates all 2,048 B/buffer, so 2 blocks hold 32,768 allocated bits exactly;
effective user utilisation is 30,720/32,768 = **93.75%** (83.33% of physical
18,432 bits x 2).

### 1.2 Exact HDMI scaling (worked)

`a2fpga_hdmi_overlay.v:52-58,84-95,100-122` computes:
`WIN_W=SRC_W*SCALE`, `WIN_H=SRC_H*SCALE`,
`WIN_X0=(DST_W-WIN_W)/2`, `WIN_Y0=(DST_H-WIN_H)/2`,
`WIN_X1=WIN_X0+WIN_W`, `WIN_Y1=WIN_Y0+WIN_H`;
`win_x=[WIN_X0,WIN_X1)`, `win_y=[WIN_Y0,WIN_Y1)` (special `WIN_Y0==0`
upper-bound compare); `scan_x=rel_x[9:2]` (4x shift), `scan_y=rel_y[8:2]`;
`scan_vblank=(hdmi_y>=480)`. Defaults `SRC_W=128, SRC_H=120, DST_W=720,
DST_H=480, SCALE=4`.

- **128x120:** `WIN_W=512`, `WIN_H=480`, `WIN_X0=(720-512)/2=104`,
  `WIN_X1=616`, `WIN_Y0=0`, `WIN_Y1=480`. Active mapped pixels are
  `hdmi_x=104..615` -> `scan_x=0..127`, `hdmi_y=0..479` -> `scan_y=0..119`.
  This is **512x480**, not 512x384, and it is **not** aligned to the Apple
  //e 560x384 active window (`direct_display.sv:36,44-45`, x=80..639,
  y=48..431).
- **160x96 overlay-only:** `WIN_W=640`, `WIN_H=384`, `WIN_X0=40`,
  `WIN_X1=680`, `WIN_Y0=48`, `WIN_Y1=432` -> 640x384 at x=40..679,
  y=48..431. It works standalone in `tb_a2fpga_hdmi_overlay.v:134-151,854-881`
  with constant mock raster inputs. In the integrated path
  `a2n20v2_coproc_shim.sv:130-135,174` connects only `ov_scan_x[6:0]` and
  the raster accepts only `[6:0]`/`y<120`; the raster cannot store or draw
  160x96. The full-card doc (`a2fpga-ring9-fullcard-integration.md:21-30`)
  and `rtl/README.md:218-219,230` must be read as **overlay mapper geometry
  only**, not rasterizer capability.
- `ENABLE_RASTER=0` is a 0-cycle combinational passthrough
  (`a2fpga_hdmi_overlay.v:33-37,152-164`); enabled path has a 2-clk logic
  pipeline matching the registered raster outputs (`:165-202`). Base Apple
  active window is **560x384**, not 640x480; actual HDMI active raster is
  **720x480** (`:56-57`). `640x480` is a hypothetical alternate DST preset /
  A2Mega target, not the current A2N20v2 raster.

### 1.3 Docs audit and NOT-implemented list

- `docs/hardware/wpu/` and `rtl/README.md` at base contain **no `280x192`
  string/claim** (`rg`). The only overstated capability is the "160x96"
  rasterizer phrasing in `a2fpga-ring9-fullcard-integration.md:21-30,229`
  and `rtl/README.md:218-219,230`; clarify to "overlay mapper standalone
  profile (mock raster inputs)".
- Staged A2-4183 (`f5234869`, not on base) correctly labels A2N20v2 as
  `128x120`, keeps A2Mega geometry `UNKNOWN`, and records the legacy
  `CAPS=0x07` contract (`wozgpu-capability-discovery-abi.md:89,136-142,
  196,263-264`). Its discovery offsets `0x09-0x0E` are all occupied.
- `apps/maux/wozcube.c:6-8,110,383-401` supports only `ascii|lores|dlores`;
  **`--backend fpga` does not exist yet**. `lores/dlores` are 40x40/80x40
  text-range renderers unrelated to the 128x120 raster.

**Not implemented anywhere today:** 280x192 (or 256/560/640) raster
geometry; 9/10-bit X coordinates; 2-bpp or 4-bpp pixel storage/palette
mapping; row strides 35/36/70/72/80/288 B; bank-split multi-block
framebuffers; Bank-2 discovery registers; multi-color scanout; a WozGL /
wozcube FPGA backend; any full-card 280x192 synthesis/timing evidence.

## 2. Stripped MB4 BSRAM Breakdown and True Floor

Real archived MB4 (`coordination/evidence/a2fpga-a2n20v2-slot4/`): manifest
`upstream_sha=8f5a1f2`, overrides `MOCKINGBOARD=1, SUPERSPRITE=0,
SUPERSERIAL=0, DEBUG_OVERLAY=0, wozgpu_rtl=none`; PnR BSRAM **29/46**
(`SDPB 28 + pROM 1`) (`manifest.json:7-17,35-58`; archive `pnr.rpt.txt:59-61`;
`syn.rpt.html:319-327,367`). Stock A2-4191 Config A real `gw_sh`: **40/46**
(`SDPB28 + DPB8 + DPX9B2 + pROM2`), RB 4946/29 vs A 8810/40.

Offline `gw_sh V1.9.11.03 run syn` hierarchy attribution (scratch copies;
upstream untouched; stock vs MB4, rc=0, 0 `ERROR` lines):

| Upstream module | BSRAM stock | BSRAM MB4 | Explanation |
|---|---:|---:|---|
| `apple_memory.text_vram` | 4 | 4 | `sdpram32 ADDR_WIDTH=10`, 4 byte-lane arrays = 4 x 1024x8 = 4 SDPB (`apple_memory.sv:332-342`; `sdpram32.sv:20-34`) |
| `apple_memory.hires_main_2000_5FFF` | 8 | 8 | `ADDR_WIDTH=12`, 4 lanes x 4096x8 = 8 SDPB (`apple_memory.sv:354-364`) |
| `apple_memory.hires_aux_2000_5FFF` | 8 | 8 | 8 SDPB (`apple_memory.sv:434-444`) |
| `apple_memory.hires_aux_6000_9FFF` | 8 | 8 | 8 SDPB (`apple_memory.sv:449-460`) |
| `gen_pixel_stream_video.apple_video_gen` | 1 | 1 | font `viderom_r` 4096x8 array; `charRomAddr` top bit=`0` -> 2048x8 = 1 pROM (`apple_video_gen.sv:87-91,403-412`) |
| `f18a.inst_ram` + `inst_sprites` | 10 | 0 | SuperSprite/F18A VRAM+sprites; disabled by `SUPERSPRITE=0` |
| `super_serial_card.rom` | 1 | 0 | SSC ROM pROM; disabled by `SUPERSERIAL=0` |
| `debug_overlay` | 0 | 0 | Only REG/LUT/SSRAM; `DEBUG_OVERLAY=0` saves 0 BSRAM |
| **Total** | **40** | **29** | stock 28 SDPB+8 DPB+2 DPX9B+2 pROM -> MB4 28 SDPB+1 pROM |

**11 reclaimed = F18A 10 (DPB8+DPX9B2) + SSC ROM 1 (pROM).** MB4 keeps
Mockingboard (`A2_FEATURE_MOCKINGBOARD=1`), which uses 0 BSRAM (audio uses
SSRAM/registers/PSG/6522 logic) and keeps its IRQ/VIA timing.

**Can MB4 reclaim further safely? No — 29 is the practical floor on
A2N20v2.** The 28 Apple-memory blocks implement all Apple IIe text/HGR/DHGR
main+aux video/RAM paths with `VGC_MEMORY=1`; removing any breaks text,
80-col, HGR or DHGR/aux modes. The 1 pROM is the Apple character font
(2,048x8); replacing it in LUT/ROM16 would be large and is not a safe
reclaim. Debug overlay already contributes 0 BSRAM, Mockingboard 0. Moving
Apple memory to the A2Mega 108 MHz PSRAM spine is an architectural change
(not an A2N20v2 reclaim; see A2-4183 §2.2), not a safe local block reclaim.

### 2.1 Free framebuffer headroom (exact, matching A2-4196)

`fixed = MB4 29 + u_tap (2 for RING_AW=9; 4 for RING_AW=10) = 31 / 33`.
`u_pro` uses 8 SSRAM (RAM16), **0 BSRAM**; HDMI overlay 0 BSRAM; raster
framebuffer is the only user of the remaining budget.

| Profile | Fixed non-FB | FB budget `46-fixed` | Current raster FB | Full card | Free | Real `gw_sh` evidence |
|---|---:|---:|---:|---:|---:|---|
| MB4 + WPU AW9 + raster | 31 | **15** | 2 | **33/46** | 13 | A2-4196 MB4 AW9: 33/46 (`SDPB32+pROM1`), Logic 8192, REG 4226, clk_logic 71.681 MHz, clk_pixel 45.783 MHz, TNS 0 |
| MB4 + WPU AW10 + raster | 33 | **13** | 2 | **35/46** | 11 | A2-4196 MB4 AW10: 35/46 (`SDPB34+pROM1`), Logic 8257, REG 4228, clk_logic 76.625 MHz, clk_pixel 46.208 MHz, TNS 0 |
| Stock + WPU AW9 (D) | 40 | 6 | 2 | 44/46 | 2 | A2-4191 row D |
| Stock + WPU AW10 (derived +2 tap) | 40 | 0 | 2 | 46/46 | 0 | stock 40 + measured +2 tap vs AW9 |

The 11 reclaimed blocks are exactly what upgrades the framebuffer allocation
from 2 blocks (stock + WPU AW10 saturates 46/46) to **13 blocks on AW10**
(15 on AW9), i.e. +11 incremental blocks beyond the existing 2.

## 3. Gowin BSRAM Packing Model (16 Kbit user vs 18 Kbit physical)

Gowin GW2AR/GW5A BSRAM macros are **18 Kbit physical** blocks:
- `SDPB`/`DPB` modes: `16Kx1, 8Kx2, 4Kx4, 2Kx8, 1Kx16, 512x32` — every
  byte/word mode gives **16,384 user bits = 2,048 B per block**. The extra
  2 Kbit is parity/ECC overhead, only addressable in x9/x18
  (`SDPX9B`/`DPX9B`) modes, which are not byte-native and cannot cleanly
  pack pixel bytes without bit-unpacking/parity waste.
- Therefore byte-oriented framebuffer arithmetic must use **2,048 B/block**,
  never `18,432/8=2,304 B/block`. E.g. 13,440 B/buffer is 6.56 blocks (7),
  not 5.83 blocks.
- **Bank-split rule:** a flat inferred array rounds depth up to the next
  power of two (`6,720 -> 8,192x8 = 4 blocks`; `6,144 -> 8,192x8 = 4`
  rather than 3; `9,600 -> 16,384x8 = 8` rather than 5; `13,440 ->
  16,384x8 = 8` rather than 7). To hit the packed counts below, split each
  buffer into explicit `N x (2048x8)` banks (13-bit/12-bit local offset,
  bank-select decode) and use the RTL's single write-port / shared read-port
  SDPB topology (`a2fpga_raster.v:129-135`). A flat array costs the higher
  "pow2-depth" column; both are shown.
- All candidate rows are exact multiples of 8 bits (no partial row bits).
  Recommended padded strides simplify address math to shifts/adds with
  **0 DSP**: 36 B (`(y<<5)+(y<<2)`), 72 B (`(y<<6)+(y<<3)`), 80 B
  (`(y<<6)+(y<<4)`), 288 B (`(y<<8)+(y<<5)`).

Device capacity (physical / user byte-addressable, and committed headroom):

| Device | BSRAM blocks | Physical | User (2 KiB/blk) | Committed baseline | Free | Source |
|---|---:|---:|---:|---|---:|---|
| GW2AR-18C (`GW2AR-LV18QN88C8/I7`) | 46 | 103.5 KiB | 92 KiB | stock 40/46; MB4 29/46; MB4+MW AW9 33; AW10 35 | 6 stock / 17 MB4 / 13 AW9 / 11 AW10 | A2-4196; A2-4191; archive manifest |
| GW5AT-60 (`GW5AT-LV60PG484AC1/I0`) | 118 | 265.5 KiB | 236 KiB | A2Mega 60K 76/118 (PSRAM spine; no WPU; no SSC) | **42** | `boards/a2mega/impl/a2mega_resources.json`; A2-4183 |
| GW5AST-138 (`GW5AST-LV138PG484AC1/I0`) | 340 | 765 KiB | 680 KiB | A2Mega 138K 250/340 (PSRAM spine; includes SSC+65C816 accel) | **90** | `boards/a2mega/impl/a2mega_138B_resources.json`; `pnr/a2mega_138B.rpt.txt:43-70`; A2-4183 |

A2Mega baselines are committed existing cores (no WPU integrated; framebuffer
already in carrier PSRAM, `apple_memory` uses 0 BSRAM); they are used only
as measured free-pool screens, not as synthesized A2Mega+WPU baselines.

## 4. Expanded Framebuffer Trade-Off Matrix

Bytes/row are exact raw (packed) unless padded; block counts are Gowin SDPB
`2,048 B/block` with per-buffer bank split backing. Clear time is
`bytes/buffer / 54 MHz` (current FSM writes 1 B/cycle; 36/72/288 strides
include padding). "AW10/AW9 total" = fixed 33/31 + total BSRAM; free =
46-total. A2Mega fit = committed baseline + total <= device blocks.

| Config | Geometry / bpp / buffering | Raw B/buf | Raw row | Recommended stride | Packed B/buf | SDPB blk/buf | Total BSRAM (packed) | Flat pow2-depth total | Clear cycles / us | AW10 total/free | AW9 total/free | 60K 76+FB / free | 138K 250+FB / free |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|---|---|---|
| **0** | 128x120 1bpp double (published) | 1,920 | 16 B | 16 B | 2,048 | 1 | **2** | 2 | 1,920 / 35.56 | 35 / **11** | 33 / **13** | 78 / 40 | 252 / 88 |
| **1** | 256x192 1bpp double | 6,144 | 32 B | 32 B | 6,144 | 3 | **6** | 8 | 6,144 / 113.78 | 39 / **7** | 37 / **9** | 82 / 36 | 256 / 84 |
| **2** | 280x192 1bpp double | 6,720 | 35 B | 36 B (6,912) | 8,192 cap | 4 | **8** | 8 | 6,720 / 124.44 (6,912 / 128.00) | 41 / **5** | 39 / **7** | 84 / 34 | 258 / 80 |
| **3** | 280x192 2bpp double | 13,440 | 70 B | 72 B (13,824) | 14,336 cap | 7 | **14** | 16 | 13,440 / 248.89 (13,824 / 256.00) | **47 / -1 (NO)** | **45 / 1 (YES)** | 90 / 28 | 264 / 76 |
| **4** | 140x192 2bpp double | 6,720 | 35 B | 36 B (6,912) | 8,192 cap | 4 | **8** | 8 | 6,720 / 124.44 (6,912 / 128.00) | 41 / **5** | 39 / **7** | 84 / 34 | 258 / 80 |
| **5** | 160x120 4bpp double | 9,600 | 80 B | 80 B | 10,240 cap | 5 | **10** | 16 | 9,600 / 177.78 | 43 / **3** | 41 / **5** | 86 / 32 | 260 / 80 |
| **6** | 560x192 1bpp double | 13,440 | 70 B | 72 B (13,824) | 14,336 cap | 7 | **14** | 16 | 13,440 / 248.89 (13,824 / 256.00) | 47 / -1 (NO) | **45 / 1 (YES)** | 90 / 28 | 264 / 76 |
| **7a** | 560x192 4bpp double | 53,760 | 280 B | 288 B (55,296) | 55,296 | 27 | **54** | 64 | 53,760 / 995.56 (55,296 / 1,024.0) | 87 / -41 | 85 / -39 | **130 / NO** | **304 / 36** |
| **7b** | 640x480 1bpp double | 38,400 | 80 B | 80 B | 38,400 | 19 | **38** | 64 | 38,400 / 711.11 | 71 / -25 | 69 / -23 | **114 / 4** | 288 / 52 |
| **7c** | 640x480 2bpp double | 76,800 | 160 B | 160 B | 76,800 | 38 | **76** | 128 | 76,800 / 1,422.22 | 109 / -63 | 107 / -61 | **152 / NO** | **326 / 14** |
| **7d** | 640x480 4bpp double | 153,600 | 320 B | 320 B | 153,600 | 75 | **150** | 256 | 153,600 / 2,844.44 | 183 / NO | 181 / NO | **226 / NO** | **400 / NO** (PSRAM) |

Additional arithmetic:
- **Single-buffer Config 3/6:** 7 blocks (14,336 B cap). AW10: 33+7 =
  **40/46, 6 free**; AW9: 31+7 = **38/46, 8 free**. Fits AW10 but has
  VBL tear risk if drawing/clearing the visible buffer; double-buffering
  (+7 blocks) is strongly preferred.
- **Config 7a on GW2AR-18C:** 860,160 raw bits > all 46 user blocks
  (753,664 bits) and even > 46 physical 18,432 bits (847,872 bits):
  physically impossible on GW2AR-18C regardless of other logic.
- **PSRAM path (`A2Mega`, 108 MHz synchronous spine, no CDC):** APS6408L
  Xccela PSRAM is 64 Mbit = 8 MiB (`A2-4183 §2.2`). 640x480 4-bpp double
  is only 307,200 B (300 KiB, 3.7% of PSRAM); 640x480 8-bpp double is
  614,400 B (300 blocks BSRAM impossible, 600 KiB PSRAM). At 60 Hz,
  640x480x4bpp is 73.7 Mbit/s per stream — well within the 108 MHz PSRAM
  spine; BSRAM cannot hold it on either A2Mega die.
- **Clear fit:** double-buffered clears run on the back buffer while the
  front scans, so only frame budget (~16.67 ms) matters; single-buffered
  tear-free clear would need <= vblank (~1.43 ms at 720x480/60). Config 7a
  clear 0.996 ms fits vblank; Config 7d 2.844 ms does not. Port A clear is
  write-only and does not steal scanout port B (`a2fpga_raster.v:129-164`).

### 4.1 Exact HDMI scaling per config

Actual A2N20v2 HDMI active = **720x480**; Apple //e visible window =
**560x384** at x=80..639, y=48..431 (`direct_display.sv:36,44-45`).
Current overlay supports one `SCALE` for both axes; Configs 4 (`4x2`) and 6
(`1x2`) require separate `SCALE_X/SCALE_Y`, and `scan_x/scan_y` widths must
widen (raster/top currently `[6:0]`). "560x384 window" column is positioning
inside the Apple active window.

| Config | Integer scale | On 720x480 (global x,y) | Alignment to 560x384 Apple window | On hypothetical 640x480 |
|---|---|---|---|---|
| 0 (128x120) | 4x4 | 512x480 x=104..615, y=0..479 | 4x3=512x360 fits inside (x=104..615? window-centered x=80+24=104..615, y=60..419 for 4x3); current overlay is not window-aligned | 512x480 x=64..575, y=0..479 |
| 1 (256x192) | 2x2 | 512x384 x=104..615, y=48..431 | 512 of 560 wide, full 384 height; centered | 512x384 x=64..575, y=48..431 |
| 2 (280x192) | **2x2** | **560x384 x=80..639, y=48..431** | **exact fill 1:1** | 560x384 x=40..599, y=48..431 |
| 3 (280x192 2bpp) | 2x2 | 560x384 x=80..639, y=48..431 | exact fill 1:1 (2x2 color pixels) | 560x384 x=40..599, y=48..431 |
| 4 (140x192 2bpp) | **4x2** (color-pixel aspect 2:1) or 2x2 | 4x2: 560x384 x=80..639, y=48..431; 2x2: 280x384 x=220..499, y=48..431 | 4x2 exact fill 1:1 (matches Apple artifact-color pixel aspect); needs dual scale | 4x2: 560x384 x=40..599, y=48..431 |
| 5 (160x120 4bpp) | **4x4** | 640x480 x=40..679, y=0..479 (full height, 40 px pillarbox) | 3x3=480x360 inside window x=120..599, y=60..419; 4x4 exceeds 384 height | 4x4 = 640x480 fills frame exactly |
| 6 (560x192 1bpp) | **1x2** | 560x384 x=80..639, y=48..431 | exact fill 1:1 (DHGR pixel aspect 1:2) | 560x384 x=40..599, y=48..431 |
| 7a (560x192 4bpp) | 1x2 | 560x384 x=80..639, y=48..431 | exact fill 1:1 | 560x384 x=40..599, y=48..431 |
| 7b-d (640x480) | 1x1 | 640x480 x=40..679, y=0..479 | exceeds 560x384 window: crop/scroll or non-integer 0.875x0.8 | 1x1 fills frame |
| A2Mega 1080p DP | 2x2 | 1280x960 centered in 1920x1080 (x=320..1599, y=60..1019); 1.5x3?/non-integer 3x2.25 fills 1080p | n/a (DP path in PSRAM framebuffer) | n/a |

### 4.2 Address math, clear latency and feasibility probe (Config 2)

All strides use shift/add only (0 DSP):
- Config 1: `y*32={y,5'b0}`, bank=`y[7:6]` (0..2), 3 banks/buffer.
- Config 2: `y*36=(y<<5)+(y<<2)`, offset `=y*36 + x[8:3]` (byte) and bit
  `x[2:0]`; 4 banks/buffer (8192 B capacity, 6912 B used with 36 B stride).
- Config 3/6: `y*72=(y<<6)+(y<<3)`, 7 banks/buffer; Config 3 uses byte
  offset `x[8:2]`, 2-bit lane `x[1:0]` (byte RMW); Config 6 bit `x[2:0]`.
- Config 4: `y*36`, 4 banks/buffer, lane `x[1:0]`; Config 5: `y*80`,
  5 banks/buffer, byte `x[7:1]`, nibble `x[0]`; Config 7a/640 rows:
  `y*288`, `y*80/160/320`, 27/19/38/75 banks per buffer.
- Sub-byte 2-bpp/4-bpp storage needs byte RMW (or 4/8x storage explosion);
  it costs cycles/logic, not extra BSRAM. Multi-color scanout additionally
  needs pixel-to-palette mapping (current `overlay_color` is one `palette`
  nibble for lit pixels, `a2fpga_raster.v:187-190,285`).

**Offline feasibility check (strictly `/tmp`, deleted before handback):**
A scratch `a2fpga_raster` variant for 280x192 1-bpp double-buffered, 9-bit X
via `CTRL[5:4]`, 36 B stride, one 16,384x8 array (2 buffers x 8 KiB) was
synthesized with Yosys 0.52 `synth_gowin -family gw2a -top a2fpga_raster`:

| Implementation | LUT1-4 | MUX2_LUT5-8 | DFF* | ALU | DPB/BSRAM | DSP |
|---|---:|---:|---:|---:|---:|---:|
| Published 128x120 standalone (same tool/flow) | 398 | 90 | 165 | 128 | 2 | 0 |
| `/tmp` 280x192 1-bpp double variant | **612** | 245 | **177** | 169 | **8** | **0** |
| Delta | **+214 (+53.8%)** | +155 | +12 | +41 | **+6** | 0 |

A `/tmp` probe wrapper (LFSR/fold overhead; not full card) passed
`nextpnr-himbaechel-gowin` GW2A-18C seed 1 at **183.89 MHz** post-route
(constraint 54 MHz), 8/46 BSRAM, 654 LUT4, 0 DSP, 0 MULT. This is a
standalone feasibility probe only; it is not functionally verified, not
multi-seed, not full-card, and not deployable. The 8-BSRAM mapping confirms
the packing arithmetic.

## 5. Bank-2 MMIO Extension & Capability Discovery (matching A2-4183)

### 5.1 Collision and extension options

A2-4183's Bank-2 map occupies **all** direct offsets: `0x00-0x08` legacy
raster (`0x00-0x08`, `0x0F` bank select), `0x09 CAP_SEL`, `0x0A CAP_DATA`
(RO), `0x0B CAP_ABI=0x01`, `0x0C TARGET_CLASS`, `0x0D RING_AW`,
`0x0E FB_FORMAT` (`wozgpu-capability-discovery-abi.md:190-240`), plus
indexed `0x00-0x0C` fields (`FB_WIDTH_LO/HI`, `FB_HEIGHT_LO/HI`,
`FB_FORMAT`, `DOUBLE_BUF`, `RING_AW`, `FEATURE_LO/HI`, magic `'W','P'`).
There is **no free register offset** for a high-bit X register at `0x09+`.

Options evaluated:
- **CTRL reserved bits `[5:4]` on DRAW_LINE (recommended for <=280-wide
  9-bit X):** `CTRL[4]=X0[8]`, `CTRL[5]=X1[8]`; Y remains 8-bit
  (0..191 fits). Old conforming software writes `CTRL=0x02` with bits 5:4=0;
  legacy 128x120 builds compile/ignore them so behavior is bit-identical.
  No new offset, no bank switch, no extra MMIO write. `bad_coords` compares
  `{CTRL[4],x0} >= FB_W`, `{CTRL[5],x1} >= FB_W`, Y >= FB_H. CTRL readback
  stays unchanged; high bits are command-scoped (write them on the
  DRAW_LINE write). Limitation: only 2 spare bits (supports up to 511);
  cannot express 560/640-wide X (needs 10 bits = 4 extra X bits) or wider Y.
- **Bank 3 16-bit endpoint page (recommended for >=560-wide / A2Mega):**
  enable `BANK_SEL=0x03` only on expanded builds that advertise
  `COORD16_BANK3`; offsets `0x0-0x7` = `X0_LO/HI, Y0_LO/HI, X1_LO/HI,
  Y1_LO/HI` RW (0x8-0xE unmapped, 0xF remains shared bank select); set
  coords in Bank 3, switch to Bank 2, issue CTRL draw. Keeps Bank-2
  0x00-0x0E bit-identical, supports 16-bit X/Y, costs 4 extra MMIO writes
  per line; legacy builds continue to fail closed on bank 3.
- **Rejected:** a high-bit-`X` at `0x09` collides with CAP_SEL; overloading
  `COLOR[3:1]` is unsafe (old palette writes may set reserved bits and
  COLOR is writable during BUSY, `a2fpga_raster.v:263-268,285`); Bank 3 for
  280x192 alone adds unnecessary MMIO/bank overhead when CTRL[5:4] suffices.

### 5.2 Discovery v2 proposal (extends A2-4183 without changing its map)

Keep direct `0x09-0x0E` and indexed `0x00-0x0C` offsets/encodings/magic;
keep `CAPS=0x07` as the legacy A2-4116 compatibility word. For geometries
outside the 128x120/8-bit-coordinate legacy contract (280x192, 2-bpp, 560,
640), report `CAP_ABI=0x02` (direct `0x0B` and index `0x00`). Existing v1
probes that require `CAP_ABI==0x01` fall back to legacy 128x120 safely;
new probes accept `0x01` or `0x02`. Additive indexed fields (index namespace
is independent of direct register offsets, `wozgpu-capability-discovery-abi.md:250-253`):

| Task name / new field | A2-4183 mapping / new index | Encoding |
|---|---|---|
| `FB_W` | index `0x02/0x03` `FB_WIDTH_LO/HI` | LE16 pixels |
| `FB_H` | index `0x04/0x05` `FB_HEIGHT_LO/HI` | LE16 pixels |
| `FB_BPP` | index `0x06` / direct `0x0E` `FB_FORMAT[3:0]` | v2 extends allowed BPP to `{1,2,4,8}`; palette format `[7:4]` 0=indexed palette (v2 extends to 1/2/4bpp), 1..3 RGB444/666/888 |
| `FB_FLAGS` | **new index `0x0D`** + existing `0x07 DOUBLE_BUF`, index `0x09 FEATURE_LO`, `0x0A FEATURE_HI` | bit0 DOUBLE_BUF (mirror), bit1 `X9_CTRL` (X0/X1 MSB in CTRL[4]/[5]), bit2 `STRIDE_VALID`, bit3 `PACKED_SUBBYTE` (byte RMW), bit4 `COORD16_BANK3`, bits7:5=0 |
| `FB_STRIDE_LO/HI` | **new index `0x0E/0x0F`** | LE16 bytes/row (16,32,36,72,80,288,...) |
| Optional `FB_BYTES_LO/HI` | new index `0x10/0x11` | LE16 bytes/buffer (<=65535 covers 153,600? no: config 7d 153,600 exceeds; use 32-bit `0x10-0x13` if needed, or omit) |
| `CAP_SEL` range | direct `0x09` | extend to `0x00-0x11`; out-of-range writes leave selector unchanged |
| `CAP_DATA` | direct `0x0A` | remains **read-only** for all indices (no write trap) |

Do not set `FEATURE_LO` HDMI_OVERLAY (bit7) or DP_1080P_OVERLAY until
integrated hardware/path signoff (A2-4183 rules); A2N20v2 baseline remains
`FEATURE_LO=0x01` (LINE_RASTER), `FEATURE_HI=0x00`.

Reference discovery values for the proposed profiles (not yet implemented):

| Profile | ABI | FB_W | FB_H | FB_BPP | PAL fmt | DOUBLE | RING_AW | FB_FLAGS | FB_STRIDE |
|---|---:|---:|---:|---:|---:|---:|---:|---|---:|
| 0 legacy 128x120 | 0x01 | 128 | 120 | 1 | 0 | 1 | 9/10 | legacy (index 0x0D absent) | 16 |
| 1 256x192 1bpp | 0x02 | 256 | 192 | 1 | 0 | 1 | 10 | 0x0D (DOUBLE+STRIDE+PACKED) | 32 |
| **2 280x192 1bpp (recommended)** | **0x02** | **280** | **192** | **1** | **0** | **1** | **10** | **0x0F (+X9_CTRL)** | **36** |
| 3 280x192 2bpp | 0x02 | 280 | 192 | 2 | 0 | 1 | 9/10 | 0x0F (+X9_CTRL) | 72 |
| 4 140x192 2bpp | 0x02 | 140 | 192 | 2 | 0 | 1 | 10 | 0x0D | 36 |
| 5 160x120 4bpp | 0x02 | 160 | 120 | 4 | 0 | 1 | 10 | 0x0D | 80 |
| 6 560x192 1bpp | 0x02 | 560 | 192 | 1 | 0 | 1 | 9 | 0x16 (DOUBLE+STRIDE+PACKED+COORD16_BANK3) | 72 |
| 7a 560x192 4bpp | 0x02 | 560 | 192 | 4 | 0 | 1 | 10(138K) | 0x16 | 288 |
| 7b-d 640x480 | 0x02 | 640 | 480 | 1/2/4 | 0 | 1 | n/a (PSRAM/138K) | 0x16 | 80/160/320 |

`wozcube --backend fpga` (not yet implemented) must probe Bank 2 as in
A2-4183 §3.1, verify magic `0x57/0x50`, accept ABI 1/2, read `FB_W/FB_H/
FB_BPP/FB_FLAGS/FB_STRIDE`, validate `LINE_RASTER` and palette format, clamp
drawing to the reported geometry, select CTRL[5:4] vs Bank-3 16-bit
coordinates via `FB_FLAGS`, and fall back to legacy 128x120 only on v1/ID/
CAPS rather than hardcoding `128`, `280`, or `560`. Current `wozcube.c`
remains `ascii|lores|dlores`; no `fpga` backend or Bank-2 probe exists.

## 6. Recommended A2N20v2 Target Profile

**Recommend Config 2 on `MB4 + RING_AW=10`: 280x192 1-bpp double-buffered,
35 B raw / 36 B padded row stride, 4 SDPB blocks per buffer = 8 BSRAM, total
41/46 (5 free), HDMI 2x2 to exact Apple //e 560x384 window (x=80..639,
y=48..431).**

Rationale:
- Native Apple //e HGR resolution; 2x2 integer scale exactly fills the
  existing 560x384 Apple active window (unlike 256-wide 2x2 = 512x384,
  which leaves 24 px inside each window side, and unlike current 128x120
  4x4 = 512x480, which is not window-aligned).
- 8 BSRAM fits AW10's 13-block budget with **5 free** blocks; clear is
  6,912 cycles = 128.0 us (0.77% of a 60 Hz frame); double-buffered clears
  run on the back buffer with no VBL tear; `y*36=(y<<5)+(y<<2)` uses zero
  DSP; 9-bit X uses CTRL[5:4], no new register/bank switch, while 560/640
  profiles can later use Bank-3 16-bit coordinates.
- Offline feasibility: standalone Yosys maps 8 DPB/BSRAM, 612 LUT1-4 (+214
  vs published 398), 177 DFF (+12), 0 DSP; single-seed nextpnr probe
  183.89 MHz. Real full-card `gw_sh` synthesis/timing signoff of the
  implemented profile remains mandatory (A2-4196 baseline: 35/46 BSRAM,
  clk_logic 76.625 MHz, clk_pixel 46.208 MHz, TNS 0; overlay 0 BSRAM).
- Rejected/alternate: Config 1 (6 BSRAM, 7 free) is smaller but non-native
  width/alignment; Config 3/6 double (14) miss AW10 by 1 but fit AW9
  (45/46) or single-buffer AW10 (40/46, VBL tear risk); Config 5 (10)
  fits AW10 (43/46) for 16-color 160x120 but lower resolution; Config 7a
  560x192 4bpp (54) is impossible on GW2AR-18C and exceeds GW5AT-60 free
  42, fits GW5AST-138 (304/340) but is naturally a 108 MHz PSRAM target on
  A2Mega.

## 7. Proven / Tested / Trusted / Out of Scope

**Proven**
- Published RTL is exactly 128x120 1-bpp double-buffered, 2 BSRAM, 4x4 to
  512x480 at x=104..615/y=0..479 on 720x480; 160x96 is overlay-only
  standalone (raster/top scan bus is 7-bit and rejects x>=128/y>=120).
- Stripped MB4 29 BSRAM = 28 Apple memory (`text_vram` 4 + 3 hires x 8) +
  1 font pROM; 11 reclaimed = F18A 10 + SSC ROM 1; 29 is the practical
  A2N20v2 floor; free framebuffer budget 15 (AW9) / 13 (AW10).
- Exact Gowin SDPB 2,048 B/block Packing and matrix totals/corrections;
  Config 2 = 8 BSRAM (41/46, 5 free); Config 3/6 identical 14 BSRAM
  (AW9 45/46 fits, AW10 47/46 no); Config 5 = 10 (43/46, 3 free);
  Config 7a = 54 (60K free 42 insufficient, 138K 304/340 fits).
- Scratch Yosys standalone 280x192 variant: 8 DPB/BSRAM, 612 LUT1-4,
  177 DFF, 0 DSP; single-seed nextpnr probe 183.89 MHz, 8/46 BSRAM.

**Tested**
- Offline `gw_sh V1.9.11.03 run syn` scratch copies of upstream stock and
  MB4 profiles (rc=0, 0 ERROR lines) reproduced hierarchy BSRAM attribution
  and 29/40 totals; upstream cache untouched at `8f5a1f2`.
- Yosys 0.52 `synth_gowin` published vs `/tmp` 280x192 variant; nextpnr
  single-seed probe; no RTL committed; no hardware, MAME, flashing, PR or
  `.fs`.

**Trusted**
- A2-4191 real `gw_sh` matrix (stock 40, MB4 29, C1/C2/C3/D); A2-4196 real
  full-card MB4+WPU AW9/AW10 results (33/35 BSRAM, timing, hierarchy
  preservation); archived MB4 manifest/reports; upstream `apple_memory.sv`,
  `sdpram32.sv`, `apple_video_gen.sv`; A2-4183 staged ABI/portability audit
  and committed A2Mega resource JSONs/reports (60K 76/118, 138K 250/340);
  Gowin BSRAM mode documentation.

**Out of Scope**
- Implementing 280x192/2bpp/4bpp RTL, palette mapping, Bank-3 page,
  discovery v2 registers or `wozcube --backend fpga`; functional simulation
  of the `/tmp` feasibility variant; full-card 280x192 `gw_sh`
  synthesis/P&R/timing signoff; A2Mega+WPU integration synthesis; hardware
  access/flashing; reclaiming below MB4's 29 BSRAM; Apple II video/timing closure;
  any `.fs` or firmware artifact.
