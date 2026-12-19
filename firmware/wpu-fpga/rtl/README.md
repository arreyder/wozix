# A2FPGA RTL handoff — register file, golden vectors, and checks

This directory is the **machine-checked handoff contract** between the
executable C models (A2-1652 bulkio, A2-1656 streaming reducer) and a
future RTL implementation:

```
rtl/a2fpga_regs.v      synthesis-oriented Verilog-2001 register file,
                       window decode, indexed reducer side-port, and the
                       LC-refusal / hostile-state capture invariants
rtl/tb_a2fpga_regs.v   self-checking register-file testbench (probe,
                       descriptor latches, LC refusal, state capture)
rtl/a2fpga_passive_tap.v      passive cycle-timestamped bus-event ring
                              with the address/R-W/slot/flag/trigger
                              filter (A2-1862); input-only bus pins,
                              8-byte timestamped records, overflow
                              counter + sticky bit, eviction shadow
rtl/tb_a2fpga_passive_tap.v   self-checking ring/overflow/filter
                              testbench for the tap
rtl/a2fpga_tap_mmio.v         slot-register wrapper around the tap
                              (A2-1871): 16-byte window at
                              $C080+(slot<<4), filter/status/overflow/
                              drain registers, ARM/RESET/sticky-clear,
                              BRAM-latency drain pipeline
rtl/tb_a2fpga_tap_mmio.v      C-vs-RTL vector replay for the wrapper
rtl/tap_pnr_top.v             P&R/timing probe top (A2-1886): the
                              wrapper driven by an internal LFSR with
                              only clk/reset/4 status pins
rtl/tap_pnr_top.cst           probe pin constraints (card clk=4, S1=88)
```

The passive-tap golden vectors are emitted by the host model
(`test/test_a2fpga_passive_tap.c --emit-vectors`); the MMIO wrapper
vectors come from `test/test_a2fpga_tap_guest.c --emit-mmio-vectors` and
the end-to-end guest run (`test/test_a2tapctl_e2e.c
--emit-vectors-io/--emit-vectors-slot`, replayed with
`-DE2E_RING_AW6`). `make rtl-check` regenerates all of them twice,
replays them through the `--check-*` modes, and runs the testbenches
under iverilog when it is installed. The vector files are decimal so the
Verilog bench can parse them with `%d`.

The guest CLI `guest/a2tapctl.c` (A2-1872) is built on the guest helper
and compile-checked for 65C02 by `rtl-check`; `docs/hardware/wpu/
a2fpga-passive-tap-synth.md` records the Yosys `synth_gowin -family
gw2a` fit probe (4 BSRAM blocks at the default `RING_AW=10`) and the
A2-1886 `nextpnr-himbaechel-gowin` P&R/timing result (156 MHz vs the
54 MHz logic clock). `make synth-gate` and `make par-gate` re-run the
two gates; `test/check_synth_stat.py --selftest` runs in `make test`.

## Contract owned by `a2fpga_regs.v`

| area | behaviour |
|---|---|
| window | `$C0C0–$C0CF`: offsets 0x0–0xB bulkio, 0xC–0xF reducer side-port (`EXT_IDX`, `EXT_DATA`, `EXT_STAT`) |
| identity | bulkio `0xB1/0x10/0x7F` at 0x1/0x2/0x3; reducer `0x52` from `EXT_IDX` |
| locking | descriptor writes ignored while BUSY; only `ABORT` (bulkio CTRL bit 1, reducer CTRL bit 1 via the port) and IRQ_ACK pass |
| LC refusal | a bulkio LC operand (`MODE` bit 4/5) without `LC_EN`, or any LC start with bank 2 live, raises the refusal pulse **before** the engine strobe; the reducer refuses `CTRL.LC_EN` with bank 2 live |
| hostile state | `RDRAMRD` / `RD80STORE` are captured at START into `saved_*`; the engine's restore path can only put those values back (the `A2FPGA_SIM` assertion block enforces it) |
| readbacks | bulkio STATUS/MOVED/ERRCODE; reducer STATUS/ERRCODE/MOVED plus the merged and per-lane result registers, read as little-endian byte runs with auto-increment |

The engine datapaths (copy/fill/scroll address generators, lane pipeline)
are deliberately **not** in this skeleton: they hang off the
`b_*`/`r_*` handshake ports and are the next RTL milestone.

## Golden vectors

`test/gen_rtl_vectors.c` drives the executable models through scripted
scenarios and emits a deterministic vector file:

```
CASE <name> KIND <bulkio|reducer>
SWITCH ramrd=<0|1> store80=<0|1> lc_bank2=<0|1>
MEM <addr> <bytes...>          initial memory image (hex)
W <addr> <byte>                stimulus bus write
E <addr> <byte>                expected bus readback
R <KEY> <hex>                  expected model state (MOVED, ERRCODE,
                               STATUS, switches, RAMHASH, RESULT, SWORACLE)
```

Coverage: probe reads, copy/fill/scroll, `$C000` range refusal (with a
RAM hash proving no partial output), LC misuse and bank-2 refusal,
hostile-state restore, IRQ completion, abort, and the reducer with
1/2/4 lanes (sum32, minmax, match, hist bin, crc32, fnv1a). `RAMHASH` is
FNV-1a over Main+Aux+LC1, so any stray write fails the check.

`make -C firmware/wpu-fpga rtl-check`:

1. regenerates the vectors twice and requires byte-identical output;
2. **replays** every stimulus through the models and compares every
   expected readback/state (a drift between generator and models fails);
3. recomputes each reducer stream result with the software oracle
   (`SWORACLE`) — an independent value check;
4. runs `iverilog`/`verilator` on `tb_a2fpga_regs.v` **if installed**,
   otherwise prints that the simulator is absent and exits 0 (the
   vectors are still machine-checked against the models).

The same vector file is the stimulus a full-engine RTL testbench should
reuse, so the C checker and the future RTL sim stay in lockstep.
