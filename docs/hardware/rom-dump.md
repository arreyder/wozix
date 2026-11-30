# Dumping the Apple IIe's ROMs over the Super Serial Card

Status: procedure verified end to end **in MAME** (emulated SSC, null modem
to a file). Not yet run on the physical machine.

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
