# Upstream contribution register

The owner authorizes internal review in verified private repositories
under the project owner's authorized personal GitHub account. Upstream URLs are source
provenance and fetch endpoints. External PRs, issues, comments and
maintainer contact require separate owner authorization.

The [Unix roadmap](docs/unix-roadmap.md) records the sequence of
integration work. The [existing contribution packages](docs/upstream/README.md)
retain the evidence and reproductions that predate the migration.
The private [publication procedure](https://[private-lab-repository])
records destination and history review status.

| Project | Revision and proposal | Qualification and publication blocker |
| --- | --- | --- |
| [LLVM-MOS](https://github.com/llvm-mos/llvm-mos) | Base `a40207a371b60ff787ece46817d9c0f62eada719`, source patch `7e528a1e9315e38a0fc2c5435ab5814d3910759d`, locally staged `exp/mos-cmpzero-repair` at `f1ddccdc7d7e93b7fc2e62824366f6d256428c63`. [Patch and reproduction](docs/integration/llvm-mos-flag-repair.md) | Qualified in MOS lit, mos-sim and MAME. Fetched the exact non-shallow ancestry. The upstream test dumps include captured contributor directory and environment metadata. This holds transfer of the unmodified history. The repair, regression suite and exact upstream pin remain preserved locally. Agent 2 owns replacement qualification. |
| [maux](https://github.com/maux-os/maux) | MIT v1.0 `599db109a251b7e774198aaeadbb632b77592975`. Frozen patch stack `exp/apple2-lab-0001-0010` at `c641efb8040441a8539178e91a0258fac81573e4`. [Build and patch notes](os/maux/README.md) | Keep the committed patch sets and their integration checkpoints in the lab. The local frozen source checkout is a reproducible comparison base. A separate remote can be reconsidered for independently maintained changes after vintage archive and disk fixture clearance. E13 remains withdrawn. |
| [MAME](https://github.com/mamedev/mame) | W65C02 timing candidate E9 targets `mame0285` (`f379cd060ac3b2bd567ebbd0957aed059d6895ff`). [Lua reproduction and proposed patch](docs/upstream/E9-mame-w65c02-shift-absx/) | Keep the pinned patch package in the lab. A separate repository adds a large upstream history to audit for a single patch. |
| [A2osX](https://github.com/A2osX/A2osX) | Release series `0.95` (`c483f7b04e9ae27007ccd8ee4e869000cdafeae5`), Uthernet TxLength order E17. [Patch procedure and measurements](docs/upstream/E17-a2osx-uthernet-txlength/) | Keep the disk transformation and reproduction package in the lab. The GPL v2 source and its distributed floppy and ProDOS-related files have separate provenance questions. Controller hardware remains a separate question. |
| [FujiNet tnfsd](https://github.com/FujiNetWIFI/tnfsd) | MIT base `f32f49c65a90be4fdeeb920128b3513a9ed29f91`. `exp/apple2-lab-patch` at `3226d29d863a25d7e22df513ea17540279e11731`. [Bind-address patch](third_party/patches/tnfsd/) | Complete staged history scanned. The Linux build succeeded and its usage displays the bind-address option. Historical MIT service executables are part of upstream history. The two reviewed refs are published in the verified [private repository](https://[private-repository]) and passed a fresh-clone integrity check. |
| [ii-pix](https://github.com/KrisKennaway/ii-pix) | BSD-2-Clause base `f55e878b8eb2643d040c683110e263074f0c8ab6`. `exp/apple2-lab-patch` at `58c79b5ced3c781b6649e1ace64727f4847e2539`. [Lazy import patch](third_party/patches/ii-pix/) | Keep the one-file lazy-import change as a pinned lab patch. A full mirror would require tracing historical example disk images and their derivatives to their licenses. |

## Secondary emulator candidates

The [differential suite](docs/research/secondary-emulator.md) adds an
independent Apple2TS timing witness to MAME E9 and quantifies a separate
VIA timer difference. Preserve the E9 patch and attach the paired timing
results for owner review. Keep the VIA result as a hardware-verification
candidate. Apple2TS could expose a supported frame step and snapshot API
for headless tests. Upstream maux could clarify how to run its referenced
`check-apple2ts` target or guard the cross-check when the recipe is absent.

## tnfsd bind-address candidate

Review the standalone [private comparison](https://[private-repository])
against the preserved FujiNet baseline. The corresponding lab patch
is [0001-add-bind-address-option.patch](third_party/patches/tnfsd/0001-add-bind-address-option.patch).
The change adds an explicit IPv4 listen address for the TNFS daemon.
The retained checkout uses the original upstream as a fetch-only remote.

```sh
git clone https://[private-repository] tnfsd
git -C tnfsd switch --detach 3226d29d863a25d7e22df513ea17540279e11731
make -C tnfsd/src OS=LINUX ENABLE_CHROOT=no ATARI_BOOT_ASM= clean all
mkdir -p tnfsd-test-root
tnfsd/bin/tnfsd -b 127.0.0.1 -p 16384 -r tnfsd-test-root
```

The Linux build passed. A temporary loopback run verified the daemon's
tracked UDP socket was bound to `127.0.0.1`. The source license and
historical service executable objects remain from the upstream baseline.

## maux kernel and SDK candidates

The [hardening register](docs/upstream/maux-contribution-register.md)
identifies independently reviewable fixes and their test evidence.
The upstream ABI documentation candidate describes the `JSR $FF00`
requirement for blocked-call retries. `SYS_KSTAT` fast paths and
`SYS_POLL` are optional upstream kernel proposals. Keep the SDK
retry fix, pipe write loop, errno mapping and linkage, Language Card
overlay checks, and the compiler sandbox in the lab. `maux_poll()`
can accompany `SYS_POLL` if an upstream kernel proposal is prepared.
The 128-byte pipe atomicity proposal remains a design. The SDK
advertises `PIPE_BUF = 1`. The [integration evidence](docs/integration/upstream-candidates.md)
also records the independent TCP peer validation.

Agent 3's SDK qualification extends the register with descriptor validation,
archive granularity, weak fd-backed stdio, Language Card build identity, and
the repaired LLVM-MOS sandbox overlay. The errno split overlaps `c1108cb`.
The weak stdio design is a possible LLVM-MOS SDK contribution. The portable
overlay and the a2cc cache recovery are lab integration changes.
[Private SDK qualification register](https://[private-lab-repository])

The root project also contains deliberately licensed decoder ports and
patches for sbase and A2Pico. Retain their provenance and associated
source pins. They continue to be reconstructed by the lab's build
scripts. Their dependency checkouts are outside the lab's Git history.

For the compiler handoff, use the exact [build inputs, hashes and cost
measurements](docs/integration/llvm-mos-flag-repair.md). Patched CTCP
passes the exact 0001–0008 peer gate and reports failure on 0001–0010
in the extended diagnostic. The verified cc65 CTCP build passes both
peer gates. [Network investigation](docs/integration/llvm-mos-cmpzero.md)

Agent 2's later integration stack with the repaired kernel and rebuilt
compiler passed three independent nine-peer scale audits.
[Integration results](benchmarks/results/integ/qual-compiler/scale-peers-summary.txt)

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

## maux: `PRC_PIPE` allocation leak on failure paths (stock maux 1.0)

**Status:** reproduced on unmodified stock maux 1.0 in MAME 0.285; fixed
locally by patch 0011; **not reported upstream** (owner approval needed).

| Item | Detail |
|---|---|
| Upstream | maux v1.0 `599db109a251b7e774198aaeadbb632b77592975`, `src/kernel/process2.s` `PRC_PIPE` |
| Defect | the routine unwinds only its first two failures. If the write end's fd allocation fails (`PRC_FND_FR_FD`, the caller has exactly one free fd in 3–7), `PALOBJ_W` has already taken a write OFT entry and set `PIPE_WREFS` to 1 with no PCB referring to it: **one OFT slot (of 15) and one pipe slot (of 8) leak for the whole boot**, surviving the caller's exit. `PALOBJ_W` failure and a bad user output address (`PWRPAR_BYTE`) leak the already-bound fds and OFTs for the process lifetime and occupy the caller's fd slots. |
| Reproduction | `apps/maux/cpipeleak.c` via `scripts/test-pipe-leak.sh --repro-stock` on `third_party/cache/maux-1.0.po`: `CPIPELEAK FAILED` (stolen fd 7 on path A; stolen fds and later `EAGAIN`/`$E1` on path E) |
| Fix | `third_party/patches/maux/0011-kernel-pipe-atomic-rollback.patch` (Agent 3, `125c36d`, integration `3bc3ea1`; comments rewrapped to the 64-character Merlin limit in integration, code byte-identical): every failure unwinds what was allocated, via `PRC_DEC_OBJ` and `PCLS_ONE_FD`, and leaves through `PRC_FAIL_A`. +35 B flat kernel; no KBSS, KSEG or LSEG change |
| Regression evidence | `CPIPELEAK OK`, 20 checks × RAMWorks 1, 2, 4 and 8 MiB (five failure paths, a nine-child cross-exit, post-failure recovery); gate stage `pipe-leak` |
| Integration review | the unwind order is safe: `PCLS_ONE_FD` and `PRC_DEC_OBJ` don't touch `PRC_PARM`, so the read fd saved at `PRC_PARM+2` survives the write-end close ([review notes](docs/integration/rc2-review.md)) |
