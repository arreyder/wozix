# MAME ⇄ RP2350 Hardware-in-the-Loop bridge: architecture and plan

Status: **DESIGN ONLY** (A2-2002, base `main` `69130757`). There is no code, no MAME boot and no
device access behind this document. Every claim about MAME behaviour that has not been checked
in this repository is marked **VERIFY** and gets checked in Phase 0.

## 1. Question

Can the headless MAME Apple //e (`apple2-lab:dev`, apt `mame=0.285+dfsg1-1`) show the spare
USB-attached **RP2350 Pico 2 WH** (`/dev/ttyACM0`, `wpu-rp2350` firmware, `main_cdc.c` or
`main_cogs_open.c` entry) as a card in **slot 6** (`$C0E0-$C0EF`)? The goal is to run real Wozix
65C02 drivers against real RP2350 firmware before anything goes into the physical //e.

**Answer: yes, with a scope.** The cheapest working form needs no MAME rebuild and no firmware
change, as long as the guest uses the **WPU v0.1 register file** (`wpu_abi.h`: `ID/ABI/STATUS/CTRL/
TX/RX/RXCNT/TXFREE/IRQ/SCRATCH`, the ABI used by `apps/maux/wpuctl`). Two parts:

- a Lua read/write tap on `$C0E0-$C0EF`;
- a host bridge daemon that keeps the 16-register file and carries only the TX/RX byte stream
  over the CDC framed transport that already exists (`wpu_usb_cdc.c`).

Facts from the tree that set the scope:

| Fact | Source | Consequence |
|---|---|---|
| MAME comes from Ubuntu apt and is pinned by version | `container/Dockerfile:8-19` | A C++ `a2bus` card means building MAME ourselves (Option B costs a lot) |
| The harness already uses `install_read_tap`/`install_write_tap` | `emulator/mame/harness.lua:440-666` | The tap mechanism and the rule that handles must stay global are known |
| Slot 6 is empty in the `live` profile (`-sl6 ""`); slot 7 holds `a2sd`, slot 2 the SSC | `emulator/mame/profiles/live` | `$C0E0-$C0EF` is free to claim in EMU |
| On USB the firmware speaks WPU frames (`'W''P'`, ver, type, seq, status, len, payload, CRC-16) | `wpu_abi.h:41-69`, `wpu_usb_cdc.h` | The bridge can talk to unmodified firmware |
| The slot register file is a thin FIFO shim over those frames | `wpu_abi.h:110-128` | The bridge can be the register file. The RP2350 only sees frames |
| `cogs.drv` speaks the **CoGS techref** ABI (ID `$A2` at `+5`, `opcode/LEN/payload`) and probes slot 3 and the SmartPort slots, not slot 6 | `os/maux/direct/drv/cogs-abi.md` | HIL does **not** cover `cogs.drv` unless a CoGS register personality is added (Phase 6, optional) |

## 2. Options compared

| | (A) Lua tap + host bridge (**recommended**) | (B) C++ `a2bus_wpuhil` card | (C) SSC null-modem proxy |
|---|---|---|---|
| MAME change | none (Lua in `harness.lua`/new `wpuhil.lua`) | rebuild MAME from source, new Dockerfile stage | none (`-bitb socket.` already used) |
| Guest code under test | real `wpuctl` / WPU slot driver, real slot addresses | same, plus IRQ | the 6551 serial path only, not the slot ABI |
| Reads return live bytes | yes, if the read tap's return value replaces the data (**VERIFY**, P0) | yes (native `read_c0nx`) | n/a |
| IRQ line | no (Lua cannot reliably drive `IRQ`; treated as Trusted) | yes | n/a |
| `-nothrottle` race | none: the tap blocks the emulation thread, so emulated time stops while the wire answers | none (same model) | yes: bitbanger timing is in wall-clock time |
| Save state / rewind | the tap is outside save state | can be added | no |
| Cost | ~4 small tasks | ~2–3 tasks + MAME build image (~1 h of CPU, a new pinned artifact) | 1 task |
| Verdict | **Phases 1–4** | **Phase 5, only if an IRQ-driven driver needs HIL** | **Phase 0b smoke** for the bridge, not the target |

### Why blocking in the tap is correct and not a race
MAME runs the Lua tap callback on the emulation thread, inside the 65C02 memory access. While
the callback waits on the bridge, the emulated machine is frozen. No cycles pass, and
`-nothrottle` is irrelevant because it only skips the wall-clock sleep between frames. So the
guest sees a card with no latency at all, and the result is deterministic. Only wall time grows
(about 1 ms per USB round trip at full speed). That is why the bridge answers almost every
register access **locally** and touches USB only once per complete frame (§3.3).

## 3. Architecture (Option A)

```
 docker (apple2-lab:dev, --network none)          host (single owner)
 ┌──────────────────────────────────────┐       ┌───────────────────────────────┐
 │ mame apple2ee -sl6 ""                │       │ a2wpuhil-bridge               │
 │  wpuhil.lua                          │ unix  │  flock /run/a2lab/ttyACM0.lock │
 │   read_tap/write_tap $C0E0-$C0EF ────┼──────►│  16-reg file + TX/RX FIFOs    │
 │   (blocking req/resp, 4-byte msgs)   │ sock  │  WPU frame (de)framer + CRC   │
 └──────────────────────────────────────┘ (bind │  /dev/ttyACM0 raw 8N1, no echo│
     only the socket file is mounted;     mount)└──────────────┬────────────────┘
     /dev/ttyACM0 never enters the container                   │ USB CDC (WPU frames)
                                                    RP2350 Pico 2 WH (wpu_usb_cdc + bridge)
```

### 3.1 Components and paths (new files, by phase)

| Path | Phase | What |
|---|---|---|
| `emulator/mame/wpuhil.lua` | 1 | the taps; loaded by `harness.lua` when `A2_WPUHIL_SOCK` is set |
| `cmd/a2wpuhil/` (Go, like `cmd/a2prof`) | 1 | the bridge daemon: register file, socket server, serial owner, `--loopback` mode (built-in `wpu_proto` model, no device) |
| `scripts/emu-run.sh` | 2 | `-H <sock>` flag: bind-mount the socket's directory read/write, set `A2_WPUHIL_SOCK`, add `-sl6 ""` |
| `emulator/mame/profiles/hil-wpu` | 2 | `live` minus the SSC network: `-sl6 ""`, `-aux rw3`, `-sl7 a2sd` |
| `scripts/test-wpuhil-host.sh` | 1 | HOST gate: bridge `--loopback` against a Go client that replays `wpuctl_slot_host_test` sequences |
| `scripts/hil-wpu-run.sh` | 3 | the only entry that opens the device: takes the lease, starts the bridge, runs `emu-run.sh -H`, tears everything down |
| `docs/hardware/wpu/hil-runbook.md` | 3 | owner runbook and evidence layout |

### 3.2 Lua ⇄ bridge wire (fixed 4-byte messages)

Request `op, off, val, seq` → response `st, val, seq, 0`.
`op`: `R`=0x52 (read register `off`), `W`=0x57 (write `val`), `H`=0x48 (hello, `val`=proto 1),
`T`=0x54 (tick: guest cycle count low byte, optional).
`st`: 0 ok, 1 bridge-fault (the tap returns `$FF` and logs it; the run fails the gate).
Transport, in order of preference (**VERIFY** P0):

1. MAME `emu.file` opened on `socket.` or a domain-socket path;
2. two FIFOs opened with Lua `io.open` (`req.fifo` written, `rsp.fifo` read, unbuffered,
   `setvbuf("no")`).

The FIFO pair needs no MAME support and is the fallback. Both stay inside the single
bind-mounted directory.

### 3.3 Bridge register semantics (mirror of `wpu_abi.h`)

| Off | Read | Write |
|---|---|---|
| 0,1 | `'W'`,`'P'` (local) | ignored |
| 2,3 | ABI u16 from the CAPS frame fetched at bridge start | ignored |
| 4 | last `WPU_ST_*` (local; updated from response headers) | ignored |
| 5 | 0 | bit0: soft reset → flush FIFOs and send `WPU_T_RESET`, wait for `ACK`. bit1: IRQ enable (stored; no line, §5) |
| 6 | open bus `$FF` | push a byte into TX. When TX holds a complete valid frame (header + `len` + CRC), send it to USB and **block until the full response frame arrives** (≤ 250 ms, else `STATUS=timeout` and a logged fault) |
| 7 | pop RX (empty → `$00` and an `rx_underflow` counter) | ignored |
| 8 | `min(len(RX),255)` (local) | ignored |
| 9 | `min(free(TX),255)` (local) | ignored |
| A | IRQ enable/pending (local) | ack |
| F | scratch (local, reset to 0) | store |

So the only USB traffic is one request frame and one response frame per guest transaction:
**lockstep mode**. Its result is deterministic. `RXCNT` is non-zero on the guest's first poll
after the last TX byte, a stronger guarantee than real silicon gives, and §5 covers that. A
`--async` mode, which forwards and returns at once so that `RXCNT` rises when USB delivers, is a
later option for exercising timeout paths. It is not deterministic and is never used in a gate.

Malformed TX (bad magic, `len>256`, CRC): the bridge **still forwards it**, because exercising
the firmware's fault and resync path is a stated goal, and then waits for `WPU_T_FAULT` or
times out. No frame larger than `WPU_FRAME_MAX` (266) is ever buffered.

### 3.4 Device ownership and safety rules

1. **Only the host bridge opens `/dev/ttyACM0`.** The container gets `-v <dir>:/hil` holding one
   socket or FIFO pair. It never gets `--device`, never `--privileged`, and the network stays
   `none`.
2. The bridge takes `flock(LOCK_EX|LOCK_NB)` on `/run/a2lab/ttyACM0.lock` (or
   `[internal-coordination]`, decided in Phase 3). It also takes `TIOCEXCL` on the tty
   and refuses to start if either is held. One owner, no sharing with `apple2-mcp` leases.
3. The bridge opens the port raw (`cfmakeraw`, no `HUPCL` toggling of DTR on close). It
   **never** sends a 1200-baud touch (the BOOTSEL trigger), never opens `/dev/sd*`/the
   RP2350 mass-storage volume, and has no flash or `picotool` code path. Byte budget guard:
   it refuses frame types outside `PING/CAPS/ECHO/RESET` plus an allowlist that grows only by
   reviewed task.
4. Before the first guest access it checks the device's identity: `PING` → `PONG`, then
   `CAPS` with `board_id` ∈ {A2Pico2, CoGS-open}. A mismatch means it exits without
   forwarding anything.
5. Teardown (`trap EXIT` in `hil-wpu-run.sh`): stop MAME with `docker stop` on its
   `--name a2hil-$$`, stop the bridge, remove the socket directory, and release the lock.
   `docker ps -a --filter name=a2hil-` must be empty afterwards (gate check).
6. A run needs **owner authorization and a live lease** on the USB device in the task brief,
   the same as `/dev/ttyUSB0`. Phases 0–2 never touch it.

## 4. Phases (each one bounded task)

| # | Task | Inputs → outputs | Gate (evidence class) | Rollback |
|---|---|---|---|---|
| **P0** | MAME Lua capability probe | Tiny Lua script in a bounded MAME run: (a) a read tap on `$C0EF` returns `$5A` and a guest `LDA $C0EF` sees it; (b) a write tap sees value and offset; (c) `emu.file("socket.…")` or FIFO `io.open` round trip from the tap; (d) the tap count for `LDA abs`, `LDA (zp),Y`, `LDA abs,X` page-cross, and `STA abs,X` (65C02 dummy-read audit on `$C0E7`, the RX pop) | EMU. Record yes/no per item and the measured round-trip µs | none (script only) |
| P0b | Optional: SSC null-modem smoke | `-bitb socket.` → bridge `--raw` → `--loopback`. Shows bridge framing without slot taps | HOST/EMU | drop |
| **P1** | `cmd/a2wpuhil` + `wpuhil.lua`, loopback only | Bridge with an in-process WPU model (port `wpu_proto` semantics, or cgo-link `libwpu.a`). The Lua uses whichever transport P0 found | HOST: `test-wpuhil-host.sh` replays the `wpuctl_slot_host_test` sequences, with byte-exact register traces. `go test -race` | delete the files |
| **P2** | EMU loopback | `emu-run.sh -H`, profile `hil-wpu`, guest `wpuctl probe/ping/caps/echo 256` against `--loopback` | EMU: guest output matches the oracle; 0 bridge faults; 0 container leftovers; same transcript under `-nothrottle` and throttled | revert the flag |
| **P3** | **First HIL**: real RP2350 | `hil-wpu-run.sh` with the owner lease. The device runs the current `main_cdc` image, unchanged, with its SHA-256 recorded | EMU+DEVICE ("HIL"): PING/CAPS/ECHO (1, 255, 256 B), RESET mid-frame, corrupt-CRC → `FAULT` → resync, 1,000-iteration echo soak. Bridge counters and firmware `rx_overflows`/`tx_backpressure` from CAPS/trace stay 0 | stop the run; the device is untouched |
| P4 | Wozix kernel/userland paths | wpuctl file offload, the trace WSP service (`wpu_trace_svc`), `wpu-runtime` module upload/verify/VM over HIL | HIL. Differential against the HOST loopback transcripts (`apple2-differential-oracles`) | — |
| P5 | Optional `a2bus_wpuhil` C++ card | Only if an IRQ-driven driver needs HIL. Multi-stage Dockerfile building pinned MAME 0.285 + a ~150-line device that keeps the same 4-byte socket protocol | EMU. P2/P3 transcripts identical to the Lua path; IRQ assert/ack test | keep the apt image as the default |
| P6 | Optional CoGS-techref personality | A bridge `--personality cogs` register file (ID `$A2` at +5, CONTROL/SYNC, `opcode/LEN/payload`), mapped to WPU frames, or to a firmware CoGS mode. Lets `cogs.drv` run under HIL in slot 3 | HIL. The `cogs.drv` operations 0–4 | — |

**No firmware change is needed for P0–P4.** The only firmware work this plan could add comes
later: an optional `WPU_T_REGMIRROR` (`0x05`) frame, `{off,val}` pairs → `{status,rxcnt,txfree,irq}`.
It would let the bridge read the firmware's own STATUS and IRQ state instead of computing them.
It is a separate, owner-gated task with a `test_wpu.c` extension, used only if P3 shows
bridge-local STATUS diverging from the firmware.

## 5. Proven / Tested / Trusted / Out of scope (what HIL can claim)

| Class | Claim |
|---|---|
| **Proven by HIL (P3/P4)** | Real Wozix 65C02 guest code (built with the pinned toolchain) drives the WPU register ABI. The real RP2350 firmware binary parses, CRC-checks, faults, resyncs and answers those exact byte streams: wire protocol, state machine, ring backpressure, the runtime verifier/VM on real Cortex-M33 silicon and real USB CDC chunking |
| **Tested (EMU only)** | The guest's register access pattern and its count, and the guest's handling of timeouts and faults (with `--async`) |
| **Trusted (until the physical //e bus)** | 1.023 MHz `PHI0` and `DEVSEL` setup/hold timing. The PIO slot-bus decoder and snooping (`wpu_firmware.h` GH20 watch). The **real latency** of `RXCNT` going non-zero (lockstep hides it). The IRQ line and `RTI` interaction. Bus-safe GPIO start-up under 5 V levels. That the bridge-local register file matches the firmware's future on-card register file (P-REGMIRROR closes part of it) |
| **Out of scope** | `cogs.drv` and the CoGS techref ABI (unless P6). Flashing or BOOTSEL. W5500 networking on the device. Any `/dev/ttyUSB0` or physical //e access. Save state and rewind across HIL |

## 6. Risks

| Risk | Mitigation |
|---|---|
| Read-tap return value does not override the bus value on MAME 0.285 | P0(a) decides. Fallback: P5 C++ card, or a `-sl6` stub card plus a tap. Stop and re-plan if neither works |
| 65C02 dummy reads pop RX twice | P0(d) audit. The guest drivers already use single-access `(zp),Y` (`check-wpuctl-slotio.py`). The bridge logs every RX pop with its PC (`manager.machine.devices[":maincpu"].state["PC"]`) so a double pop shows in the evidence |
| Debugger or memory-view reads trigger taps | HIL runs are headless with no `-debug`. The tap also ignores accesses while `machine.debugger` is active (**VERIFY**) |
| A stuck USB device hangs MAME forever | Every bridge wait is bounded (250 ms per frame, 5 s on hello). `emu-run.sh` already wraps everything in `timeout $((secs+30))`. A watchdog runs per `apple2-emulator-evidence` |
| A CDC reopen resets or DTR-toggles the Pico | Open once per run, no `HUPCL`. P3 records the firmware uptime from CAPS/trace before and after |
| Wall-clock blow-up from polling loops | Local register answers. Only one USB round trip per frame |

## 7. Evidence layout (for P2+)

`reports/agent-N/evidence/A2-xxxx/`:

- `bridge.log` (every register op: seq, PC, off, val);
- `usb.bin` (raw CDC bytes each way, with timestamps);
- `guest.txt`;
- `device.json` (firmware `.uf2` SHA-256, CAPS payload hex, board id);
- `docker-ps-after.txt` (empty).

Each one is labelled **HIL**, which is EMU plus a real device: a new class, distinct from PHYSICAL.

## 8. P0/P1 results (A2-2008)

Implemented in:

- `internal/wpuhil` (register file, framing, device backend, FIFO/UNIX server);
- `cmd/a2wpuhil`;
- `emulator/mame/wpuhil.lua`, with the probe `emulator/mame/wpuhil-smoke.lua`;
- the HOST gate `scripts/test-wpuhil-host.sh`.

P0 smoke run, **EMU**, against the **host_cdc_daemon PTY twin**, not a device. Run under MAME
0.285, `apple2ee -sl6 "" -nothrottle`, `--network none`, with only the FIFO directory shared:

| P0 item | Result |
|---|---|
| (a) The read tap's return value replaces the bus value | **yes**: `LDA $C0E0/$C0E1` read `57 50` |
| (b) The write tap sees the offset and value | **yes**: SCRATCH `$5A` round trip |
| (c) Transport | Lua `io.open` on a FIFO pair works. The `emu.file` socket path was not needed and was not tried |
| (d) Taps per access | exactly 1 for `LDA abs`, `STA abs`, `LDA abs,X` with no page cross. The trace shows 10 TX writes and 10 RX pops for a 10-byte frame, and 0 accesses during ROM boot |
| Lockstep | RXCNT = 10 on the first read after the last TX byte. A PING reply `57 50 01 81 33 00 00 00 C1 AD` came back through RX |

Decisions made during the implementation, which differ from §3:

- **The tap transport is a FIFO pair.** A UNIX socket (`-sock`) is also served, for Go and
  Python clients.
- **The bridge rejects these locally and never forwards them:**
  - leading non-magic bytes (counted once per run);
  - bad version and length > 256 (a local `FAULT`, then a resync like `wpu_proto`'s);
  - types off the allowlist, which are core `01-04` plus bridge hooks `20-2A`. These get a
    `FAULT` with status `$E0`, and the rest of the declared frame is discarded.
- **Bad CRC is still forwarded**, so the firmware's own `FAULT`/resync path answers.
- **Device policy** allows only `/dev/ttyACM*`, plus `/dev/pts/*` with `-allow-pty`.
  `/dev/ttyUSB*` is refused by name. The bridge takes an exclusive `flock` on the tty and on an
  optional lock file, and sets `TIOCEXCL`. The line is raw at 115200 with `HUPCL` cleared, and
  no code path sets 1200 baud.

Still open: **P2** (`emu-run.sh -H` integration and a guest `wpuctl` run) and **P3** (the
first real `/dev/ttyACM0` run, which needs owner authorization).

## 9. P2 results (A2-2020): first live HIL

`scripts/test-mame-rp2350-hil.sh` runs one headless `apple2ee -sl6 "" -nothrottle` boot
(`--network none`, container `a2-2020-hil`, no `--device`, only the FIFO dir, module dir and
ROMs are mounted). `emulator/mame/wpuhil-p2.lua` plants a resident 65C02 routine at `$0300`
that sends each staged frame through `STA $C0E6`, pops the reply with `LDA $C0E8`/`LDA $C0E7`
into `$2000`, and waits for a go flag at `$02F7` between steps. PC is written once only:
re-setting PC per step lost the jump after step 2 in the first boot. Default is the
`host_cdc_daemon` PTY twin (mock). `--device /dev/ttyACM0` is the owner-authorized HIL mode.
`--preflight-only` runs `scripts/wpuhil-client.py` over `-sock` with no MAME.

**HIL** (real Pico 2 WH, `wpu-rp2350-firmware.uf2` `23b5bd14…`, unchanged): PING, CAPS
(board `0001`, ABI `0001`, caps `0000077f`), ECHO 255, crc32.wpu LOAD + EXEC on `123456789`
→ guest RAM `$2008` = `26 39 F4 CB` (**`0xCBF43926`**), bad-CRC → firmware `FAULT 05` → PING
resync, type `$31` → bridge `FAULT E0` (not forwarded), final PING. 12/12 ok, 0 tap faults, 0
timeouts/IO/underflow, 0 leftover containers, device released.
