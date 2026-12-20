# A2PXE: network boot for the Apple //e over a Uthernet II

Status: **implemented and HOST-verified** (A2-935, 2026-12-12). Not yet run on the bench:
the CPU harness models the W5100 from its datasheet's register map, not the chip, and the
first physical run is the owner's to authorise (it is the first time anything writes to
`$C0B4-$C0B7`; see [Limits](#limits)).

`a2pxe.po` is a 140 KB disk image that does one thing: boot a //e from the A2Pico's
SmartPort, bring up the Uthernet II in slot 3, ask a host for a 65C02 program over UDP, check
it, and run it. Copy it onto Drive 1 of the A2Pico2's MicroSD once; after that every
iteration is "rebuild the payload, start a2pxed, reboot the //e" with nothing touched on the
Apple.

```
 Apple //e (128 KB, Enhanced)          Linux host
 slot 5  A2Pico2 SmartPort  ──boot──►  (a2pxe.po on the MicroSD)
 slot 3  Uthernet II (W5100)  10.42.0.2 ──UDP 6503 → 6502──►  tools/a2pxed.py   10.42.0.1
```

## Using it

```
scripts/build-a2pxe-image.sh                         # build/disks/a2pxe.po (143,360 bytes)
tools/a2pxed.py --payload build/mything.bin --load-addr 0x4000     # on 10.42.0.1
```

Everything is the bench network by default (`10.42.0.2/24`, gateway and server `10.42.0.1`,
MAC `02:a2:2e:19:83:01`, server port 6502, local port 6503, Uthernet II in slot 3). Another
network or slot is an option of the image builder, which patches it into the loader:

```
scripts/build-a2pxe-image.sh --out other.po --ip 203.0.113.9 --server 203.0.113.1 \
    --mask 255.255.255.0 --gw 203.0.113.1 --mac 02:11:22:33:44:55 --port 7000 \
    --local-port 7001 --w5100-slot 4 --name boot
```

`a2pxed.py` binds `10.42.0.1:6502` by default and says so if that address is not on an
interface (`--bind 0.0.0.0` listens everywhere). `--payload FILE` is the default payload,
`--payload NAME=FILE` a named one (the loader asks for `--name`; empty means the default).
The file is read again at every HELLO, so a rebuilt payload is the next boot's; one transfer is
served from the copy its HELLO took, so a rebuild in the middle of a boot cannot give the //e
half of each. `--load-addr` and `--entry-addr` (default: the load address) are `$3000-$BEFF`.
`--blockdev FILE` serves 512-byte blocks (the a2nbd primitive; the loader does not ask yet).
`-v` logs every packet.

What the screen shows (80 columns, with MouseText apples on an Enhanced //e):

```
@A A2PXE 1.0  network boot
Boot     slot 5 SmartPort unit 1
W5100    slot 3 Uthernet II RTR=07D0 RCR=08 MAC 02:A2:2E:19:83:01
Network  10.42.0.2 mask 255.255.255.0 gw 10.42.0.1
Server   10.42.0.1:6502
Payload  5000 bytes at $4000, entry $4000, CRC-32 8DCFB64F
Transfer [##################################################] 5/5 chunks
retries 1, bad packets 0
running the payload
ESC/M Monitor   B Applesoft   R ask again
```

**Way out.** ESC or `M` go to the Monitor, `B` to Applesoft, at any moment; `R` asks the
server again at once. If there is no W5100 in the slot (checked the way a reset chip reads:
`RTR=$07D0`, `RCR=$08`), or the server never answers (40 asks, about 20 s), or it says no, or
its manifest is not one the loader will run, or the payload fails its CRC-32 three times, the
loader says why and goes to Applesoft after five seconds. It never waits for ever.

## The protocol

One UDP datagram is one packet. Little-endian; the loader sends from `local_port` to
`server_port` on the server's IP and takes answers only from that address and port.

```
+0  'A' '2'        magic
+2  type           1 HELLO  2 MANIFEST  3 GET  4 DATA  5 ERROR  6 DONE  7 BLKGET  8 BLKDATA
+3  0              flags (sent 0, ignored)
+4  seq    u16     the request's number, echoed by the answer
+6  len    u16     bytes of body
+8  body[len]
+8+len crc16 u16   CRC-16/CCITT-FALSE (poly $1021, init $FFFF) of everything before it
```

| type | direction | seq | body |
|---|---|---|---|
| HELLO | client → server | 0 | version (1), name length, name (≤ 32) |
| MANIFEST | server → client | 0 | version, flags, chunk u16 (≤ 1024), length u32, load u16, entry u16, CRC-32 u32 of the payload |
| GET | client → server | chunk index | empty |
| DATA | server → client | chunk index | the chunk (the last is shorter) |
| ERROR | server → client | echoed | code (1 no such payload, 2 bad request, 3 out of range, 4 version, 5 I/O, 6 no device), text |
| DONE | client → server | 0 | status (0 = checked and entered), CRC-32 u32 of what it holds; no answer |
| BLKGET / BLKDATA | client → server / back | echoed | block u32 + count (1); block u32 + 512 bytes (a2nbd) |
| BLKINFO / BLKINFOR | client → server / back | echoed | empty; blocks u32, flags u8 (1 = read-only) (a2nbd) |

The client is stop-and-wait. It sends a request, then waits for the answer with the right type
and seq, and throws away everything else: a stale or duplicated answer (wrong seq), another
sender, a packet whose length or CRC-16 is wrong, a length that is not the one asked for.
Half a second without the answer sends the request again; a chunk is asked for up to 8 times,
the manifest up to 40. The server's answers are idempotent, so a repeated GET is harmless. The
whole payload is then checked against the manifest's CRC-32 (end to end: it catches a payload
that changed on the server, or reassembled wrong, which no per-packet CRC can); if it does not
match the loader asks for everything again, up to three times.

The loader refuses a manifest whose version is not 1, chunk is 0 or over 1024, length is 0 or
over `$8F00`, load address is below `$3000` or whose last byte is above `$BEFF`, or whose entry
is outside the payload, and asks for nothing.

## Memory map and the payload's contract

| | |
|---|---|
| `$0800-$0BFF` | the CRC-32 tables (where stage 1 was) |
| `$0C00-$2BFF` | the loader (7,941 of 8,192 bytes), then its bss (`$2B..-$2E..`), soft stack down from `$3000` |
| `$3000-$BEFF` | **the payload** (`PX_LOAD_MIN`..`PX_LOAD_MAX`) |

On entry: interrupts off, decimal clear, stack `$01FF`, **X = the boot slot × 16**, main RAM and
the ROM as the firmware left them, the screen in 80-column text (if there is aux memory), the
W5100 up and socket 0 an open UDP socket to the server. At `$0300` the a2boot boot-info block
(`A2BI`, boot slot and unit, SmartPort and block entries stage 1 found, columns). At `$0380`
the netboot block: `A2PX`, then the slot, our IP, mask, gateway, the server, our MAC, the load
and entry addresses, the length and CRC-32 (`PXI_*` in `os/maux/a2pxe/a2pxe.h`).

## How it boots

The volume is ProDOS order (a `.po`, 280 blocks) and a valid ProDOS volume (directory in
blocks 2-5, bitmap in 6, one file `A2PXE` of type BIN at blocks 7-23), so CiderPress II reads
it; nothing of ProDOS is on it. Block 0 is **a2boot's stage 1, unchanged**: the firmware loads
it to `$0800` and jumps to `$0801` with X = slot × 16; stage 1 checks that the card is a
SmartPort, reads the loader from the blocks its patch table names (the builder fills them in)
to `$0C00`, checks `A2S2` and jumps to `$0C04`. Any SmartPort slot boots it.

## Tests (all HOST: 0 MAME, 0 Docker)

`scripts/test-a2pxe.sh`: the C protocol core against its standard check values; `a2pxe.po`
built twice from scratch, bit for bit the same; 31 tests of the server and the image builder;
and `scripts/check-a2pxe.py`, 155 checks of the loader booted from slot 5 in a stock 128 KB
//e (`--banks 1`) in the CPU harness, whose W5100's socket 0 is a real UDP socket to the real
`a2pxed.py` on the loopback (`sim.c --net`; the harness waits for the answers, so nothing
depends on timing, and faults are injected by count: `--net-drop-rx`, `--net-drop-tx`,
`--net-corrupt-rx`, `--net-spoof-rx`, `--net-dup-rx`). It covers the cold boot to the payload
(screen, registers, memory byte for byte, the blocks `$0300` and `$0380`), payloads of 1 byte
to the whole window, every lost, corrupted, duplicated and misaddressed packet, and every way
out above. Twenty-two broken loaders (a CRC not checked, a seq not checked, a window not
checked, a key to the wrong place, an off-by-one in the assembly loops...) are each caught.

## Limits

- **Not run on the bench.** The model has the W5100's register map (indirect mode, socket 0
  UDP, the TX/RX rings) but not its ARP, timing or quirks. First run: the Uthernet II in slot
  3 gets its first writes to `$C0B4-$C0B7` (a reset, then the configuration), which the
  runbook holds back until it is commissioned. A W5100 that something else configured is reset.
- **Payloads are at most 36,608 bytes** and load in `$3000-$BEFF`: the loader owns
  `$0800-$2FFF`. A larger system loads in two steps (a payload that moves things).
- **About 4.6 s for 30 KB at 1.02 MHz** (7 KB/s: 37 cycles a byte for the receive and CRC-16
  loop, 52 for the CRC-32 pass, the rest in the request round trips).
- **The loader is 7,941 of 8,192 bytes**, the most stage 1 reads. The tables (1.5 KB) are built
  in assembly and the hot loops are assembly; a more elaborate loader needs its own stage 1.
- UDP broadcast, DHCP, ARP of our own and the gateway are not implemented: the W5100 does
  the ARP, and the addresses are fixed in the image. A server on another subnet needs the
  gateway set right (the W5100 sends through it).
- `BLKGET`/`BLKDATA` are not in the loader (they are in a2nbd, below).

## a2nbd: blocks over the network (A2-938)

`a2nbd.bin` is a payload for `a2pxe.po` that lifts the 36 KB window: it reads 512-byte blocks of a
disk image from `a2pxed.py --blockdev` and boots from them. Serve it as the default payload (it
is linked at `$4000`, a2pxed's default load address, so no other option is needed):

```
tools/a2pxed.py --payload build/a2pxe/a2nbd.bin --blockdev build/disks/maux-direct-workstation.hdv
```

a2pxe fetches it like any payload and enters it with the W5100 up and socket 0 open. a2nbd asks
the server for the device's size (`BLKINFO`), shows it, waits a second for a key (Return: now; **T**:
a self-test of the block reads; ESC/M: Monitor; B: Applesoft), then does what a2boot's **stage 1**
does with a card, from the network: block 0 holds the `S2@` table of the sectors of stage 2, which it
reads to `$0C00`, checks for `A2S2` and enters at `$0C04`. Stage 2 is told that **the SmartPort is
a2nbd's**: `BI_SP_ENTRY` is `$4003` and `BI_BLK_ENTRY` `$4006`. Stage 2 then finds its root file
system on "slot 5 unit 1", offers its menu and **loads the kernel from the network** (`a2boot` 1.0
reads only through `ReadBlock`).

| Entry | What |
|---|---|
| `$4000` | where a2pxe enters |
| `$4003` | SmartPort style: `JSR`, `.byte cmd`, `.word list`. `ReadBlock` (1) and `Status` (0, code 0: byte `$B4` and the 3-byte block count) for unit 1; `$01` bad command, `$04` bad parameter count, `$11` bad unit, `$21` bad status code, `$27` I/O error, `$2B` write (there is no write), `$2D` bad block. Carry set on error. Saves and restores `$60-$9F`, has its own stack, reads no keys and draws nothing (a program that called it may want them), tries each block 8 times |
| `$4006` | ProDOS block-device style: `$42` command (0 status, 1 read), `$43` unit, `$44/$45` buffer, `$46/$47` block; `A` and carry as ProDOS; status gives X, Y = the block count (at most 65,535) |

**What `a2pxed.py --blockdev` does:** a read-only device of 512-byte blocks from any file; the
size is read at every request (an image rebuilt while it runs is the one served); a last block that
is not a whole 512 bytes is served zero-padded and the server says so at start; `BLKGET` is checked
exactly (body of 5 bytes, count 1, block + count inside the device: `ERROR 3` otherwise, `ERROR 5`
if the read fails, `ERROR 6` with no device); each client's first query, every refusal and every 256
blocks are logged (`-v`: every block).

**Where it stops.** The a2boot **kernel** is loaded from the network and entered, and that is where
the network stops: the kernel (`direct.s`) mounts its root through `BI_SP_ENTRY` too, but it loads
over `$0A00-$BFFF` including a2nbd, so its first read of the root finds the shim overwritten. Booting
the whole workstation over Ethernet needs a block driver *inside* the kernel (the planned
`/lib/drv/w5100.drv`); a2nbd does not change the kernel. The test boots the real workstation card's
kernel through it as far as that point (355 blocks over UDP, "loading /boot/maux... ok"). **A ProDOS
volume cannot be booted this way**: ProDOS's boot block calls the slot ROM it was loaded from, which
a2nbd cannot replace.

**Test.** `scripts/test-a2nbd.sh` (`scripts/check-a2nbd.py`, 118 checks): the payload built twice
from scratch, bit for bit the same; a2pxe.po fetching it and it booting a2boot volumes in the CPU
harness, the memory the kernel gets compared byte for byte with a plain boot of the same volume and
the blocks the server was asked for with those the card was asked for (block 0, then exactly the
same, in order; the slot-5 card is not read after a2pxe's loader); a stock one-bank machine and 64
banks (the Phase-A kernel with its aux segment); stage 2's menu (key 2) and Return at the countdown;
stage 2 in several runs of sectors; the self-test (key **T**) against images of 300 and 100,000 blocks
(sequential and pseudo-random reads compared byte for byte with the image, both entries called
as another program would, the error codes, the server's range errors); every lost, corrupted,
duplicated and misaddressed answer (address *and* port) at the size query, block 0, stage 2 and the
kernel, and a lost request; a key typed while the shim retries; ESC, M, B; a server with no device,
one that goes away, one that lies about the block, and images that are not a2boot volumes (no `S2@`,
0 or 17 sectors, no stage 2 mark, sectors past the end, a ProDOS block 0, zeros). Twenty-one broken
payloads (a CRC, seq, sender, block echo, unit, write or window not checked, the shim reading keys,
the zero page not restored, the return address off by one, ...) are each caught.

## a2bench: the //e as a bench instrument with no keyboard (A2-944)

`a2bench.bin` is a payload for `a2pxe.po` that boots the //e straight into remote control. Serve it as the
default payload (`tools/a2pxed.py --payload build/a2pxe/a2bench.bin`); a2pxe fetches it, the stub at `$4000`
copies the resident part up to `$8000-$BEFF` (so `$0800-$7FFF` is the test programs'), and from then on the
machine listens, with **no key pressed**, on **both** the Uthernet II (the W5100 socket 0 a2pxe left open: UDP
port 6503, `10.42.0.2` on the bench) and the **Super Serial Card in slot 2** (19200 8N1, polled), and answers on
the transport a command came by. `tools/a2benchctl.py` is the host side:

```
a2benchctl.py ping                          # --udp 10.42.0.2:6503 is the default
a2benchctl.py info                          # version, hardware, slots, free RAM, counters (--json)
a2benchctl.py peek 0x0800 64 [--aux]        # main memory, or the auxiliary bank
a2benchctl.py poke 0x2000 a9ff8d00c060      # or --file; read back and CRC-checked; --unsafe for page 0-1, I/O
a2benchctl.py load build/test.bin 0x2000
a2benchctl.py run build/test.bin --addr 0x2000 --args 5,6,7    # load, run, print what it printed COUT
a2benchctl.py runat 0x2000 --propagate      # run what is there; the program's A is the exit status
a2benchctl.py chainboot --slot 5            # boot the card in slot 5 (a2pxe again)
a2benchctl.py chainboot --addr 0x4000       # enter a payload loaded there (a2nbd.bin), as a2pxe does
a2benchctl.py reboot --wait 30              # slot 5 again, and wait for a2bench to come back
a2benchctl.py --serial /dev/ttyUSB0 info    # the SSC (owner-authorised bench use only)
```

The protocol (`a2bench.h`) uses a2pxe's frame (`'A2' type flags seq len body crc16`, CRC-16/CCITT-FALSE) with
request types `$20-$2E` (even) and answers one above. Every request is numbered; the host repeats it until it is
answered (`--retries`), and **a request repeated with the same seq, type and CRC is answered from a cache and not
run again**: a lost answer costs a repeat, never a second RUN. A frame with a bad CRC or length is not answered; on
the serial line the device finds frames in the byte stream as the host does (it tries every "A2" in what it holds,
so noise, an echo or half a frame cost nothing). `RUN` calls the program with `JSR` (A, X, Y as given, interrupts off,
its `RTS` returns), captures what it prints through COUT (`$FDED`, by pointing `CSW` at a hook; 512 bytes kept, the rest
counted as lost, fetched past 128 bytes with `OUTPUT`) and returns A (the exit code), X, Y, P; the zero page it uses, the
stack pointer, `CSW` and the soft switches are put back. `POKE`s are read back by the device and their CRC compared
by the host; writes to the resident part are refused always, to page 0-1 and I/O without `--unsafe`.

**Reset recovers.** A program that never returns can only be stopped by a reset, and a reset comes back to a2bench:
`$03F2` points at it (power-up byte `$03F4` set). It puts the screen, the SSC and, if the Uthernet II was reset too, the
W5100 (from the netboot block) right again, **throws away the commands that queued while the program spun** (so a
repeated RUN is not run after the reset) and goes back to the loop with its memory and counters intact. ESC or M at the
keyboard go to the Monitor, B to Applesoft.

**Chainboot.** Kind 1 boots slot *n*: the screen goes to 40 columns and ROM as the firmware leaves it, the slot ROMs are
mapped and `$Cn00` is entered with X = slot * 16 (the A2Pico boots Drive 1, which is a2pxe: a2bench comes back after
it fetches it again). Kind 2 enters the code at an address as a2pxe enters a payload: W5100 socket 0 back on the
server it was opened to (not left on the controller), X = the boot slot * 16.

**Limits.** The 6551 has no FIFO and the loop polls both transports, so a command on one line is not noticed while a
command on the other is being run (a RUN of a long program blocks both). **115,200 baud is not this program's:** it
uses the 6551's own divisors (19200 at most); the divide-by-16 path to 115,200 on a stock SSC
(`docs/research/ssc-115200.md`, qualified on the bench) is not wired into it. The resident part is 11 KB (C for a 6502
is fat); a smaller one is a rewrite of the command handler.

**Back-to-back serial frames (A2-958).** The 6551 holds one byte. Once a byte arrives, the loop now reads until the
line has been quiet for a moment (`SSC_QUIET` polls) and only then parses, does not rescan a frame it can see is
incomplete, and draws the status line before it sends an answer, not after: a host that sends the next frame the
moment the answer ends no longer overruns it. `a2benchctl.py --pace MS` puts a gap between the bytes it writes, for a
payload built before this.

**Test.** `scripts/test-a2bench.sh`: `a2bench.bin` twice from scratch, bit for bit the same, and `a2pxe.po` unchanged;
`test/ssc_burst_test.c` (a 6551 that holds one byte, fed at 19200 the moment each answer ends: no overrun);
`scripts/test-a2benchctl.py` (34 tests: the host tool against a model of the protocol, on UDP and on a pty, with every
kind of bad answer); `scripts/check-a2bench.py` (129 checks): the sim runs as a process (`--bridge`) with the W5100's
socket 0 open to the real `a2pxed.py` and to the host (`--net-ctl`) and the SSC's far end a pty (`--ssc-pty`), and
`a2benchctl.py` is run against it as a user would, over UDP and over the pty's device, in a stock 128 KB //e: ping and
info over both, ten commands alternating between them, a second controller on another port, frames that must not be
answered, repeats, memory in both banks (with the refusals), programs (output, exit codes, arguments, a program that
trashes the zero page, the stack and CSW, output past a frame), a command or an answer lost, damaged or doubled on UDP by
the datagram and on the serial line by the byte (the program ran once), line noise and a false header ahead of a
frame, a program that never returns and the reset, ESC/M/B, REBOOT and CHAINBOOT through a boot ROM (a2pxe runs
again and a2bench comes back), and CHAINBOOT into the real `a2nbd.bin` streamed over UDP, which then boots a2boot's
kernel over the network. Twenty-five broken payloads (a CRC, the repeat cache, the protection of the resident
part, the zero page or CSW not put back, the reset vector, the flush, the chain's slot or socket, an off-by-one in
the relocation...) and sixteen broken host tools are each caught.

## a2flash: a disk image onto the card, over the network (A2-958)

`a2flash.bin` (`os/maux/a2flash/a2flash.s`, 2.5 KB) writes an image that a host streams to it onto a unit of the
SmartPort card in slot 5, in blocks, without the card leaving the machine.

```
tools/a2flash.py --unit 2 image.po --launch        # load it through a2bench, run it, write, report
tools/a2flash.py --unit 2 image.po                 # it is already running (a2pxe served it, say)
```

It loads at `$4000` (standalone: at the end R reboots, M is the Monitor) and `$4003` is a subroutine that returns its
status in A, which is what a2bench's `RUN` calls; its buffer and CRC tables are `$5000-$55FF`, so it fits a 128 KB
machine under a2bench's resident part. It listens on **UDP port 6504, socket 1** of the Uthernet II that a2pxe or
a2bench left configured (slot from the netboot block, else 3): socket 0 is not touched, so a2bench answers again when
it returns.

**Protocol.** `'A' 'F' type flags seq len body crc16` (little-endian, CRC-16/CCITT-FALSE over all before it), one
frame a datagram, the host waiting for each answer:

| frame | body | answer |
|---|---|---|
| `S` start | unit, flags (1 allow unit 1, 2 do not check CRC), first block, block count | `A`: status, the unit's size (3 bytes), version |
| `D` data, seq = datagram number | 1,024 bytes (2 blocks; 512 for an odd last one) | `A`, **before the blocks are written** |
| `F` finish, seq = datagrams | | `A`: status, blocks written |
| any | | `E`: code, SmartPort error, the datagram expected |

A datagram already taken is acknowledged again and not written again; one from ahead is refused with the number wanted
(the host goes back to it); a bad CRC is refused and sent again. Because `D` is acknowledged before it is written, a
block that fails to write is told with the next answer, and `FINISH` never reports success past it.

**What is not written.** Unit 0; **unit 1 without `--allow-unit1`**, refused by the tool before anything is sent and by
the Apple whatever it is sent (unit 1 is what boots the machine); a unit the card says is write-protected, not
writable or absent; a range past its end.

**Zero page.** A card may trash far more than the `$40-$4F` the SmartPort protocol names (the lab's test card writes
`$20-$4F` and `$60-$9F`), and `$36/$37` is `CSW`: a2flash keeps `$20-$39` and gives it back around every `COUT`.

**Speed (HOST cycle counts at 1.02 MHz; the card's time per block is assumed, not measured; the harness's host answers
in 1.5 ms).** For 512 KiB:

| cycles the card takes per block | CRC-16 checked | `--no-crc` |
|---|---|---|
| 3,000 | 22.0 KB/s | 43.2 KB/s |
| 6,000 | 19.5 KB/s | 34.5 KB/s |
| 12,000 | 15.9 KB/s | 24.5 KB/s |

The task's 40-45 KB/s is **not reached with a checked CRC**: a table-driven CRC-16 costs about 33 cycles a byte on
this processor, which alone caps the rate near 30 KB/s before the wire and the card. `--no-crc` (opt-in) relies on the
W5100 dropping a datagram whose UDP checksum is wrong, which is **assumed: not checked against its datasheet or on
the card** (the Ethernet frame check covers the wire itself). The slower, checked transfer is the default.

`--window N` (1 to 32, default 1) keeps up to N data datagrams in flight instead of one at a time: the per-datagram
CRC-16 stays on, so the transfer is still verified, and the round trip leaves all but every Nth datagram. The Apple
ACKs before it writes, so a clean link keeps the window full; its `E_SEQ` rewind drives loss recovery, and a transfer
that draws two rewinds narrows the window back to one (the safe fallback). An Apple that refuses the no-CRC flag is
retried CRC-checked. `--stats` prints one line (sent, resent, waits, rewinds, window, CRC mode). `--json` prints
one deterministic result object on stdout (progress/stats go to stderr; no elapsed-time fields, and
`window_effective` records a fallback to 1) with the same exit codes. Usage/validation failures (including the
Unit-1 `--allow-unit1` gate) also emit one `ok:false`, `status: "invalid"` JSON object with exit 2, and runtime
failure objects include the requested/effective mode plus `sent`/`resent`/`rewinds` progress. Before any datagram
is sent, `--window` (1..32), `--timeout` (finite, > 0, <= 300 s), `--retries` (1..1000), `--port` (1..65535),
`--unit` (1..127) and `--first-block` are validated; an `E_SEQ` answer may only name a datagram already sent
(future/out-of-range targets fail closed), and `FL_UNIT1` is set only for unit 1. On the scripted Apple at a 4 ms
round trip, 128 KiB takes about 0.09 s at `--window 32` against about 0.87 s at the default (~10x).

**Test.** `scripts/test-a2flash.sh` (HOST, no MAME, no device): `scripts/test-a2flash.py` (11 tests: framing, refusals,
damaged/repeated/stale answers, a silent Apple, future-`E_SEQ` fail-closed, the stop-and-wait transfer),
`scripts/test-a2flash-fast.py` (A2-2037/A2-2046/A2-2069/A2-2226/A2-2257/A2-2287, 30 tests: pipelined windows
are byte-identical, loss recovery, the window fallback, the no-CRC fallback, fail-closed mute/bad-CRC/short-write
cases, option and timeout/retry upper-bound validation before send, `--json` determinism/validation/failure-progress
objects, Unit-1 guard and flag scoping, and a measured round-trip cut), `tools/test-a2cogs_slot6.py`
(A2-2201/A2-2250, 22 tests: Slot-6 CoGS probe,
STATUS/CARDCFG config model and `a2flash.py --cogs` AF-over-TCP host tests), and `tools/test-a2w5500.py`
(A2-2250, 16 tests: pure HOST W5500 SPI register/socket/MACRAW model and Slot-6 config/probe/reset-recovery
tests; see `docs/architecture/a2cogs-slot6-transport.md`). The payload suites on the OS branches
(`os/maux/a2flash/test/a2flash_test.c` on a W65C02 with a model W5100/SmartPort, and `scripts/check-a2flash.py`
through a2bench onto the simulator's unit 2) remain there. Not tested on hardware or in MAME.
