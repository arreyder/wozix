# sbase ports (native maux commands)

Upstream: suckless sbase, https://git.suckless.org/sbase, commit
`c546c3a5724c81cee9a11d816a38ccdf17472129` (2026-05-25), pinned in
`scripts/fetch-ports.sh`. License: MIT (sbase `LICENSE`; the hash
implementations in `libutil/{md5,sha1,sha256,sha512}.c` are public domain
per their headers). The sources are fetched into `third_party/src/sbase`
and patched in a build copy (`build/ports/sbase/src`) with
`ports/sbase/patches/*.patch`; the fetched tree itself is never modified.

Built with LLVM-MOS (`sdk/maux/bin/mos-maux-clang`).

| command | sources | local patches |
|---|---|---|
| sha256sum | sha256sum.c, libutil (crypt, sha256, eprintf, fshut) | 0001, 0002, 0003 |
| sha1sum | sha1sum.c, libutil (crypt, sha1, ...) | 0001, 0003 |
| md5sum | md5sum.c, libutil (crypt, md5, ...) | 0001, 0003 |
| sha512sum | sha512sum.c, libutil (crypt, sha512, ...) | 0001, 0003 |
| yes | yes.c, libutil (eprintf, fshut) | none |
| rev | rev.c, libutil (eprintf, fshut) | 0006, 0007 |
| sponge | sponge.c, libutil (concat, writeall, eprintf, fshut) | none |
| printenv | printenv.c, libutil (eprintf, fshut) | none |
| which | which.c, libutil (ealloc, eprintf, fshut) | 0004 |
| mktemp | mktemp.c, libutil (eprintf, fshut) | none |
| cols | cols.c, libutil (getlines, strtonum, ...), libutf | 0005 |
| test | test.c, libutil (eprintf, strtonum) | none |
| unlink | unlink.c, libutil (eprintf) | none |
| grep | grep.c, libutil (eprintf, fshut, ealloc, getlines, strcasestr, eregcomp, ...) | 0008 |
| sort | sort.c, libutil (getlines, linecmp, memmem, ...), libutf | 0008 |
| wc | wc.c, libutil (eprintf) | 0013 |
| cut | cut.c, libutil (eprintf, ealloc, memmem, unescape) | 0013 |
| paste | paste.c, libutil (eprintf, unescape) | 0013 |
| cat | cat.c, libutil (eprintf, writeall, fshut) | 0008, 0011 |
| tail | tail.c, libutil (eprintf, writeall, concat, fshut) | 0008, 0011 |

Patches:
- `0001-crypt-name-stdin-like-GNU.patch`: name standard input `-` in the
  output (sbase prints `<stdin>`), matching GNU coreutils.
- `0002-sha256-byte-rotations-unrolled-rounds.patch`: byte-aware 32-bit
  rotations and 8-way unrolled rounds for 65C02 (-9.3% cycles/block).
- `0003-maux-binary-stdin.patch`: call `maux_set_binary(0, 1)` when hashing
  from stdin so piped binary bytes are untranslated on maux.
- `0004-which-use-path-stat.patch`: join PATH entries and call `stat()` +
  `access()` instead of dirfd `fstatat()`/`faccessat()` (unsupported on ProDOS).
- `0005-utf-int32-rune.patch`: use `int32_t` for `Rune` in `utf.h` so
  `Runeerror` (`0xFFFD`) fits on 16-bit `int` targets (65C02).
- `0006-rev-fix-utf8-point.patch`: fix inverted `UTF8_POINT` check in `rev.c`
  (upstream sbase commit `3de61ef` regression).
- `0007-fshut-no-fflush-on-input.patch`: avoid ISO-C-UB `fflush()` on input
  streams in `fshut.c` (PDCLib attempts `write()` -> `EACCES`).
- `0008-maux-grep-sort-text-decode.patch`: add `maux_getline()`, a
  byte-wise `getc()` reader that applies the maux text rule (clear the high
  bit, CR -> LF) *before* the line split, and use it for every file/stdin
  line read in `grep`/`sort` (a post-`getline()` fix cannot work: `getline`
  splits on LF before the caller sees a CR-terminated file's bytes).  Also
  makes the `sort` port build on the 65C02: `-n` used `strtod()` (no double
  on maux) -> digit-run `numcmp()`, ASCII-only rune classification drops the
  multi-KiB UTF-8 case tables that overflowed the flat RAM region, and
  `libutf`'s `tolowerrune`/`toupperrune` returned `int` instead of `Rune`.
- `0011-tail-cat-maux-conformance.patch`: promotes `cat` and `tail` to the
  workstation card (`SBASE_PORTS` in `scripts/build-direct-workstation-image.sh`)
  and gives them separate, explicit maux text contracts:
  - `cat` is a byte-exact raw copier on stdin/stdout (binary mode on fd 0/1,
    static 512 B read/write buffer). Unix LF (`$0A`), Apple II CR and high-bit
    CR (`$0D`/`$8D`), CRLF and mixed bytes round-trip verbatim; `-u` is
    accepted for compatibility.
  - `tail` line modes (`-n`/`-N`/`+N`/default) and `-m` decode input byte-wise:
    clear bit 7, map LF, CR (`$0D`/`$8D`) and CRLF (including a CRLF pair split
    across read chunks) to one LF, keep blank lines and the final unterminated
    line verbatim. Output uses the maux text layer (`LF` -> `$8D`, high bit
    set). `tail -c` is raw bytes and binary on fd 0/1. Both paths read in 512 B
    chunks; dynamic buffers grow geometrically (max `0x4800` B, inside tail's
    heap limit) and trim via an offset with amortized O(N) compaction, so no
    scan is O(N^2).
- `0013-maux-wc-cut-paste-raw-io.patch`: maux 65C02 ports of `wc`, `cut`
  and `paste` with raw fd I/O (`maux_set_binary(0, 1)` for stdin), explicit
  LF/CR/CRLF text decoding (bit 7 clear, bare `$0D`/`$8D` -> LF, CRLF pair
  across read boundaries collapsed to one LF), 1 KiB batched reads/writes,
  bounded 4 KiB line buffers with clean `line too long` errors (flushing
  buffered output before the diagnostic), and linear scans (no `O(N^2)`).
  These three promoted ports (A2-3092) plus `cat`/`tail` (A2-3093) use a
  separate `libutil-oz.a` build at `-Oz`; the other sbase ports keep the
  original `-Os` build. Promoted to `PORTS_SBASE` and staged on
  `build/disks/maux-direct-workstation.hdv`.

Build: `make ports` puts `build/bin/ports/*.bin` into `build/disks/maux-ports.po`
and `make maux-unix` installs them into `build/disks/maux-unix.po`. The five
promoted sbase ports (`wc`, `cut`, `paste`, `cat`, `tail`) build with
`-Oz -ffunction-sections -fdata-sections` using the separate `libutil-oz.a`;
the other sbase ports keep the `-Os` build. `/bin/{wc,cut,paste,cat,tail}`
are staged on `maux-direct-workstation.hdv`; `/bin/cat` and `/bin/tail` are
recorded in the card's `wozix-bin-manifest-v1` JSON manifest, and
`/bin/{wc,cut,paste}` also have rows in `/etc/bin-manifest.txt`.
