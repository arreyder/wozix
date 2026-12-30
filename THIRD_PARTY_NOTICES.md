# Third-Party Notices and Provenance

> ## Root licensing and branding status
>
> Wozix-originated **software** is licensed under the standard, unmodified **MIT License** (`LICENSE`, canonical template `LICENSES/MIT.txt`; copyright `Copyright (c) 2026 Christopher Rhodes and Wozix contributors`). Wozix-originated **documentation** is licensed under **CC-BY-4.0** (`LICENSING.md`, legal code `LICENSES/CC-BY-4.0.txt`); code examples in documentation remain MIT unless explicitly noted otherwise. This supersedes the earlier pre-policy placeholder status; third-party components below retain their own licenses untouched.
>
> **Branding:** `assets/wozix-rocky.png` and Wozix logos, wordmarks, original branding artwork, and official project identity assets are excluded from MIT and CC-BY-4.0. They are mapped to `LicenseRef-Wozix-Branding` and governed by the friendly community-use policy in `BRANDING.md`. The existing public repository's original winged-WZ/Rocky composite artwork is the owner's project artwork with no recorded third-party assets; preserve the published file byte-for-byte, do not relicense it under MIT or CC-BY-4.0, and follow `BRANDING.md` for allowed community use and uses requiring separate permission.
>
> **AI-assisted development:** Wozix is developed with AI-assisted engineering tools alongside human review and direction. The project grants licenses only for rights it actually holds; it does not manufacture authorship claims, does not represent AI agents as legal copyright holders, and does not assert that every generated line is independently copyrightable. Authentic commit metadata is preserved subject to privacy and publication gates. See `LICENSING.md` and `CONTRIBUTING.md`.
>
> **Third-party documentation paths:** `third_party/README.md` and `third_party/decoders/README.md` are Wozix-authored explanatory documentation (CC-BY-4.0) describing third-party components; all third-party notices below remain in force for their respective components.

This file records known third-party origins, licenses, modifications, and redistribution boundaries for the public Wozix source subset. It is based on the licensing and clearance audit of the source, binary, and browser channels. Where an upstream license file exists in this tree, that file controls; where a dependency is fetched at build time and not vendored, its upstream license applies to the fetched copy. Verbatim upstream license texts preserved from pinned local sources/caches are collected under [`LICENSES/upstream/`](LICENSES/upstream/); they remain under their own upstream licenses and are not relicensed under Wozix MIT or CC-BY-4.0. This is not legal advice; obtain owner/legal review before publication.

## 1. Core lineage and upstream projects

### `maux` — MIT (© 2026 Matt Jenkins)

- **Upstream:** `https://github.com/maux-os/maux` — **MIT**, © 2026 Matt Jenkins.
- **Pinned baseline:** v1.0 tag `599db109a251b7e774198aaeadbb632b77592975`, released 2026-11-02.
- **Verbatim license:** [`LICENSES/upstream/maux-MIT.txt`](LICENSES/upstream/maux-MIT.txt) (copied verbatim from pinned `third_party/src/maux/LICENSE` @ `599db109a251b7e774198aaeadbb632b77592975`).
- **Provenance caveat:** the upstream release `MANIFEST.json` names commit `497b85b`, which is not present in the public repository's flattened six-commit history. The public `v1.0` tag reproduces the release image bytes. This caveat is published so provenance can be audited.
- **Use and modifications:** Wozix uses `maux` as its upstream operating-system foundation and applies local modifications in `third_party/patches/maux/`, `os/maux/direct/kernel/`, `os/maux/direct/vfs/`, and `os/maux/vfs/b59-patches/`. Wozix direct-boot code and native userland additions are separate Wozix-originated works licensed under the MIT License; patched `maux` portions remain subject to the upstream MIT notice.
- **Build-time fetch only:** the upstream `maux` tree and release disk are fetched at build time, not vendored into the public Wozix source tree. Retain maux's upstream `LICENSE` and copyright notice with any patched `maux` source or binary distribution.

**Explicit non-MIT fixture carve-out:** the upstream `maux` project is MIT-licensed as a whole, but its repository contains individual files with separate or missing terms that are **not** MIT. These include `fixtures/gem/XMASADV.SDK` (no recorded terms), `fixtures/asimov/VBLSET.SHK` (Doug Reeder; "free for non-commercial purposes"), `fixtures/gem/DEMOPROG.SDK` (Follett 1986; free distribution encouraged, separate terms), `fixtures/asimov/SLOTSCAN.SHK` (no recorded terms), `fixtures/shrinkit34.shk` (no recorded terms/provenance), and `docs/ftn/refs/ProDOS.File.Types.v2.0.txt` (Jon Relay 1999; separate terms). **Do not ship the upstream `maux-1.0.po` release/full disk or redistribute these fixtures without permission.** Wozix's public direct-boot `.hdv` recipe imports only `/bin`, `/etc`, and `/usr` from the patched build and explicitly excludes `VBLSET.SHK`, `SLOTSCAN.SHK`, `DEMOPROG.SDK`, and `XMASADV.SDK` (verified by listing the built image: 0 matches). The legacy bootable `play.po` recipe uses a fetched ProDOS 8 carrier and is not a public artifact; the direct-boot `.hdv` is ProDOS-free and fixture-free.

### `PLASMA` — MIT (David Schmenk)

- **Author:** David Schmenk and contributors.
- **Upstream:** `https://github.com/dschmenk/PLASMA` lineage; `maux` pins the maintained `https://github.com/emdeejay/PLASMA.git` fork at commit `1b4d711ad07a75cd615b020a23affc8f30d9ea80` (`dependencies.lock.json`).
- **License:** MIT, Copyright (c) 2010-2022 David Schmenk. Verbatim: [`LICENSES/upstream/PLASMA-MIT.txt`](LICENSES/upstream/PLASMA-MIT.txt), reproduced from the `LICENSE.md` quotation in pinned `maux` `docs/man/licenses.1`; no separate PLASMA checkout is cached locally, and no other vendored license file is bundled.
- **Use:** PLASMA language/compiler/runtime tools are part of the `maux` toolchain lineage and userland build; retain the upstream copyright and MIT notice.

### `Merlin-8` — Public Domain (Glen Bredon); `Merlin32` — build-time host tool

- **Merlin-8 author/license:** Glen Bredon; public domain. 6502 assembly/REL format lineage inherited through `maux`.
- **Merlin32 build-time tool:** Wozix builds use the compatible `merlin32` cross-assembler v1.1.10 fetched from pinned `https://github.com/lscharen/merlin32/archive/refs/tags/v1.1.10.tar.gz` (SHA-256 `79e184ff8123cb406c09cef9ea04a5d9ea3a81dad324040e4b8a8eb04bac0b9a` in `os/maux/build.sh`). The pinned tarball contains no standalone `LICENSE`/`COPYING` file and no explicit license identifier or copyright notice; its source headers identify `Auteur : Olivier ZARDINI  *  Brutal Deluxe Software  *  Janv 2011`. It is a host build-time tool and is not vendored in the public tree, so no verbatim license file is bundled locally; retain upstream notices when redistributing the tool.

### 4.3BSD / Caldera manual-page notices

- Upstream `maux` manual pages and reference documentation carry **4.3BSD-Reno / 4.4BSD Berkeley** notices and **Caldera Ancient UNIX** notices and source provenance (`docs/man/SOURCES.md`, `docs/man/BSD-LICENSE`, `docs/man/CALDERA-LICENSE` in pinned upstream `maux` `599db10`, which has 156 `.1` files under `docs/man/`).
- **Verbatim license texts:** [`LICENSES/upstream/maux-man-BSD-LICENSE.txt`](LICENSES/upstream/maux-man-BSD-LICENSE.txt) (4.3BSD-Reno `ex`/`tip`/`reset` and 4.4BSD `vi`) and [`LICENSES/upstream/maux-man-CALDERA-LICENSE.txt`](LICENSES/upstream/maux-man-CALDERA-LICENSE.txt) (Caldera Ancient UNIX grant), copied verbatim from pinned `maux` `docs/man/`.
- **Use:** When a Wozix image or source distribution includes those manual pages, retain the upstream `BSD-LICENSE`, `CALDERA-LICENSE`, `SOURCES.md`, and attribution notices, including the acknowledgements "This product includes software developed or owned by Caldera International, Inc." and "This product includes software developed by the University of California, Berkeley and its contributors." Do not strip individual man-page notices. These manual pages are not Wozix-new and are outside Domain A/B executable lineage accounting (documentation is excluded by rule).

### `sbase` — MIT + Public Domain (hash code)

- **Upstream:** `https://git.suckless.org/sbase` — **MIT** (sbase `LICENSE`); the hash implementations in `libutil/{md5,sha1,sha256,sha512}.c` are public domain per their file headers.
- **Pinned commit:** `c546c3a5724c81cee9a11d816a38ccdf17472129` (pinned in `scripts/fetch-ports.sh`); the pristine tree is fetched at build time into git-ignored `third_party/src/sbase`, patched in a build copy, and never modified in place.
- **Shipped utilities (19):** `sha256sum`, `sha1sum`, `md5sum`, `sha512sum`, `yes`, `rev`, `sponge`, `printenv`, `which`, `mktemp`, `cols`, `test`, `unlink`, `grep`, `sort`, `wc`, `cut`, `paste`, `tail`.
- **Linked libutil members (22):** `crypt`, `eprintf`, `fshut`, `md5`, `sha1`, `sha256`, `sha512`, `ealloc`, `strlcpy`, `strlcat`, `reallocarray`, `concat`, `getlines`, `linecmp`, `parseoffset`, `strsep`, `strtonum`, `unescape`, `writeall`, `strcasestr`, `eregcomp`, `memmem`. **libutf members (6):** `fgetrune`, `fputrune`, `rune`, `utf`, `utftorunestr`, `runetype`. Every port links `libutil.a`; only referenced archive members are pulled (plus shared `arg.h`).
- **Wozix patches (16 files, `ports/sbase/patches/0001..0015`; duplicate 0008 numbering preserved at base `0d1f1f94`):** `0001-crypt-name-stdin-like-GNU.patch`, `0002-sha256-byte-rotations-unrolled-rounds.patch`, `0003-maux-binary-stdin.patch`, `0004-which-use-path-stat.patch`, `0005-utf-int32-rune.patch`, `0006-rev-fix-utf8-point.patch`, `0007-fshut-no-fflush-on-input.patch`, `0008-maux-grep-sort-text-decode.patch`, `0008-sha256sum-cogs-hash-fallback.patch`, `0009-sha256sum-wpu-offload-env-gate.patch`, `0010-sha256sum-full-hash-frame-offload-trace.patch`, `0011-tail-cat-maux-conformance.patch`, `0012-sha256sum-slot1-wpu-stream.patch`, `0013-maux-wc-cut-paste-raw-io.patch`, `0014-sha256sum-check-no-heap.patch`, `0015-sha256sum-binary-stdin.patch`. These 16 files are Wozix modifications counted in third-party/ports (`87,516 B`, `3,501` lines, `3,389` nonblank SLOC), **never** in Wozix-new totals.
- **Pinned source stats @ `c546c3a5`:** 48 files, 96,032 B, 4,466 physical lines, 3,928 nonblank SLOC — 19 utility sources (45,422 B / 2,340 lines / 2,055 nonblank SLOC) plus 29 shared libutil/libutf files including `arg.h` (50,610 B / 2,126 lines / 1,873 nonblank SLOC). Fetched at build time; never vendored as Wozix source and never counted as Wozix-new.
- **Verbatim license:** [`LICENSES/upstream/sbase-MIT.txt`](LICENSES/upstream/sbase-MIT.txt) (SHA-256 `eb0b719b3327af6c4b480cd21f7944e944a5ddf571c04572eb8d025f52e056c6`).
- **Public-domain hash-code headers:** `libutil/md5.c` (`/* public domain md5 implementation based on rfc1321 and libtomcrypt */`), `libutil/sha1.c` (`/* public domain sha1 implementation based on rfc3174 and libtomcrypt */`), `libutil/sha256.c` (`/* public domain sha256 implementation based on fips180-3 */`), and `libutil/sha512.c` (`/* public domain sha256 implementation based on fips180-3 */`, upstream header spelling preserved verbatim). Quoted together in [`LICENSES/upstream/sbase-hash-public-domain-headers.txt`](LICENSES/upstream/sbase-hash-public-domain-headers.txt). This does not remove the MIT duty for the rest of sbase.
- **Use:** sbase utilities are ported/built as Wozix binaries with local modifications. Retain the MIT license text and public-domain hash-code notice with source/binary distributions, and state that files were modified for the Wozix/maux environment.

**Full verbatim sbase MIT LICENSE (including Connor Lane Smith, Dimitris Papastamos, Laslo Hunhold, and all 37 contributors):**

```text
MIT License

© 2011 Connor Lane Smith <cls@lubutu.com>
© 2011-2016 Dimitris Papastamos <sin@2f30.org>
© 2014-2016 Laslo Hunhold <dev@frign.de>

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.

Authors/contributors include:

© 2011 Kamil Cholewiński <harry666t@gmail.com>
© 2011 Rob Pilling <robpilling@gmail.com>
© 2011 Hiltjo Posthuma <hiltjo@codemadness.org>
© 2011 pancake <pancake@youterm.com>
© 2011 Random832 <random832@fastmail.us>
© 2012 William Haddon <william@haddonthethird.net>
© 2012 Kurt H. Maier <khm@sciops.net>
© 2012 Christoph Lohmann <20h@r-36.net>
© 2012 David Galos <galosd83@students.rowan.edu>
© 2012 Robert Ransom <rransom.8774@gmail.com>
© 2013 Jakob Kramer <jakob.kramer@gmx.de>
© 2013 Anselm R Garbe <anselm@garbe.us>
© 2013 Truls Becken <truls.becken@gmail.com>
© 2013 dsp <dsp@2f30.org>
© 2013 Markus Teich <markus.teich@stusta.mhn.de>
© 2013 Jesse Ogle <jesse.p.ogle@gmail.com>
© 2013 Lorenzo Cogotti <miciamail@hotmail.it>
© 2013 Federico G. Benavento <benavento@gmail.com>
© 2013 Roberto E. Vargas Caballero <k0ga@shike2.com>
© 2013 Christian Hesse <mail@eworm.de>
© 2013 Markus Wichmann <nullplan@gmx.net>
© 2014 Silvan Jegen <s.jegen@gmail.com>
© 2014 Daniel Bainton <dpb@driftaway.org>
© 2014 Tuukka Kataja <stuge@xor.fi>
© 2014 Jeffrey Picard <jeff@jeffreypicard.com>
© 2014 Evan Gates <evan.gates@gmail.com>
© 2014 Michael Forney <mforney@mforney.org>
© 2014 Ari Malinen <ari.malinen@gmail.com>
© 2014 Brandon Mulcahy <brandon@jangler.info>
© 2014 Adria Garriga <rhaps0dy@installgentoo.com>
© 2014-2015 Greg Reagle <greg.reagle@umbc.edu>
© 2015 Tai Chi Minh Ralph Eastwood <tcmreastwood@gmail.com>
© 2015 Quentin Rameau <quinq@fifth.space>
© 2015 Dionysis Grigoropoulos <info@erethon.com>
© 2015 Wolfgang Corcoran-Mathe <wcm@sigwinch.xyz>
© 2016 Mattias Andrée <m@maandree.se>
© 2016 Eivind Uggedal <eivind@uggedal.com>
```

### `LLVM-MOS` — Apache-2.0 WITH LLVM-exception

- **Upstream:** `https://github.com/llvm-mos/llvm-mos-sdk` and `llvm-mos`.
- **License:** Apache License 2.0 **with LLVM Exceptions**.
- **Pinned inputs:** SDK `v23.4.0` (SHA-256 `0b1dbc8a2b15db88a1a400a687ea24cf1a38548c5ba9fdd61a473e4580ba00c1` in `toolchains/versions.lock`); repaired compiler base `a40207a371b60ff787ece46817d9c0f62eada719` with local CmpZero repair patch in `third_party/patches/llvm-mos/`. The response-file compiler repair is built by `scripts/build-llvm-mos-repaired.sh`.
- **Verbatim license/NOTICE:** [`LICENSES/upstream/LLVM-MOS-Apache-2.0-LLVM-exception.txt`](LICENSES/upstream/LLVM-MOS-Apache-2.0-LLVM-exception.txt) and [`LICENSES/upstream/LLVM-MOS-NOTICE.txt`](LICENSES/upstream/LLVM-MOS-NOTICE.txt), copied from the local pinned LLVM-MOS compiler source tree (`build/compiler-repair/llvm-project`). The SDK `v23.4.0` tarball omits a standalone LICENSE file; its installed headers reference the `llvm-mos-sdk` LICENSE and carry `Copyright 2022 LLVM-MOS Project` / `Licensed under the Apache License, Version 2.0 with LLVM Exceptions`.
- **Use:** Wozix C binaries and VFS/userland segments link LLVM-MOS CRT/libc runtime and use its toolchains. Retain the Apache-2.0 license, LLVM exception notice, and upstream NOTICE when redistributing derived binaries; modifications to the compiler are documented in the local patch stack and must not be represented as upstream changes without separate authorization.
- **Related C library findings:** upstream LLVM-MOS stdio discrepancies were reproduced locally; workarounds are in Wozix SDK code. Do not imply upstream endorsement.

### `cc65` — zlib license

- **Upstream:** `https://github.com/cc65/cc65`.
- **License:** zlib. Verbatim: [`LICENSES/upstream/cc65-Zlib.txt`](LICENSES/upstream/cc65-Zlib.txt) (copied from pinned `toolchains/.src/cc65/LICENSE`).
- **Pinned input:** commit `2fa92f96007ef62a6b1a3d09a582f8330413e895` in `toolchains/versions.lock`; fetched/built at build time, not vendored.
- **Use:** cc65 assembler/linker/compiler and `maux` SDK libraries build parts of Wozix; retain the zlib license notice and mark modified outputs appropriately.

### Raspberry Pi `pico-sdk` — BSD-3-Clause

- **Upstream:** Raspberry Pi Pico SDK 2.1.1 (`https://github.com/raspberrypi/pico-sdk`; local pinned checkout `tools/pico-sdk-2.1.1`, `PICO_SDK_VERSION_STRING=2.1.1`, HEAD `bddd20f928ce76142793bef434d4f75f4af6e433`; see `toolchains/versions.lock` / `firmware/*/Makefile`).
- **License:** BSD-3-Clause, Copyright 2020 (c) 2020 Raspberry Pi (Trading) Ltd. Verbatim: [`LICENSES/upstream/pico-sdk-BSD-3-Clause.txt`](LICENSES/upstream/pico-sdk-BSD-3-Clause.txt).
- **Use:** build-time SDK for RP2350 WPU, graphics, and Open CoGS firmware; not vendored in the public tree (checkout supplied via `PICO_SDK_PATH`). Retain the BSD-3-Clause copyright/license notice with firmware binaries/source distributions that link or vendor SDK code.

### `tinyusb` — MIT (bundled via `pico-sdk`)

- **Upstream:** `https://github.com/hathach/tinyusb` (tinyusb.org), bundled as the `lib/tinyusb` submodule of pinned `pico-sdk` 2.1.1 at commit `86ad6e56c1700e85f1c5678607a762cfe3aa2f47`.
- **License:** MIT, Copyright (c) 2018 hathach (tinyusb.org). Verbatim: [`LICENSES/upstream/tinyusb-MIT.txt`](LICENSES/upstream/tinyusb-MIT.txt).
- **Use:** RP2350 firmware with the default `WPU_PICO_USB_STDIO ?= ON` links pico-sdk/tinyusb USB stdio code. `tinyusb` is a build-time SDK submodule, not vendored in the public Wozix source tree, and is never counted as Wozix-new.

### `a2pico` — MIT + BSD-3-Clause headers/template

- **Upstream:** A2Pico project (`a2pico` PIO library and board/notice headers).
- **License:** MIT for A2Pico code, Copyright (c) 2022 Oliver Schmidt (https://a2retro.de/); BSD-3-Clause for Raspberry Pi Pico SDK template headers retained in the vendored subset (`firmware/wpu-rp2350/pico/vendor/a2pico/` with its in-tree `LICENSE`).
- **Verbatim license:** [`LICENSES/upstream/a2pico-MIT.txt`](LICENSES/upstream/a2pico-MIT.txt) (copied from pinned `firmware/wpu-rp2350/pico/vendor/a2pico/LICENSE` @ `0d1f1f94`).
- **Use:** A2Pico2 SmartPort/WPU firmware path. Retain the in-tree license file and attribution; the local Slot-1 WPU overlay is experimental and modifies integration code, not upstream authorship.

### `a2fpga_core` — layered MIT + GPL-3.0 / GPL-2.0-or-later

- **Upstream:** `a2fpga_core` FPGA core ecosystem used by the A2FPGA Multicard path.
- **License/obligations:** layered licenses include MIT plus GPL-3.0 and GPL-2.0-or-later components. Wozix FPGA sources/patches integrating or synthesizing with that core are subject to those upstream terms. **No `.fs` bitstream is distributed** here; Gowin EDA/IP bitstream redistribution terms are also unresolved. Before distributing any synthesized bitstream, clear Gowin terms and provide required GPL source/notices and MIT attributions. Source/RTL users must review upstream a2fpga_core notices.

### `vrEmu6502` — MIT core; GPL-3.0-or-later Dormann tests excluded

- **Upstream:** `https://github.com/visrealm/vrEmu6502` — cycle-accurate 65C02 emulator core and harness; pinned upstream revision `aae98cb14386d832cb7357c99626520b6590bc24` as recorded in `tools/vendor/vrEmu6502/README.md` (vendored via integration base `0d1f1f94`, with the lab-local `A2-4027` initialization fix documented in that README).
- **License:** MIT, Copyright (c) 2022 Troy Schrapel (`tools/vendor/vrEmu6502/LICENSE` in-tree; verbatim copy at [`LICENSES/upstream/vrEmu6502-MIT.txt`](LICENSES/upstream/vrEmu6502-MIT.txt)); public-domain Bruce Clark decimal tests are included in the upstream project's test lineage.
- **Excluded GPL material:** `vrEmu6502/test/programs/**` contains **GNU GPL-3.0-or-later** Klaus Dormann 6502/65C02 functional/opcode test programs (sources and generated artifacts). The public Wozix tree/history intentionally excludes all of those files. Do not redistribute them unless you comply with GPL-3.0-or-later (including complete corresponding source and license text) or obtain separate permission; fetching them at build time as user-supplied test input is the documented boundary.
- **Notice action:** the pinned upstream revision `aae98cb14386d832cb7357c99626520b6590bc24` and the local `A2-4027` modification are recorded in `tools/vendor/vrEmu6502/README.md` and in this notice; retain the upstream MIT notice with the core/harness.

### `CiderPress II` — Apache-2.0 code/sample; CC BY-SA 4.0 documentation/images

- **Upstream:** CiderPress II file-format tool/documentation (`https://ciderpress2.com/`; upstream README references CiderPress II v1.0; the four-file documentation/config subset `tools/vendor/cp2/` is vendored via integration base `0d1f1f94` and no separate upstream Git commit SHA is recorded in the local subset).
- **License:** code/sample material is Apache-2.0 (`LegalStuff.txt`); documentation and images are **CC BY-SA 4.0** per the upstream README. Verbatim notices/licenses: [`LICENSES/upstream/CiderPress-II-LegalStuff.txt`](LICENSES/upstream/CiderPress-II-LegalStuff.txt) (copied from `tools/vendor/cp2/LegalStuff.txt`) and [`LICENSES/upstream/CiderPress-II-CC-BY-SA-4.0.txt`](LICENSES/upstream/CiderPress-II-CC-BY-SA-4.0.txt) (official CC BY-SA 4.0 legal code); `README.md` and `Manual-cp2.md` retain CC-BY-SA-4.0 attribution.
- **Use:** any vendored CiderPress II documentation in Wozix retains attribution and the appropriate CC BY-SA 4.0 notice and legal-code copy; do not relicense documentation/images as Apache-2.0. Images are excluded from the public tree; the vendored documentation subset is unmodified from the integration base.

### `lzsa` — zlib (with CC0 `matchfinder.c` note)

- **Upstream:** `https://github.com/emmanuel-marty/lzsa` (`asm/6502`), Emmanuel Marty and Peter Ferrie, pinned commit `15ee2dfe118eeb8f7683ca44f64821c3a61ca1e5` (`third_party/decoders/README.md`).
- **License:** zlib, Copyright (c) 2019 Emmanuel Marty; in-tree `third_party/decoders/lzsa/LICENSE` and `LICENSE.zlib.md` retained. Verbatim: [`LICENSES/upstream/lzsa-Zlib.txt`](LICENSES/upstream/lzsa-Zlib.txt) and [`LICENSES/upstream/lzsa-LICENSE.txt`](LICENSES/upstream/lzsa-LICENSE.txt); the upstream LICENSE pointer notes `src/matchfinder.c` is CC0 (`LICENSE.CC0.md` is not present in the pinned local decoder subset).
- **Use:** clean-room decoder benchmark lineage; retain license notices; generated ca65 versions are marked altered per zlib clause 2.

### `zx02` / `ZX0` — MIT + BSD-3-Clause

- **Upstream:** `https://github.com/dmsc/zx02` (`6502`), DMSC, pinned commit `7ffa0e782c9f5718a8d77ba021c6babc78c7fe19`; format derived from ZX0 by Einar Saukas.
- **License:** `zx02` MIT, Copyright (c) 2020 Daniel Serpell (`third_party/decoders/zx02/LICENSE`), plus ZX0 by **Einar Saukas** under BSD-3-Clause, Copyright (c) 2021 Einar Saukas (`LICENSE.zx0` retained). Verbatim: [`LICENSES/upstream/zx02-MIT.txt`](LICENSES/upstream/zx02-MIT.txt) and [`LICENSES/upstream/zx02-BSD-3-Clause.txt`](LICENSES/upstream/zx02-BSD-3-Clause.txt).
- **Use:** Wozix's ZX02 decoder derivation and `firmware/zcodec` retain both MIT and BSD-3-Clause attributions; record upstream pin/revision for the derivation in final NOTICE.

### `PDCLib` — upstream C-library lineage inside LLVM-MOS SDK (not separately vendored)

- **Exact finding at `0d1f1f94`:** `git grep -i pdclib 0d1f1f94` returns 7 lines across 6 paths: `UPSTREAM.md:109`, `apps/maux/cstdio.c:216`, `docs/unix-handoff.md:46`, `ports/sbase/README.md:49`, `ports/sbase/patches/0007-fshut-no-fflush-on-input.patch:2,4`, and `tests/ephyra/fixtures/pinned_blobs/11bca2e26db5b1f0232b452e2a58188c5cc8d9e8e9ad4f4fce5391fe8a632de3:1287`. No PDCLib source file, vendored tree, or standalone PDCLib license file exists in the tracked tree.
- **Lineage/use:** PDCLib is the upstream C-library lineage of LLVM-MOS SDK `mos-platform/common/c/stdio-full.c` and related headers (linked by `MAUX_NOSTDIO=0` apps). Local pinned llvm-mos-sdk headers state verbatim: `// Originally from the Public Domain C Library (PDCLib).` and `// Copyright 2022 LLVM-MOS Project`, `// Licensed under the Apache License, Version 2.0 with LLVM Exceptions.`, `// See https://github.com/llvm-mos/llvm-mos-sdk/blob/main/LICENSE for license information.` PDCLib behavior motivates `ports/sbase/patches/0007-fshut-no-fflush-on-input.patch` and the L1/L2/L4 entries in `UPSTREAM.md`.
- **Why no vendored PDCLib file:** Wozix does not vendor or separately adapt PDCLib at `0d1f1f94`; it consumes the build-time pinned LLVM-MOS SDK (`v23.4.0`, release `327de90` per `UPSTREAM.md`, tarball pinned in `toolchains/versions.lock`). The only pinned upstream URL/license text applicable locally is `https://github.com/llvm-mos/llvm-mos-sdk` under `Apache-2.0 WITH LLVM-exception`, captured in [`LICENSES/upstream/LLVM-MOS-Apache-2.0-LLVM-exception.txt`](LICENSES/upstream/LLVM-MOS-Apache-2.0-LLVM-exception.txt) and `LLVM-MOS-NOTICE.txt`. No standalone PDCLib source or license file is cached locally, so none is fabricated or bundled.

### `TSCrunch` — Apache-2.0 (reviewed, not vendored or shipped)

- **Upstream:** `https://github.com/tonysavon/TSCrunch` at commit `16f7376d04c91b71477cd2159b4dedf0f1d8995c` (`third_party/decoders/README.md`).
- **Disposition:** Apache-2.0; reviewed only for compression-ratio benchmarking with its C encoder. Its decoder is KickAssembler source and is not vendored, linked, or shipped in the public tree or OS image. No license file or copyright notice is cached locally in the pinned decoder subset, so no file is fabricated or bundled here.

## 2. Other fetched build/test dependencies

| Component | Upstream license / terms | Pinned revision / use | Public-tree boundary |
|---|---|---|---|
| `AppleCommander` `acx` | GPL-2.0 | `https://github.com/AppleCommander/AppleCommander/releases/download/15.2/acx-linux-amd64-15.2`, SHA-256 pinned in `toolchains/versions.lock`; host disk-image tool | Fetched at build time; not vendored. No standalone license file is cached locally; GPL-2.0 obligations apply to `acx` itself if redistributed; do not bundle it into Wozix binaries without compliance review. |
| `tnfsd` (FujiNetWIFI fork) | MIT | commit `f32f49c65a90be4fdeeb920128b3513a9ed29f91`; local bind-address patch `third_party/patches/tnfsd/` | Fetched/built at build time; include MIT notice and modification note. |
| `ii-pix` | BSD-2-Clause | commit `f55e878b8eb2643d040c683110e263074f0c8ab6`; local lazy-import patch `third_party/patches/ii-pix/` | Fetched into a local venv at build time; include BSD-2-Clause text and modification note if distributed. |
| `merlin32` | Upstream terms: pinned `https://github.com/lscharen/merlin32/archive/refs/tags/v1.1.10.tar.gz` tarball contains no standalone license file or explicit license identifier/copyright notice; source header reads `Auteur : Olivier ZARDINI  *  Brutal Deluxe Software  *  Janv 2011` | v1.1.10 tarball SHA-256 `79e184ff8123cb406c09cef9ea04a5d9ea3a81dad324040e4b8a8eb04bac0b9a` pinned in `os/maux/build.sh`; host assembler | Fetched/built at build time; not vendored; no license file cached locally so none fabricated/bundled; retain upstream notices. |
| `ACME` cross-assembler | GPL-2.0-or-later; pinned source header states `Copyright (C) 1998-2020 Marco Baye` and GNU General Public License v2 or later | `https://svn.code.sf.net/p/acme-crossass/code-0/!svn/bc/266/trunk/src`, SourceForge SVN r266 (`0.97 "Zem"`), source hash `bbfcf087ea9196637d70e0c3085abc5150880c038f3271213ce8c703bdccea5e` pinned in `os/maux/build.sh`; cached source header at `toolchains/.src/acme-0.97/acme.c` | Fetched/built at build time; not vendored; no standalone GPL license file cached locally so none bundled; retain upstream notices. |
| `tinyusb` | MIT, Copyright (c) 2018 hathach (tinyusb.org); verbatim [`LICENSES/upstream/tinyusb-MIT.txt`](LICENSES/upstream/tinyusb-MIT.txt) | Bundled via pinned `pico-sdk` 2.1.1 `lib/tinyusb` @ `86ad6e56c1700e85f1c5678607a762cfe3aa2f47`; linked by RP2350 firmware USB stdio (`WPU_PICO_USB_STDIO ?= ON`) | Build-time SDK submodule; not vendored in public tree; never Wozix-new. |
| `PDCLib` | Public-domain PDCLib lineage; LLVM-MOS SDK derived headers declare `Copyright 2022 LLVM-MOS Project` / `Apache-2.0 WITH LLVM-exception` and `Originally from the Public Domain C Library (PDCLib).` | Lineage of `llvm-mos-sdk` `mos-platform/common/c/stdio-full.c` (linked by `MAUX_NOSTDIO=0` apps); referenced in `UPSTREAM.md` and sbase patch `0007` | Not separately vendored/fetched at `0d1f1f94`; no standalone PDCLib source/license file cached locally, so none bundled; see §1. |
| `TSCrunch` | Apache-2.0; no license file/copyright notice cached locally | `https://github.com/tonysavon/TSCrunch` @ `16f7376d04c91b71477cd2159b4dedf0f1d8995c`; reviewed compression-ratio input only | Not vendored, linked, or shipped; no file fabricated/bundled; see §1. |
| Go toolchain / `go.mod` modules | Go BSD-3-Clause; module licenses per `go.mod`/`go.sum` (e.g., `go-serial` BSD-3-Clause; Go MCP SDK per upstream) | Host tools/tests in `cmd/`, `internal/`, `tools/` | Review module licenses and NOTICE obligations before distributing host binaries. Dropped lab-only MCP/tooling paths are not part of the public subset. |
| `MAME` | GPL-2.0-or-later (mostly BSD-3 components) | Optional emulator (historical baseline 0.285), not vendored | Install separately; no MAME code or E9 patch is in the public tree; GPL obligations apply to any MAME distribution you make. |
| `yosys` / `nextpnr-himbaechel-gowin` / Gowin EDA | Respective open-source/Gowin terms | Optional FPGA host tests/toolchains | Not vendored; no Gowin bitstream/EULA material redistributed; `.fs` publication blocked pending terms. |

## 3. Material explicitly excluded from the public tree

The public source subset and curated history exclude material whose redistribution terms are unresolved or prohibited:

- **Apple IIe System/Video/Keyboard/controller ROMs** and any Apple ROM bytes: proprietary; user-supplied only. The repository carries only a documentation manifest (`roms/README.md`, `roms/manifest.json`), no ROM data.
- **ProDOS 8 2.4.3 disk image / ProDOS carrier:** proprietary Apple copyright / distributed by its maintainer without an open-source redistribution license; fetched/user-supplied only. No ProDOS license file is cached locally or bundled in `LICENSES/upstream/` (there is no open-source license text to copy). The direct-boot Wozix `.hdv` does not contain ProDOS code; do not publish legacy `play.po` or `ProDOS_2_4_3.po`.
- **`TSCrunch`:** reviewed for compression-ratio benchmarking only (Apache-2.0, `https://github.com/tonysavon/TSCrunch` @ `16f7376d04c91b71477cd2159b4dedf0f1d8995c`); not vendored, linked, or shipped; no local license file cached.
- **A2osX 0.95 image/source:** GPL v2 with unresolved provenance/image terms; omitted/fetched only.
- **`tools/vendor/vrEmu6502/test/programs/**`:** GPL-3.0-or-later Klaus Dormann tests; excluded from public tree/history.
- **`docs/upstream/**` including the MAME E9 patch:** GPL-2.0-or-later derivative and private upstream-review material; excluded from the public tree.
- **Upstream `maux` release/full disk and non-MIT fixtures** listed above; excluded from public binaries.
- **Internal lab records, private CI/observability files, hardware identifiers, host paths, benchmark result bundles, and personal metadata:** excluded/sanitized in the curated public history; see [HISTORY.md](HISTORY.md).
- **FPGA `.fs` bitstreams and RP2350 `.uf2` firmware:** not published; Gowin/bitstream terms and reproducible Pico build qualification remain separate prerequisites.

## 4. License text locations and notices to retain

| Component | In-tree notice/license file or upstream reference |
|---|---|
| `maux` | Upstream `maux` `LICENSE` (fetched with pinned source); MIT © 2026 Matt Jenkins; verbatim [`LICENSES/upstream/maux-MIT.txt`](LICENSES/upstream/maux-MIT.txt) |
| `PLASMA` | Upstream PLASMA `LICENSE` (MIT © 2010-2022 David Schmenk; fetched/pinned via maux build); verbatim [`LICENSES/upstream/PLASMA-MIT.txt`](LICENSES/upstream/PLASMA-MIT.txt) |
| `sbase` | Upstream `sbase` `LICENSE` @ `c546c3a5` (MIT, 37 contributors); public-domain hash-code headers; verbatim [`LICENSES/upstream/sbase-MIT.txt`](LICENSES/upstream/sbase-MIT.txt) and [`sbase-hash-public-domain-headers.txt`](LICENSES/upstream/sbase-hash-public-domain-headers.txt) |
| `LLVM-MOS` | Upstream `llvm-mos-sdk`/`llvm-mos` `LICENSE`/NOTICE (Apache-2.0 WITH LLVM-exception); local verbatim [`LICENSES/upstream/LLVM-MOS-Apache-2.0-LLVM-exception.txt`](LICENSES/upstream/LLVM-MOS-Apache-2.0-LLVM-exception.txt) and [`LLVM-MOS-NOTICE.txt`](LICENSES/upstream/LLVM-MOS-NOTICE.txt) |
| `cc65` | Upstream cc65 `LICENSE` (zlib @ `2fa92f96`); verbatim [`LICENSES/upstream/cc65-Zlib.txt`](LICENSES/upstream/cc65-Zlib.txt) |
| `pico-sdk` | Upstream `pico-sdk` 2.1.1 `LICENSE.TXT` (BSD-3-Clause); verbatim [`LICENSES/upstream/pico-sdk-BSD-3-Clause.txt`](LICENSES/upstream/pico-sdk-BSD-3-Clause.txt) |
| `tinyusb` | Upstream pico-sdk submodule `lib/tinyusb/LICENSE` @ `86ad6e56` (MIT © 2018 hathach); verbatim [`LICENSES/upstream/tinyusb-MIT.txt`](LICENSES/upstream/tinyusb-MIT.txt) |
| `a2pico` | `firmware/wpu-rp2350/pico/vendor/a2pico/LICENSE` (MIT © 2022 Oliver Schmidt; BSD-3 template header covered by pico-sdk terms); verbatim [`LICENSES/upstream/a2pico-MIT.txt`](LICENSES/upstream/a2pico-MIT.txt) |
| `vrEmu6502` | `tools/vendor/vrEmu6502/LICENSE` (MIT © 2022 Troy Schrapel; excludes GPL tests); verbatim [`LICENSES/upstream/vrEmu6502-MIT.txt`](LICENSES/upstream/vrEmu6502-MIT.txt) |
| `lzsa` | `third_party/decoders/lzsa/LICENSE`, `third_party/decoders/lzsa/LICENSE.zlib.md` (zlib © 2019 Emmanuel Marty); verbatim [`LICENSES/upstream/lzsa-Zlib.txt`](LICENSES/upstream/lzsa-Zlib.txt) and [`lzsa-LICENSE.txt`](LICENSES/upstream/lzsa-LICENSE.txt) |
| `zx02` / ZX0 | `third_party/decoders/zx02/LICENSE` (MIT © 2020 Daniel Serpell), `third_party/decoders/zx02/LICENSE.zx0` (BSD-3 © 2021 Einar Saukas); verbatim [`LICENSES/upstream/zx02-MIT.txt`](LICENSES/upstream/zx02-MIT.txt) and [`zx02-BSD-3-Clause.txt`](LICENSES/upstream/zx02-BSD-3-Clause.txt) |
| `a2fpga_core` | Upstream a2fpga_core license/notice files; layered MIT + GPL-3.0/GPL-2.0-or-later; not cached locally in full, not vendored (only MIT top patch) |
| `CiderPress II` | Upstream `LegalStuff.txt`/README (Apache-2.0 + CC BY-SA 4.0 documentation/images); verbatim [`LICENSES/upstream/CiderPress-II-LegalStuff.txt`](LICENSES/upstream/CiderPress-II-LegalStuff.txt) and [`LICENSES/upstream/CiderPress-II-CC-BY-SA-4.0.txt`](LICENSES/upstream/CiderPress-II-CC-BY-SA-4.0.txt) |
| `ii-pix` | Upstream BSD-2-Clause © 2021 Kris Kennaway; modify note for `third_party/patches/ii-pix/`; verbatim [`LICENSES/upstream/ii-pix-BSD-2-Clause.txt`](LICENSES/upstream/ii-pix-BSD-2-Clause.txt) |
| `tnfsd` | Upstream MIT © 2010 The TNFS Developers; modify note for `third_party/patches/tnfsd/`; verbatim [`LICENSES/upstream/tnfsd-MIT.txt`](LICENSES/upstream/tnfsd-MIT.txt) |
| `4.3BSD` / Caldera man pages | Upstream maux `docs/man/BSD-LICENSE`, `CALDERA-LICENSE`, `SOURCES.md` when shipped; verbatim [`LICENSES/upstream/maux-man-BSD-LICENSE.txt`](LICENSES/upstream/maux-man-BSD-LICENSE.txt) and [`maux-man-CALDERA-LICENSE.txt`](LICENSES/upstream/maux-man-CALDERA-LICENSE.txt) |
| `PDCLib` | Not separately vendored/shipped; LLVM-MOS SDK lineage/notice only; no standalone PDCLib license file cached or bundled (see §1) |
| `ProDOS` (Apple) | Proprietary copyright; no open-source license file cached or bundled; fetched/user-supplied only, excluded from direct-boot image and public tree |
| `TSCrunch` | Apache-2.0 reviewed-only; no license file cached or bundled; not vendored or shipped (see §1) |

## 5. Common MIT notice (for components marked MIT above)

```
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

The copyright line for each MIT component belongs to its respective authors (for `maux`: © 2026 Matt Jenkins; for PLASMA: David Schmenk and contributors; for vrEmu6502, lzsa, zx02, a2pico, sbase, tnfsd, and other MIT components: their respective copyright holders). Do not replace or omit upstream copyright lines.

**Root Wozix software is MIT-licensed and original Wozix documentation is CC-BY-4.0 (see `LICENSE` and `LICENSING.md`); `assets/wozix-rocky.png` and Wozix branding are excluded from MIT and CC-BY-4.0 and governed by `BRANDING.md` (`LicenseRef-Wozix-Branding`). All third-party notices above remain intact and retain their own licenses.**
