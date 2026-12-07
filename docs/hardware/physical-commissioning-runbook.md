# Physical Apple IIe & maux Commissioning Diagnostics Runbook

**Branch / Base:** `fix/a2-011-hwprobe-zp-preserve` (preserving caller zero page `$06–$1B` in diskless `hwprobe.sys` over `fix/a2-007-commish-remediation` `8feb4af` and `exp/commissioning-diag-image` `d322d99`; `integ-rc3` = `4b8caec` and `integ-rc4` = `a254c99` unchanged)  
**Verification Class:** **MAME 0.285 emulator-verified (`physical_hardware_verified: false` for this revised `hwprobe.sys` build).** Prior stock NMOS Phase 0 physical evidence (`A2-009`) validated `8feb4af` on real silicon and identified the zero-page clobber fixed here; this `A2-011` build has not yet been re-run on physical hardware. Coordinate explicit written owner phase authorization, the exclusive bench lease, and the shared serial lock before running any test on real silicon.

---

## 1. Delivered Standalone Artifacts (`make commish-disks`)

The stock NMOS inventory path and the enhanced 65C02/RAMWorks commissioning path are strictly separated. Core RC system images (`maux-unix.po`, `maux-system.po`) remain untouched; `maux-commish.po` embeds the frozen `integ-rc6` kernel (`MAUX.SYSTEM`/`KSEG`/`LSEG`, `34,083 B` total, byte-identical to the pinned `maux-patched.po` per A2-386) with RC6-qualified diagnostic binaries (so RC6 release media still requires its own release-level steps per `docs/hardware/commissioning-acceptance.md`).

| Artifact | Size | SHA-256 (A2-011) | CPU Req | Purpose |
|---|---:|---|---|---|
| `build/bin/asm/hwprobe.sys` | 1,584 B | `ffdfadda9cd67f1d49ab471a52d399002fc6ff391e78b26001de85d9c38197aa` | **NMOS 6502** (`--cpu 6502`) | Bare-metal pre-flight probe; runs via ProDOS **or** disklessly at `$2000` (saves & restores caller zero page `$06–$1B`, safe `RTS` exit when ProDOS `$BF00/$BF03/$BF98` signature is absent) |
| `build/disks/hwprobe.po` | 143,360 B | `95d07faef9bb6b1416aa1fc87a9fc4c3de242f20efbb456829a4c618aa734286` | **NMOS 6502** | Standalone 140 KiB ProDOS bootable `HWPROBE.SYSTEM` |
| `build/disks/maux-commish.po` | 4,194,304 B | `27a83824859c5b9edab5f2c9731ec809d22468f989ea0825d951d1d03a985fa0` | **65C02 + Enh ROM + RAMWorks** | Standalone 4 MiB frozen-RC6 `maux-patched.po` + `/BIN/{cdiag,cpipeleak,cbank,lcbank,cmemstress,filestress,polltest,pollstress,netprobe,ctrunc,cctrunc,ipcbench,lctcp,free,uptime,ups,stat,netstat,msh}` + `/ETC/COMMISH.SH` + root `/HWPROBE.SYS`, `/BANKPROBE.SYS`, `/RAMTEST.SYS`, `/ROMDUMP.SYS` (verified A2-386: `PHYSICAL PASS` probe + `HOST PASS` image; pass `--allow-ramtest` when preflighting with `check-bench-media.py` since `RAMTEST.SYS` is intentionally included on the diagnostics disk) |
| `build/bin/maux-llvm/cdiag.bin` | 15,017 B | `9f96d41b7e6c2bc0bd891a9f2933c1444bd61f6d86b9372be3711f6de170ce0b` | **65C02** | Native CPU/LC/stack/preemptive-timer/serial commissioning probe (`zflag-scan2` 0 hits; static image ends `$4722`, `30,430 B` headroom below `$BE00`) |
| `build/bin/maux-llvm/ipcbench.bin` (`BIN/IPCBENCH`) | 17,360 B | `c6dfadb413a29820334d15c55d1a77077cce223cd4a00213a1f1dc6f4ff2b625` | **65C02** | IPC ping-pong benchmark (acceptance step 9) |
| `build/bin/maux/ctrunc.bin` (`BIN/CCTRUNC`) | 23,957 B | `1371906d8cd052174988dc4f0f85cf306293fb82020d7dfe7590f28e60e7a5a` | **65C02** | cc65 `ctrunc` build (acceptance step 10, 29/29 alongside LLVM build) |
| `build/bin/maux-llvm/ctrunc.bin` (`BIN/CTRUNC`) | 11,262 B | `564422c065bd8e737b99bb210e4de654b399047d1a2212b2b5e102b19c58aa` | **65C02** | LLVM-MOS `ctrunc` build (acceptance step 10) |
| `build/bin/maux-llvm/ctcp.bin` (`BIN/LCTCP`) | 20,740 B on image | — (imported as `BIN/LCTCP`) | **65C02** | TCP peer tool for `a2test scale-audit` host-peer runs (acceptance step 12) |
| `scripts/test-commissioning-image.sh` | — | — | Host + MAME | Reproducible 12-check qualification harness emitting `build/reports/commissioning-qual.json` |

---

## 2. Exact Side-Effect Taxonomy & Hardware Safety Rules

### Hard Hardware Safety Rules
1. **No hot-plugging:** Power off before seating or removing any card, CPU, ROM, or RAMWorks module.
2. **Never assume ordered hardware is installed:** Always run `hwprobe.sys` first. Never boot 65C02 binaries (`BANKPROBE.SYS`, `RAMTEST.SYS`, `ROMDUMP.SYS`, `maux-commish.po`) unless `hwprobe` confirms `CPU=CMOS65C02`, `ROM=IIE_ENH`, and `MAUX_READY=YES`.
3. **Zero writes to unknown slot I/O registers (`$C090-$C0FF`):** `hwprobe.sys` never writes peripheral slot I/O registers.
4. **No automated firmware flashing** and **no power-cycling during ProDOS writes**.
5. **Exclusive serial ownership:** Hold the shared serial lock before running `cdiag -s` or `netprobe`. **Never run `cdiag -s` while any host tool (`a2mon`, `a2netgw`, terminal) owns the serial port.**

### Honest Test-Class & Side-Effect Matrix

| Class | Tools | Exact Side Effects & Prerequisites |
|---|---|---|
| **Read-only** | `hwprobe` ROM ID & CPU check, `free`, `uptime`, `ups`, `stat`, `netstat`, `cdiag` (no `-s`), `cdiag --pool` | Zero disk writes, zero ACIA writes, zero destructive memory writes. |
| **Side-effect reads (slot ROM scan)** | `hwprobe` slot scan S1–S7, `cdiag -s` passive SSC lookup | Reading `$CnXX` selects that slot's `$C800` expansion ROM; both tools finish with `BIT $CFFF` (`CLRROM`) and skip `$C3xx` when `SLOTC3ROM == 0` (`$C017` bit 7 = 0) to avoid latching `INTC8ROM`. `hwprobe` reads `$Cn05/$Cn07/$Cn0B/$Cn0C` first and reads `$Cn03`/`$Cn01` **only** if `$Cn05 == $03` and `$Cn07` is `$00` or `$3C`; in the unlikely event a Mockingboard VIA's free-running T1C-H/T1L-H (`$C405`/`$C407`) transiently equals `$03`/`$00`, reading `$C401` would clear VIA CA1/CA2 flags (harmless during bare-metal ProDOS pre-flight). |
| **Scratch RAM writes (saved & restored)** | `hwprobe.sys` (saves & restores caller zero page `$06–$1B` including Applesoft `USR` vector `$0A–$0C` in BSS `$2630–$2868`; saves & restores aux `$0400/$0401` per bank; saves & restores `RDHIRES` `$C01D`, `RD80STORE` `$C018`, `RDPAGE2` `$C01C`, `RDINTCX` `$C015`; clears `LORES` before `SET80STORE+HISCR` so `$2000-$3FFF` stays main RAM), `BANKPROBE.SYS` (`$0400/$0401`), `cdiag` LC test (private process bank), `lcbank`/`cbank` (pool banks, freed on exit) | Non-destructive to user data; caller video/memory softswitches and zero page `$06–$1B` preserved. For diskless runs, back up `$2000–$2868` (code+rodata+BSS) and `$0300–$031D` (mailbox) before loading and restore afterward. |
| **Scratch disk writes (boot volume `/tmp`)** | `filestress 5 8`, `ctrunc` | Writes real ProDOS blocks to `/tmp` on the boot volume (`maux-commish.po`). `filestress` unlinks its 5×8 KiB files on success, but **leaves `/tmp/f*` behind if aborted or failed** (clean up manually and check `df`). |
| **Active serial (`SYS_NET`)** | `cdiag -s`, `netprobe` | `cdiag -s` checks `NET_STATS` and acquires `NET_LOCK`: if `SER_PRESENT == 0` it **FAILS** (`serial-present`); if owned (`lock_pid != 0` or `NET_LOCK` denied) it refuses `NET_INIT` and **FAILS** (`serial-unowned`); if an active/preconfigured session is already present (`irqs > 0`, `avail > 0`, or ACIA DTR bit 0 set) it **skips `NET_INIT`** (`ser=preserved:N`) to avoid altering baud/command or dropping a DATA byte; only when idle & unconfigured does it run `NET_INIT(0x1E)` (writes CONTROL `$1E`, COMMAND `$09`, reads/drops 1 stale DATA byte) and releases `NET_UNLOCK`. |
| **Destructive (explicit opt-in only)** | `RAMTEST.SYS` (present on `maux-commish.po` root — **can be selected from ProDOS launcher; do not launch casually**) | Overwrites auxiliary `$0200-$BFFF` across all distinct banks `>= 1` (skips bank 0 `/RAM`). **Cold-reboot immediately afterward.** |
| **Opt-in stress** | `cmemstress`, `pollstress` | Temporarily exhausts all RAMWorks process banks or stresses multi-process `SYS_POLL`; never invoked by `/ETC/COMMISH.SH`. |

---

## 3. Prerequisites vs. Optional Observations

`hwprobe` and `/ETC/COMMISH.SH` strictly separate **acceptance prerequisites** from **optional observations**:

| Stage | Acceptance Prerequisites (Must Pass) | Optional Observations (Informational Only) |
|---|---|---|
| **Stage 0 (`hwprobe.sys`)** | For `MAUX_READY=YES`: `CPU=CMOS65C02` **AND** `ROM=IIE_ENH` (`$FBB3=$06, $FBC0=$E0`) **AND** `AUX_CHECK=PASS` **AND** `BANKS >= 4`. Missing any prerequisite yields `MAUX_READY=NO NEED=<65C02\|ENH_ROM\|RAMWORKS>`. | `HWPROBE DONE` confirms inventory ran cleanly (even on 64K/128K/NMOS machines where `MAUX_READY=NO`). Passive slot scan `S1..S7` reports standard ROM signatures (`NONE` is expected for ROM-less cards such as Mockingboard, A2FPGA virtual S4, and Uthernet II). |
| **Stage 3 (`msh /etc/commish.sh -p N`)** | 1. Explicit independent `-p N` (`N = max(0, hwprobe_banks - 48)`; `-p 0` rejected unless `--allow-zero-pool` passed).<br>2. `cdiag` (CPU, LC, stacks, **preemptive timer `mode 1|2`**, and active SSC when `-s` passed).<br>3. `pool-match` (`cdiag --pool == N`).<br>4. `cpipeleak` (20 checks; run unredirected on TTY so `oft == 0`).<br>5. `lcbank N` (39 checks against explicit `N`).<br>6. `filestress 5 8`.<br>7. `polltest`.<br>8. `ctrunc` (29/29 LLVM-MOS checks). | `free`, `uptime`, `netstat` (`class=OBS`). Also `cdiag` read-only `SERIAL(opt)` when `-s` is not passed. |

- **Cooperative timer (`mode=3`) behavior:** Without a Slot 4 Mockingboard/A2FPGA or Mouse IRQ, default `cdiag` **FAILS** (`FAIL:timer-preemptive`, exit `1`). Passing `--allow-coop-timer` **WITHHOLDS** acceptance (`CDIAG WITHHELD`, exit `2`, `COMMISH WITHHELD`) rather than passing. Note also that in `maux` 1.0, cooperative mode parks interactive TTY `read()` in `K_IDLE_PID` (`BRA *`), so a working Slot 4 timer IRQ is practically required for interactive shell sessions (non-interactive `/etc/rc` scripts still run).

---

## 4. Staged Physical Commissioning Procedure

### Phase 0 — Stock Unenhanced Rev A NMOS 6502 IIe (128 KiB, SSC Slot 2)
*Prerequisites:* Owner written authorization for Phase 0; exclusive bench lease + shared serial lock. Do **not** run 65C02 binaries. M4 firmware builds take `SSC_SLOT=2`.

1. Establish diskless serial monitor per `docs/hardware/stock-iie-serial.md` (`a2mon-nmos-s2.bin` `9476e520…`, uploaded at `$6000`; `PR#2:IN#2`, then `POKE 2042,111` on its own line; 9600 8N1).
2. Back up `$2000–$2868` (covering `hwprobe.sys` code/rodata `$2000–$262F` and BSS `$2630–$2868`) and `$0300–$031D` (mailbox), then upload `build/bin/asm/hwprobe.sys` (`1,584 B`) to `$2000` and execute (`2000G` / `CALL 8192`). Safe even if `HIRES` or `80STORE` was left active by a prior program (e.g. `HGR:TEXT:CALL 8192`) and safe if `$BF00` contains a stale `$4C`.
3. **Expected output (SSC in Slot 2, internal 80-column ROM in Slot 3):**
   ```text
   HWPROBE V2 (NON-DESTRUCTIVE)
   CPU=NMOS6502 ROM=IIE_UNENH ID=06/EA/C1
   RAM=128K_AUX BANKS=0001 HIGH=00
   AUX_CHECK=PASS SW=00/00/00
   SLOTS (PASSIVE ROM ONLY):
   S1=NONE S2=SSC 38/18/01/31 S3=INT80 SLOTC3=00 ...
   MAUX_READY=NO NEED=65C02
   HWPROBE DONE
   ```
4. Exits cleanly via `RTS` back to Monitor/Applesoft with `HIRES`/`80STORE`/`PAGE2` and caller zero page `$06–$1B` (including Applesoft's `USR` vector `$0A–$0C`) preserved without host zero-page `POKE`s.
5. **Zero-page verification note (A2MON vs. Applesoft):** While diskless `a2mon-nmos-s2.bin` (`9476e520…`) is active, it saves Applesoft's `$06–$1F` into its internal `zpsave` buffer (`$646E–$6487`, where `$646E–$6474` holds `$06–$0C`) and uses `$06–$18` for its own monitor variables — so `a2mon peek 0006` reads A2MON's active ZP, not Applesoft's. To verify preservation of `$06–$0C` across `CALL 8192` on real hardware, either compare `a2mon peek 646E 7` (A2MON's `zpsave`) before and after `CALL 8192`, or read `$06–$0C` directly from Applesoft (`PEEK(6)..PEEK(12)`, which Applesoft's own parser does not alter, unlike its transient `$0D–$15` scratch).

### Phase 1 — Enhanced Motherboard, W65C02S, Enhanced CD/EF ROMs & RAMWorks
1. Power off; install W65C02S + enhanced ROMs + RAMWorks expansion.
2. Boot `hwprobe.po` (or run `/HWPROBE.SYS`):
   - **65C02 + Unenhanced ROM:** reports `MAUX_READY=NO NEED=ENH_ROM` (do not proceed).
   - **65C02 + Enhanced ROM + 128K only:** reports `MAUX_READY=NO NEED=RAMWORKS`.
   - **65C02 + Enhanced ROM + 4 MiB RAMWorks IIII:** reports `RAM=RAMWORKS BANKS=0040 HIGH=3F`, `AUX_CHECK=PASS`, `MAUX_READY=YES`. Record `N = 64 - 48 = 16` for Phase 3 (`-p 16`).
3. Run `BANKPROBE.SYS` to confirm bank count and alias-free bitmap.
4. *(Optional, destructive, owner opt-in)* Run `RAMTEST.SYS` once per new RAMWorks board; expect `0` errors across 2 passes, then **cold-reboot**.

### Phase 2 — Storage & Incremental Expansion Peripherals
Add one card per power cycle and re-run `hwprobe.po`:
- **A2Pico / FujiNet:** Expect `SMARTPORT 03/00/...` in its installed slot.
- **SSC (Slot 2, SW2-6 IRQ ON):** The bench SSC lives in Slot 2 (relocated 2026-12-05); expect `S2=SSC 38/18/01/31` and `S3=INT80 SLOTC3=00`. If a card shuffle moved it, power off and restore Slot 2 before proceeding.
- **A2FPGA (Slot 7 + virtual Mockingboard Slot 4):** Confirm physical Slot 4 is empty first; Slot 7 breaks downstream INT/DMA chains.
- **Uthernet II (Slot 3):** ROM-less W5100; passive `hwprobe` shows `S3=INT80` (or `NONE` if `SLOTC3ROM=1`). Do not poke `$C0B4-$C0B7` until dedicated Uthernet II commissioning.

### Phase 3 — Native maux Commissioning (`maux-commish.po`)
*Prerequisites:* `hwprobe` reported `MAUX_READY=YES`, expected pool `N = hwprobe_banks - 48` recorded independently.

1. Boot `maux-commish.po`.
2. Run **directly on TTY (unredirected, so `cpipeleak` observes `oft == 0`)** with the independent `-p N`:
   ```sh
   msh /etc/commish.sh -p 16          # 4 MiB RAMWorks IIII (64 - 48 = 16)
   msh /etc/commish.sh -p 80          # MAME 8 MiB rw3 (128 - 48 = 80)
   msh /etc/commish.sh -p 16 -s       # with SSC in Slot 2 & exclusive serial lock
   ```
3. **Expected summary (8 MiB MAME `rw3`, `-p 80`):**
   ```text
   COMMISH_SUMMARY pass=7 fail=0 wh=0 obs=3 exp_pool=80 act_pool=80
   COMMISH OK
   ```
4. For full 14-step physical acceptance (10/10 cold boots, 59.9 Hz wall-clock check, `pollstress`, concurrent `filestress` + host `cmp`, 100× `sh -c true`, cc65 `ctrunc`, and RC6 release media steps 4 & 8–14), follow `docs/hardware/commissioning-acceptance.md`.

---

## 5. Failure Recovery Quick Reference

| Failure | Meaning | Recovery |
|---|---|---|
| `MAUX_READY=NO NEED=65C02\|ENH_ROM\|RAMWORKS` | Hardware prerequisite missing | Halt before booting `maux-commish.po`; install/reseat CPU, CD/EF ROMs, or RAMWorks. |
| `COMMISH_PREREQ reason=missing_expected_pool\|zero_pool_requires_flag` | Missing `-p N` or unintended `-p 0` | Pass independent `-p N` computed from `hwprobe` (`--allow-zero-pool` only for `<= 2 MiB`). |
| `POOL_CHECK expected=N actual=M` mismatch | RAMWorks bank failure or wrong `-p` | Halt; power off, reseat RAMWorks, re-run `hwprobe.po` & `RAMTEST.SYS`. |
| `FAIL:timer-preemptive` (`mode=3`) | No Slot 4 Mockingboard/Mouse IRQ | Check A2FPGA virtual Slot 4 or physical Mockingboard & INT daisy chain. |
| `FAIL:serial-present` (`-s`) | SSC missing or not in Slot 2 | Power off; restore SSC to Slot 2 (SW2-6 IRQ ON). |
| `FAIL:serial-unowned` (`-s`) | Another process holds `NET_LOCKPID` | Stop active serial process (`ps` / `netstat`) and re-verify exclusive serial lock before retrying. |
| `cpipeleak` fails with `oft=1` | Stdout redirected to a file | Re-run unredirected directly on TTY. |
| `filestress` fails | Disk/SmartPort error or full volume | Run `rm -f /tmp/f*`, check `df`, inspect storage card. |
| Kernel wedge / IRQ storm | Bus or IRQ conflict | Power-cycle (`Ctrl-OA-Reset`), boot `hwprobe.po`, remove last-added card. |

---

## 6. MAME 0.285 Qualification Evidence vs. Unverified Physical Items

All **12/12** checks in `scripts/test-commissioning-image.sh` passed in MAME 0.285 against the RC3 baseline (`remediation_task: A2-011`, `physical_hardware_verified: false` at that time — the byte-identical revised probe has since earned `PHYSICAL PASS` in A2-375/A2-379). The RC3 qualification JSON was not carried forward as an RC6 claim. RC6 status: A2-386 rebuilt the image on frozen `integ-rc6` (`HOST PASS`, `maux-commish.po` `27a83824…`); A2-402 confirms the same pins `HOST GO`; full RC6 MAME requalification is pending/in flight under A2-405 (Agent 2). The RC3 check list below is retained as the historical baseline:
- `01` `zflag-scan2(cdiag)`: PASS (0 hits).
- `02` `hwprobe(apple2ee 128K ext80)`: PASS (`MAUX_READY=NO NEED=RAMWORKS`).
- `03` `hwprobe(apple2ee 8 MiB rw3)`: PASS (`BANKS=0080`, `MAUX_READY=YES`).
- `04` `hwprobe(apple2ee + SSC S2)`: PASS (`S2=SSC 38/18/01/31`, `MAUX_READY=YES`).
- `05` `hwprobe(stock NMOS apple2e HIRES+80STORE+stale $BF00=$4C+22B ZP)`: PASS (no crash, clean `RTS` to `$0380`, `hires=80 s80=80 pg2=00`, `zp_diffs=0` across all 22 bytes `$06–$1B` including `USR` vector `4C 99 E1`, `S3=SSC`, `MAUX_READY=NO NEED=65C02`).
- `06` `hwprobe(W65C02 + 8 MiB RAMWorks + unenhanced ROM ID $06/$EA)`: PASS (`MAUX_READY=NO NEED=ENH_ROM`).
- `07` `maux-commish.po` explicit `-p 80`: PASS (`pass=7 fail=0 wh=0 obs=3 exp_pool=80 act_pool=80`, `COMMISH OK`).
- `08` `commish.sh` bad-pool rejection: PASS (`R_MISS=2`, `R_ZERO=2`, `R_WRONG=1`, `POOL_CHECK expected=16 actual=80`, `COMMISH FAILED`).
- `09` `cdiag -s` with missing SSC: PASS (`FAIL:serial-present`, `RC_NOSSC=1`).
- `10` `cdiag` cooperative timer `mode=3` (`-sl4 ""`): PASS (`FAIL:timer-preemptive` `RC_COOP_DEF=1`; `--allow-coop-timer` `WITHHELD:timer-cooperative` `RC_COOP_OPT=2`).
- `11` `cdiag -s` active SSC Slot 2: PASS (`R1=0 ser=init:2`, `R2=0 ser=preserved:2`, `R3=1 FAIL:serial-unowned ser=busy:0` while `holdlock` holds `NET_LOCK`).
- `12` `hwprobe(stock NMOS apple2e real ROM Applesoft CALL 8192 + PRINT 2+2)`: PASS (monitor-side ZP check before `CALL 8192`, after `CALL 8192`, and after `PRINT 2+2` with zero host POKEs: `$06–$09 = A1B2C3D4` `diffs=0`, `USR` vector `$0A–$0C = 4C99E1` `diffs=0`, `$16–$1B` `diffs=0`, `PRINT 2+2 -> 4`, mailbox exact; Applesoft's own transient `$0D–$15` parser scratch recorded separately).

**Remains unverified on physical hardware:** Real-silicon W65C02S/NMOS bus timing, RAMWorks IIII refresh/aliasing/reset state, 80-column firmware interaction with real IIe video hardware, RS-232 cable/baud/SW2-6 IRQ behavior, A2FPGA Slot 7 INT daisy-chain, and A2Pico/FujiNet/Uthernet II compatibility.
