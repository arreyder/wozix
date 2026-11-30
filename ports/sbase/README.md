# sbase ports (native maux commands)

Upstream: suckless sbase, https://git.suckless.org/sbase, commit
`c546c3a5724c81cee9a11d816a38ccdf17472129` (2026-05-25), pinned in
`scripts/fetch-ports.sh`. License: MIT (sbase `LICENSE`; the hash
implementations in `libutil/{md5,sha1,sha256}.c` are public domain per
their headers). The sources are fetched into `third_party/src/sbase` and
patched in a build copy (`build/ports/sbase/src`) with
`ports/sbase/patches/*.patch`, which are listed below; the fetched tree
itself is never modified.

Built with LLVM-MOS (`sdk/maux/bin/mos-maux-clang`): sbase's hashes keep
the message length in `uint64_t`, which cc65 does not have.

| command | sources | local changes |
|---|---|---|
| sha256sum | sha256sum.c, libutil (crypt, sha256, eprintf, fshut) | 0001 |
| sha1sum | sha1sum.c, libutil (crypt, sha1, ...) | 0001 |
| md5sum | md5sum.c, libutil (crypt, md5, ...) | 0001 |

Patches:
- `0001-crypt-name-stdin-like-GNU.patch`: name standard input `-` in the
  output (sbase prints `<stdin>`), matching GNU coreutils. Found by
  difftest case `sha256-stdin`.

Build: `make ports` (needs `scripts/fetch-ports.sh` once) puts
`build/bin/ports/*.bin` into `build/disks/maux-ports.po` (maux 1.0 + the
SDK test programs + these, in `/bin`).

Behaviour against GNU coreutils: `tests/diff/checksums.json`, run by
`make difftest` (docs/difftest.md).
