# ROM requirements and acquisition (MAME 0.285, enhanced Apple IIe)

Investigated and verified 2026-11-29. Machine-readable identities and pinned
sources: [`roms/manifest.json`](../../roms/manifest.json). Tooling:
`make roms` (= `build/tools/a2rom install`) fetches, extracts, verifies and
installs into `roms/mame/<set>/` (git-ignored). `a2rom identify FILE` finds
known ROMs inside any file (vendor images, chip-reader output, dumps).

## What MAME requires

From `mame -listroms` / `-listcrc` for `apple2ee` and the devices in our
profiles (`emulator/mame/profiles/`):

| MAME set / file | size | CRC32 | SHA1 | role | CPU-dumpable? |
|---|---:|---|---|---|---|
| apple2ee `342-0304-a.e10` | 8192 | 443aa7c4 | 3aecc56a26134df51e65e17f33ae80c1f1ac93e6 | enhanced **CD** ROM, $C000-$DFFF | partial: $C100-$DFFF (page $C000 is under I/O) |
| apple2ee `342-0303-a.e8` | 8192 | 95e10034 | afb09bb96038232dc757d40c0605623cae38088e | enhanced **EF** ROM, $E000-$FFFF | yes (LC set to read ROM) |
| apple2ee `342-0265-a.chr` | 4096 | 2651014d | b2b5d87f52693817fc747df087a4aa1ddcdb1f10 | enhanced video/character ROM (2732) | **no** - chip reader |
| apple2ee `341-0132-d.e12` | 2048 | c506efb9 | 8e14e85c645187504ec9d162b3ea614a0c421d32 | keyboard encoder ROM (2716) | **no** - chip reader |
| votrsc01a `sc01a.bin` | 512 | fc416227 | 1d6da90b1807a01b5e186ef08476119a862b5e6d | Votrax SC-01-A internal ROM (Mockingboard speech) | **no** - inside the die |
| a2diskiing `341-0027-a.p5` | 256 | ce7144f6 | d4181c9f046aafc3fb326b381baac809d9e38d16 | Disk II boot PROM (P5) | yes ($C600 page) |
| d2fdc `341-0028-a.rom` | 256 | b72a2c70 | bc39fbd5b9a8d2287ac5d0a42e639fc4d3c2f9d4 | Disk II sequencer PROM (P6) | **no** - bipolar PROM reader |
| a2ssc `341-0065-a.bin` | 2048 | b7539d4c | 6dab633470c6bc4cb3e81d09fda46597caf8ee57 | Super Serial Card firmware | yes ($C800-$CEFF + $Cn00 page) |
| a2sd `appleiisd.bin` | 2048 | e82eea8a | 7e0acef01e622eeed6f8e87893d07c701bbef016 | AppleIISd firmware (GPL-3.0) | n/a (open source) |
| apple2e `342-0135-b.64` / `342-0134-a.64` | 8192 each | e248835e / fc3d59d8 | see manifest | **unenhanced** CD/EF (Rev A board's factory ROMs) | as above |
| apple2e `342-0133-a.chr` | 4096 | b081df66 | see manifest | unenhanced video ROM | no |
| apple2e `342-0132-c.e12` | 2048 | e47045f4 | see manifest | keyboard ROM rev C | no |

RAMWorks III (`rw3`) and the Mockingboard need no ROMs of their own (the
Mockingboard pulls in the SC-01 speech chip).

Naming trap: in MAME, **`342-0304-a.e10` is the CD chip** and
`342-0303-a.e8` is EF (`-listxml` shows 0304 loaded at region offset 0).

## Sources found (all verified against MAME CRC32 + SHA1)

| ROM | ReActiveMicro downloads | JD Micro (ROMXe vendor) | result |
|---|---|---|---|
| enhanced CD + EF | `Apple IIe CD/EF Enhanced - 342-0304-A / 342-0303-A - 2764.bin` | `ROMXe V1_20 Factory Images.zip` -> `IMAGE1.RMX` ("Apple Enhanced ROM") offsets 0 / $2000 | **exact match, both sources** |
| unenhanced CD + EF | `... Unenhanced - 342-0135-B / 342-0134-A` | `IMAGE2.RMX` ("Apple UnEnhanced ROM") | exact match, both |
| enhanced video | `Video ROM/Apple IIe Video - Enhanced - 342-0265-A - 2732.bin` | `ROMXce 1Mb Video ROM V7.zip`, bank 0 (offset 0) | exact match, both |
| keyboard 0132-D / -C | `Keyboard ROM/...342-0132-D/-C - 2716.bin` | - | exact match |
| unenhanced video 0133-A | file of that name exists | - | **does NOT match** MAME (crc 816a86f1): different revision |
| SSC, Disk II P5/P6 | not published | not published | **must be dumped** |
| sc01a | none | none | placeholder (zeros); MAME warns, speech only |

Provenance notes:

* ReActiveMicro sells the Apple IIe Enhancement Kit and RAMWorks; JD Micro
  (TheROMExchange, Dean Claxton & Jeff Mazur) makes the ROMXe the owner
  purchased and distributes these images for loading into it. Neither page
  states a licence for the Apple-authored ROM contents. They are used here
  only as local, git-ignored emulator inputs for an owner of the hardware;
  nothing is redistributed from this repository.
* `.RMX` format (decoded here, not from vendor docs): 16 KiB image of
  $C000-$FFFF, then 16 KiB of zero padding, then a 256-byte trailer:
  `JM` + image name in high-bit ASCII.
* The first page of the CD chip ($C000-$C0FF, never CPU-visible) is all
  zeros in both vendor images, and the zero-filled CPU dump reproduces the
  MAME hash exactly (verified in emulation, below).

## Legitimately distributed replacements

None exists for the enhanced IIe system ROM. Checked 2026-11-29:

* "Open A2 Firmware Specification" (applefritter node 39598,
  github.com/tmcintos/OpenA2FirmwareSpecification): an LLM-assisted
  clean-room **specification only** - no ROM code; thread inactive since
  2026-02.
* Gameware ROM (Steve Nickolas, NCSA licence): partial monitor, needs a
  65C02, no BASIC - not a drop-in IIe ROM.
* ROM eX (mgcaret/romex): modifies Apple's enhanced ROM; not a replacement.
* Microsoft open-sourced 6502 BASIC in Sept 2025 (MIT) per forum reports
  (unverified here). That covers Microsoft BASIC, not Apple's monitor, 80-column
  firmware or the IIe's $C100-$CFFF code.

So development did **not** block: the owner-hardware vendor images let MAME
run today, and everything else (cc65, LLVM-MOS, sims, disk tooling, MCP)
needs no ROM at all.

## What still needs the physical machine

| ROM | method | why |
|---|---|---|
| SSC `341-0065-a` | CPU dump over the SSC itself (`docs/hardware/rom-dump.md`) | enables MAME `ssc` and maux's serial gates |
| Disk II P5 `341-0027-a` | CPU dump ($C600 page) | enables MAME Disk II |
| Disk II P6 `341-0028-a` | chip reader that can **read** 256x4 bipolar PROMs (74S287/82S129-class) | MAME's Disk II needs the sequencer |
| owner's own CD/EF/video/keyboard | CPU dump (CD/EF) + chip reader (video, keyboard) | cross-check the vendor images against this machine's chips; Rev A factory ROMs are the unenhanced set |
| ROMXe active image | CPU dump while each image is selected | confirm what the ROMXe actually maps (it may differ from factory images, e.g. clock patches) |

Until then the emulator profile omits the SSC (`-sl2 ""`) and Disk II
(`-sl6 ""`), and uses a zero `sc01a.bin` placeholder.

## Verification performed

* `a2rom install` checks every file's size, CRC32 and SHA1 against the
  manifest; downloads are additionally pinned by SHA-256.
* `mame -verifyroms apple2ee`: only `sc01a.bin` (placeholder) and the two
  Disk II PROMs are reported; `a2sd` verifies good.
* End-to-end dump test (`a2test emu`, case `romdump`): ROMDUMP runs on the
  emulated IIe, streams over an emulated SSC to a file, and
  `a2romdump assemble` reproduces `342-0304-a.e10` and `342-0303-a.e8`
  bit-exactly from the CPU-visible bytes.


The stock physical IIe archive identifies the motherboard CD/EF
ROMs, the slot 3 SSC and slot 6 Disk II P5. Keep the capture files
in the ignored ROM tree. The [physical report](../hardware/rom-dump.md#physical-archive-result)
records their identities, checksums and decode boundaries.
