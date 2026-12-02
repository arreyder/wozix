# Upstream behaviour discrepancies and contributions (register)

Nothing listed here has been reported or submitted upstream. No
external publication or upstream submission happens without the
owner's explicit approval (owner decision D1).

Related registers:
- [docs/upstream/](docs/upstream/README.md): prepared packages
  (E9 MAME, E13 maux, E17 A2osX, local patch series);
- [docs/integration/upstream-candidates.md](docs/integration/upstream-candidates.md):
  integration contribution candidates (LLVM-MOS CmpZero repair,
  accounting, SDK retry, pipes, overlay identity, acceptance design);
- `docs/upstream/sdk-qual-candidates.md` on `feat/maux-stdio-qual`
  (Agent 3: Q1–Q5).

## Upstream libc behaviour discrepancies (reported 2026-12-01)

Found by Agent 3's stdio compatibility suite (`apps/maux/cstdio.c`,
`scripts/test-stdio-compat.sh`, `docs/integration/rc-and-stdio-handoff.md`)
on `feat/maux-stdio-qual` at `7f20874`, MAME 0.285.
- **Status:** reported, not yet reproduced independently by
  integration, not reported upstream.
- **Not in the initial release candidate:** the suite and the maux
  `ministdio` it qualifies; they're preserved for post-RC qualification.

| ID | Upstream | Behaviour observed | Expected (standard) | Impact on maux | Evidence |
|---|---|---|---|---|---|
| L1 | **llvm-mos-sdk** `stdio-full.c` (PDCLib-derived) | `ungetc()` at end of file is **rejected** and `_FEOF` stays set | ISO C99 §7.19.7.11: a successful `ungetc` clears the end-of-file indicator, and the pushed-back byte is readable | LLVM-MOS programs using full stdio can't push back after EOF; maux's `ministdio` and cc65 behave per the standard | `cstdio` check 4b: ministdio PASS, stdio-full **diverges**, cc65 PASS |
| L2 | **llvm-mos-sdk** `stdio-full.c` | after a write fails with `EPIPE`, the buffer index (`bufidx`) **stays non-zero**, so the next flush or `_stdio_closeall()` **re-emits stale bytes** | a failed flush shouldn't leave already-failed data queued for re-emission; error state via `ferror` | a broken pipe can produce duplicated or stale output later in the same process. Passes only when isolated in a fork child that `_exit()`s | `cstdio` check 5: stdio-full PASS isolated, **diverges** in-process |
| L3 | **cc65** `libsrc/common/fputs.s` | `fputs()` returns `EOF` on a write error **without setting the stream error flag** (`_FERROR`); `fputc()` does set it | C99 §7.19.7.4 and §7.19.1: on a write error the error indicator is set and `ferror()` reports it | cc65 programs can't detect an `fputs` failure through `ferror()`; `fputc` is correct | `cstdio` check 5: cc65 `fputc` PASS, `fputs` **diverges** |

**Next steps (post-RC; owners: Agent 3 for reproduction, owner approval
for any report):**
1. Reduce each to a standalone reproducer against the upstream release
   in use: llvm-mos-sdk v23.4.0 and cc65 V2.19 `2fa92f9`.
2. Check upstream's current main for an existing fix.
3. Only with approval: report or contribute, with the reproducer.
