# SY6551 and serial-link findings that only the physical machine showed

**For Agent 1 and anyone writing 6551 receive code** (native IPv4/TCP,
maux drivers, A2MON). Every item here was observed on the owner's IIe
(Rev A 820-0064-A, NMOS 6502, SSC in slot 3, SY6551 date code 8441,
repaired TERMINAL block, C2G 02446 adapter, FTDI FT232R). None of them
appeared in MAME. A design that passes MAME alone can still fail on this
machine.

Details and measurements: [ssc-115200.md](ssc-115200.md), in the
"Hardware findings" and "Streamed writes" sections. Code:
`firmware/a2mon/hs.inc` on branch `exp/ssc-highspeed`.

## 1. Error flags are sticky; key only on RDRF

The SY6551 keeps its framing, overrun and parity bits set after the data
register is read. They clear only when the next character arrives
without an error, as the data sheet says ("Cleared automatically after
a read of RDR and the next error-free receipt of data"). MAME clears
them on every read.

**What broke:** a receive loop that treated any nonzero low status
nibble as "byte waiting" spun forever after wrong-rate input. A stale
framing error with nothing to read looked like a byte.

**Rule:** test `status & $0F == $08` (RDRF alone) for the fast path.
Treat any other value as an error only when RDRF is also set; otherwise
the line is idle. After the fix, a wrong-rate burst returns to 9600
BASIC in 28.3 s, through the normal watchdog.

## 2. The real chip reports overruns that MAME hides

On the SY6551, a character that arrives before the previous one was read
sets OVRN, and the data register holds the **newer** character. MAME
either clears the flag on the read or silently loses a byte in a
status/data race. On the card, a guard `$7E` that arrived late was
reported as an overrun. The receiver threw away the start flag of the
next frame along with it, and the frame was lost.

**Rule:** between frames, an overrun whose data register holds the
frame flag (`$7E`) is a frame start, not an error. These are counted
separately ("benign flag overruns" in INFO). Inside a frame, an overrun
always means the frame is lost: hunt for the next flag, and let the
host's resend recover.

## 3. A damaged header can misdirect a store before the CRC fails

Line errors happen at 115200 on this cable, and MAME has none. A data
frame whose offset byte was damaged passed the bounds check, was stored
at the wrong offset (still inside the declared range) and then failed
its CRC. It had overwritten bytes that were already acknowledged.

**Rule:** when data goes straight to its destination as it arrives,
protect the header separately and check it before the first store. Here
that is a one-byte check: `LEN + offlo + offhi + $5A`. Then verify the
whole range at the end and repair any differences. The safety boundary
(nothing written outside the declared range) held throughout. The
correctness repair is VERIFY plus resend.

## 4. No hardware flow control with this wiring

Probed with `a2hs dtrprobe` and `rtsprobe`:
- 6551 DTR reaches host **DSR**, and 6551 RTS reaches host **DCD**.
- Host **CTS is always asserted**.

The FT232R can't flow-control on DCD. **The receiver must pace the
sender in the protocol** (credits, bursts sized by the receiver, a
reply after each burst). Changing the cable or block to route RTS to CTS
would be a hardware change and needs owner approval. The repaired 1–16
jumper plausibly carries the RTS → DCD path, which is unconfirmed until
a continuity check.

## 5. Rates and the control register

- **115200 works:** control `$10` (16× external clock from the
  1.8432 MHz crystal) runs this 8441 chip at 115200. Qualified in
  ladder, soak and benchmark runs with 0 errors on clean runs.
- **Character time:** 88.6 CPU cycles at 115200. Any code path between
  two reads must fit, or the protocol must buy time: a guard flag, an
  escape, or a reply turnaround.
- **Host trap:** writing a frame and then changing the FTDI rate
  without draining sends the tail at the new rate. Drain before every
  rate change.

## 6. Host-side latency (FTDI)

- **16 ms quantization:** the FT232R's default 16 ms latency timer puts
  a 16 ms floor under every request-reply round trip.
- **Low-latency flag:** setting `ASYNC_LOW_LATENCY` (`TIOCSSERIAL`, no
  root) gives 1 ms, a 2.2 ms round trip at 115200.
- **Host cost:** about 977 extra USB interrupts per second, even when
  idle.
- **Lifecycle:** use the recorded-original lifecycle
  (`a2hs latency hold|restore`). Never leave the setting changed
  system-wide.

## 7. Transient character loss at 9600 Applesoft entry

Typed commands sent to Applesoft at 9600 sometimes lost a character.
Retrying the line fixed it. The tooling verifies the echoed line before
relying on it.
