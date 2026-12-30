![Wozix winged WZ and Rocky the raccoon](assets/wozix-rocky.png)

# Wozix

A Unix-like, multitasking operating system for the Enhanced Apple //e, built on maux.

**1.023 MHz · 65C02 · 4 MiB RamWorks**

Wozix started with a question: how much of a multiuser workstation can you fit on an Apple //e without replacing its processor?

On real hardware, we can boot from SmartPort, log in over serial and Ethernet, and run multiple shells while the machine keeps serving other users. For graphics, the goal is to put a rotating, shaded 3D object on the original CRT while a second user keeps working.

## Development preview

This repository contains the Wozix source distribution, build/test instructions, and project documentation. It does not contain a prebuilt bootable release or binary disk/firmware images. Hardware listed here describes our development machine, not a minimum configuration.

[December 2026 retrospective and hardware notes](docs/retrospective-2026-12.md)

## Documentation

- [Building Wozix](BUILDING.md)
- [Architecture](ARCHITECTURE.md)
- [Hardware and compatibility](HARDWARE.md)
- [Performance](PERFORMANCE.md)
- [History](HISTORY.md)
- [Lineage from maux](LINEAGE.md)
- [Roadmap](ROADMAP.md)
- [Development and project status](DEVELOPMENT.md)
- [Security](SECURITY.md)
- [Third-party notices](THIRD_PARTY_NOTICES.md)
- [Licensing](LICENSING.md)
- [Branding](BRANDING.md)
- [Contributing](CONTRIBUTING.md)

## Licensing & Branding

Wozix software is open source under the standard, unmodified **MIT License** ([LICENSE](LICENSE)); original Wozix documentation is **CC-BY-4.0** ([LICENSING.md](LICENSING.md)), with code examples remaining MIT unless noted otherwise.

Wozix branding — logos, wordmarks, Rocky the raccoon mascot artwork, and official project identity assets — is excluded from MIT and CC-BY-4.0 and governed by our friendly community-use policy in [BRANDING.md](BRANDING.md). You're welcome to refer to Wozix accurately, say "Works with Wozix", review or teach with it, and use unmodified official artwork to identify the project; please ask before using official branding as an independent fork's identity, for merchandise, or to imply endorsement.

Wozix builds on the MIT-licensed **`maux`** project by **Matt Jenkins** and contributors, the MIT-licensed **`sbase`** Unix utilities by suckless contributors, and other upstream foundations including **PLASMA** (David Schmenk), **Merlin-8/Merlin32**, **LLVM-MOS**, **cc65**, **lzsa**, **zx02/ZX0**, **a2pico**, **pico-sdk**, **tinyusb**, **vrEmu6502**, **tnfsd**, **ii-pix**, **Caldera/4.3BSD-Reno/4.4BSD man pages** (via `maux`), and **PDCLib** (via LLVM-MOS); full attribution, verbatim upstream licenses under [`LICENSES/upstream/`](LICENSES/upstream/), and non-Wozix-new lineage accounting are in [LINEAGE.md](LINEAGE.md) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Apple ROMs and **ProDOS** 8 are not shipped (the direct-boot image is ProDOS-free), and **TSCrunch** was reviewed but is not vendored or shipped. Contributions use inbound=outbound terms (MIT for code, CC-BY-4.0 for documentation) with no mandatory CLA at this stage ([CONTRIBUTING.md](CONTRIBUTING.md)); the project is not yet soliciting general contributions or accepting support obligations. Wozix is developed with AI-assisted engineering tools alongside human review and direction; see [DEVELOPMENT.md](DEVELOPMENT.md) and [LICENSING.md](LICENSING.md) for the AI-assisted rights scope.

Required upstream manual-page acknowledgements (when `maux` manual pages derived from Ancient UNIX / 4.3BSD-Reno / 4.4BSD are included):

> This product includes software developed or owned by Caldera International, Inc.
>
> This product includes software developed by the University of California, Berkeley and its contributors.

<!--
SPDX-License-Identifier: CC-BY-4.0
-->

**Mascot:** Rocky the raccoon · **Project domain:** wozix.org
