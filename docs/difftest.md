# Differential testing: native maux commands vs Linux

`a2test difftest -spec tests/diff/SUITE.json` (or `make difftest` for every
suite) runs each case's command line on maux 1.0 in MAME and on the Linux
host, then compares what both did. Results: a table on stdout and
`build/reports/difftest-SUITE.json` (machine-readable, one object per case
with both sides' stdout, stderr, status and files, the verdict and every
mismatch). Exit status 1 if any case FAILs or ERRORs. Two optional flags:
`-image FILE` runs the guest side from an explicit disk image instead of the
suite's `image` (absolute as-is; relative resolves from the caller's working
directory), and `-out FILE` additionally writes the result table as Markdown
(parent directories created; nothing extra is written when `-out` is omitted).

## How a run works

1. The suite's image (e.g. `build/disks/maux-ports.po`) is copied to
   `build/difftest/SUITE/in.po`. Each case gets a directory `/tmp/dt/cN`
   (ProDOS `TMP/DT/CN`) holding its fixture files, imported byte-exact
   with `acx --raw`; stdin, if any, is the file `ZZIN`.
2. One maux shell script runs every case:
   `cd /tmp/dt/cN; ARGS < ZZIN > ZZOUT 2> ZZERR; echo $? > ZZRC`
   (stdin is `/dev/null` when the case has none), then prints
   `DIFFTEST-DONE`. A run without that marker is an error, not a result.
3. After MAME exits, the scratch disk is read with `internal/prodos`
   (`ReadFile`): ZZOUT/ZZERR/ZZRC and every other file left in the case's
   directory.
4. The same fixtures go into a fresh host directory and the reference
   command runs there with `LC_ALL=C`: `ref_args`, else the same argv with
   `reference_prefix` prepended to the command name. **The reference is
   GNU coreutils**: on this host (Ubuntu 26.04) the plain names are uutils
   0.10 (Rust) and GNU coreutils 9.7 is installed as `gnu*`, so suites set
   `"reference_prefix": "gnu"`. The versions used are in the report.

## Spec

```json
{"suite": "checksums", "image": "build/disks/maux-ports.po",
 "reference_versions": ["sha256sum"],          // first --version line, recorded
 "reference_prefix": "gnu",                     // Linux side runs gnusha256sum ...
 "frames": 0,                                   // 0: 900 + 240 per case
 "cases": [
  {"name": "sha256-hello", "args": ["sha256sum", "a.txt"],
   "files": {"a.txt": {"text": "hello\n"}},
   "stdin": {"random": 3000, "seed": 1},        // text | hex | random+seed | repeat+count
   "stderr": "present",                         // exact | present (default) | ignore
   "known": "why this differs"}]}               // optional, see verdicts
```

`input` encodes the case's text fixtures and stdin **on the maux side
only**: `raw` (default), `cr`, or `hicr` = maux's own text convention
(bit 7 set, `$8D` line ends), which maux's native text tools expect -- fed
LF text they see one long line (measured: `wc` counted 0 lines). With
`hicr`, files maux leaves behind are decoded like stdout. `stdout:
"fields"` compares whitespace-separated fields line by line, for output
whose padding POSIX leaves open (`wc`, `uniq -c`, `od`); it is declared
per case, never a default. Byte-oriented tools (`od`, `cksum`) get `raw`.

Fixture names must be legal ProDOS names (letter first, letters, digits
and `.`, at most 15) and must not start with `ZZ`; the runner refuses
anything else rather than renaming it. Arguments must be printable and
single-quote-free (maux `sh` quoting); the runner refuses otherwise.
Random fixtures use Go's `math/rand` with the given seed, so they are the
same on every run and on both sides.

### maux `sh` builtins shadow bare command names

maux `sh` runs a bare `test`, `[`, `cd`, `exit`, `export`, ... as a
**builtin** (`testeval.s` and friends), so a bare name never reaches the
`/BIN` port binary -- a `test` case would silently exercise the shell
builtin, not the sbase port. To differential-test a shipped port, invoke
it by absolute path on the maux side and keep the bare name as the host
reference via `ref_args`:

```json
{"name": "test-str-eq", "args": ["/bin/test", "abc", "=", "abc"],
 "ref_args": ["test", "abc", "=", "abc"]}
```

`args` is the maux `sh` command line; `ref_args` (when present, else
`args`) is the host reference command line. Use this for every port whose
name is also a shell builtin (`test`, `[`, `echo`, `printf`, `pwd`, ...).

## What is compared, and what may be normalised

| field | rule |
|---|---|
| exit status | exact |
| stdout | exact, after decoding maux text (below) |
| stderr | `present` (default): both empty or both non-empty -- message wording legitimately differs between implementations, but one side failing silently is caught. `exact` when wording matters. |
| files | every file left in the case directory, by name (case-insensitive: ProDOS) and exact bytes |

**The only normalisation is maux's text convention.** maux programs write
text to the terminal and to redirected fds 0-2 with bit 7 set and `$8D`
line ends; the SDK does this for C programs too. Output whose bytes *all*
have bit 7 set is decoded (clear bit 7, CR -> LF). Output with *no* high
bytes is compared raw. Output that mixes both is reported as a mismatch,
never repaired. This decoding cannot distinguish a program writing `\r`
from one writing `\n` (both become `$8D`), which is a real limit of the
maux text convention, documented in sdk/maux/POSIX.md.

Not normalised, on purpose: filename case in output (the program prints
what it was given), messages, exit codes, trailing whitespace.

## Verdicts

| verdict | meaning |
|---|---|
| PASS | identical under the rules above |
| FAIL | a difference with no explanation recorded: a defect until shown otherwise |
| KNOWN | the case carries `known` (a documented, understood difference) and still differs. Reported, never counted as a pass |
| FIXED | the case carries `known` but now matches: delete the `known` |
| ERROR | the case could not be run (bad fixture name, maux run incomplete) |

## Suites

| suite | image | cases | status |
|---|---|---|---|
| `tests/diff/coreutils.json` | maux-ports | 67 cases, 25 of maux's native commands (cat head tail wc sort uniq tr cut grep sed nl fold expand paste comm join tsort basename dirname expr printf true false od cksum), `"input": "hicr"` (maux text) except byte tools | 55-case baseline: 51 PASS, 4 KNOWN (od's documented hex offsets); A2-2092 added 12 option-matrix cases (head/tail -n, wc -w/-c, sort -n -r, grep -v -c / -i -v, cut -b/-s, tr -c/-d -s), not yet MAME-qualified |
| `tests/diff/checksums.json` | maux-ports | vs GNU coreutils 9.7; 19: sha256sum (NIST vectors, padding boundaries 55/56/64/119, seeded random 3000 B, two files, missing file, stdin, `-c` ok/bad), sha1sum, md5sum | 19 PASS (2026-11-30) |
| `tests/diff/native-extra.json` | maux-unix | 40 cases (A2-2092 added `du-s`, known ProDOS-block difference; A2-2306 added bounded `ls` `-1`/`-d`/`-l`/`-a`/`-al`/`-R` and directory `du -s`/`-a` cases with host-reference/coverage checks in `cmd/a2test/difftest_native_extra_test.go`); HOST option matrix in `scripts/test-command-option-matrix-host.py` | not yet MAME-qualified |

A2-2407: `scripts/test-cmd-options-diff-host.py` (previously not called
by any gate) now validates the coreutils/rgrep/option-matrix option specs,
host-runs all 176 option-case GNU references, and runs in both
`test-trunk-ci.sh --host-only`/`--full` and `test-host-scripts.sh`. The
HOST option matrix (`scripts/test-command-option-matrix-host.py`) adds
missing valid combinations (sort `-ru`/`-nu`/`-rnu`, grep/rgrep
`-i -v`/`-v -n`/`-i -c`, cut default-tab `-f` and `-b -n`/`-c` lists,
tr `-C` and `-c -s`, wc `-m`/`-lm`/`-lwm`, tar `-cvf`/`-xvf`), explicit
head/tail `-n`/`-c`/default rows, and a required-coverage audit for every
Owner P1 command flag.

What difftest has found so far:
- **SDK defect, fixed:** C programs crashed on maux's warm respawn (a second
  run of the same program reuses its bank without reloading the image,
  so initialized `.data` kept the previous run's values). Every second
  case failed with status 133 (killed by BRK). Fixed in both crt0s
  (sdk/maux/README.md, "Warm respawn").
- **GNU compatibility, fixed by a port patch:** sbase names stdin
  `<stdin>`, GNU `-` (ports/sbase/patches/0001).
