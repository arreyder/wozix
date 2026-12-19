# Compression for the Apple IIe transport (NMOS 6502 decoders)

Status (2026-11-30): **measured in sim65; one codec implemented and run
physically** (bounded ZX02 DECOMP in the experimental `$9000` monitor).
Evidence labels:
- **sim65:** cc65 2.19, NMOS 6502, deterministic cycle counter latched
  around the decoder call only;
- **physical:** the owner's stock IIe, SY6551, slot 3;
- **model:** computed from measured parts.

## Candidates, provenance and licenses

| Codec | Source | License | Used as |
|---|---|---|---|
| LZSA1, LZSA2 (fast and small 6502 decoders) | [emmanuel-marty/lzsa](https://github.com/emmanuel-marty/lzsa) `15ee2df`, decoders by Emmanuel Marty and Peter Ferrie | zlib | vendored, syntax-ported (`third_party/decoders/lzsa`) |
| ZX02 (fast, optim, small) | [dmsc/zx02](https://github.com/dmsc/zx02) `7ffa0e7` (format derived from ZX0 by Einar Saukas) | MIT (+BSD-3 for ZX0) | vendored, syntax-ported; basis of the bounded decoder |
| TSCrunch | [tonysavon/TSCrunch](https://github.com/tonysavon/TSCrunch) `16f7376` | Apache-2.0 | ratio only: its decoder is KickAssembler source and was not ported |
| RLE, zero-run | apple2-lab originals (`firmware/zcodec/rle.s`) | project | bounded decoders |

The ports are syntax-only (`benchmarks/zbench/port.py`), and each
generated file is marked as altered. The bounded decoder
`firmware/zcodec/zx02b.s` keeps the ZX02 MIT notice.

## Corpus (`a2zbench corpus`, manifest with sources and SHA-256)

Fifteen items, each the first ≤16 KiB of a real artifact:
- **maux:** kernel (`MAUX.SYSTEM`), kernel segment (`KSEG`), shell
  (`BIN/SH`), four native utilities concatenated, and the cc65 C library;
- **A2MON:** both monitor images;
- **text:** assembly source and a Markdown document;
- **filesystem:** the first 32 blocks of the ProDOS dev disk;
- **memory snapshots** from the physical machine: hi-res pages and high
  RAM;
- **screen:** the physical text screen;
- **network:** Agent 1's native-IPv4 TUN capture, read-only;
- **incompressible:** 16 KiB of seeded random data.

## Results (sim65, every output verified byte-exact)

| Codec | Decoder bytes | Corpus ratio | Mean cycles per output byte | Worst (item) |
|---|---:|---:|---:|---:|
| lzsa1-fast | 306 | 56.7% | 56.5 | 64.3 (C library) |
| lzsa1-small | 172 | 56.7% | 58.4 | 66.7 |
| lzsa2-fast | 252 | 51.9% | 64.4 | 75.9 (shell) |
| lzsa2-small | 241 | 51.9% | 67.0 | 78.9 |
| zx02-fast | 174 | **49.8%** | **51.1** | 70.4 (shell) |
| zx02-optim | 132 | 49.8% | 53.6 | 66.8 |
| zx02-small | 121 | 49.8% | 84.4 | 103.1 |
| **zx02-bounded** (ours) | 225 | 49.8% | 59.1 | 75.3 |
| rle | 171 | 86.3% | 25.3 | 43.4 |
| zero-run | 171 | 92.0% | 25.1 | 43.4 |
| tscrunch | — | 59.2% | — | — |

Per item, ZX02 compresses:
- the maux kernel to 57% and the shell to 64%;
- the C library to 46%;
- assembly source to 37% and the Markdown document to 46%;
- filesystem blocks to 56%;
- the sparse physical memory snapshots to 2–4%;
- the text screen to 20% and the network capture to 31%;
- random data to 100.7% (expansion).

RLE helps only the sparse memory (51–52%) and the text screen (33%).
Full tables: `build/zbench/summary.md`, `build/zbench/report.json`.

**Selection.** ZX02 leads on ratio, speed and code size together, so it
is the format. LZSA2 is close on ratio but 20% slower to decode; LZSA1
is worse on both. TSCrunch's ratio is worse on this corpus. RLE is only
worth keeping as a cheap pre-pass for sparse memory, and ZX02 already
gets 2–4% there.

### Worst case and safety

The reference decoders trust their input. A fuzz run of 400 mutated
streams (`a2zbench fuzz -codec zx02-optim`) gave:
- 11 writes outside the destination, caught by the canaries;
- 29 crashes or runaways (illegal opcodes, cycle cap).

`zx02b.s` adds three bounds checks:
- **Output:** checked at every output page crossing against the last
  validated page.
- **Input:** checked at every input page crossing.
- **New match distances:** each must not exceed the bytes already
  written, so back-references cannot read ROM or I/O, where a read of
  `$C0xx` toggles soft switches.

Over 1,000 mutated streams it broke no canaries and never hung: 239 were
refused by the decoder, and 761 decoded garbage, which the block CRC
catches. The checks cost 10% (59.1 against 53.6 cycles per output byte).

The worst-case cycles per output byte is bounded by match copies, about
20 cycles per byte, plus the per-token decode. A single match can copy
256 bytes, about 5,100 cycles, without reading any input. That is 10
characters at 19200 and 57 at 115200.

## Execution strategies

- **A. Receive the compressed block, then decode.** Implemented as
  DECOMP in this monitor. The host waits for the reply, which gives
  receiver-controlled backpressure without hardware flow control.
- **B. Decode between received bytes.** This needs either:
  - an interrupt-driven receiver feeding a ring while the decoder runs;
  - or polling the UART inside every match-copy loop at least once per
    character.

  The diskless monitor is polled and the SSC interrupt switch stays as
  it is. With no RTS/CTS, the decoder's 5,100-cycle match copies would
  overrun the 6551 at any rate above about 1,800 baud. **B is not
  practical on this link without interrupts.** Under maux, with the
  interrupt receiver of patch 0005, B becomes a natural fit at 9600 and
  19200.

Modeled whole-corpus rates (uncompressed bytes/s). Link capacities are
the measured protocol payload rates, and the CPU column is B's busy
share:

| | 9600 A | 9600 B | 19200 A | 19200 B (CPU) | 115200 A | 115200 B (CPU) |
|---|---:|---:|---:|---:|---:|---:|
| raw | 924 | 924 | 1,849 | 1,849 (11%) | 10,966 | 10,966 (64%) |
| zx02-bounded | 1,675 | 1,855 | 3,055 | 3,712 (32%) | 9,680 | 11,473 (100%) |
| lzsa2-fast | 1,601 | 1,781 | 2,909 | 3,563 (33%) | 9,059 | 10,686 (100%) |

At 115200, compression does not pay with strategy A on this corpus:
decode time cancels the wire saving. At 9600 and 19200 it nearly doubles
useful throughput.

## Physical compressed transfers

Physical, 2026-11-30, 1 ms latency, byte-time engine at every rate
(`build/reports/hs-z2-1ms.log`). Each row is a 16 KiB item (the network
capture is 3,301 B), streamed in 4 KiB blocks, with a final VERIFY of the
whole range. Rates are useful (uncompressed) bytes per second, end to
end, and every transfer was verified byte-exact.

| Item | ZX02 on wire | 9600 raw | 9600 ZX02 | 19200 raw | 19200 ZX02 | 115200 raw | 115200 ZX02 |
|---|---:|---:|---:|---:|---:|---:|---:|
| maux kernel | 59.5% | 881 | 1,210 | 1,713 | 2,042 | 8,048 | 4,796 |
| maux shell | 67.9% | 882 | 1,079 | 1,716 | 1,841 | 8,058 | 4,455 |
| assembly source | 42.9% | 882 | 1,552 | 1,717 | 2,519 | 8,061 | 5,242 |
| filesystem blocks | 57.7% | 882 | 1,246 | 1,716 | 2,105 | 8,049 | 4,948 |
| hi-res memory | 4.0% | 883 | 5,540 | 1,716 | 6,800 | 8,046 | 8,431 |
| network capture | 31.4% | 869 | 1,965 | 1,687 | 3,141 | 7,869 | 6,227 |
| random | 100% (raw fallback) | 877 | 854 | 1,707 | 1,638 | 8,012 | 6,894 |

Findings:
- **At 9600 and 19200, compression wins on everything compressible:**
  1.2–1.8 times for code and text, 6–4 times for sparse memory.
- **At 115200, compression loses on everything except near-empty
  memory.** The physical DECOMP takes about 1.6 s per 16 KiB, which is
  ~100 cycles per output byte. That is sim65's 59 cycles plus the 32
  cycles per byte of the output CRC that DECOMP returns, plus per-block
  overhead. The wire time saved is smaller than that.
- **Incompressible data falls back to raw** blocks automatically. The
  cost is the wasted compression attempt on the host and a slightly
  lower rate (3–14%), because the fallback block is staged and then
  copied.
- The strategy A model above was about 10–20% optimistic, mostly
  because it left out the output CRC.

**Recommendation:** compress per block only when the link is 19200 or
slower, or when the block compresses below about 15% (sparse memory).
At 115200, send raw. The host can choose per block, because it knows
both the ratio and the link rate.

## Delta transfers (`benchmarks/zbench/delta-builds.sh`, `a2zbench delta`)

Inputs are real successive builds:
- A2MON.SYSTEM at ten consecutive commits;
- the 8 KB high-speed image at each commit of this branch;
- four edit-compile micro-iterations: one string, one inserted
  instruction, one constant.

| Change | Bytes | Changed bytes / blocks | Full ZX02 | Changed-block ZX02 | ZX02 with the old image as dictionary |
|---|---:|---:|---:|---:|---:|
| one string byte | 1,964 | 1 / 1 | 1,070 | 100 | 36 |
| one inserted instruction | 1,965 | 790 / 7 | 1,073 | 1,089 | 305 |
| one constant (code moves) | 1,963 | 42 / 6 | 1,075 | 1,077 | 108 |
| typical commit (A2MON.SYSTEM) | 1,454–1,964 | 945–1,397 / 5–8 | 758–1,070 | 775–1,086 | 368–555 |
| high-speed image commits | 6,912–8,448 | 153–5,449 / 2–31 | 3,645–4,558 | 429–4,570 | 169–2,088 |

Findings:
- **Moved code defeats positional diffs.** One inserted instruction
  marks every block after it. Changed-block deltas are then no better
  than full compression.
- **Dictionary compression captures the moved code.** Compressing the
  new build with the old one as a ZX02 prebuffer is 2–5 times smaller
  than full ZX02. It needs the old image immediately before the output
  in memory, because back-references are relative. That suits maux,
  with banked RAM and a loader, more than in-place A2MON updates.
- **Discovering changes on the Apple** (block CRCs at 32 cycles per
  byte, plus 2 bytes per block on the wire) costs about 0.06–0.3 s for
  these images. That only pays when changes are small and positional, a
  data patch rather than a rebuild. The host knowing what is installed
  (cached state) costs nothing, but must still be confirmed by the final
  VERIFY.
- **For programs under 8 KB at 115200,** sending the compressed image
  (0.27–1.2 s) is simpler and close to optimal. At 9600 and 19200, a
  cached positional delta wins for data patches, and dictionary
  compression wins for rebuilds.
- **Zero-fill and sparse uploads:** ZX02 already reduces mostly-zero
  memory to 2–4%, so a dedicated zero-fill command saves little.

Full table: `build/zbench/delta.md`.

## CPU availability for maux

Polling is not idle time. A polled transfer, such as this monitor's
engine at any rate, owns the 6502 for the whole transfer. Only the time
between transfers is available to a scheduler. The table separates what
was measured from what is modeled.

| Mode | CPU per received byte | Useful bytes/s | CPU busy during the transfer | Basis |
|---|---:|---:|---:|---|
| Polled engine, 115200, raw | 64 cycles in the loop, and the rest of each 88.6-cycle character spent polling | 10,966 | 100% (72% working, 28% polling) | measured (profile, physical rates) |
| Polled engine, 19200, raw | 64 of 532 cycles | 1,849 | 100% while polled | measured |
| maux interrupt receive, 19200, raw | ~150–250 (IRQ entry, ROM vector, maux entry, `NET_ISR` ~90) | ≤1,849 | ~30–50% | estimate from source; the maux profile measured the ISR body at 0.38–0.57% of cycles at its low traffic rate |
| maux interrupt receive, 9600, raw | same | ≤924 | ~15–25% | estimate |
| maux interrupt receive, 19200, ZX02 (B) | interrupts per wire byte, plus 59 per useful byte decoding | ~3,700 | ~45–70% | model |
| maux polled bursts, 115200 | 64 per byte inside a burst | ~10,900 during a burst | 100% for the burst, 0% between bursts | model from measured loop |

Interrupt-per-byte receive is impossible at 115200: entry alone costs
more than the 88.6-cycle character. So the high-speed rate suits
receiver-sized polled bursts, with the scheduler paused and the burst
size chosen by the receiver, as the WACK credits do here. Lower rates
with interrupts leave CPU for other processes.

Compressed 19200 roughly doubles useful throughput over raw 19200 (about
3.7 against 1.8 KB/s). It costs **more** total CPU per useful byte than
raw 115200 bursts (about 60–125 cycles against 64), but spread over
time: about a third to two thirds of the CPU instead of all of it for a
third of the time. It does not reach 115200's useful throughput (about
11 KB/s). In emulation this is modeled from measured component costs,
not tested against competing workloads. The maux netbench tooling is
the place to test it once the interrupt receiver carries compressed
data.

## Decision matrix

| Use | Rate and latency | Transfer | Compression | Why |
|---|---|---|---|---|
| Bulk provisioning (A2MON: images, RAM, ROM) | 115200, 1 ms | streamed READ and WRITE, one VERIFY at the end | none for most data; ZX02 for sparse or text-heavy blocks (the sender can try both per block) | wire-bound at ~11 KB/s; decode time cancels the saving on binaries |
| Interactive management (PEEK, POKE, CALL) | 115200, 1 ms | single requests | none | 2.2 ms round trip; latency, not bandwidth |
| Recovery and Applesoft entry | 9600 | Applesoft, then negotiate | none | known-good; every failure returns here |
| maux networking (Telnet-style) | 19200 with interrupts (9600 fallback) | serial frames | RFC 1144 headers; payload compression rarely useful for keystrokes | header bytes dominate small packets |
| maux bulk loading (executables) | 115200 polled bursts, or 19200 with interrupts and ZX02 | per-block CRC plus a final check | ZX02; dictionary ZX02 against the previous build for rebuilds | 2–5x smaller deltas; decode is cheap next to wire time below 115200 |
| Multitasking while transferring | 9600–19200 with interrupts | — | ZX02 between bytes (B) | the CPU stays available; 115200 bursts block the scheduler |

## Delta updates: identifying the exact base image (requirement)

**Today there is no delta-update path on the Apple.** The delta work is
a host-side study (`a2zbench delta`) between build files the host
already has. DECOMP can't apply a dictionary delta either: the bounded
decoder refuses any back-reference that reaches before the start of its
own output (`zb_base`), and a dictionary delta depends on exactly such
references. So no current code path can apply a delta to the wrong
base. A future implementation must keep that property explicitly:

1. **Identify the base by content, not by name or version.** The host
   records the SHA-256 of the exact image it believes is installed, plus
   its address and length. A delta is built against those bytes only.
2. **Confirm the base on the Apple before applying anything.** The
   Apple-side check must cover the whole base range. VERIFY's CRC-16 is
   not enough as the only check: random mismatches pass 1 time in 65,536,
   and it has no strength against crafted input. Use a CRC-32 or a
   read-back hash for the confirmation, or read the base back.
3. **Bind the delta to the base.** The delta header carries the base
   digest, and the decoder's dictionary window (`zb_base` lowered to the
   base start) is opened only when the confirmed digest matches.
4. **Decode into a new location, then switch atomically.** Never decode
   over the base in place: the base is the dictionary. Verify the output
   (final VERIFY or a stronger hash), then switch. If anything fails, the
   old image stays intact. A full compressed transfer is the fallback.
5. **Treat a cached "installed" record as a hint.** Any change outside
   the tool (a POKE, a crash, another agent) invalidates it, so step 2
   runs on every delta.

## Remaining limitations (compression and streamed writes)

- **Physical coverage of the last firmware changes.** The escaped
  header-check and write-state fixes (`fbeb950`) are MAME-verified only.
  The physical runs used the previous firmware. None of their frames had
  a `$7D`/`$7E` check byte, which is why they were unaffected. Requalify
  on the machine before relying on it.
- **The header check is a one-byte sum.** A random header corruption
  passes it 1 time in 256, and some two-byte compensating errors (for
  example LEN+1 with offlo−1) always pass. Such a frame is stored inside
  the declared range before its CRC fails. VERIFY and the repair loop
  correct it, and the write then reports the whole range as possibly
  modified. Writes outside the declared range are impossible: bounds
  are checked before any store.
- **Stored before trusted.** Data bytes reach destination memory before
  the frame CRC is known, by design, for speed. A failed frame leaves
  damaged bytes in its own range until it is resent. Callers must treat
  `Possibly` as modified even if the write later fails.
- **DECOMP is strategy A only.** It holds the whole compressed block in
  the staging buffer (`$8100–$8FFF`, 3,840 bytes) and decodes in one
  call. Blocks are 4 KiB uncompressed. Decoding while bytes arrive
  (strategy B) is not implemented.
- **At 115200, compression is slower than raw** except for near-empty
  memory. The host does not yet choose per block from the link rate; it
  falls back to raw only for incompressible blocks.
- **Decoder speed:** 59 cycles per output byte (sim65), about 100
  including the output CRC (physical). The faster unbounded decoders are
  unsafe on untrusted input (the fuzz run caught 11 writes outside the
  destination).
- **Corpus.** The corpus is project-specific and stays out of git (it
  includes a ProDOS disk image and RAM captures). Results may differ on
  other workloads. The manifest records each item's source and SHA-256.
- **CPU-availability figures for maux** are estimates and models, not
  measurements under a competing workload.
- **Unexercised path:** a second negotiated session after an abandoned
  write is covered by inspection only. No MAME case runs two
  negotiations in one emulator session.
