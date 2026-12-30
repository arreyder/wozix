# Lineage from `maux`

Wozix did not start from a blank sheet. Its operating system core is built on **`maux`**, an early-Unix operating system for the Enhanced Apple //e created by **Matt Jenkins** and `maux` contributors. We also build on and learn from many other open-source and public-domain projects. This page gives generous credit to those projects and presents the exact, zero-inflation quantitative lineage measured from pinned Git objects and a clean build.

> **Headline:** The Merlin32-linked kernel listing is **71.51% surviving `maux` bytes** (28,785 B surviving, 6,763 B modified, 4,707 B Wozix-new). The complete direct-boot `maux.a2k` payload is **31.60% surviving `maux` bytes, 7.42% modified `maux` bytes, and 60.34% Wozix-new bytes**, plus 0.64% padding/fill. The shipping-OS source split is **Domain A (65C02 guest OS): 36.1% unchanged `maux` / 18.9% modified / 3.1% replaced / 41.1% Wozix-new / 0.8% third-party** and **Domain B (coprocessor firmware and FPGA gateware): 97.7% Wozix-new / 2.3% third-party**.

This document intentionally separates byte accounting from source-line accounting and physical lines from SLOC. Nothing here is rounded up into a larger claim; percentages are reported to two decimal places where the exact underlying counts support them. Verbatim upstream license texts preserved from pinned local sources are collected under [`LICENSES/upstream/`](LICENSES/upstream/) and itemized in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md); they remain under their own upstream licenses and are never counted as Wozix-new.

## 1. Credit to upstream and peer projects

- **`maux` — Matt Jenkins and contributors.** `maux` is the upstream operating-system base: a multitasking, Unix-like OS for the Enhanced Apple //e where each 64 KiB RAMWorks bank can be a process. Wozix pins `maux` v1.0 at commit `599db109a251b7e774198aaeadbb632b77592975` (released 2 November 2026), licensed MIT. Wozix's direct-boot kernel, much of its shell/userland foundation, its syscall and loader conventions, and a large share of its resident executable bytes are `maux` work. Upstream provenance note: `maux` v1.0's release `MANIFEST.json` names commit `497b85b`, which is not present in the public project's flattened six-commit history; the public `v1.0` tag (`599db10`) nevertheless reproduces the release image bytes. This caveat is recorded so downstream readers can audit the pin honestly.
- **`PLASMA` — David Schmenk.** MIT-licensed PLASMA tools and runtime conventions underpin part of the `maux` toolchain and userland; upstream license notices are retained in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- **`Merlin-8` — Glen Bredon.** Public-domain 6502 assembly/REL lineage; Wozix builds use the compatible `merlin32` cross-assembler (pinned locally by `os/maux/build.sh`) to assemble the resident kernel. Merlin-8 and Merlin32 provenance is retained separately.
- **`sbase` — suckless sbase contributors (Connor Lane Smith, Dimitris Papastamos, Laslo Hunhold, and 37 additional contributors).** MIT-licensed Unix utilities plus public-domain hash code (`libutil/{md5,sha1,sha256,sha512}.c`), pinned at `https://git.suckless.org/sbase` commit `c546c3a5724c81cee9a11d816a38ccdf17472129`. Wozix ships 19 sbase utilities under `ports/sbase/` with 16 local build patches and GNU differential tests; verbatim license [`LICENSES/upstream/sbase-MIT.txt`](LICENSES/upstream/sbase-MIT.txt) and public-domain hash headers [`LICENSES/upstream/sbase-hash-public-domain-headers.txt`](LICENSES/upstream/sbase-hash-public-domain-headers.txt). See §1.1 for the exact utilities/patches breakdown; fetched sbase source is never counted as Wozix-new.
- **`LLVM-MOS` — LLVM-MOS contributors.** Apache-2.0 WITH LLVM-exception SDK and compiler, used for Wozix userland, VFS bank, and firmware tooling, with a documented local compiler repair. Wozix's native C toolchain builds depend on this project.
- **`cc65` — cc65 contributors.** zlib-licensed 6502/65C02 C compiler, assembler, linker, and libraries used for Wozix SDK/userland builds.
- **`a2pico` — A2Pico contributors.** MIT-licensed PIO/board library and BSD-3-Clause Raspberry Pi Pico SDK template headers used by the A2Pico2 SmartPort/WPU firmware path.
- **`a2fpga_core` — a2fpga_core contributors.** The FPGA core ecosystem used by the A2FPGA Multicard path; its layered MIT and GPL-3.0/GPL-2.0-or-later components require careful license handling before any bitstream is distributed (no `.fs` is published here).
- **`vrEmu6502` — vrEmu6502 contributors.** MIT-licensed cycle-accurate 65C02 emulator core/harness used by host tools and tests. Its GPL-3.0-or-later Klaus Dormann test programs are excluded from the Wozix public tree; Bruce Clark's decimal tests are public domain.
- **`CiderPress II` — CiderPress II contributors.** File-format and documentation references; code/sample material is Apache-2.0 and documentation/images are CC BY-SA 4.0 as described in its upstream README. Attribution and license distinctions are retained.
- **`lzsa` — lzsa contributors.** zlib-licensed compression/decompression implementation used by the 6502 decoder benchmark.
- **`zx02` / ZX0 — Einar Saukas and contributors.** MIT-licensed zx02 plus BSD-3-Clause ZX0 (by Einar Saukas) decoder lineage; in-tree license files are retained, and Wozix's decoder derivation carries both attributions.
- Additional build-time dependencies and notices (Go standard library/tooling, `tnfsd` MIT, `ii-pix` BSD-2-Clause, Raspberry Pi `pico-sdk` BSD-3-Clause, `tinyusb` MIT, `PDCLib`/LLVM-MOS lineage, `sbase`, and others) are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md); verbatim local license copies for shipped upstreams are under [`LICENSES/upstream/`](LICENSES/upstream/). No Apple ROMs, ProDOS images, MAME code, or GPL Dormann test programs are bundled in the public source tree.

### 1.1 `sbase` shipped utilities and patches breakdown

Upstream: `https://git.suckless.org/sbase` pinned at `c546c3a5724c81cee9a11d816a38ccdf17472129`. Verbatim license: [`LICENSES/upstream/sbase-MIT.txt`](LICENSES/upstream/sbase-MIT.txt) (MIT; 3 named authors plus all 37 contributors) and [`LICENSES/upstream/sbase-hash-public-domain-headers.txt`](LICENSES/upstream/sbase-hash-public-domain-headers.txt). The pristine tree is fetched at build time into git-ignored `third_party/src/sbase` and patched in a build copy; it is **never** vendored as Wozix source and **never** counted as Wozix-new.

| Category | Files | Bytes | Physical lines | Nonblank SLOC | Accounting classification |
|---|---:|---:|---:|---:|---|
| Verbatim upstream `sbase` source @ `c546c3a5` — 19 utility `.c` files | 19 | 45,422 | 2,340 | 2,055 | Upstream sbase; fetched at build time; **NEVER Wozix-new** |
| Verbatim upstream `sbase` shared libraries — 22 `libutil` + 6 `libutf` members + shared `arg.h` | 29 | 50,610 | 2,126 | 1,873 | Upstream sbase; fetched at build time; **NEVER Wozix-new** |
| **Verbatim upstream `sbase` total** | **48** | **96,032** | **4,466** | **3,928** | **Fetched at build time; excluded from Wozix-new totals** |
| Wozix sbase build patches — `ports/sbase/patches/` (16 files, `0001..0015` with duplicate 0008 at base `0d1f1f94`) | 16 | 87,516 | 3,501 | 3,389 | Wozix modifications to third-party ports; counted in Domain A imported third-party, **NEVER Wozix-new** |

- **19 shipped `sbase` utilities (`.c` sources, bytes/lines):** `sha256sum` (778/45), `sha1sum` (762/45), `md5sum` (774/46), `sha512sum` (778/45), `yes` (313/25), `rev` (1,153/74), `sponge` (701/42), `printenv` (546/39), `which` (1,648/101), `mktemp` (1,641/92), `cols` (2,087/98), `test` (6,472/247), `unlink` (348/27), `grep` (4,866/266), `sort` (9,468/438), `wc` (1,853/122), `cut` (4,145/215), `paste` (2,734/144), `tail` (4,355/229). Source-level own `.c` patched (9): `sha256sum`, `rev`, `which`, `grep`, `sort`, `wc`, `cut`, `paste`, `tail`; the other 10 utility `.c` files are verbatim upstream source (linked libutil/libutf archive members may still include patched objects).
- **22 `libutil` members:** `crypt`, `eprintf`, `fshut`, `md5`, `sha1`, `sha256`, `sha512`, `ealloc`, `strlcpy`, `strlcat`, `reallocarray`, `concat`, `getlines`, `linecmp`, `parseoffset`, `strsep`, `strtonum`, `unescape`, `writeall`, `strcasestr`, `eregcomp`, `memmem`. **6 `libutf` members:** `fgetrune`, `fputrune`, `rune`, `utf`, `utftorunestr`, `runetype`; shared `arg.h` is the 48th file.
- **16 Wozix patch files (`ports/sbase/patches/0001..0015`):** `0001-crypt-name-stdin-like-GNU.patch`, `0002-sha256-byte-rotations-unrolled-rounds.patch`, `0003-maux-binary-stdin.patch`, `0004-which-use-path-stat.patch`, `0005-utf-int32-rune.patch`, `0006-rev-fix-utf8-point.patch`, `0007-fshut-no-fflush-on-input.patch`, `0008-maux-grep-sort-text-decode.patch`, `0008-sha256sum-cogs-hash-fallback.patch`, `0009-sha256sum-wpu-offload-env-gate.patch`, `0010-sha256sum-full-hash-frame-offload-trace.patch`, `0011-tail-cat-maux-conformance.patch`, `0012-sha256sum-slot1-wpu-stream.patch`, `0013-maux-wc-cut-paste-raw-io.patch`, `0014-sha256sum-check-no-heap.patch`, `0015-sha256sum-binary-stdin.patch`. (At integration HEAD `7edf974b` disk only `0001..0007` remain after drift; this breakdown records the brief-base `0d1f1f94` inventory.)
- **Original Wozix & `maux` utilities (NOT sbase ports):** `msh`, `bsort`, `rgrep`, `awk`, `tar`, `seq`, `hexdump`, `base64`, `tac`, `stat`, `less`, `uptime`, `free`, `ups`, `top`, `vmstat`, `iostat`, `netstat`, `cc`, `evi`, `ed`, `a2proactive`; the native `maux` `wc`/`cut`/`paste`/`tail` utilities are replaced on the direct-boot image by the promoted sbase ports. Wozix-authored artifacts about sbase (`ports/sbase/README.md`, `tests/diff/sbase-ports.json`, difftest/bench/test scripts) are original Wozix work about sbase, not upstream sbase source.

### 1.2 Other upstream accounting rows

| Component | License / verbatim copy | Shipped source/OS accounting | Wozix-new? |
|---|---|---|---|
| `maux` | MIT © 2026 Matt Jenkins — [`LICENSES/upstream/maux-MIT.txt`](LICENSES/upstream/maux-MIT.txt) | Upstream OS base; Domain A counts 296 unchanged + 109 modified + 21 replaced upstream files (see §3.3); fetched at build time with upstream notices retained | Upstream `maux` rows are not Wozix-new; Wozix patches/new files are counted separately |
| `tinyusb` | MIT © 2018 hathach (tinyusb.org) — [`LICENSES/upstream/tinyusb-MIT.txt`](LICENSES/upstream/tinyusb-MIT.txt) | Bundled via pinned `pico-sdk` 2.1.1 `lib/tinyusb` @ `86ad6e56`; linked into RP2350 firmware USB stdio (`WPU_PICO_USB_STDIO ?= ON`); build-time SDK submodule, 0 tracked public Wozix source files | **No** — never counted as Wozix-new |
| `pico-sdk` | BSD-3-Clause © 2020 Raspberry Pi (Trading) Ltd. — [`LICENSES/upstream/pico-sdk-BSD-3-Clause.txt`](LICENSES/upstream/pico-sdk-BSD-3-Clause.txt) | Build-time SDK 2.1.1 for RP2350/CoGS firmware; not vendored in public tree; Domain B imported third-party 5 files are A2Pico/ZX02 files, not SDK files | **No** — never counted as Wozix-new |
| `Caldera` / `BSD` man pages | Caldera Ancient UNIX grant + 4.3BSD-Reno/4.4BSD Berkeley notices — [`LICENSES/upstream/maux-man-CALDERA-LICENSE.txt`](LICENSES/upstream/maux-man-CALDERA-LICENSE.txt), [`LICENSES/upstream/maux-man-BSD-LICENSE.txt`](LICENSES/upstream/maux-man-BSD-LICENSE.txt) | Carried by pinned `maux` `docs/man/` (156 `.1` files, `SOURCES.md`); shipped only when those manual pages are included; documentation lines are excluded from Domain A/B executable source scope by rule | **No** — upstream manual notices, not Wozix-new |
| `PDCLib` | Public-domain PDCLib lineage; local llvm-mos-sdk headers state `Copyright 2022 LLVM-MOS Project`, `Apache-2.0 WITH LLVM-exception`, and `Originally from the Public Domain C Library (PDCLib).` — no standalone PDCLib file cached/bundled | At `0d1f1f94`: 0 PDCLib source files; 7 textual references across 6 paths (`UPSTREAM.md:109`, `apps/maux/cstdio.c:216`, `docs/unix-handoff.md:46`, `ports/sbase/README.md:49`, patch `0007:2,4`, fixture blob `11bca2e2...:1287`); consumed only as lineage of LLVM-MOS SDK `stdio-full.c` in `MAUX_NOSTDIO=0` apps | **No** — no Wozix-new PDCLib code; no separately vendored files |
| `TSCrunch` | Apache-2.0; reviewed not vendored; no local license file cached | `https://github.com/tonysavon/TSCrunch` @ `16f7376d04c91b71477cd2159b4dedf0f1d8995c`; compression-ratio benchmark reference only; 0 shipped files | **No** — not shipped |
| `vrEmu6502` | MIT © 2022 Troy Schrapel — [`LICENSES/upstream/vrEmu6502-MIT.txt`](LICENSES/upstream/vrEmu6502-MIT.txt) | Vendored host harness `tools/vendor/vrEmu6502/` at `0d1f1f94`; host tooling excluded from shipping-OS scope; GPL Dormann tests excluded | **No** — upstream vendor code |
| `tnfsd` | MIT © 2010 The TNFS Developers — [`LICENSES/upstream/tnfsd-MIT.txt`](LICENSES/upstream/tnfsd-MIT.txt) | Build-time fetch @ `f32f49c6`; local bind patch `third_party/patches/tnfsd/`; not vendored | **No** — upstream + third-party patch |
| `ii-pix` | BSD-2-Clause © 2021 Kris Kennaway — [`LICENSES/upstream/ii-pix-BSD-2-Clause.txt`](LICENSES/upstream/ii-pix-BSD-2-Clause.txt) | Build-time fetch @ `f55e878b`; local lazy-import patch `third_party/patches/ii-pix/`; not vendored | **No** — upstream + third-party patch |
| `ProDOS` (Apple) | Proprietary Apple copyright; no open-source license file cached/bundled | Not in public tree or direct-boot Wozix `.hdv`; legacy ProDOS carrier images excluded | **No** — excluded |

## 2. Exact executable-byte lineage

### 2.1 Method

A real production direct kernel was built in a disposable clone at the pinned source snapshot using the production build recipe (`MAUXPLAY.SYSTEM`, its linked Merlin segments, and the ca65/LLVM-MOS-linked segments), and every byte was attributed by source:

- **Merlin32 listing attribution:** each emitted listing row is mapped by its recorded `Size` and `Address` fields (not by inline byte previews, which show only a small sample) to a unique `(source file, line)` pair. Rows are classified with a unified diff of modified lines between upstream `maux` v1.0 (`599db10`) and the effective patched tree. Non-Merlin ca65/LLVM-MOS segments are attributed at file level from linker maps/ELF section accounting; no per-byte guess is made.
- **Byte categories:** `original_maux_surviving` = bytes emitted from unchanged upstream `maux` v1.0 lines; `modified_maux` = bytes emitted from lines added or changed inside upstream files by Wozix's patch stack; `wozix_new` = bytes emitted from newly authored Wozix source files (including all non-Merlin VFS/init/LC/KEXT/a2boot code). Padding, fill, zero gaps, alignment, and container headers are reported separately and are **never** attributed to upstream or Wozix source.
- **Container accounting:** `maux.a2k` is an A2K1 version 4 image with a 512-byte header, 91,104-byte payload, and 1,056 bytes of 512-byte alignment padding, for 92,672 bytes total (10 segments; entry point `$A800`). The bootloader `a2boot` is separate from `maux.a2k`.

### 2.2 Merlin32-linked kernel listing

The linked Merlin32 listing contains 16,754 emitted rows carrying 40,255 source-emitted bytes; **0 bytes are unattributed**. (The stored segment files total 40,933 B because they include 678 B of fill/padding.)

| Byte category | Emitted bytes | Share | Emitted source lines | Source files |
|---|---:|---:|---:|---:|
| Original `maux` surviving | 28,785 | **71.51%** | 12,152 | 45 |
| Modified `maux` | 6,763 | 16.80% | 2,706 | 41 |
| Wozix-new | 4,707 | 11.69% | 1,896 | 12 |
| **Total** | **40,255** | **100.00%** | **16,754** | — |

Notes for zero-inflation precision:

- The 28,785 B / 71.51% figure is the exact surviving upstream share of the Merlin32-linked listing. The listing includes the flat resident kernel (`MAUXPLAY.SYSTEM`, 33,765 B: 25,311 surviving / 6,361 modified / 2,093 new), plus linked Merlin segments KSEG (3,072 B emitted/stored with 72 B fill), LSEG (2,048 B with 156 B fill), LSEG2 (1,024 B with 249 B fill), and CSEG (1,024 B with 201 B fill). The 823 B of CSEG emitted bytes are in the listing (and in the Wozix-new 4,707 B total) but **CSEG is not staged in the direct `maux.a2k`**.
- Emitted bytes count only Code/Data rows with a determinate size; comment, equivalence, empty, dum, and directive rows emit zero bytes. Emitted source lines are deduplicated `(path, line)` pairs; for these Merlin rows physical and non-blank SLOC are identical because only emitting lines are counted.

### 2.3 Complete direct-boot `maux.a2k` payload

`maux.a2k` (92,672 B on disk) has a 91,104 B payload made of ten segments: flat kernel, LSEG, LSEG2, direct residue/vectors, `__init`/VBOOT, KSEG, copy-in page, Bank-59 VFS (`b59.bin`, 43,816 B), Bank-1 Language Card island (`bank1.bin`, 3,021 B), and the 6-byte KEXT leaf gate (`kext.bin`). All linked non-Merlin source files are Wozix-new; no byte is attributed to upstream `maux` without a listing mapping.

| A2K payload category | Bytes | Share of 91,104 B payload |
|---|---:|---:|
| Original `maux` surviving | 28,785 | **31.60%** |
| Modified `maux` | 6,763 | **7.42%** |
| Wozix-new | 54,975 | **60.34%** |
| Padding/fill | 581 | 0.64% |
| **Total payload** | **91,104** | **100.00%** |

The Wozix-new payload bytes include 3,884 B of Merlin-staged new kernel code plus 51,091 B in newly authored non-Merlin segments (VRES, `__init`, copy-in page, VFS Bank 59, LC Bank 1, KEXT). The 581 B of in-image fill consists of 477 B Merlin fill plus 104 B non-Merlin fill (VRES 3, INIT 29, copy-in gap 67, VFS alignment 5). The container adds 512 B header + 1,056 B alignment padding = 1,568 B overhead; none of that is counted as source lineage.

**Bootloader:** `a2boot` is 9,123 B total (stage 1, 437 B; stage 2, 8,686 B) and is **100% Wozix-new**. It is not inside `maux.a2k`; it is stored separately on the boot volume (`/boot/a2boot`). `bye.bin` (3,037 B), alternate `stub*.bin` images, and the emitted `MAUXPLAY_CSEG` are likewise not linked into the production `maux.a2k`.

## 3. Exact shipping-OS source lineage

### 3.1 Scope and inclusion rules

The shipping-OS scope covers **only source that ships as the operating system or its firmware/gateware**, split into two domains:

- **Domain A — 65C02 guest OS:** Kernel, Filesystem, Drivers, Networking, SDK & Runtime, and Userland.
- **Domain B — host/coprocessor firmware and FPGA gateware:** WPU firmware, CoGS firmware, FPGA gateware, and other device firmware.

The audited universe contains **5,452 file records**: 1,446 entries in the effective patched `maux` tree (upstream `599db10` plus Wozix's patch stack, 0 deleted upstream files) plus 4,006 files in the Wozix source tree at the audit snapshot. Every record carries an explicit included/excluded decision. Tests and verification code, documentation, fixtures/data, build tooling, generated build output, host tooling/emulators, patch manuscripts, lab-internal records, and upstream tooling were excluded by rule. Result: **1,172 included files, 4,280 excluded files, 0 unclassified files**. Exclusions were not silent; 16 `ports/sbase` patch files were counted inside Domain A Userland as third-party imports before generic patch exclusion, 17 production RTL `.v/.sv` files were included while 16 `tb_*` testbenches were excluded, and generated artifacts such as a lookup-table include and compiled ROM binary were excluded rather than counted as authored source.

### 3.2 Domain totals

| Domain | Files | Physical lines | Non-blank SLOC | Bytes |
|---|---:|---:|---:|---:|
| Domain A — 65C02 guest OS | 1,052 | 330,444 | 314,716 | 11,230,227 |
| Domain B — firmware and gateware | 120 | 30,973 | 28,743 | 1,085,991 |
| **Shipping OS total** | **1,172** | **361,417** | **343,459** | **12,316,218** |

### 3.3 Domain A — 65C02 guest OS categories

| Category | Files | Share of files | Physical lines | Non-blank SLOC | Bytes | Share of bytes |
|---|---:|---:|---:|---:|---:|---:|
| Original `maux` unchanged | 296 | 28.14% | 118,038 | 114,540 | 4,053,330 | **36.09%** |
| Original `maux` modified | 109 | 10.36% | 53,988 | 52,212 | 2,123,542 | **18.91%** |
| Original `maux` replaced | 21 | 2.00% | 10,204 | 9,788 | 352,177 | **3.14%** |
| Wozix-newly authored | 610 | 57.98% | 144,713 | 134,787 | 4,613,662 | **41.08%** |
| Imported third-party | 16 | 1.52% | 3,501 | 3,389 | 87,516 | **0.78%** |
| **Total Domain A** | **1,052** | **100.00%** | **330,444** | **314,716** | **11,230,227** | **100.00%** |

The rounded headline (36.1% unchanged / 18.9% modified / 3.1% replaced / 41.1% Wozix-new / 0.8% third-party) is the byte share. The 16 imported files are the `ports/sbase` patches (MIT + public-domain hash code) counted in Userland; no other third-party source is folded into Domain A.

### 3.4 Domain A by subsystem

| Subsystem | Files | Physical lines | Non-blank SLOC | Bytes |
|---|---:|---:|---:|---:|
| Kernel | 141 | 43,763 | 42,288 | 1,726,699 |
| Filesystem | 53 | 12,461 | 11,715 | 392,726 |
| Drivers | 9 | 4,111 | 3,944 | 103,224 |
| Networking | 37 | 10,761 | 9,926 | 328,524 |
| SDK & Runtime | 200 | 40,692 | 38,682 | 1,316,986 |
| Userland | 612 | 218,656 | 208,161 | 7,362,068 |

The Filesystem, Drivers, and Networking subsystems are all Wozix-new under the classification rules; Kernel is 34.75% Wozix-new by file count, with 27 unchanged and 64 modified upstream files; Userland carries 228 unchanged and 40 modified upstream files plus 20 replaced upstream utilities and 308 Wozix-new files.

### 3.5 Domain B — firmware and gateware

| Category | Files | Share | Physical lines | Non-blank SLOC | Bytes | Share of bytes |
|---|---:|---:|---:|---:|---:|---:|
| Original `maux` unchanged/modified/replaced | 0 | 0.00% | 0 | 0 | 0 | 0.00% |
| Wozix-newly authored | 115 | 95.83% | 30,078 | 28,055 | 1,060,580 | **97.66%** |
| Imported third-party | 5 | 4.17% | 895 | 688 | 25,411 | **2.34%** |
| **Total Domain B** | **120** | **100.00%** | **30,973** | **28,743** | **1,085,991** | **100.00%** |

Domain B has no upstream `maux` files. Its 5 imported files are 3 A2Pico source files, `a2pico2.h`, and the `firmware/zcodec/zx02b.s` decoder (MIT/BSD-3 lineage), totaling 2.34% of Domain B bytes. Subsystem totals: WPU Firmware 72 files / 17,598 physical / 16,052 SLOC / 656,119 B; CoGS Firmware 12 / 2,155 / 1,972 / 76,942 B; FPGA Gateware 17 / 4,423 / 4,142 / 185,854 B; Other Device Firmware 19 / 6,797 / 6,577 / 167,076 B.

### 3.6 Broader source-tree context (for completeness)

The full counted lineage universe — including tests, documentation, build tooling, fixtures, and lab-internal files, but excluding the 173 patch manuscripts emitted separately — contains **5,279 files / 1,743,034 non-blank SLOC / 76,717,160 bytes**:

| Full-universe category | Files | Non-blank SLOC | Bytes |
|---|---:|---:|---:|
| Original `maux` unchanged | 1,256 | 330,578 | 15,375,135 |
| Original `maux` modified | 146 | 85,844 | 3,976,044 |
| Original `maux` replaced | 21 | 9,788 | 352,177 |
| Wozix-newly authored | 3,468 | 1,052,206 | 49,006,143 |
| Imported third-party | 74 | 73,737 | 3,465,170 |
| Lab-internal excluded from shipping OS | 314 | 190,881 | 4,542,491 |
| **Total counted universe** | **5,279** | **1,743,034** | **76,717,160** |

The shipping-OS tables above are the right numbers for questions about what runs on or with the system. The broader universe numbers explain the whole repository, including testing, documentation, and tooling; do not confuse the two scopes.

## 4. Counting definitions and methodology reconciliation

These definitions are used consistently in all lineage figures:

- **`physical_lines` (`raw_physical_lines`)** — `splitlines()` count on UTF-8 text (0 for an empty file). Includes blank, comment-only, and code-bearing lines. A trailing newline terminates the last line and does not add an empty line.
- **`blank_lines`** — lines where `line.strip() == ""`; excluded from non-blank SLOC.
- **`comment_lines`** — comment-only lines: non-blank lines whose first non-whitespace token matches a deterministic per-language prefix rule. This is a subset of non-blank SLOC, not code-bearing SLOC.
- **`nonblank_sloc`** — `raw_physical_lines - blank_lines` (the standard reported SLOC): comment-only lines + code-bearing lines. It is **not** physical lines and must not be reconciled directly against `git diff --numstat`.
- **`code_bearing_sloc`** — `nonblank_sloc - comment_lines`.
- **`diff_added` / `diff_deleted`** — `git diff --numstat` physical lines added/deleted; includes blank and comment lines and counts each modified line as one deletion plus one addition. Diff counts reconcile to raw physical lines only.
- **`bytes`** — authoritative `git ls-tree -l` blob size. Binary files are tracked separately and do not contribute source SLOC.
- **`executable_byte_category`** — for Merlin32 rows, surviving original / modified upstream / Wozix-new as defined above; padding/fill is explicit and never attributed to source.

The deterministic comment-only prefix rule:

| File type | Comment-only if the first non-whitespace token is |
|---|---|
| `.s`, `.S`, `.equ`, `.inc`, `.pla`, `.plh`, `.TXT` | `;` or `*` |
| `.py`, `.sh`, `.mk`, `Makefile` | `#` |
| `.c`, `.h`, `.v`, `.sv`, `.ld` | `//`, `/*`, `*`, or `*/` |
| `.cfg` | `;`, `#`, or `//` |
| `.wpuasm`, `.pio` | `;`, `//`, or `#` |
| `.1` (roff manpages) | `.\"`, `\"`, or `'\"` |
| `.md`, Markdown, `.txt` plain text | no comment-only syntax; comment-only = 0, so non-blank prose counts as code-bearing in this schema |

The rule is intentionally simple and reproducible; block comments are not parsed beyond lines beginning with `*`, `/*`, or `*/`. Category classification is patch-derived, not file-copy-derived: upstream maux files are followed through the effective patch stack, with 21 upstream paths classified as replaced (20 `src/bin/*.s` utilities plus `src/bootblock.s`), 146 upstream files modified, 1,256 unchanged, and 23 patch-added paths. Among the 146 modified upstream files, "150 upstream files changed" in a raw diff includes 4 paths later classified as replaced, leaving exactly 146 `original_maux_modified` files.

### Physical-line vs SLOC reconciliation for the 146 modified upstream files

| Quantity | Exact count | Definition |
|---|---:|---|
| Original raw physical lines | 86,187 | upstream `599db10` before patches |
| Diff added physical lines | 8,066 | `git diff --numstat`, includes blanks/comments and +1 side of modified lines |
| Diff deleted physical lines | 4,300 | `git diff --numstat`, includes blanks/comments and -1 side of modified lines |
| Post-patch raw physical lines | 89,953 | 86,187 + 8,066 - 4,300 |
| Before blank / comment / code | 4,029 / 28,953 / 53,205 | sums to 86,187 |
| After blank / comment / code | 4,109 / 30,413 / 55,431 | sums to 89,953 |
| After non-blank SLOC | 85,844 | 30,413 comment + 55,431 code |

`untouched_original_lines = 86,187 - 4,300 = 81,887` is a **physical-line** count (blank and comment lines included), not SLOC. The apparent 86,187-versus-85,844 difference is fully explained by 4,109 blank lines and the change in comment lines; the identities above are exact. By subsystem, the 146 modified files are Documentation & Build Tooling 27 files (31,247 raw), Kernel 65 (30,605), SDK 5 (2,635), Testing/Verification/Emulation 9 (4,609), and Userland 40 (20,857); after non-blank SLOC totals are 29,152 / 29,637 / 2,533 / 4,381 / 20,141 = 85,844.

## 5. Provenance and scope boundaries

- Source lineage is measured from pinned Git objects, not from file-copy similarity. It classifies the effective patched `maux` tree and Wozix source tree; it does not claim every Wozix file was copied from `maux`, nor hide Wozix-authored code inside an upstream percentage.
- Executable lineage covers the production direct kernel built from the pinned tree; non-Merlin segments are attributed at file level, and padding/fill is separate. It is not a line-by-line disassembly map for ca65/LLVM-MOS output.
- `maux` is MIT-licensed, but upstream includes non-MIT fixtures and reference documents. Wozix does **not** redistribute the upstream release disk, and the direct-boot `.hdv` excludes `VBLSET.SHK`, `SLOTSCAN.SHK`, `DEMOPROG.SDK`, and `XMASADV.SDK` (confirmed by image listing against the built recipe). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- Wozix-originated software is MIT-licensed and original Wozix documentation is CC-BY-4.0 (code examples remain MIT); `assets/wozix-rocky.png` and Wozix branding are excluded from MIT and CC-BY-4.0 and governed by [BRANDING.md](BRANDING.md) (`LicenseRef-Wozix-Branding`). Third-party components keep their own licenses and notices. AI-assisted development is disclosed transparently; Wozix grants licenses only for rights it actually holds, does not manufacture authorship claims, does not represent AI agents as legal copyright holders, and does not assert that every generated line is independently copyrightable. Authentic commit metadata is preserved subject to privacy and publication gates. See [LICENSING.md](LICENSING.md), [CONTRIBUTING.md](CONTRIBUTING.md), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
