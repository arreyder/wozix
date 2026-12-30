# Building Wozix
<!--
SPDX-License-Identifier: CC-BY-4.0
-->

This document describes how to build and test the public Wozix source tree on an independent Linux host. The public build does **not** depend on any private hosting service, CI runner, or coordination system. Everything is built repo-locally or from pinned public upstream sources.

Wozix is an experimental development-preview operating system for the Enhanced Apple //e. The build is not a production release process, and no binary release artifact is implied by these instructions.

## 1. What is in the public tree

The public tree is a curated source subset of the engineering tree plus the existing public project files. It contains the OS sources (`os/`, `apps/`, `sdk/`, `ports/`), coprocessor and FPGA sources (`firmware/`), host tools and tests (`cmd/`, `internal/`, `emulator/`, `tools/`, `tests/`, `scripts/`), patches and decoder notices (`third_party/`), and selected documentation (`docs/`). It does **not** contain Apple ROMs, ProDOS disk images, upstream `maux` release disks, fetched toolchains, build outputs, or private lab records. See [LICENSE](LICENSE), [LICENSING.md](LICENSING.md), [BRANDING.md](BRANDING.md), [CONTRIBUTING.md](CONTRIBUTING.md), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for licensing, branding, contribution, and third-party provenance notices.

Wozix software is MIT-licensed and original Wozix documentation is CC-BY-4.0; Wozix branding is excluded from both licenses and governed by `BRANDING.md`. AI-assisted development is disclosed transparently; Wozix grants licenses only for rights it actually holds, does not manufacture authorship claims, does not represent AI agents as legal copyright holders, and does not assert that every generated line is independently copyrightable. Authentic commit metadata is preserved subject to privacy and publication gates. See [LICENSING.md](LICENSING.md), [DEVELOPMENT.md](DEVELOPMENT.md), and [CONTRIBUTING.md](CONTRIBUTING.md).

The tree uses these main build entry points:

- `Makefile` — top-level host tool, SDK, firmware host-test, and optional image targets.
- `toolchains/versions.lock` — pinned versions of fetched host dependencies.
- `scripts/bootstrap.sh` — fetches and builds the pinned public toolchains into repo-local `toolchains/.install`.
- `os/maux/build.sh` — builds the pinned Merlin32 and ACME host assemblers locally, clones upstream `maux` v1.0, and applies Wozix's local patches.
- `scripts/build-direct-minix-image.sh` and `scripts/build-direct-workstation-image.sh` — build the direct-boot (ProDOS-free) Minix image from a patched `maux` build.
- Per-component Makefiles under `firmware/` — host tests for WPU/GFX/FPGA/open-CoGS code and optional cross-build targets.

## 2. Host prerequisites

Recommended host: x86-64 Linux with a POSIX shell. The pinned LLVM-MOS SDK download in `toolchains/versions.lock` is a Linux x86-64 archive; other hosts may build parts of the tree but are not expected to reproduce that download as-is.

Install these host prerequisites with your system package manager:

- `bash`, `make`, `git`, `curl`, `tar`, `xz`, and coreutils (`head`, `wc`)
- a C/C++ compiler and binutils (`gcc`, `g++`, `clang`, `clang++`, `ld`, `ar`, `ranlib`)
- `python3` (3.10 or newer)
- `python3-venv` with `ensurepip` (needed by `scripts/bootstrap.sh` for the `ii-pix` image converter and by `scripts/build-llvm-mos-repaired.sh`; on Debian/Ubuntu this is the `python3-venv` package; verify with `python3 -m ensurepip --version`)
- `cmake` and `ninja` (needed by `scripts/build-llvm-mos-repaired.sh` to build the pinned LLVM-MOS compiler with the CMake Ninja generator)
- Go matching `go.mod` (`go 1.27.0`)
- optional for firmware cross-builds: a Raspberry Pi Pico SDK 2.1.1 checkout
- optional for FPGA RTL host tests or synthesis: `yosys`, `nextpnr-himbaechel-gowin`, and a Gowin toolchain if you already have one under its own license

The full bootstrap (`scripts/bootstrap.sh all`, including `ii-pix`) and the repaired LLVM-MOS compiler (`scripts/build-llvm-mos-repaired.sh`) require `python3-venv`/`ensurepip`, `cmake`, and `ninja`, plus network access to the public upstream URLs. Without them (or without `ii-pix`), you can still run the host-only maux path and Go/C tooling: `os/maux/build.sh tools`, `os/maux/build.sh clone`, `os/maux/build.sh patched`, the individual `scripts/bootstrap.sh cc65`, `scripts/bootstrap.sh llvm-mos`, `scripts/bootstrap.sh acx`, and `scripts/bootstrap.sh tnfsd` steps, Go tools built directly with `go build ./cmd/<name>`, C-only firmware host tests, and the headless host simulator build from `os/maux/a2boot/test/sim.c` plus `tools/vendor/vrEmu6502/src` with `gcc`. Building the direct-boot images and LLVM-MOS targets needs the repaired compiler; either install the prerequisites above and run `scripts/build-llvm-mos-repaired.sh`, or place a compatible pinned tree at `toolchains/.install/llvm-mos-repaired` (see section 3). If `ccache` wraps `clang` on your `PATH`, run `scripts/build-llvm-mos-repaired.sh` with a standard `PATH` (`PATH=/usr/local/bin:/usr/bin:/bin scripts/build-llvm-mos-repaired.sh`) to bypass the wrapper.

**Use a full git clone (`git clone` without `--depth 1`) for image builds.** The direct-boot image builders call `scripts/direct-vfs-src.sh`, which runs `git archive f16211d6` against an earlier commit in repository history; shallow clones do not contain that commit and fail. Host-only tool builds and unit tests do not need that earlier history.

Run `make help` for the available top-level targets and `make doctor` for a prerequisite diagnosis after bootstrapping the toolchains. No Docker container is needed or provided by the public tree; optional emulator runs use a separately installed native `mame` (see section 5.3 and section 7).

## 3. Fetch pinned public dependencies

No fetched dependency is tracked in Git. Fetch them into the git-ignored `toolchains/`, `third_party/`, and `build/` directories:

```sh
# Pinned cross-compiler and host tool dependencies (cc65, LLVM-MOS SDK,
# AppleCommander acx, tnfsd, ii-pix). Fetched from public upstream URLs.
scripts/bootstrap.sh all

# Build Merlin32 v1.1.10 and ACME 0.97 locally and fetch upstream maux v1.0.
# Force LC_ALL=en_US.UTF-8 for the ACME tools build so pinned source-hash checks
# do not vary even when the parent shell exports LC_ALL=C.
LC_ALL=en_US.UTF-8 os/maux/build.sh tools
os/maux/build.sh clone

# Optional: fetch the pinned upstream third-party disk images used by some
# legacy/optional recipes (maux v1.0 release image, A2osX, ProDOS 8 2.4.3).
make third-party
```

Read `toolchains/versions.lock`, `third_party/README.md`, and `UPSTREAM.md` for the exact revisions, hashes, and which packages are fetched at build time. The patched maux build uses a locally applied LLVM-MOS compiler repair; build it with the documented script and pin:

```sh
scripts/build-llvm-mos-repaired.sh
```

This script runs the full LLVM-MOS compiler build (about 20-35 minutes); it has no `--check` fast-path option.

This produces `toolchains/.install/llvm-mos-repaired` from the pinned upstream compiler base and the local repair patch. If your environment already has a compatible pinned toolchain directory, place it in `toolchains/.install` with the same layout instead of running the source build.

Whichever path you used, create the compatibility symlink for `scripts/check-msh-alloc.py` (its pre-existing path lookup for `llvm-objdump` is under `llvm-mos-repaired.rc1`; see DEVELOPMENT.md section 7):

```sh
ln -sfn llvm-mos-repaired toolchains/.install/llvm-mos-repaired.rc1
```

## 4. Host-only build and tests (no ROMs, no emulator, no hardware)

These steps exercise the public source tree without an Apple //e, ROMs, or MAME:

```sh
# Build the maux SDK libraries first (some tests need build/sdk/maux).
make -j4 maux-sdk

# Go unit tests, host simulators, and packet-adapter tests.
make -j4 test

# Build host tools and Apple II target artifacts (no ROM/MAME needed).
make tools
make -C tools
export PATH="$PWD/tools:/usr/sbin:/sbin:$PATH"  # tools/a2emu65 + /usr/sbin/mkfs.vfat for host-script checks
make asm cc65 llvm host sims

# Host tests for individual firmware components.
make -C firmware/wpu-gfx test
make -C firmware/wpu-rp2350 test
make -C firmware/open-cogs test
make -C firmware/wpu-fpga test

# Build the patched maux play image and direct workstation card needed by
# host-script checks (job_workstation and job_command_options).
os/maux/build.sh patched
scripts/build-direct-workstation-image.sh

# Host script and contract checks (run under LC_ALL=C for tools/a2lisp.py
# binary-stdin diagnostics; see DEVELOPMENT.md section 7).
LC_ALL=C bash scripts/test-host-scripts.sh
```

Some tests under `tests/` are optional host/emulator case definitions; `make test` is the host baseline and does not launch MAME. Build outputs go under `build/` and are git-ignored.

## 5. Building and booting under emulation

### 5.1 Build the direct-boot image

The direct-boot path uses `a2boot` plus the A2K1 production kernel and a Minix v2 volume. It is intended to boot without ProDOS code on the volume or in memory. It needs the patched upstream `maux` play image during the local build recipe, because the builder imports only `/bin`, `/etc`, and `/usr` from that image. Image builds require a **full git clone** (no `--depth 1`), because `scripts/direct-vfs-src.sh` runs `git archive f16211d6` against an earlier commit in repository history (see section 2).

```sh
# Build the patched maux play image. This fetches upstream maux v1.0 and
# applies the local patch stacks; upstream build steps may fetch the
# upstream release/tool inputs listed in third_party/README.md.
os/maux/build.sh patched

# Build a ProDOS-free direct-boot Minix card image.
scripts/build-direct-minix-image.sh
# or the full workstation card (release tools, native tools, manual pages):
scripts/build-direct-workstation-image.sh

# Host contract checks for the direct-boot image builders.
scripts/test-direct-minix.sh
scripts/test-direct-workstation.sh
```

Important boundaries for this path:

- `os/maux/build.sh patched` fetches upstream `maux` v1.0 from GitHub and locally applies Wozix's patches. The upstream patched `play.po` is an **intermediate** builder input. Its upstream recipe uses a fetched ProDOS 8 2.4.3 carrier. Do **not** redistribute `play.po`, the ProDOS carrier, or the upstream `maux-1.0.po` release disk: their redistribution terms are not established here.
- The direct-boot `.hdv` built by the direct recipe contains `a2boot`, the A2K1 kernel, and the Minix v2 filesystem; it has no ProDOS code and no upstream maux fixture files. It is the intended public binary path once release artifacts are formally published.
- If you work offline or in a restricted environment, provide your own local, legally obtained copy of the ProDOS 8 2.4.3 carrier at the path expected by the upstream recipe; the repository does not ship it. If the upstream `mirrors.apple2.org.za` mirror is temporarily unreachable, the identical carrier (same locked SHA-256) is also published at `http://releases.prodos8.com/ProDOS_2_4.dsk`.
- The `maux-direct-workstation.hdv` requires at least 7 RamWorks banks (448 KiB), 8 banks (512 KiB) with tmpfs, and 9+ banks for the dedicated KEXT bank; a timer card (Mockingboard 6522 or AppleMouse) is also required for the keyboard scheduler. See [HARDWARE.md](HARDWARE.md) and the upstream/build documentation under `os/maux/` and `docs/architecture/`.

### 5.2 Zero-ROM interactive host simulator quickstart (`direct-sim` / `vrEmu6502`)

No Apple ROMs, MAME, Docker, or hardware are needed for this path. The in-tree simulator (`os/maux/a2boot/test/sim.c`) runs on the vendored `tools/vendor/vrEmu6502/src` 65C02 core and boots the direct-boot card with the SmartPort card ROM built from `os/maux/direct/test/sp.S`. It is the same harness used by `scripts/test-direct-workstation.sh` (`stage_sim` and `stage_boot`).

After the prerequisites and repaired compiler from sections 2-3 are installed, these three steps build the workstation card, build the simulator, and boot to a live shell:

```sh
# 1. Build the direct-boot workstation image (16 MiB; no ProDOS, no Apple ROMs).
scripts/build-direct-workstation-image.sh

# 2. Build the host simulator and its SmartPort card ROM, then extract the boot sector.
mkdir -p build/sim
gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I tools/vendor/vrEmu6502/src \
    -o build/sim/sim os/maux/a2boot/test/sim.c tools/vendor/vrEmu6502/src/vrEmu6502.c
toolchains/.install/llvm-mos-repaired/bin/mos-common-clang \
    -mcpu=mos65c02 -nostdlib -T os/maux/direct/test/sp.ld \
    -o build/sim/sp.bin os/maux/direct/test/sp.S
head -c 512 build/disks/maux-direct-workstation.hdv > build/sim/boot.bin

# 3. Boot to the live Wozix shell and run four commands.
build/sim/sim build/sim/boot.bin build/sim/sp.bin \
    build/disks/maux-direct-workstation.hdv --mockingboard \
    --settle 12000000 --max 1500000000 \
    --on 'a2e0$' 'uname -a; echo E""ND1\r' \
    --on 'END1' 'pwd; echo E""ND2\r' \
    --on 'END2' 'ls /bin | wc -l; echo E""ND3\r' \
    --on 'END3' 'cat /usr/share/doc/wozix/ACKNOWLEDGEMENTS.txt; echo E""ND4\r' \
    --until 'END4'
```

The `E""NDn` spelling keeps the typed command from matching the `ENDn` marker in the echoed input; the shell prints the real marker after each command finishes. The simulator prints the final 80-column screen (`SCREEN ...` lines) and a `STATE ...` line. `uname -a` identifies the Wozix 65C02 kernel, `pwd` prints `/`, `ls /bin | wc -l` prints the installed tool count, and the last command prints the Caldera/UC Berkeley acknowledgement lines. The guest console is 80 columns: long lines wrap and full `ls /bin` output scrolls, so pipe long lists to `wc -l`, `head`, or a pager.

For the smaller Minix-only image, substitute `scripts/build-direct-minix-image.sh` and `build/disks/maux-direct.hdv` (its shell prompt is `$` rather than `a2e0$`, and `--usr` adds the manual-page tree). Both direct-boot scripts default to the in-tree `$ROOT/tools/vendor/vrEmu6502/src` simulator core.

### 5.3 Optional native host MAME (no container)

The public tree does not include a Docker image or `container/` directory; `make container` is not available in this distribution. To run optional MAME checks, install the `mame` package separately (the reference qualification profile uses MAME 0.285 with `apple2ee`) and supply your own legally obtained Enhanced Apple //e ROMs. Wozix redistributes no Apple ROMs and no ROM bytes are stored in this repository.

`make roms` builds the `a2rom` helper, downloads only the pinned vendor-hosted images listed in `roms/manifest.json`, verifies their sizes, CRC32 and SHA1, and installs them into the git-ignored `roms/mame/<set>/` tree:

- fetched from pinned vendor URLs: enhanced IIe CD/EF (`342-0304-a.e10`, `342-0303-a.e8`), enhanced video (`342-0265-a.chr`), keyboard encoder (`341-0132-d.e12`), unenhanced CD/EF (`342-0135-b.64`, `342-0134-a.64`), keyboard rev C (`342-0132-c.e12`), and the open-source AppleIISd firmware (`appleiisd.bin`).
- dump-only (not fetched; place your own images in `roms/dumps/` or use your own `MAME_ROMPATH`): Super Serial Card firmware (`341-0065-a.bin`), Disk II P5 (`341-0027-a.p5`), Disk II P6 (`341-0028-a.rom`), and unenhanced video (`342-0133-a.chr`). The default `target` profile leaves the SSC (slot 2) and Disk II (slot 6) unpopulated until those dumps are supplied.
- placeholder: `sc01a.bin` (Votrax speech ROM) is 512 zero bytes because it is internal to the die and cannot be dumped normally; MAME warns about it, and only Mockingboard speech synthesis is affected.

```sh
# Fetch/verify available vendor ROMs into the git-ignored roms/mame tree.
make roms

# Run optional MAME checks with native host MAME (not Docker).
A2_EMU_DIRECT=1 make emulator-test
# Or point at your own rompath (for example a roms/mame tree you manage):
MAME_ROMPATH=/path/to/roms/mame A2_EMU_DIRECT=1 make emulator-test
# One headless native MAME boot of the DEV image (screenshot under build/emu/dev/):
A2_EMU_DIRECT=1 make emulator
```

`make roms` exits successfully when the default profile's required sets are installed even though dump-only SSC/Disk II PROMs are reported missing. `mame -verifyroms apple2ee` likewise reports the zero `sc01a.bin` placeholder and dump-only gaps; that is expected for the default profile. The `-U` Uthernet/TAP cases of `emulator-test` still need a TAP-capable container or equivalent host network setup; MAME timings are **EMU** evidence, not physical hardware measurements. See [PERFORMANCE.md](PERFORMANCE.md), [docs/references/roms.md](docs/references/roms.md), and [roms/README.md](roms/README.md).

## 6. Firmware builds

### RP2350 WPU / graphics firmware

The portable WPU graphics core and the A2Pico2 Slot-1 firmware have host tests and optional Pico SDK cross-build targets:

```sh
make -C firmware/wpu-gfx test
make -C firmware/wpu-rp2350 test
# Optional cross-build (requires a Pico SDK 2.x checkout):
PICO_SDK_PATH=/path/to/pico-sdk make -C firmware/wpu-rp2350 pico-slot1
```

On a fresh clone, `make -C firmware/wpu-rp2350 test` requires `scripts/bootstrap.sh cc65` first; it assembles and links a 65C02 bench ROM with `ca65`/`ld65` from `toolchains/.install/cc65/bin`.

Without `PICO_SDK_PATH`, the Makefile prints a skip verdict; no `.uf2` is produced. No prebuilt `.uf2` is included in the repository. Firmware flashing and board-level electrical changes are outside this build document; follow the board and slot safety documentation under `docs/hardware/wpu/`.

### Open CoGS firmware

```sh
make -C firmware/open-cogs test
# Optional RP2350 build (requires Pico SDK 2.x):
PICO_SDK_PATH=/path/to/pico-sdk make -C firmware/open-cogs rp2350
```

The Open CoGS work is experimental; the stock A2CoGS card firmware is a separate, user-owned device baseline. Do not overwrite stock card firmware without an explicit recovery and hardware-safety plan.

### A2FPGA / FPGA RTL

```sh
make -C firmware/wpu-fpga test
```

Host RTL tests run without vendor FPGA tools. Synthesis/PnR targets require `yosys`, `nextpnr-himbaechel-gowin`, and, for full-card targets, Gowin EDA under the user's own license. No FPGA bitstream (`.fs`) is distributed in the repository; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for the unresolved Gowin/bitstream and layered open-core licensing boundaries.

## 7. Apple ROMs and optional MAME (separate from source builds)

**No Apple ROMs are included in the repository or fetched by the standard source build, bootstrap, or host tests.** Optional ROM acquisition and the fetched / dump-only / placeholder split are described in section 5.3 and `roms/manifest.json`; `make roms` only downloads the pinned vendor-hosted images when invoked and redistributes no ROM bytes. You are responsible for holding a lawful copy of any Apple ROM you use. Do not commit ROMs, ProDOS images, or other third-party disk images.

MAME is an optional emulator, not a build dependency for the host tests and not part of the Wozix source distribution. The historical qualification baseline used MAME 0.285 with an Enhanced Apple //e profile and a Mockingboard timer; install `mame` separately from your package manager. There is no Docker/container build in the public tree; run native host MAME with `A2_EMU_DIRECT=1` as shown in section 5.3. MAME timings are **EMU** evidence, not physical hardware measurements. See [PERFORMANCE.md](PERFORMANCE.md) and [docs/references/roms.md](docs/references/roms.md) for evidence labels and ROM provenance.

Some emulator cases include placeholder or synthetic expectations and require the exact fixture/tool state described in their source files. Treat emulator passing as one evidence class, not as physical qualification.

## 8. Reproducibility, clean builds, and troubleshooting

- All pinned revisions and hashes live in `toolchains/versions.lock`, `third_party/README.md`, `os/maux/build.sh`, and `scripts/bootstrap.sh`.
- `os/maux/build.sh` builds upstream `maux` v1.0 (`599db109a251b7e774198aaeadbb632b77592975`) reproducibly. Upstream's release `MANIFEST.json` names commit `497b85b`, which is not in the public six-commit upstream history; the public tag nevertheless reproduces the release image bytes. This provenance caveat is documented in `UPSTREAM.md`.
- `make clean` and removal of `build/` are the safe reset paths for generated artifacts. Keep fetched tree/toolchain caches if you want faster rebuilds.
- If a script reports a missing toolchain, check the corresponding `toolchains/.install` path and the pinned version in `toolchains/versions.lock`. Do not edit pins merely to silence a version check; record any pin change intentionally.
- If a script mentions a development-only path for an optional SDK (for example a Pico SDK location), override it with `PICO_SDK_PATH` to your own checkout.
- For public issues, follow [DEVELOPMENT.md](DEVELOPMENT.md): the project is not yet soliciting external contributions or support obligations. Report security concerns as described in [SECURITY.md](SECURITY.md).
