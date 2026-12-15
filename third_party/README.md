# Third-party inputs

Our code does not vendor third-party sources, with one documented
exception: the two 6502 decompressors under `third_party/decoders/`
(LZSA, zlib; zx02/ZX0, MIT/BSD-3) are tracked unmodified for the
compression benchmark with their licenses kept -- see
[`decoders/README.md`](decoders/README.md). Everything below is fetched at
a pinned revision into git-ignored directories (`toolchains/.src`,
`toolchains/.install`, `third_party/cache`, `third_party/src`).

| component | upstream | licence | pin | where | local patches |
|---|---|---|---|---|---|
| cc65 | github.com/cc65/cc65 | zlib | 2fa92f96007ef62a6b1a3d09a582f8330413e895 | toolchains/.src/cc65 | - |
| LLVM-MOS SDK | github.com/llvm-mos/llvm-mos-sdk | Apache-2.0 WITH LLVM-exception | v23.4.0, sha256 0b1dbc8a... | toolchains/.install/llvm-mos | - |
| AppleCommander acx | github.com/AppleCommander/AppleCommander | GPL-2.0 | 15.2, sha256 bde18303... | toolchains/.install/bin/acx | - |
| tnfsd | github.com/FujiNetWIFI/tnfsd | MIT | f32f49c65a90be4fdeeb920128b3513a9ed29f91 | toolchains/.src/tnfsd | `patches/tnfsd/0001-add-bind-address-option.patch` |
| ii-pix | github.com/KrisKennaway/ii-pix | BSD-2-Clause | f55e878b8eb2643d040c683110e263074f0c8ab6 | toolchains/.src/ii-pix + iipix-venv | `patches/ii-pix/0001-lazy-import-pygame.patch` |
| MAME | mamedev.org (Ubuntu package) | GPL-2.0+ (mostly BSD-3) | 0.285+dfsg1-1 | container apple2-lab:dev | - |
| ProDOS 8 2.4.3 | prodos8.com (via AppleWin@d3c98ba) | freely distributed by its maintainer; Apple copyright | sha256 398d333c... | third_party/cache | - |
| maux | github.com/maux-os/maux | MIT | v1.0 (599db10); release image sha256 2fa8e7fb... | third_party/src/maux, third_party/cache | [0001–0006](patches/maux/) in the patched play image |
| A2osX | github.com/A2osX/A2osX | see repo | f3fe66f; STABLE.32MB.po sha256 552694ee... | third_party/cache | - |
| merlin32 | github.com/lscharen/merlin32 | see repo | v1.1.10 tarball sha256 79e184ff... | toolchains/.install/maux-tools | - |
| ACME | sourceforge acme-crossass | GPL-2.0 | svn r266 (0.97 "Zem"), source hash in os/maux/build.sh | toolchains/.install/maux-tools | - |
| Go MCP SDK | github.com/modelcontextprotocol/go-sdk | see repo | v1.8.0 (go.sum) | Go module cache | - |
| go-serial | github.com/bugst/go-serial | BSD-3-Clause | v1.8.0 (go.sum) | Go module cache | - |

Patches are candidates for upstreaming (tnfsd bind option; ii-pix lazy
pygame import). maux upstream issues found are listed in
`os/maux/README.md`.
