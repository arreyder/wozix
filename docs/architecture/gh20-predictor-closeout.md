# GH #20 closeout: predictive-execution offload — evidence pack

- **Branch:** `feat/a2-1882-gh20-uf2` (tip at closeout: A2-1899 doc commit on top
  of `52f169f8`).  Chain: `e426b5d8` (A2-1828) → `ade11351` (A2-1864) →
  `c0c0a58d` (A2-1869) → `443a60b1` (A2-1873) → `86c327bf` (A2-1876) →
  `487699e4` (A2-1879) → `eb420a04` (A2-1882) → `fc6bb660` (A2-1888) →
  `aee49a53` (A2-1890) → `a5dcf634`/`9db3478c`/`0c2a7ba5` (A2-1894) →
  `52f169f8` (A2-1898).
- **Scope:** the WPU/RP2350 side of #20 (GH20 chain predictor in the slot
  submit path) and #16/#17 (Pico 2 WH USB CDC firmware image).

**Evidence labels used below** — read them strictly:

| label | meaning |
|---|---|
| **HOST** | executed on this workstation (host-compiled C/Python); no 6502 or RP2350 silicon involved |
| **MODEL** | measured on the reference model / held-out workload model, not on a guest |
| **CROSS-BUILD** | compiled/linked by `arm-none-eabi-gcc` / the Pico SDK; not executed |
| **RTL-SIM** | inputs produced by an RTL testbench (iverilog), not silicon |

## 1. Headline results

| result | value | label | source |
|---|---|---|---|
| held-out http-get transfer | **+316,467** (43.46%) | MODEL | A2-1864 §5, `wpu-predictor-masked-replay.md` §5 |
| held-out vfs-walk transfer | **+214,811** (30.73%) | MODEL | A2-1864 §5 |
| strict prime/eval (vfs-walk) | 6 specs / 3 accepted / net 164,973 | MODEL | A2-1876, doc §11 |
| strict prime/eval (http-get) | 2 specs / 0 accepted / net 241,298 | MODEL | A2-1876, doc §11 |
| burst-mix refuse | 13 / 8 + 12 refusals / 654,446 | MODEL | A2-1876, doc §11 |
| burst-mix replace | 27 / 10 + 14 replacements / 671,190 | MODEL | A2-1876, doc §11 |
| firmware decision parity | **6/6 configs decision-identical, 6/6 decode digests match** | HOST | A2-1888/A2-1894 gate |
| firmware replay checks | **102 / 0 ×5** (plain ×2, `WP_STR_LEN=16` ×1, ASan/UBSan ×2) | HOST | `test-a21888-glue-replay.sh` |
| port test | **12 / 0 ×4** (plain ×2, ASan/UBSan ×2) | HOST | `test-a21879-fw-predictor.sh` |
| C99 predictor suite | **20,940 checks / 0 failures** | HOST | `tools/wpu-predictor` |
| reference suite | **102 tests OK** | HOST | `scripts/test-wpu-predictor-masked-replay.py` |
| C99↔reference parity | **29 checks / 0 failures** | HOST | `scripts/test-a21869-parity.py` |
| Cortex-M33 cross delta | port `.text` **970 B**, core `.text` 8,727 B, zero libc/malloc imports | CROSS-BUILD | A2-1879 gate |

Captures used for the firmware replay are generated twice and byte-compared
(HOST); their step digests are the manifest: train-vfs-walk
`2186bd1b928cb18e`, eval-vfs-walk `c3192c9b31ff7572`, train-http-get
`9a7d190fa0ae8208`, eval-http-get `4892783aa272be5e`, train/eval burst-mix
`40467a8c2999342d`/`3f41cf13990819a1`.

## 2. Final firmware image (A2-1898)

| build | `.uf2` sha256 | `.text` | `.bss` |
|---|---|---:|---:|
| OFF (default) | `96ea15cdd95634e1ae57903da2a7cd16d87345e624871ab9fa799cd0f06dcd57` | 31,940 | 126,832 |
| ON (`WPU_GH20_PREDICT=ON`) | `5700fc530c074623dd8ea1fecf4172d789bb8eafbf2248a307de9c91629032c0` | 40,968 | 139,968 |

ON delta vs OFF: **+9,028 B text / +13,136 B bss** (the predictor state,
the port, the slot glue and the freestanding tool core; the A2-1890 trim
cut this from +18,188/+26,064).  `WPU_GH20_PREDICT` defaults **OFF**; the
boot self-test keeps the optional path a link-time fact when ON.

**Stack budget (CROSS-BUILD, linked-ELF gate):** `__StackTop-__StackBottom`
= **4,096 B**; worst modeled chain **1,136 B** + `WPU_STACK_MARGIN` 1,024 B →
**headroom +1,936 B** (`main > wpu_usb_cdc_poll > wpu_proto_feed.part.0 >
bridge_hook > on_exec > wpu_proto_send > wpu_ring_write`).  GH20-only ceiling:
**728 B ≤ 768 B**.  The 36,960 B `wpu_verify` frame that this gate found in
A2-1894 was fixed in A2-1898 (static scratch + `PICO_STACK_SIZE=0x1000`).

Pinned regression ceilings in `scripts/test-a21888-glue-replay.sh`: OFF
byte-identity, ON text ≤ 40,968, ON bss ≤ 139,968, GH20 ≤ 768 B, linked-ELF
headroom ≥ 0.

## 3. What is NOT physical

* **No RP2350 silicon was flashed or booted** in any phase on this branch:
  all firmware evidence is HOST (host harnesses), CROSS-BUILD (compile/link
  deltas) or MODEL.  MAME cannot execute the RP2350 image; the MAME gates
  apply to the 6502 guest side only.
* **No Pico 2 WH was placed in an Apple II slot**, so no real slot-bus timing,
  no USB CDC on hardware, no power/thermal behaviour, and no interaction with
  the Apple II bus are measured here.
* **The passive slot tap is not wired in the image yet**: nothing calls
  `wpu_gh20_watch`; it is exercised as a gate root and through the host
  replay only.  The slot decode remains bench bring-up work.
* The A2-1876 captures are **RTL-SIM** inputs (iverilog testbench), not
  silicon traces; the held-out percentages are **MODEL** numbers from the
  reference, reproduced decision-identically by the firmware decode (HOST).

## 4. Gates run on the final head (A2-1899)

| gate | result |
|---|---|
| `scripts/test-a21879-fw-predictor.sh` | **PASS** (port 12/0 ×4, replay 102/0 ×5, budget + linked-ELF stack) |
| `scripts/check-wpu-cross.sh` (no SDK) | **PASS=11 FAIL=0**, exit 0 (`WPU-ELF-STACK-SKIP`) |
| `scripts/check-wpu-cross.sh` (SDK set) | **PASS=13 FAIL=0**, exit 0 (`ELF stack 4096 >= 1136 + 1024`) |
| `scripts/test-a21888-glue-replay.sh` | **PASS** (nested in the A2-1879 gate) |
| `make -C tools/wpu-predictor test` | **20,940 checks / 0 failures** |
| `python3 scripts/test-wpu-predictor-masked-replay.py` | **102 tests OK** |
| `python3 scripts/test-a21869-parity.py` | **29 checks / 0 failures** |
| `make -C firmware/wpu-rp2350 crosscheck` | 14 objects / 0 warnings |

## 5. Blockers and next steps

* **Blockers: none.**  The A2-1894 finding (36 KiB verifier frame on the
  synchronous USB EXEC path) is fixed in A2-1898 and the linked-ELF gate is
  green with +1,936 B headroom.
* **Next (physical, owner-gated):** flash the OFF or ON `.uf2` to the Pico 2
  WH, then wire the slot decode/tap and take real Apple II bus captures;
  re-run the replay against silicon captures.  Flashing/physical work is not
  authorized for agent-9.
* **Next (integration):** the drafted GitHub #20 comment (in the
  coordination repo: `reports/agent-9/evidence/A2-1899/host/
  gh20-issue-comment-draft.md`) is for Agent 0 to post; the issue stays open
  until physical bring-up.
* **Maintenance:** keep `WPU_GH20_PREDICT` default-OFF and re-run
  `test-a21879-fw-predictor.sh` plus `check-wpu-cross.sh` with the SDK on any
  change to `firmware/wpu-rp2350`, `firmware/wpu-runtime` or
  `tools/wpu-predictor`.
