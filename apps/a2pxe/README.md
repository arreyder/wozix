# A2PXE — 2 KiB SSC serial-PXE auto-boot ROM

`a2pxe_rom.s` + `a2pxe_rom.cfg` assemble to an exact **2,048-byte** `a2pxe_rom.bin`
for a 24-pin `28C16A-25/P` EEPROM in an Apple II Super Serial Card.

## Layout

- `$C800-$CFFF` (2 KiB): the expansion ROM. `apps/a2pxe/a2pxe_rom.cfg` places
  `HEADER` at `$C800`, `CODE` at `$C820`, `SLOT` at `$CF00`.
- Slot page `$CF00-$CFFF` = the card's `$Cn00` ROM: `$Cn00 = JMP $C820`, the
  Apple II autostart signature `$Cn01=$20, $Cn03=$00, $Cn05=$03, $Cn07=$3C`, and
  `$CnFF = $00` (the ROM's `$7FF` is clean).

## Boot flow

1. Dynamic slot discovery (`JSR $FF58 / TSX / LDA $0101,X`, `AND #$F0`) → `X = slot*16`,
   so the same ROM works in Slot 2 or any slot 1–7 (`$C088+X`..`$C08B+X`).
2. SY6551 init: CONTROL `$1E` = 9600 8N1 internal clock; COMMAND `$0B` = DTR on,
   RX IRQ off, RTS low, no echo.
3. Send `A2PXE1\r\n`; poll RX with a ~2 s timeout, aborting on any key (`$C000` bit 7).
4. Receive a framed image, verify CRC-16/CCITT-FALSE, reply `OK\r\n` (or `ERR\r\n`),
   `BIT $CFFF` (deselect the expansion ROM) and `JMP (entry_addr)`.
5. Silent ~2 s timeout / key abort (with `BIT $C010` strobe clear) falls back to Applesoft without `ERR`; wire/magic/length/CRC/inter-byte errors do send `ERR`. Both exits stage `BIT $CFFF` + `JMP target` in ZP `$0012` and run it with `JMP $0012` (never unmapping the ROM under the program counter); `failout` also inits `SOFTEV`/`PWREDUP` (`$03F2=$03,$03F3=$E0,$03F4=$00`). `txbyte` paces ~1,303 cycles (~1.27 ms); `rxbyte` has a bounded ~1 s timeout.

## Wire frame (host → card)

```
magic "PX01" | load(2 LE) | len(2 LE) | entry(2 LE) | payload[len] | crc16(2 BE)
```

`crc16` = CRC-16/CCITT-FALSE (poly `$1021`, init `$FFFF`) over `magic..payload`.
The payload stages into `$0800` (≤256 bytes with this RAM page).

## Host responder

`scripts/a2pxe-serve.py --port <dev> --file <bin> [--load-addr 0x2000] [--entry-addr 0x2000]`

stdlib-only; honors `A2_SERIAL_LOCK` (`A2_SERIAL_LOCK_HELD=1` bypasses). The PTY
tests in `scripts/test_a2pxe_serve.py` exercise the framing, CRC and handshake.
