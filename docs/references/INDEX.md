# Reference index

Versioned index of authoritative sources for agents and humans. Retrieved
or link-checked **2026-11-29** unless stated. Copyrighted manuals are
**linked, not vendored**: the Apple II Documentation Project (ADP) mirror
hosts scans whose licensing is not ours to restate.

Legend for **status**: `pinned` = fetched at a fixed revision/hash and used
by the build; `verified` = URL resolved and content checked against our
use; `linked` = URL resolved (directory or file listing), content not
re-verified here; `given` = URL supplied by the owner, not fetched.

Trust rule: hardware behaviour cited in code comments must come from a
manual/datasheet below, an emulator measurement (say which, which version),
or the physical machine. Forum posts and community wikis are leads, not
facts; label them so.

ADP = `https://mirrors.apple2.org.za/Apple%20II%20Documentation%20Project/`

## Apple IIe, monitor, Applesoft

| document | location | status | notes |
|---|---|---|---|
| Apple IIe Technical Reference Manual | ADP `Computers/Apple%20II/Apple%20IIe/Manuals/Apple%20IIe%20Technical%20Reference%20Manual.pdf` | linked | soft switches (ch. 5-6), memory map, 80-col firmware, aux memory |
| Apple IIe Reference Manual + Addendum: Monitor ROM Listings | ADP same dir, `Apple%20IIe%20Reference%20Manual*.pdf` | linked | monitor entry points used in `apps/common/a2.inc` |
| Apple IIe Enhancement Kit Dealer's Installation Instructions | ADP same dir | linked | enhanced ROM/65C02 swap |
| Gary B. Little, *Inside the Apple IIe* | ADP `Books/Gary%20B.%20Little%20-%20Inside%20the%20IIe.pdf` | linked | readable soft-switch/firmware companion |
| Dougherty, *The Apple II Monitor Peeled* | ADP `Books/` (with authorization note) | linked | monitor internals |
| Applesoft BASIC Programming Reference Manual | ADP `Software/Languages/` (search "Applesoft") | linked (dir) | |
| Microsoft 6502 BASIC source (MIT, Sept 2025) | reported on applefritter; not checked | lead | Applesoft ancestor, not Applesoft |

## 6502 / 65C02

| document | location | status | notes |
|---|---|---|---|
| WDC W65C02S datasheet | https://www.westerndesigncenter.com/wdc/documentation/w65c02s.pdf | linked | cycle counts, new opcodes; the IIe enhancement used NCR/GTE/Rockwell 65C02s (no WAI/STP, no RMB/SMB on some) |
| cc65 65C02 / sim65 docs | https://cc65.github.io/doc/ | linked | `sim65` counter peripheral used for cycle counts |
| LLVM-MOS wiki (calling convention, imaginary registers) | https://llvm-mos.org/wiki/ | given (HTTP 403 to automated fetch, 2026-11-29) | `__rc0/__rc1` soft stack pointer used in `cpu_probe.c` |

## ProDOS 8

| document | location | status | notes |
|---|---|---|---|
| ProDOS 8 Technical Reference Manual | ADP `Software/Operating%20Systems/Apple%20ProDOS/` | linked (dir) | MLI, SYS file conventions ($2000 entry), directory format (implemented in `internal/prodos`) |
| *Beneath Apple ProDOS* (+ supplements) | ADP `Books/Beneath%20Apple%20ProDOS.pdf` | linked | |
| ProDOS 2.4.3 | https://prodos8.com/releases/prodos-243/ ; image pinned from AppleWin@d3c98ba | pinned | releases.prodos8.com TLS cert mismatch on 2026-11-29; http copy byte-identical |
| ProDOS 2.5 alpha 8 | https://prodos8.com/releases/prodos-25/ | linked | not used (alpha) |

## Cards and peripherals

| document | location | status | notes |
|---|---|---|---|
| Apple Super Serial Card manual | ADP `Interface%20Cards/Serial/Apple%20II%20Super%20Serial%20Card/` | linked (dir) | DIP switches, 6551 registers at $C088+n*16 |
| Rockwell/Synertek 6551 ACIA datasheet | (search ADP `Chips/` / bitsavers) | lead | control $1E = 9600 8N1 internal clock, command $0B (used in romdump) |
| Disk II interface card | ADP `Interface%20Cards/Disk%20Drive%20Controllers/Apple%20Disk%20II%20Interface%20Card/` | linked (dir) | P5/P6 PROMs |
| Mockingboard (Sweet Micro Systems) | ADP `Interface%20Cards/Audio/Sweet%20Microsystems%20Mockingboard/` | linked (dir) | 6522 VIAs at $Cn00 (slot 4: $C400, VIA2 $C480); T2 used for cycle timing |
| MOS/Rockwell 6522 VIA datasheet | (search ADP/bitsavers) | lead | T2 one-shot semantics, IFR bit 5 |
| SmartPort protocol | Apple IIc/IIgs firmware references; ADP `Interface%20Cards/Disk%20Drive%20Controllers/Apple%20II%203.5%20Disk%20Controller%20Card/` | lead | needed for A2retroNET/SoftSP specifics |
| RAMWorks III manual (Applied Engineering) | ADP `Interface%20Cards/Memory/` (a2heaven RAMWorks 8M present) | linked (dir) | bank register $C073 (write-only) |
| RAMWorks IIII kit (ReActiveMicro) | https://wiki.reactivemicro.com/RAMWorks_IIII_Kit | given | 4 MiB target card |
| Apple IIe Enhancement Kit (ReActiveMicro) | https://wiki.reactivemicro.com/Apple_IIe_Enhancement_Kit | given | |
| ReActiveMicro ROM/JEDEC downloads | https://downloads.reactivemicro.com/Apple%20II%20Items/ROM_and_JEDEC/IIe/ | verified | CD/EF/video/keyboard ROMs; see `roms.md` |
| ROMXe / ROMXce (JD Micro, TheROMExchange) | https://jdmicro.com/hardware/romxe , /utilities/romxce , /rom_images/romxce , /documentation/romxce | verified | firmware v1.2.1 (2024-06-17), factory images V1_20, RTC + ProDOS clock driver v0.96; PDFs not machine-readable here |
| A2FPGA | https://wiki.reactivemicro.com/A2FPGA ; https://github.com/a2fpga/a2fpga_core (latest release tag 12-14-2024; main pushed 2026-11-28) | given/linked | HDMI + Mockingboard firmware; capture-device compatibility unverified |
| A2Pico / A2retroNET | (owner to supply exact repo/firmware versions) | open | SmartPort storage card; slot behaviour to verify on hardware |
| FujiNet | https://fujinet.online/ ; https://fujinetwifi.github.io/fujinet-docs/ ; https://github.com/FujiNetWIFI/fujinet-firmware (v1.6.1, 2026-06-18) ; https://github.com/FujiNetWIFI/fujinet-lib (v5.1.1, 2026-11-11) | given/linked | Apple II path is SmartPort (SoftSP on A2Pico) |
| TNFS protocol | `toolchains/.src/tnfsd/tnfs-protocol.md` (FujiNetWIFI/tnfsd @ f32f49c) | pinned | implemented by `internal/tnfs` |

## Operating systems

| document | location | status | notes |
|---|---|---|---|
| maux | https://maux-os.github.io/ ; https://github.com/maux-os/maux (v1.0, tag 599db10) | pinned + verified | see `os/maux/README.md`; docs/SYSCALL.md, MEMMAP.md, ARCHITECTURE.md, SUPPORT.md, KNOWN-LIMITATIONS.md are the primary sources |
| A2osX | https://github.com/A2osX/A2osX (master f3fe66f, 2026-11-28) | verified (boots) | see `os/a2osx/README.md` |

## Toolchains and emulators (pinned in `toolchains/versions.lock`)

| project | location | pin |
|---|---|---|
| cc65 | https://github.com/cc65/cc65 | git 2fa92f9 (V2.19+) |
| LLVM-MOS SDK | https://github.com/llvm-mos/llvm-mos-sdk | v23.4.0 (sha256 0b1dbc8a...) |
| AppleCommander | https://github.com/AppleCommander/AppleCommander | acx 15.2 native (sha256 bde18303...) |
| ii-pix | https://github.com/KrisKennaway/ii-pix | f55e878 + lazy-pygame patch |
| tnfsd | https://github.com/FujiNetWIFI/tnfsd | f32f49c + bind-address patch |
| MAME | https://www.mamedev.org/ ; Ubuntu 26.04 package | 0.285+dfsg1-1 in container |
| apple2ts | https://github.com/ct6502/apple2ts | evaluated, not used (bundles Apple ROMs; browser-first) |
| Go MCP SDK | https://github.com/modelcontextprotocol/go-sdk | v1.8.0 |
| go-serial | https://github.com/bugst/go-serial | v1.8.0 |
| merlin32 / ACME (maux build) | lscharen/merlin32 v1.1.10 ; SourceForge acme-crossass svn r266 | see `os/maux/build.sh` |
