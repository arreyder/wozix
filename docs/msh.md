# msh — Compact POSIX-Subset Shell for maux (Apple IIe 65C02)

`msh` (`apps/maux/msh.c`) is a native C POSIX-subset shell engineered for a single 64 KiB RamWorks III bank on the Apple IIe under `maux` 1.0, while also compiling cleanly for Linux host differential testing (`gcc -DMSH_HOST`). Stock `/bin/sh` is preserved unmodified on all images so existing upstream gates stay green.

## Architecture & Memory Budget

- **Binary size:** ~46.4 KiB flat ProDOS `BIN` (`$0800-$BD9C`, keeping `$BE00-$BEFF` clear for `maux`'s spawn-zeroed `BC_ZPAGE`).
- **Language Card overlay (`MAUX_LC=1`, `sdk/maux/llvm-mos/link-lc.ld`, `crt0-lc.S`):** `11,723 B` of cold shell code (`$D000-$FDCB` in `LCBANK2_RAM` `$C08B`) is copied once per bank on cold load and overlaid in `$0800-$BEFF` by `.bss` + heap, leaving **`8,055 B` (~7.9 KiB) of free heap** + 2 KiB soft stack. See [docs/lc-overlays.md](lc-overlays.md) for the full memory map and bank-switching specification.
- **`fork()` LC reload (`msh_fork()`):** Because `maux`'s `fork()` ABI (`procfork.s`) copies `$0000-$BEFF` and leaves the child's `$D000-$FEFF` blank, `msh_fork()` reloads the `.lc` slice into `$D000+` from `self_path` (`/bin/msh`) immediately in the child (using low-RAM code only, re-latching `$C08B` per chunk). Normal external commands and external pipelines use direct `maux_spawn()` with zero `fork()` overhead.
- **Zero-stdio / zero-bloat build (`MAUX_NOSTDIO=1`):** Direct `read()`/`write()`, in-place pointer-sliced execution (no AST heap bloat), single `"NAME=VAL"` variable store (zero-copy `envp`), raw ProDOS directory walking, zero-fd `MLI_GETINFO` `PATH` lookup, and direct `SYS_TTYMODE` raw terminal control.
- **9-stage pipelines inside scripts:** Script files are slurped and closed before execution, and pipes are created stage-by-stage (closing spent fds immediately), staying within `maux`'s 8 fds/process limit and supporting up to 9 concurrent stages (`PIPE_COUNT = 8`).

## Supported Shell Language

| Category | Supported |
|---|---|
| Quoting & escaping | `'...'`, `"..."`, `\char` |
| Variables & expansion | Unlimited `NAME=val`, `$var`, `${var}`, `${#var}`, `${var:-w}`, `${var-w}`, `${var:=w}`, `${var=w}`, `${var:+w}`, `${var+w}`, `$?`, `$$`, `$!`, `$#`, `$*`, `$@`, `$0`–`$9`, `IFS` field splitting |
| Arithmetic | `$(( ... ))` with `+`, `-`, `*`, `/`, `%`, `==`, `!=`, `<`, `<=`, `>`, `>=`, unary `+`/`-`/`!`, parentheses, variable references |
| Globbing | `*`, `?`, `[...]` / `[!...]` / `[a-z]`, sorted lexicographically |
| Pipelines | Up to 9 concurrent stages (`cmd1 \| cmd2 \| ...`), `!` pipeline negation, subshells & compound commands (`cmd \| while read line`) in pipelines |
| Redirection | `<`, `>`, `>>`, `N<&M`, `N>&M`, `N<&-`, `N>&-`, `<<EOF`, `<<'EOF'`, compound redirections (`for ... done 2>/dev/null`), persistent `exec N>...` / `exec N>&-` |
| Command substitution | `$(...)` including arbitrary nesting (`$(echo $(echo ok))`) |
| Control flow | `;`, `&&`, `\|\|`, `if`/`elif`/`else`/`fi`, `while`/`until`/`do`/`done`, `for`/`in`/`do`/`done`, `case`/`in`/`esac`, `{ ...; }`, `( ... )`, `break [n]`, `continue [n]` |
| Functions & scripts | `name() { ... }`, positional params `$1`–`$9`/`$#`/`$*`/`$@`, `return [n]`, `msh script [args]`, `msh -c cmd`, `msh -e`, `. file`, `eval` |
| Background jobs | `&`, `$!`, `wait`, `wait $pid ...`, automatic zombie reaping |
| Builtins | `:`, `true`, `false`, `cd`, `export`, `unset`, `set -e/+e`, `shift`, `exit`, `return`, `break`, `continue`, `eval`, `.`, `read`, `test`, `[`, `wait`, `exec` (external `/bin/echo`, `/bin/pwd`, `/bin/kill` used via direct `maux_spawn`) |
| Interactive editing | Raw-mode VT100 line editor: Backspace/Del, Ctrl-U clear, Ctrl-C cancel, Ctrl-D EOF, 8-entry Up/Down history, Tab filename completion |

## Intentional Deviations from Full POSIX / Bash

- No `` `...` `` backtick substitution (use `$(...)`), no `<<-` tab-stripping heredocs, no `${var#pat}`/`${var%pat}` substring stripping, no `~` tilde expansion (use `$HOME`), no `jobs`/`fg`/`bg` job control, no `trap`, no temporary prefix assignments (`VAR=1 cmd`; use `VAR=1; export VAR; cmd`).
- Line length cap 255 bytes (`MAX_LINE`); max 40 expanded arguments per command (`MAX_ARGS`); max 9 pipeline stages (`MAX_PIPE`, matching kernel `PIPE_COUNT = 8`); max 16 tracked background PIDs (`MAX_JOBS`).
- Interactive line editor supports end-of-line editing, Backspace, Ctrl-U, history recall, and Tab completion (mid-line cursor insertion omitted to keep binary size < 46.5 KiB with >= 8 KiB heap).

## Known limits

- **Script size (F10): mitigated, ceiling ~3.4 KB; a full fix needs an owner-gated LC/libmaux option.** `slurp_fd` grows the script buffer one 255 B `read()` at a time (A2-1944; was 128 B), and the guarded allocator in the 9670 B heap window (`$983A..$BE00`) coalesces only backward, so the largest script that slurps with an empty heap is ~3.4 KB (HOST model; was ~2.2 KB). `scripts/test-os-dogfood.sh` caps staged guest scripts at `SLURP_CAP=3000` B, and `scripts/check-a21944-slurp-heap.py` asserts the cap fits, 3500 B OOMs and the margin stays >=256 B (A2-1959). In-binary fixes (grow-in-place, allocator hint, `exec_cmd` reclaim) all exceeded the `$BE00` ceiling by >=107 B (A2-1953/1956/1957); loading msh past `$BE00` into the LC or resizing libmaux is not authorized.

## Verification

- **Host differential check:** `gcc -O2 -DMSH_HOST -o build/host/msh apps/maux/msh.c` verified against `/bin/sh` (`dash`).
- **Emulated 65C02 acceptance suite:** `make unix-accept` (`a2test unix-accept -spec tests/unix/acceptance.json -shell msh -image build/disks/maux-unix.po`) — **22/22 PASS** on `maux apple2e 1.0 1.0 65c02` in MAME 0.285.
- **Interactive MAME smoke test:** `build/tools/a2test emu -only maux-msh`.
