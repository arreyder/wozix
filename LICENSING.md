# Wozix Licensing

Wozix uses a simple, permissive licensing policy approved by the project owner
on 2026-12-29. It separates software, documentation, and branding so that
permission is clear without rewriting historical commits or adding repetitive
file headers.

## At a glance

| Material | License | Notes |
|---|---|---|
| Wozix-originated software | **MIT** (`SPDX-License-Identifier: MIT`) | Standard, unmodified MIT License text in `LICENSE`; canonical template in `LICENSES/MIT.txt`. Copyright: `Copyright (c) 2026 Christopher Rhodes and Wozix contributors`. |
| Wozix-originated documentation, technical articles, architecture docs, tutorials, and original demo recordings | **CC-BY-4.0** (`SPDX-License-Identifier: CC-BY-4.0`) | Complete verbatim Creative Commons Attribution 4.0 International legal code in `LICENSES/CC-BY-4.0.txt`. |
| Code examples embedded in documentation | **MIT** | Unless a specific example explicitly says otherwise; the surrounding prose remains CC-BY-4.0. |
| Branding artwork and official identity assets | **`LicenseRef-Wozix-Branding`** (excluded from MIT and CC-BY-4.0) | Rocky mascot artwork, Wozix logos/wordmarks, original branding artwork, and official identity assets are governed by `BRANDING.md`. |
| Third-party components and notices | Their original licenses, untouched | Verbatim upstream license texts under `LICENSES/upstream/**` keep their upstream SPDX terms in `REUSE.toml` and are **not** relicensed under Wozix MIT or CC-BY-4.0. See "Third-party components" below and `THIRD_PARTY_NOTICES.md`. |

The full MIT License is in `LICENSE` (with the project copyright notice) and in
`LICENSES/MIT.txt` (canonical reusable text). The full CC-BY-4.0 legal code is
in `LICENSES/CC-BY-4.0.txt`; it is the official verbatim 18,651-byte text whose
SHA-256 is `fd3a263fe19ed8faa9068b43abaebafc02c77897b0c6fc09abc04bb592e5f16e`.
All licenses apply only to rights the project actually holds.

Verbatim upstream license texts preserved from pinned local sources/caches live under `LICENSES/upstream/` (including `sbase-MIT.txt`, `maux-MIT.txt`, `lzsa-*`, `zx02-*`, `a2pico-MIT.txt`, `pico-sdk-BSD-3-Clause.txt`, `tinyusb-MIT.txt`, `LLVM-MOS-*`, `cc65-Zlib.txt`, `PLASMA-MIT.txt`, `tnfsd-MIT.txt`, `ii-pix-BSD-2-Clause.txt`, `maux-man-*`, `CiderPress-II-LegalStuff.txt`, `CiderPress-II-CC-BY-SA-4.0.txt`, and the companion `sbase-hash-public-domain-headers.txt`). These files are third-party license/notice records, not Wozix-originated software or documentation; they retain their upstream terms and are **not** relicensed under MIT or CC-BY-4.0. Upstreams without a locally cached license file (for example standalone PDCLib, Merlin32, ACME, AppleCommander `acx`, TSCrunch, and proprietary ProDOS) are documented with their exact pinned URL/license/copyright findings in `THIRD_PARTY_NOTICES.md`, including why no vendored file is bundled.

## Software is MIT

All eligible Wozix-originated software is licensed under the standard,
unmodified MIT License: the Wozix OS and kernel modifications, bootloaders,
applications and utilities, libraries, headers, SDKs, drivers, WPU firmware and
runtime, Open CoGS firmware, FPGA HDL/gateware, emulators and development
tools, build systems, tests, and verification material. The notice is:

> Copyright (c) 2026 Christopher Rhodes and Wozix contributors

Existing copyright holders and years in third-party and upstream files are
preserved. The project does not claim ownership of upstream or third-party
work, and it adds no restrictions to the MIT License. The earlier Apache-2.0
placeholder is superseded for Wozix-originated material by this MIT policy;
third-party components retain their own licenses.

## Documentation is CC-BY-4.0

Eligible original Wozix documentation is licensed under Creative Commons
Attribution 4.0 International (CC-BY-4.0): technical articles, architecture
docs, tutorials, reference material, qualification notes, and original demo
recordings. Attribution should credit "Wozix contributors" and link to
`https://github.com/arreyder/wozix` where practical, and should identify
modifications when changes are made.

Code examples in documentation remain MIT unless explicitly noted otherwise.
Third-party illustrations, screenshots, embedded media, branding artwork, and
material the project cannot grant are excluded from CC-BY-4.0.

## Branding is excluded and governed by BRANDING.md

Rocky mascot artwork, Wozix logos and wordmarks, original branding artwork, and
official project identity assets are **not** licensed under MIT or CC-BY-4.0.
They are mapped to `LicenseRef-Wozix-Branding` and governed by `BRANDING.md`,
which permits friendly community use such as accurate references, "Works with
Wozix" compatibility statements, reviews, demos, articles, educational
presentations, reasonable use of unmodified official artwork to identify the
project, and identifying forks as "based on Wozix". Separate permission is
required for using official branding as an independent fork's identity,
merchandise featuring official artwork, representations of endorsement or
affiliation, and branding independent products as official Wozix
distributions. `BRANDING.md` does not restrict nominative fair use or
statutory rights, makes no registered-trademark claims, does not assert rights
to ideas or functionality, and imposes no branding conditions on use of the
software itself.

The existing public artwork `assets/wozix-rocky.png` is a branding asset under
`LicenseRef-Wozix-Branding`; it remains in the public repository history under
the community-use policy without being relicensed by MIT or CC-BY-4.0.

The project-built ROM test fixture `internal/prof/testdata/proftest.sys` is
generated from tracked MIT `apps/proftest` sources and is included on the
explicit binary allowlist enforced by the licensing gate; it contains no
Apple ROM bytes. Other project-built binaries (`apps/a2pxe/a2pxe_rom.bin` and
the synthetic `benchmarks/fixtures/rand4k.bin`) are likewise allowlisted with
tracked source or deterministic provenance.

## `maux` foundation and upstream fixture carve-out

Wozix is built on the MIT-licensed `maux` project by **Matt Jenkins** and
`maux` contributors (`https://github.com/maux-os/maux`, v1.0 pinned at
`599db109a251b7e774198aaeadbb632b77592975`). Wozix retains the `maux` MIT
license and copyright notices. Wozix's patches and modifications to `maux` are
provided under MIT as part of the Wozix software.

Upstream `maux` release-disk fixtures are **not** relicensed by Wozix and are
not included in Wozix public artifacts. The upstream `maux` NuFX fixture
images `VBLSET.SHK` (non-commercial terms), `SLOTSCAN.SHK` and `XMASADV.SDK`
(no recorded redistribution terms), and `shrinkit34.shk` (no recorded terms)
remain excluded; `DEMOPROG.SDK` (Follett copyright) also remains excluded.
Do not redistribute upstream `maux-1.0.po` or `full.po`. Wozix direct-boot
images are built without ProDOS and without these fixtures.

## Third-party components are untouched

Third-party licenses are preserved with their original copyright holders and
years; Wozix never claims ownership of them and does not add restrictions to
their licenses. Component-by-component dispositions and the three-channel
clearance matrices (Source, Bootable Binary, Browser) are maintained in the
public-prep clearance records (v2, approved-policy re-evaluation). Key
components and their SPDX identifiers are:

- **LZSA 6502 decompressors** (`third_party/decoders/lzsa/**`): `Zlib`,
  authors Emmanuel Marty and Peter Ferrie, pinned `15ee2dfe118eeb8f7683ca44f64821c3a61ca1e5`;
  verbatim `LICENSES/upstream/lzsa-Zlib.txt` and `lzsa-LICENSE.txt` (the
  upstream LICENSE pointer notes `src/matchfinder.c` is CC0; no CC0 file is
  present in the pinned local subset).
- **ZX02 decoders** (`third_party/decoders/zx02/**`): `MIT` for the decoders
  (Daniel Serpell, 2020) and `BSD-3-Clause` for ZX0 format material
  (`LICENSE.zx0`, Einar Saukas, 2021), pinned `7ffa0e782c9f5718a8d77ba021c6babc78c7fe19`;
  verbatim `LICENSES/upstream/zx02-MIT.txt` and `zx02-BSD-3-Clause.txt`;
  `firmware/zcodec/zx02b.s` is a bounded MIT derivation of the DMSC ZX02
  decoder and retains its notice.
- **A2Pico library and board/notice headers**
  (`firmware/wpu-rp2350/pico/vendor/a2pico/**` and related headers): `MIT`
  from Oliver Schmidt / a2pico (verbatim `LICENSES/upstream/a2pico-MIT.txt`),
  with `BSD-3-Clause` Raspberry Pi pico-sdk template portions in
  `pico/boards/a2pico2.h`.
- **pico-sdk / tinyusb**: `BSD-3-Clause` for pico-sdk 2.1.1
  (`LICENSES/upstream/pico-sdk-BSD-3-Clause.txt`) and `MIT` for its
  `lib/tinyusb` submodule @ `86ad6e56`
  (`LICENSES/upstream/tinyusb-MIT.txt`); build-time SDK inputs, never
  Wozix-new.
- **vrEmu6502** (`tools/vendor/vrEmu6502/**`): `MIT` © 2022 Troy Schrapel
  core and harness (`LICENSES/upstream/vrEmu6502-MIT.txt`), pinned upstream
  revision `aae98cb14386d832cb7357c99626520b6590bc24` with the lab-local
  `A2-4027` initialization change documented in
  `tools/vendor/vrEmu6502/README.md`, and public-domain Bruce Clark decimal
  tests; the GPL-3.0-or-later Klaus Dormann test programs under
  `tools/vendor/vrEmu6502/test/programs/**` are a hard exclusion and are not
  part of the public tree.
- **CiderPress II documentation** (`tools/vendor/cp2/**`): `Apache-2.0` for
  `LegalStuff.txt` and sample config, and `CC-BY-SA-4.0` for the documentation
  files `README.md` and `Manual-cp2.md`; images are excluded. Verbatim
  `LICENSES/upstream/CiderPress-II-LegalStuff.txt` and official
  `LICENSES/upstream/CiderPress-II-CC-BY-SA-4.0.txt`.
- **sbase** (`ports/sbase/**`): `MIT` for sbase (pin
  `c546c3a5724c81cee9a11d816a38ccdf17472129`; 19 shipped utilities, 22
  `libutil` + 6 `libutf` members plus shared `arg.h`) and
  `LicenseRef-Public-Domain` for the public-domain sbase libutil hash
  implementations (`apps/bench/sha/sha_opt.c`, `sha_ref.c`, `sha256k.h`).
  Verbatim `LICENSES/upstream/sbase-MIT.txt` and
  `sbase-hash-public-domain-headers.txt`; the 16 Wozix patches in
  `ports/sbase/patches/` remain third-party/port modifications, never
  Wozix-new.
- **maux / PLASMA / LLVM-MOS / cc65**: `MIT` © 2026 Matt Jenkins (`maux-MIT.txt`),
  `MIT` © 2010-2022 David Schmenk (`PLASMA-MIT.txt`),
  `Apache-2.0 WITH LLVM-exception` (`LLVM-MOS-Apache-2.0-LLVM-exception.txt`,
  `LLVM-MOS-NOTICE.txt`), and `Zlib` (`cc65-Zlib.txt`), all in
  `LICENSES/upstream/` with exact pins in `THIRD_PARTY_NOTICES.md`.
- **tnfsd / ii-pix**: `MIT` © 2010 The TNFS Developers
  (`LICENSES/upstream/tnfsd-MIT.txt`, pin `f32f49c6`) and `BSD-2-Clause`
  © 2021 Kris Kennaway (`LICENSES/upstream/ii-pix-BSD-2-Clause.txt`, pin
  `f55e878b`); both build-time fetches with local patches under
  `third_party/patches/`.
- **Caldera / 4.3BSD-Reno / 4.4BSD man pages** (via `maux`): verbatim
  `LICENSES/upstream/maux-man-CALDERA-LICENSE.txt` and
  `maux-man-BSD-LICENSE.txt`; retain notices and both required verbatim
  acknowledgements in documentation, OS-image notices, and any release
  announcement or advertising materials when those manual pages ship:
  - `This product includes software developed or owned by Caldera International, Inc.`
  - `This product includes software developed by the University of California, Berkeley and its contributors.`
  Never count these manual pages as Wozix-new.
- **PDCLib**: not separately vendored or shipped at `0d1f1f94`; referenced
  only as the upstream C-library lineage of LLVM-MOS SDK `stdio-full.c` and
  headers (`Originally from the Public Domain C Library (PDCLib).`,
  `Copyright 2022 LLVM-MOS Project`, `Apache-2.0 WITH LLVM-exception`). No
  standalone PDCLib license file is cached or bundled; see
  `THIRD_PARTY_NOTICES.md`.
- **Third-party patches**: `ii-pix` (`BSD-2-Clause`), `llvm-mos`
  (`Apache-2.0 WITH LLVM-exception`), `tnfsd` (`MIT`), and `maux` patches
  (`MIT`).
- **a2fpga_core patch** (`firmware/wpu-fpga/synth/a2n20v2_top_ring9.patch`):
  `MIT` for the A2FPGA-authored files patched; no upstream `a2fpga_core` source
  or GPL components are vendored in the public tree.

The following are hard-excluded from the public tree and fail-closed for
publication: the GPL-3.0-or-later Klaus Dormann tests; `docs/upstream/**`
including the GPL-2.0-or-later MAME W65C02 patch; Apple //e/II+ ROMs,
character/video/keyboard ROMs, and controller ROMs; the ProDOS 8 2.4.3 disk
image (including legacy `play.po` artifacts embedding it); A2osX 0.95
image/source; upstream `maux` fixtures; Gowin FPGA `.fs` bitstreams with
unresolved EDA redistribution terms; WASM MAME; and unallowed binary assets.
External build/test dependencies fetched by scripts remain fetch-only or
user-supplied and are not committed; wherever a third-party notice or license
text is required, it is recorded in `THIRD_PARTY_NOTICES.md` and mapped in
`REUSE.toml`.

## AI-assisted development

Wozix is developed with AI-assisted engineering tools alongside human review
and direction. AI-assisted development is disclosed transparently in project
records and preserved attribution metadata. The project grants licenses only
for rights it actually holds, does not manufacture authorship claims,
does not represent AI agents as legal copyright holders, and does not assert
that every generated line is independently copyrightable. Authentic commit
metadata is preserved subject to privacy and publication gates. The copyright
notice `Copyright (c) 2026 Christopher Rhodes and Wozix contributors` applies
to the project's contributions and does not claim upstream or third-party
ownership.

## 3-channel summary (Source / Bootable Binary / Browser)

| Channel | Disposition under approved MIT + CC-BY-4.0 + BRANDING.md policy |
|---|---|
| **Source** | Wozix-originated software is MIT; original documentation is CC-BY-4.0; code examples are MIT; branding assets are excluded under `LicenseRef-Wozix-Branding`; third-party components keep their exact SPDX licenses and notices. Hard-excluded GPL/proprietary patch material (including the `.deps` symlink patch row) remains fail-closed. |
| **Bootable Binary** | Direct-boot images are MIT-compatible and ProDOS-free, fixture-free, and ROM-free, with the MIT license plus `maux` MIT, PLASMA MIT, Merlin-8 public domain, sbase MIT/public domain (including all 19 utilities + 16 patches), LLVM-MOS `Apache-2.0 WITH LLVM-exception`, pico-sdk/tinyusb BSD-3/MIT, PDCLib lineage via LLVM-MOS, and BSD/Caldera man-page notices included at build time. Legacy `play.po` remains blocked by ProDOS 8; upstream `maux` fixture images remain excluded; Gowin `.fs` remains blocked; RP2350 `.uf2` remains conditional on reproducible qualification/notices. |
| **Browser** | Apple ROMs, controller ROMs (including GPL AppleIISd), ProDOS/play.po images, and WASM MAME remain fail-closed/excluded. The direct-boot Wozix image may be offered only with the full license/notice bundle and no ROM/fixture bytes; `wozix-rocky.png` and branding remain under `LicenseRef-Wozix-Branding`, not MIT/CC-BY-4.0; future web code follows MIT/CC-BY-4.0 with third-party JS/font notices. |

## Machine-readable metadata and no source churn

License and copyright dispositions are recorded centrally in `REUSE.toml`
using REUSE Specification v3.3 annotations, with inline
`SPDX-License-Identifier` headers accepted where already present. Every tracked
public file must have a known license disposition. The project does not rewrite
historical commits merely to insert license headers, and does not require
per-file boilerplate; see `CONTRIBUTING.md` for inbound=outbound terms.

A fail-closed licensing gate (`license-gate.py`) validates candidate public
trees against `REUSE.toml`, third-party notices, branding exclusions, binary
allowlists, and required license files before any publication step. Missing or
unknown dispositions, unattributed third-party additions, incorrect branding
mappings, unknown binary blobs, or missing mandatory notices block publication.

## Questions and permission requests

Open a public issue on `https://github.com/arreyder/wozix` after the repository
opens. Before publication, questions may be recorded in the project's internal
staging notes; no private email address is required or published here.
