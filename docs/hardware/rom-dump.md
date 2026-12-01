# Dumping the Apple IIe's ROMs over the Super Serial Card

The legacy serial dumper is verified in MAME. The stock NMOS
archive procedure below is verified on the physical machine.

Tools: `firmware/romdump/romdump.s` (65C02, ~415 bytes),
`build/tools/a2romdump` (host). Build with `make firmware tools`.

## What the CPU can and cannot see

| range | how ROMDUMP reaches it | notes |
|---|---|---|
| $C000-$C0FF | **never read** | soft switches and slot I/O: reads have side effects. This is the hidden first page of the CD chip; it is zero in every known enhanced/unenhanced image and the dump fills it with zeros. A chip reader is the only way to prove it on a given chip. |
| $C100-$CFFF internal | `STA $C007` (SETINTCXROM) | maps the CD chip over all slot space; the SSC firmware disappears, so ROMDUMP drives the 6551 ACIA registers ($C0A8-$C0AB for slot 2) directly. `STA $C006` restores. |
| $D000-$FFFF | `LDA $C082` twice (language card: read ROM, write-protect) | after ProDOS boots, LC RAM normally shadows the ROM; ROMDUMP switches explicitly. The upper 4K bank select does not matter for ROM reads. |
| $Cn00-$CnFF slot pages | INTCXROM off | slot 3 is dumped **last**: reading $C3xx with SLOTC3ROM off sets INTC8ROM. Each read of $Cnxx also selects that card's $C800 ROM. |
| $C800-$CFFE per slot | `LDA $CFFF` (release all), touch $Cn00, read $C800-$CFFE | $CFFF itself is never read inside a region (it releases the window). The SSC's 2K ROM = $C800-$CEFF (offsets $000-$6FF) + its $C200 page (offsets $700-$7FF); the stitcher also checks that $CF00-$CFFE mirrors the $C200 page. |
| video ROM, keyboard ROM, Disk II P6 | not CPU-visible | chip reader (2732, 2716, bipolar PROM). |

Interrupts are disabled for the whole run. On exit ROMDUMP leaves INTCXROM
off, the $C800 window released and the language card reading ROM, then
enters the monitor; **reboot before using ProDOS** (its LC RAM is no longer
mapped).

## Wire protocol

9600 8N1, no flow control (programmed directly into the 6551: control $1E,
command $0B). ASCII lines, CR LF:

```
A2ROMDUMP 1 S2
R IC C100 0F00                      region tag, address, length
D C100 4C13C2A4...(32 bytes)... D4  address, data, 8-bit sum of addr hi+lo+data
...
E
```

A full dump (IC, LC, 7 slot pages, 6 expansion windows) is ~72 KB of text,
about 75 s at 9600 baud. Bad lines are reported individually, so a noisy
capture yields an exact list of addresses to retry.

## Procedure on the physical machine

Hardware: SSC in slot 2, FTDI USB-RS232 adapter + null-modem cable to the
SSC's DB-25 (check the SSC jumper block orientation: **terminal** for a
null modem, **modem** for a straight cable). Set the SSC's DIP switches for
9600 baud, 8 data bits (SW1-1..4 = baud, see the SSC manual) so the
firmware's IN#2 link matches the dumper's rate.

1. Boot to Applesoft without a disk (or Ctrl-Reset), then route the console
   through the SSC: `PR#2` and `IN#2` (the SSC firmware now echoes over the
   serial line).
2. On Linux, confirm the link with a terminal
   (`picocom -b 9600 /dev/ttyUSB0`) and enter the monitor by typing
   `CALL -151`. You should see the `*` prompt. Quit picocom without
   resetting the line (`a2romdump typein` expects the monitor prompt).
3. Type the dumper into memory at $0800 and start it:
   ```sh
   build/tools/a2romdump typein -port /dev/ttyUSB0 build/bin/firmware/romdump-0800.bin
   ```
   (Alternatively print the monitor lines with `a2romdump script ...` and
   paste them by hand.)
4. Immediately capture:
   ```sh
   build/tools/a2romdump capture -port /dev/ttyUSB0 -o roms/dumps/capture-$(date +%F).txt
   ```
   (Starting capture first and then typein from a second shell also works.)
5. Assemble and verify:
   ```sh
   build/tools/a2romdump assemble -out roms/dumps roms/dumps/capture-*.txt
   build/tools/a2rom status          # dumps in roms/dumps/<name> are now used
   ```
   Images whose CRC32 **and** SHA1 match a manifest identity are written
   under their MAME names; anything else is kept in `roms/dumps/candidates/`
   with a report (`dump-report.json`) - e.g. a ROMXe image that differs
   from Apple's.

For the ProDOS route (once A2retroNET/FujiNet storage works), boot
`build/disks/romdump.po`: it runs the same code as `ROMDUMP.SYSTEM`.

## Safety

* Read-only: ROMDUMP writes only the 6551 command/control registers of the
  configured slot, its own zero-page bytes ($06-$09, $EB-$EF) and the
  documented soft switches above. It never writes ROMXe, ROMX flash or any
  card register outside the SSC.
* Do not run it with the ROMXe's flash-update utility loaded, and never in a
  state where a ROMXe menu is active.
* If the line shows garbage, stop: wrong baud or jumper orientation. Nothing
  on the Apple side needs recovering beyond Ctrl-Reset.

## Stock NMOS IIe archival workflow

Use the routed slot 3 ROM Applesoft prompt and the diskless A2TOP
image at `$7000`. The archive command uses no ProDOS calls and
returns to the original 9600 console. Run the capture under the
physical serial lease through the stock hardware script.

```sh
make firmware tools SSC_SLOT=3
port=/dev/serial/by-id/usb-SERIAL-if00-port0
scripts/physical-observability.sh roms "$port"
```

The script checks free RAM. A small NMOS helper at `$5A00` copies
the selected ROM address range into main RAM starting at `$A800`.
It refuses active auxiliary or language-card RAM mappings. The host
saves and restores both scratch ranges. Interrupts stay disabled
inside the monitor, and the copy routine does not access UART data
while changing ROM visibility.

- The internal read enables INTCXROM with `$C007` and copies
  `$C100–$CFFF`. It reads `$D000–$FFFF` through the already visible
  ROM mapping. The CPU cannot see CD-chip offsets corresponding to
  `$C000–$C0FF`. The stitched CD comparison image zero-fills only
  those offsets.
- The slot read releases the expansion selection at `$CFFF`,
  selects external slot ROMs with `$C006` and selects slot 3 with
  `$C00B`. It reads `$Cn00–$CnFF` and copies the corresponding
  `$C800–$CFFE` window to RAM. The helper skips `$CFFF` during
  each expansion copy. It then restores the saved switches and
  reselects the SSC firmware for the routed console.
- The host reads every region twice. Unstable slot or expansion
  reads remain raw observations. The existing stitcher combines
  the SSC's seven expansion pages and slot page. The physical
  archive records `$CF00–$CFFE` as a separate diagnostic region.
- The archive writes SHA-256, CRC32, repeatability and manifest
  matches to its report. ROM binaries and raw readback stay in
  the Git-ignored archive directory. The live spectator receives
  region names, progress and match results.

The stock MAME fixture compared the full internal 3,840-byte
region with its installed unenhanced CD image. The physical
mask and slot-page results are documented independently below.


### Physical archive result

The accepted archive is
`roms/dumps/stock-20261201-015257-PWulHu/`.
The two reads of the CPU-visible system ROMs, slot 3 ROM and
its `$C800–$CEFF` decode, and slot 6 boot PROM matched byte for
byte. The manifest matched these parts:

| Image | Identified ROM | CRC32 | SHA-256 |
| --- | --- | --- | --- |
| CD | `342-0135-b.64` | `e248835e` | `f119063639c04770ea4a8e6515304560c348ca9bd10da4055623efbbdc198c65` |
| EF | `342-0134-a.64` | `fc3d59d8` | `ca06c6e6921d5709538fb1a60d3ecbb4623f13c69fca828985963753c95b6285` |
| SSC, slot 3 | `341-0065-a.bin` | `b7539d4c` | `4fa1323ba31f4bd562486838397b7744257c126806766e360876720daca6e2aa` |
| Disk II P5, slot 6 | `341-0027-a.p5` | `ce7144f6` | `de1e3e035878bab43d0af8fe38f5839c527e9548647036598ee6fe7ec74d2a7d` |

Slot 1's page repeated with CRC32 `2813909e` and no manifest
identity. Other slot or expansion observations listed in the
report varied. In particular, the physical SSC's `$CF00–$CFFE`
tail varied and did not mirror the slot page. The archive preserves
both diagnostic reads, and the accepted 2 KiB SSC image uses
`$C800–$CEFF` followed by `$C300–$C3FF`. Video, keyboard and
the Disk II timing PROM are outside CPU-readable archival scope.

The host restored and verified the helper and scratch memory after
the capture, and received `4` from `PRINT 2+2`.
[Local checksum and repeatability report](../../roms/dumps/stock-20261201-015257-PWulHu/report.json)
