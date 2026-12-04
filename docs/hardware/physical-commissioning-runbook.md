# Physical Apple IIe & maux Commissioning Diagnostics Runbook

**Branch / Base:** `exp/commissioning-diag-image` (branched from qualified `integ-rc3-docs` `fa40f77`; `integ-rc3` = `4b8caec` unchanged)  
**Verification Class:** **MAME 0.285 emulator-verified only (`physical_hardware_verified: false`).** No physical Apple IIe hardware was accessed while creating or qualifying these images. Coordinate exclusive physical hardware access before running any test on real silicon.

---

## 1. Delivered Standalone Artifacts

Keep core RC system images (`maux-unix.po`, `maux-system.po`) clean; build commissioning media separately with `make commish-disks`:

| Artifact | Size | CPU Req | Purpose |
|---|---:|---|---|
| `build/bin/asm/hwprobe.sys` | 1,311 B | **NMOS 6502** (`--cpu 6502`) | Bare-metal pre-flight probe; runs via ProDOS **or** disklessly at `$2000` (`RTS` exit if `$BF00 != $4C`) |
| `build/disks/hwprobe.po` | 140 KiB | **NMOS 6502** | Standalone ProDOS bootable `HWPROBE.SYSTEM` |
| `build/disks/maux-commish.po` | 4.0 MiB | **65C02 + RAMWorks** | Standalone RC3 `maux-patched.po` (`MAUX.SYSTEM` `34,080 B` unmodified) + `/BIN/{cdiag,cpipeleak,cbank,lcbank,cmemstress,filestress,polltest,pollstress,netprobe,ctrunc,free,uptime,ups,stat,netstat,msh}` + `/ETC/COMMISH.SH` + root `/HWPROBE.SYS`, `/BANKPROBE.SYS`, `/RAMTEST.SYS`, `/ROMDUMP.SYS` |
| `scripts/test-commissioning-image.sh` | — | Host + MAME | Reproducible 7-check qualification harness emitting `build/reports/commissioning-qual.json` |

---

## 2. Safety & Non-Destructive Classification

### Hard Hardware Safety Rules
1. **No hot-plugging:** Power off before seating/removing any card, CPU, ROM, or RAMWorks module.
2. **No unsafe I/O probing:** `hwprobe.sys` performs **zero writes** to `$C090-$C0FF` and reads only side-effect-free slot ROM offsets (`$Cn05/$Cn07/$Cn0B/$Cn0C`, reading `$Cn03/$Cn01` only when `$Cn05 == $03`, skipping `$C3xx` when `$C017` bit 7 is 0 to avoid latching `INTC8ROM`, and ending with `BIT $CFFF`). It never touches Mockingboard VIA interrupt-clearing registers (`$C400/$C401/$C404/$C408`).
3. **Never assume arriving hardware is installed:** Do not run 65C02 binaries (`bankprobe.sys`, `ramtest.sys`, `romdump.sys`, `maux-commish.po`) on the stock unenhanced NMOS 6502 IIe; always run `hwprobe.sys` first to confirm `CPU=CMOS65C02` and `MAUX_READY=YES`.
4. **No automated firmware flashing** and **no power-cycling during ProDOS writes**.
5. **Single serial owner:** Only one host tool (`a2mon`, `a2netgw`, terminal emulator) may own the serial port at a time.

### Tool Classification Matrix

| Tool | Environment | CPU Req | Destructive? | What It Tests |
|---|---|---|---|---|
| `hwprobe.sys` / `hwprobe.po` | Bare metal / ProDOS | **NMOS 6502** | **Non-destructive** (saves/restores aux `$0400/$0401`, restores `INTCXROM`) | CPU (NMOS vs 65C02), ROM ID (`$FBB3/$FBC0/$FBBF`), 64K/128K/RAMWorks bank count, passive slot ROM signatures S1–S7, `MAUX_READY` verdict |
| `BANKPROBE.SYS` | ProDOS | 65C02 | **Non-destructive** (saves/restores aux `$0400/$0401`) | Full 256-bank RAMWorks presence bitmap (`$0308` mailbox) |
| `RAMTEST.SYS` | ProDOS | 65C02 | **DESTRUCTIVE** to aux `$0200-$BFFF` of banks `>= 1` (skips bank 0 `/RAM`) | Two-pass full-bank RAMWorks write/verify memory test; **cold-reboot after use** |
| `ROMDUMP.SYS` | ProDOS | 65C02 | **Non-destructive** (writes dump file to disk) | Captures motherboard + slot ROM images for verification |
| `cdiag` (default) | Native maux | 65C02 | **Non-destructive** (serial read-only) | 65C02 opcodes, 11 RMW `abs,X` + CMOS BCD flags, LC Bank 1/2 `$C083/$C08B` + sleep/fork isolation, HW/SW stack depth & canaries, timer tick progress, `SYS_NET` read-only stats |
| `cdiag -s` | Native maux | 65C02 | **Low-impact active** (`SYS_NET NET_INIT` 9600 8N1 on detected SSC; no TX) | Adds live 6551 ACIA control/status readback (`ctl=1E`, `TDRE/DSR/DCD`) |
| `cpipeleak` | Native maux | 65C02 | **Non-destructive** (run **unredirected on TTY** so `oft==0`) | Patch 0011 atomic `PRC_PIPE` rollback across 5 error paths + cross-child OFT/pipe reclamation (20 checks) |
| `lcbank N` / `cbank N` | Native maux | 65C02 | **Non-destructive** (frees all pool banks; cleans child) | `SYS_POOL` multi-bank integrity, boundary copies, isolation, exhaustion, child-exit reclamation (39 checks). Note: LLVM-MOS `lcbank` spawns `/bin/lcbank`; cc65 `cbank` spawns `/bin/cbank` |
| `filestress 5 8` | Native maux | 65C02 | **Scratch disk I/O** (creates & unlinks 5×8 KiB files in `/tmp`) | ProDOS MLI 4-buffer lending under 5 concurrent open files + byte verification |
| `polltest` | Native maux | 65C02 | **Non-destructive** | `SYS_POLL` timeout deadline, pipe readiness/wakeups, EOF, closed/tty error handling, ping-pong RTT |
| `ctrunc` | Native maux | 65C02 | **Non-destructive** | RC3 SDK T1–T8 integer-truncation bounds guards (29/29 checks) |
| `free`, `uptime`, `ups`, `stat`, `netstat` | Native maux | 65C02 | **Read-only** | Kernel `SYS_KSTAT` bank/OFT/pipe/timer/CPU/serial accounting |
| `cmemstress` | Native maux | 65C02 | **OPT-IN STRESS** (exhausts all RAMWorks process banks temporarily) | Verifies graceful `ENOMEM` and full bank reclamation under exhaustion |
| `pollstress` | Native maux | 65C02 | **OPT-IN STRESS** | Multi-process concurrent `SYS_POLL` stress & starvation immunity |
| `netprobe` | Native maux | 65C02 | **OPT-IN ACTIVE SERIAL** (requires host peer / `netd` or loopback) | Serial framing and `netd` transport verification |

---

## 3. Staged Physical Commissioning Procedure

### Phase 0 — Current Hardware Baseline (Stock Unenhanced Rev A NMOS 6502 IIe, 128 KiB, SSC Slot 3)
*Prerequisites:* Stock Rev A IIe (NMOS 6502, unenhanced ROMs, 128 KiB, no floppy drives, SSC in Slot 3, 9600 8N1). Do **not** boot `maux-commish.po` or run `65SC02` binaries here.

1. Establish diskless serial monitor per [stock-iie-serial.md](stock-iie-serial.md) (`a2mon-nmos-s3.bin`, `POKE 49163,0:PR#3:IN#3`).
2. Upload `build/bin/asm/hwprobe.sys` (`1,311 B`) to `$2000` and execute (`2000G` / `CALL 8192`).
   - *Note:* AppleIISd SmartPort ROM requires 65C02 and will not boot on NMOS 6502; diskless upload at `$2000` is the verified path for the current stock IIe.
3. **Expected output (with `SLOTC3ROM` enabled via `POKE 49163,0`):**
   ```text
   HWPROBE V1 (NON-DESTRUCTIVE)
   CPU=NMOS6502 ROM=IIE_UNENH ID=06/EA/C1
   RAM=128K_AUX BANKS=0001 HIGH=00
   SLOTS (PASSIVE ROM ONLY):
   S1=NONE ...  S2=NONE ...  S3=SSC 38/18/01/31 ...
   MAUX_READY=NO NEED=65C02
   HWPROBE OK
   ```
   *(If `SLOTC3ROM` is off, `S3=INT80 SLOTC3=00` is expected.)*
4. **Exit:** Returns cleanly via `RTS` (does not invoke ProDOS `$BF00`).

### Phase 1 — Alternate Motherboard, W65C02S, Enhanced ROMs & Banked Memory
*Prerequisites:* Power off, install W65C02S + enhanced CD/EF ROMs + RAMWorks expansion (e.g., RAMWorks IIII 4 MiB). Keep only storage card + SSC installed for initial bring-up.

1. Boot `hwprobe.po` (or run `/HWPROBE.SYS`).
2. **Expected output:**
   - Enhanced 128 KiB only (before RAMWorks): `CPU=CMOS65C02 ROM=IIE_ENH ID=06/E0/00`, `RAM=128K_AUX BANKS=0001 HIGH=00`, `MAUX_READY=NO NEED=RAMWORKS`.
   - With 4 MiB RAMWorks IIII: `RAM=RAMWORKS BANKS=0040 HIGH=3F`, `MAUX_READY=YES`. (MAME `rw3` 8 MiB shows `BANKS=0080 HIGH=7F`.)
3. Run `BANKPROBE.SYS` to confirm bank count and alias-free bitmap.
4. **Destructive memory soak (recommended once per new RAMWorks board):** Boot `ramtest.po` (or run `RAMTEST.SYS`). Expect `RAMTEST $0040 BANKS, $000000 ERRORS` (4 MiB). **Cold-reboot afterward.**
5. **Failure recovery:**
   - `CPU=NMOS6502` -> CPU is still NMOS; halt before running 65C02 binaries.
   - `BANKS=0001` with RAMWorks installed -> power off, clean edge connector, reseat auxiliary card.
   - Non-zero `RAMTEST` errors -> halt; isolate defective DRAM/SRAM bank before trusting maux.

### Phase 2 — Storage & Arriving Expansion Peripherals (Incremental Slot Bring-Up)
Add **one** new card per power cycle and re-run `hwprobe.po` after each addition:

- **A2Pico (A2retroNET / softSP) or FujiNet:** Expect `SMARTPORT 03/00/...` in its installed slot (target: S5 for A2retroNET boot, S1 for softSP/FujiNet). Verify clean ProDOS boot before adding another card.
- **Super Serial Card (target Slot 2):** Move SSC from Slot 3 to **Slot 2** (`SW2-6` IRQ ON when ready for streaming). Expect `S2=SSC 38/18/01/31` and `S3=INT80 SLOTC3=00`.
- **A2FPGA (Slot 7 + virtual Mockingboard in Slot 4):** Confirm physical Slot 4 is **empty** first (`S4=NONE A0/A0/A0/A0`). With A2FPGA installed in Slot 7 and virtual Slot 4 enabled, `S4=NONE` will show live VIA bytes (non-`$A0`) without triggering IRQ side effects. Remember A2FPGA breaks INT/DMA daisy chains downstream, so it belongs in Slot 7.
- **Uthernet II (W5100, Slot 3):** Uthernet II has **no `$C300` option ROM**; passive `hwprobe` will report `S3=INT80` (or `NONE` if `SLOTC3ROM=1`). Do **not** blindly write `$C0B4-$C0B7` until ready for dedicated Uthernet II commissioning.

### Phase 3 — Native maux Non-Destructive Commissioning (`maux-commish.po`)
*Prerequisites:* `hwprobe` reported `MAUX_READY=YES` (`CPU=CMOS65C02`, `BANKS >= 4`).

1. Boot `maux-commish.po` (boots RC3 `MAUX.SYSTEM` `34,080 B`).
2. Run the automated non-destructive 8-step suite **directly on the TTY (do not redirect stdout to a file**, because `cpipeleak` verifies `oft == 0`):
   ```sh
   msh /etc/commish.sh
   ```
   *(When SSC is seated in Slot 2 with SW2-6 IRQ ON, pass `-s` to include active ACIA check and `netstat`: `msh /etc/commish.sh -s`. To override expected `SYS_POOL` bank count, pass `-p 16` for 4 MiB RAMWorks.)*
3. **Expected machine-readable summary (8 MiB MAME `rw3`):**
   ```text
   CDIAG_KV status=OK pass=15 total=15 timer=2 banks=43/128 pool=80 serial=ro0
   COMMISH_STEP name=cdiag status=PASS
   COMMISH_STEP name=free status=PASS
   COMMISH_STEP name=uptime status=PASS
   COMMISH_STEP name=cpipeleak status=PASS
   COMMISH_STEP name=cbank status=PASS
   COMMISH_STEP name=filestress status=PASS
   COMMISH_STEP name=polltest status=PASS
   COMMISH_STEP name=ctrunc status=PASS
   COMMISH_SUMMARY pass=8 fail=0 pool=80
   COMMISH OK
   ```
   *(On 4 MiB RAMWorks IIII: `pool=16`, `banks=.../64`. With `-s` on Slot 2 SSC: `pass=9 fail=0`, `CDIAG_KV ... pass=16 total=16 ... serial=s2`.)*
4. **Optional opt-in stress & serial tests (run individually after Step 3 passes):**
   - `cmemstress` — bank exhaustion + recovery (`free` must return to baseline after exit).
   - `pollstress` — concurrent `SYS_POLL` stress.
   - `netprobe` — active serial transport test (only with coordinated host peer).

---

## 4. Failure Diagnosis & Recovery Procedures

| Symptom | Likely Cause | Recovery |
|---|---|---|
| `cdiag` fails `lc-bank12` or `lc-sleep-retain` | Language Card / aux-LC switching fault | Halt; do **not** run `MAUX_LC=1` apps (`msh`, `awk`). Cold-reboot and run `RAMTEST.SYS`. |
| `cdiag` reports `TIMER: mode=3` | No Mockingboard/Mouse IRQ in Slot 4 | Check A2FPGA virtual Slot 4 or physical Mockingboard & INT daisy chain. Preemptive tests (`polltest`) are degraded. |
| `cdiag -s` reports `SYS_NET unavailable (err=E1)` | `SER_PRESENT == 0` at boot (SSC missing or still in Slot 3 hidden by internal 80-col ROM) | Power off; move SSC to Slot 2 and reboot. |
| `cdiag -s` fails `serial-ctl-readback` | 6551 ACIA not latching `$C08B + slot*16` | Power off; reseat SSC / 6551 chip. |
| `cpipeleak` fails with `oft=1` (unchanged across all paths) | Stdout redirected to a file (1 OFT held by redirection) | Re-run `cpipeleak` or `msh /etc/commish.sh` directly on TTY without `>` redirection. |
| `filestress` fails with I/O error or mismatch | Storage/SD/SmartPort error or full disk | Check `df`, remove leftover `/tmp/f*`, verify SmartPort/SD card media. |
| Hung user process | Infinite loop / blocked I/O | Press `Ctrl-C`; if unresponsive, switch VT (`OA-2`) and `kill -9 <pid>`. |
| Kernel wedge / IRQ storm | Hardware IRQ conflict or bus fault | Power-cycle (`Ctrl-OA-Reset`), boot `hwprobe.po`, remove last-added expansion card. |

---

## 5. Emulator Qualification Evidence vs. Unverified Physical Items

### MAME 0.285 Emulator-Verified (`scripts/test-commissioning-image.sh` → `build/reports/commissioning-qual.json`)
All **7/7** automated checks passed in MAME 0.285 on `2026-12-04`:
- `zflag-scan2` on `cdiag.bin` (`18,121 B`): **PASS (0 hits)**.
- `hwprobe.sys` (`1,311 B`, `--cpu 6502`) on stock unenhanced NMOS 6502 `apple2e` (`128 KiB` + SSC S3): **PASS** (`CPU=NMOS6502`, `ROM=IIE_UNENH`, `RAM=128K_AUX`, `S3=SSC`, `MAUX_READY=NO NEED=65C02`).
- `hwprobe.po` on enhanced 65C02 `apple2ee` (`128 KiB ext80`): **PASS** (`MAUX_READY=NO NEED=RAMWORKS`).
- `hwprobe.po` on enhanced 65C02 `apple2ee` (`8 MiB rw3` target): **PASS** (`BANKS=0080`, `S7=SMARTPORT`, `MAUX_READY=YES`).
- `hwprobe.po` on enhanced 65C02 `apple2ee` + SSC S2: **PASS** (`S2=SSC 38/18/01/31`, `MAUX_READY=YES`).
- `maux-commish.po` full non-destructive runner (`msh /etc/commish.sh`): **PASS** (`COMMISH_SUMMARY pass=8 fail=0 pool=80`, `COMMISH OK`).
- `maux-commish.po` active SSC Slot 2 (`cdiag -s; netstat`, IRQ ON): **PASS** (`CDIAG_KV status=OK pass=16 total=16 timer=2 banks=43/128 pool=80 serial=s2`).

### Explicitly Unverified on Physical Hardware (`physical_hardware_verified: false`)
Emulation cannot validate the following; all remain pending coordinated physical Apple IIe execution:
1. Real-silicon W65C02S / NMOS 6502 electrical bus timing, clock-phase setup/hold, and thermal drift.
2. Real RAMWorks IIII refresh retention, `$C073` decode capacitance, and full 4 MiB SRAM/DRAM integrity (`RAMTEST.SYS`).
3. Real Super Serial Card RS-232 cabling, baud-rate crystal tolerance, DSR/DCD/RTS/DTR line polarity, and physical `SW2-6` IRQ delivery under load.
4. Physical Slot 7 A2FPGA INT/DMA daisy-chain interaction with Slot 2 SSC and virtual Slot 4 Mockingboard.
5. Real A2Pico (A2retroNET / softSP), FujiNet SmartPort timing, and Uthernet II W5100 bus compatibility.
