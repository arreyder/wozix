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
| sha256sum | sha256sum.c, libutil (crypt, sha256, eprintf, fshut) | 0001, 0002, 0003, 0008, 0009, 0010, 0012, 0014, 0015 |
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
- `0011-tail-cat-maux-conformance.patch`: promotes `tail` to the workstation
  card (`SBASE_PORTS` in `scripts/build-direct-workstation-image.sh`) and gives
  it an explicit maux text contract.  It touches only `tail.c`; the shared
  `util.h` `maux_getline()` hunk was dropped (A2-3356 PORT-01), so all other
  sbase ports keep their exact base bytes.  Native release `/bin/cat` stays
  unchanged (byte-exact raw copier and EISDIR refusal already; main patch
  0044 fixes its A2-3146 open-error fallthrough independently, and keeping
  native cat avoids +9,761 B of sbase-cat bloat for no LF-specific need).
  - `tail` line modes (`-n`/`-N`/`+N`/default) and `-m` decode input byte-wise:
    clear bit 7, map LF, CR (`$0D`/`$8D`) and CRLF (including a CRLF pair split
    across read chunks and across the initial/follow boundary of `-f`) to one
    LF, keep blank lines and the final unterminated line verbatim. Output
    converts to the maux text-layer bytes (`LF` -> `$8D`, high bit set) and
    writes fd 1 in binary mode in one call, so a large window is one syscall
    rather than the stdio text-layer per-255-byte loop. `-f` follow data uses
    the same decode and carried CR state; a zero-count follow (`-n 0 -f`,
    `-c 0 -f`, `-m 0 -f`) seeks a regular file to EOF before the follow loop
    so only appended bytes are shown, and a timerless/COOP machine (the
    `sleep(1)` result reports `ENOSYS`) exits 1 with the native-compatible
    `tail: -f: no timer (needs a mouse card or Mockingboard)` diagnostic after
    the initial tail output. `tail -c` is raw bytes and binary on
    fd 0/1. All modes read in 512 B chunks and share one bump-allocated
    `0x4800` B buffer taken once from the SDK heap window
    (`__heap_start..__stack-0x800`), avoiding libc malloc/free; tail keeps
    9 KB+ windows on large inputs by compacting dead prefixes before the cap
    check, in amortized O(N) time. The retained line/`-m`/`-c` window has a
    hard limit of `0x4800` B (18,432 B); over-cap input exits 1 with
    `tail: input too large (retained window > 0x4800 bytes)`.  Line-mode
    overflow drops the oldest line(s) and fails only if a dropped line is
    still in the final N-line window (long-prefix/short-suffix inputs succeed);
    a completed line that exactly fills the `0x4800` B cap is dropped when a
    following line arrives rather than failing as a partial line. Directory
    operands are refused via `stat()` before `open()` (maux
    `fstat()` reports an open directory fd as regular) with
    `tail: <name>: Is a directory` and exit 1.
- `0013-maux-wc-cut-paste-raw-io.patch`: maux 65C02 ports of `wc`, `cut`
  and `paste` with raw fd I/O (`maux_set_binary(0, 1)` for stdin), explicit
  LF/CR/CRLF text decoding (bit 7 clear, bare `$0D`/`$8D` -> LF, CRLF pair
  across read boundaries collapsed to one LF), 1 KiB batched reads/writes,
  bounded 4 KiB line buffers with clean `line too long` errors (flushing
  buffered output before the diagnostic), and linear scans (no `O(N^2)`).
  These three promoted ports (A2-3092) plus `tail` (A2-3093) use a separate
  `libutil-oz.a` build at `-Oz`; the other sbase ports keep the original `-Os`
  build. Promoted to `PORTS_SBASE` and staged on
  `build/disks/maux-direct-workstation.hdv`.
- `0015-sha256sum-binary-stdin.patch`: `sha256main()` sets fd 0 raw with
  `maux_set_binary(0, 1)` for both no-operand and `-` stdin operands (A2-3761,
  gh#48). 0008 had bypassed `cryptmain()`'s 0003 `maux_set_binary(0, 1)`,
  leaving binary stdin text-translated in normal digest mode; `-c` check mode
  keeps its fd 0 text list reader.

Build: `make ports` puts `build/bin/ports/*.bin` into `build/disks/maux-ports.po`
and `make maux-unix` installs them into `build/disks/maux-unix.po`. The four
promoted sbase ports (`wc`, `cut`, `paste`, `tail`) build with
`-Oz -ffunction-sections -fdata-sections` using the separate `libutil-oz.a`;
the other sbase ports keep the `-Os` build. `/bin/{wc,cut,paste,tail}` are
staged on `maux-direct-workstation.hdv`; all four promoted binaries have rows
in the on-card `/etc/bin-manifest.txt` 7-column TSV (`wc`/`cut`/`paste` from
patch 0013, `tail` from patch 0011), alongside the A2-3119 rows for patched
native `sort`/`uniq` and the A2-3199 rows for native `echo`/`printf`, and the
deterministic `wozix-bin-manifest-v1` JSON manifest beside the card covers all `/bin`
entries (including retained native `/bin/cat`, which is recorded as release
provenance). `scripts/check-a2-3093-native-cycles.py` measures the promoted
tail port against the replaced native-asm binary on >=16 KiB file/stdin/pipe
corpora (same sim `--profile` harness, no-op baseline subtraction and +10%
ceiling), and `scripts/check-a2-3093-tail-cat-size.py` reports tail
binary/BSS/heap deltas and re-verifies the promoted sbase manifest rows
against the shipped card bytes.
