# Executable-load cycle accounting, warm spawn, and a direct-to-bank loader (A2-2118)

Status: HOST measurement + design. No kernel, VFS-bank or guest-ABI change ships
with this note; the instrumentation is `sim.c --count/--count-a/--fill-aux` and
`scripts/a22118-exec-acct.py` / `scripts/test-a22118-fsctr.py`.

## Method (the A2-2085 reference methodology)

Every number is a **differential**: two runs that differ in one controlled thing,
in the cycle-exact `sim.c` harness (vrEmu6502 W65C02, Apple //e MMU, 64 RamWorks
banks, instant SmartPort card, 1.0218 MHz), cycles counted from the Return key to
the END marker.

* **Load cost** — two probe programs with identical code and BSS that differ only
  in 27,000 B of `.rodata` (`pz` 1,356 B, `pp` 28,369 B), each spawned cold in a
  fresh boot. `cycles(pp) − cycles(pz)` is the cost of 27,013 more bytes; the
  `--profile` difference, folded by stage, says where it goes; the work counters
  say how many calls, blocks and copies each byte took.
* **Warm spawn** — `X` vs `X; X` in one boot; the second run is the warm spawn.
  A `:` / `:; :` builtin pair is subtracted from both columns.
* **Work counters** — `sim.c --count NAME=C:ADDR` counts instructions that start
  at ADDR in context C (`k` kernel, `v` VFS bank, `u` process), so a counter on
  a routine's first instruction counts calls; `--count-a NAME=C:ADDR@MEM`
  histograms a main-memory byte at that point (the VFS mailbox command at `$BF10`
  on `bank59_entry` gives VFS calls by MLI command). Addresses are resolved from
  this tree's `build/direct/obj/b59.map`, `MAUXPLAY.SYSTEM_Output.txt` and the
  LC `.lbl` files on every run, so they follow the build.

Reproduce: `python3 scripts/a22118-exec-acct.py SIM SP_BIN CARD OUTDIR`
(≈25 s for all sections, 8 parallel boots).

## 1. Where the 93.5 cycles/byte go (cold load, base `27b68e6f`)

27,013 extra bytes cost **2,525,000 cycles = 93.47 cycles/byte**; the stage table
sums to **100.0 %** of that delta.

| # | stage | cycles | c/byte | share |
|---|---|---:|---:|---:|
| 1 | bulk engine, kernel side: SmartPort bounce (`$0800`, main) → VFS cache slot (bank 59) | 530,878 | 19.65 | 21.0 % |
| 2 | bulk engine, VFS side: cache slot (bank 59) → kernel `PMLI_XFER_BUF` (main) | 406,207 | 15.04 | 16.1 % |
| 3 | `COPYOUT_ENTRY` (entry2.s, 4×-unrolled): `PMLI_XFER_BUF` → child aux bank | 371,260 | 13.74 | 14.7 % |
| 2c | VFS dispatch + READ bookkeeping (pdos `__bank59_run`: by_ref/ref_node/zone/xfer) | 267,896 | 9.92 | 10.6 % |
| 2c' | VFS bank entry + glue (32-byte ZP save/restore, `b59stub` piece loop) | 199,775 | 7.40 | 7.9 % |
| 5 | `vfs_irq_gap` (direct.s): IRQ window before every P1 piece | 178,531 | 6.61 | 7.1 % |
| 6 | timer tick / tty / scheduler tax while the load runs | 167,041 | 6.18 | 6.6 % |
| 4 | loader loop + kernel MLI / `VFS_HOOK` per 512-B chunk (procspawn3, procfd, lazyfree) | 128,915 | 4.77 | 5.1 % |
| 7 | SmartPort card firmware (**sim fake-card model**; real firmware is slower) | 64,476 | 2.39 | 2.6 % |
| 4b | direct.s glue (`dv_mli`, `dv_send`, `sp_read_blk512`) | 54,934 | 2.03 | 2.2 % |
| 4a | `COPYIN_ENTRY` in the LC (mailbox / parameter copies) | 49,128 | 1.82 | 1.9 % |
| 4c | page-0/1 entry stubs | 44,974 | 1.66 | 1.8 % |
| 3a | `BankCopy` setup per chunk (bankcopy.s) | 33,685 | 1.25 | 1.3 % |
| 9 | the process itself (crt0) | 12,825 | 0.47 | 0.5 % |
|   | other kernel (entry.s, prockstat.s, …) | 14,475 | 0.54 | 0.6 % |
|   | **sum** | **2,525,000** | **93.47** | **100.0 %** |

**Copies per loaded byte: three** (four on real hardware, where the card firmware's
own byte loop into the bounce buffer is not instant):

1. bounce `$0800` → bank-59 cache slot — 28,820 bulk-loop iterations per 27,013 B;
2. bank-59 cache slot → `PMLI_XFER_BUF` — 27,127 iterations;
3. `PMLI_XFER_BUF` → child bank — 6,648 four-byte groups (26,592 B).

The raw copy loops (stages 1, 2, 3) are **48.4 c/B (52 %)**; the other **45 c/B
(48 %)** is per-call and per-chunk structure: 53 VFS READ calls (one per 512-B
chunk) at ≈ 8.8 K cycles each of dispatch/bookkeeping/glue, 906 P1 windows with
an IRQ gap each, 53 `SCH_SWITCH` yields (one per chunk), 54 SmartPort reads.

Work per 27,013 extra bytes: `vfs_call(READ)=53 ld_chunk=53 bankcopy=53
sch_switch=53 vfs_rdblk=54 spr=54 cache_miss=27 cache_lookup=95 vfs_copyout=106`.

**Negative result (measured, not adopted).** Raising the P1 piece size
`RW_CHUNK` from 128 to 255 (the `K_CPY_LEN` maximum) on a scratch card moved
the load only 93.47 → 91.81 c/B (−1.8 %) and made the warm spawn *slower*
(352,536 → 438,868 cycles). The piece count is not the lever; the copies and the
per-READ structure are.

## 2. Warm spawn (lazy-free bank reuse) — it works; it just is not reached

`lazyfree.s` keeps a dead process's bank tagged with its program and gives it to
the next spawn of the same **absolute** path with no OPEN, no read loop and no
copy (freshness: GET_FILE_INFO mtime + the kernel's write-path invalidation).

| command (sim, one boot) | cold | warm (2nd run) | saved | tries | hits | stale | misses |
|---|---:|---:|---:|---:|---:|---:|---:|
| probe `pp` (28 KB) | 3,341,317 | 352,536 | 89 % | 2 | 1 | 0 | 1 |
| `ls /` | 4,832,308 | 1,139,884 | 76.4 % | 3 | 2 | 0 | 1 |
| `ls -al /` | 7,836,220 | 4,166,582 | 46.8 % | — | +1 | — | — |
| `lsslot` | 3,188,754 | 1,504,486 | 52.8 % | 3 | 2 | 0 | 1 |
| `ls /bin` | 11,980,865 | 8,209,841 | 31.5 % | 3 | 2 | 0 | 1 |
| `du /bin` | 9,000,865 | 7,434,841 | 17.4 % | 3 | 2 | 0 | 1 |
| `true` | 176,387 | 227,401 | — | 1 | 1 | 0 | 0 |

(`true` is already warm at its first typed run: boot scripts spawned it.)

* The warm spawn is **size-independent** (pz and pp warm both ≈ 0.35 M cycles) and
  hits for `time -p ls` (the C `time` spawns `/bin/ls`), for `cd /bin; ls`, and
  for the dogfood order (`ls -1 /bin` then `ls -al /`). A 12-command mixed
  sequence (`ls, uptime, ls -1, du, tar, lsslot, ps, df, free, id, cat, ls`)
  reclaimed **no** tagged bank: the pool is not the limit.
* **Why A2-2085 paid 3.3 M for ls.bin:** every A2-2085 sim case was a *fresh
  boot*, so each `ls` was the first spawn of `/bin/ls` — a guaranteed miss.
  Structural blockers, in order of impact:
  1. **first spawn after boot (or after the bank was reclaimed) is always cold** —
     this is the 93.5 c/B path, and on PHYSICAL it is also ~68 SmartPort block
     reads for ls.bin;
  2. **relative spawn names are never tagged or matched** (by design: spawn's
     path copier does not canonicalize): `cd /root; ../bin/pp; ../bin/pp` loads
     cold twice (counter-verified, 112+ chunks, 0 hits);
  3. **bug found:** `./name` (one component after `./`) fails to spawn at all:
     `cd /bin; ./true` → `msh: spawn: ./true`, rc 126, while `./bin/true` from `/`,
     `./../bin/true` and `../bin/true` work.
* Warm cost still includes the image's own startup (LC copy, BSS, argv, page
  zero) — for `ls /` ≈ 0.9 M of the 1.14 M.

## 3. Filesystem work counters (cold single run)

| workload | VFS block reads (=SmartPort) | cache lookups | cache misses | dir-synth blocks | dir counts | VFS copy-outs | BankCopy | loader chunks | warm try/hit/miss | VFS calls |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|---|
| `true` | 8 | 6 | 4 | 0 | 0 | 4 | 95 | 0 | 1/1/0 | GFI 2 |
| `lsslot` | 52 | 54 | 26 | 0 | 0 | 65 | 229 | 35 | 2/1/1 | GFI 4 OPEN 2 READ 25 WRITE 10 CLOSE 2 … |
| `ls /` | 88 | 135 | 44 | 0 | 0 | 149 | 262 | 68 | 2/1/1 | GFI 4 OPEN 2 READ 67 … |
| `ls /bin` | 158 | 804 | 79 | 25 | 1 | 204 | 285 | 100 | 2/1/1 | GFI 5 OPEN 3 READ 92 … |
| `du /bin` | 128 | 943 | 64 | 25 | 2 | 126 | 257 | 52 | 2/1/1 | GFI 5 OPEN 4 READ 51 GETEOF 2 … |

`dir counts` is `count_files()` (a full readdir walk at every directory OPEN);
`dir-synth blocks` is `make_dirblk()`.

## 4. Direct-to-process-bank loading: feasibility and design

**Constraint.** The bank-59 cache slot and the child image are both aux banks and
`$C073` maps one aux bank at a time, so cache-slot → child bank cannot be a
single pass; any path through the VFS cache needs a main-RAM bounce. The copy
that *can* go straight to the child is the one that starts in main RAM: the
SmartPort bounce buffer (`SP_BOUNCE`, `$0800`).

**Design D1 — `READ_TO_BANK` for loader opens, executed in the VFS bank.**
`do_open` already knows a loader open (`parms == KB_LOADER` → `PD_F_EXEC`). For
such an fd the kernel's loader passes `{child bank, user pointer, length}` in
the mailbox (one new READ variant; the kernel side is the existing chunk loop
minus its `BankCopy`). Bank 59, per zone of the file:

1. zone resident in the cache → bulk-copy slot → `PMLI_XFER_BUF` → child as
   today (coherent with dirty, unflushed slots — a just-written binary);
2. zone not resident → `sp_read_blk512` into `SP_BOUNCE` (main) and bulk-copy
   `SP_BOUNCE` → child bank directly (`BULK_BANK` = child, `$C005` RAMWRT aux,
   IRQs open as `copy` already does), **without populating the cache**;
3. a hole → zero-fill in the child.

Per cold byte this removes copy 1 into the cache (19.65), copy 2 (15.04),
copy 3 + BankCopy setup (14.99) and replaces them with one bulk copy
(≈ 13 c/B incl. setup): **≈ −36 c/B**. Serving 2 KB–4 KB per mailbox call
instead of 512 B cuts the per-READ structure (2c/2c'/4/4a, ≈ 24 c/B at 53 calls)
roughly by the call ratio: **≈ −12 to −18 c/B**, while still returning to the
loader between calls so `^C` (`LDR_INT`) and the per-chunk yield keep working.
**Modeled: 93.5 → ≈ 40–45 c/B cold (≈ 2.1–2.3× faster); ls.bin 3.3 M → ≈ 1.5 M.**

**Bank / IRQ invariants (apple2-kernel-bank-irq) the implementation must keep:**

* `$C073` is restored to `K_CURBANK` (the running process) on every exit and
  across every IRQ: the bulk engine's `BULK_BANK`/`BULK_MODE` + `irq`/
  `irq_return` path already re-selects the child bank after a tick; a READ that
  aborts mid-copy must `stz BULK_MODE` and reselect bank 59 (`$52`) — never leak
  `BANKSEL`=child or 0 (A2-805).
* SmartPort firmware runs with I=1, main ZP/stack (`ALTZP` main), RAMRD/RAMWRT
  main, and clobbers `$20–$4F` and `$60–$9F` (A2-958): the bounce→child copy
  starts only after the firmware call returns, and the bank-59 ZP save in
  `bank59_body` already covers its own cells.
* Bulk windows keep IRQs enabled (A2-1003: 115.2 k SSC); no new `sei` span longer
  than today's P1 window.
* The child bank is not yet runnable (`PRC_CHLD_BANK` during spawn) — nothing else
  writes it; a `^C` between calls frees it through the existing `:ldint` path.
* Lazy-free semantics are unchanged: the cold load still populates the bank that
  becomes the tag (`LZ_BEGIN` before, `LZ_COMMIT` after), and the GFI mtime stamp
  is taken before OPEN as today.
* 80STORE off and LC bank state as `vfs_call` forces today; `RDLCBNK2`
  untouched.

**Budget.** Kernel: the loader loop loses its `BankCopy` call and gains the
mailbox fields (net ≈ 0 B flat; any growth goes to LSEG/LSEG2, not the flat
kernel with its 63 B floor). Bank 59: ≈ 150–250 B of `.text` for the zone loop
(A2-1977 recorded the fixed-page pressure: put it out of line, NOINLINE). Gate
with `check-banked-kernel-abi.py` and `check-direct-lseg2.py`.

## 5. Ranked plan

| rank | change | where | modeled gain | risk |
|---|---|---|---|---|
| 1 | D1 `READ_TO_BANK` for loader fds (above) | VFS bank + loader | cold load 93.5 → 40–45 c/B; every first spawn | medium (bank/IRQ) |
| 2 | canonicalize relative spawn names for lazy-free tags (`PRC_CANON` is already used for invalidation keys) + fix the `./name` spawn failure | kernel spawn | relative/`./` spawns become warmable; `./x` works at all | low–medium |
| 3 | per-directory `nfiles` cache `{ino, mtime} → nfiles` (4 entries) so OPEN of a directory stops re-running `count_files()`; stat's GET_EOF stays byte-identical | VFS bank | `lstat("/bin")` 1.12 M → ~0.1 M on repeats; `ls -l /`, `du` | low |
| 4 | larger loader chunk (1–4 KB per VFS call) even without D1 | kernel + VFS | ≈ −12 to −18 c/B (per-READ structure) | low–medium |
| 5 | tty tick: skip the 12+6-byte BankCopy/COPY cell save/restore when no key is pending | kernel tty.s | ≈ −1.2 c/B on loads; all CPU-bound work | low |
| — | `RW_CHUNK` 128 → 255 | VFS | −1.8 % load, warm slower | **rejected** (measured) |

Reprofile after each step with `scripts/a22118-exec-acct.py` and keep
`scripts/test-a22118-fsctr.py` (counter invariants: chunks = ceil(size/512) =
VFS READs, SmartPort reads = VFS block reads = 2 × misses, warm hit = 0 chunks)
green — D1 will intentionally change those invariants, and the test is where the
new ones get written down.

## 6. A2-2134: what was built — loader blocks straight into `PMLI_XFER_BUF`

**D1 as designed (§4) did not fit the VFS bank.** The bank-59 image had 252 B
free below the fixed page (it must keep 16 B, `build-direct-minix-image.sh`).
A C zone loop that reads into the child bank measured 641 B, and the
assembly version measured 699 B (it adds the kernel-cell reads, the child
bank's `$C073` operand swap in the LC bulk engine, and the kernel reply).
Folding the logic into `do_read` cost +537 B. `__bank59_run` inlines
`do_read`, and llvm-mos register pressure there turns each C statement into
tens of bytes.

**Built instead: the variant with the same copy count.** The SmartPort
upcall reads the block straight into the kernel loader's `PMLI_XFER_BUF`
(`$B800`, Main), and the kernel's existing BankCopy moves it into the child.

| | copies per byte |
|---|---|
| Before | firmware → bounce `$0800` → bank-59 cache slot → `$B800` → child: 3 + firmware |
| After | firmware → `$B800` → child: 1 + firmware |
| D1 as designed | firmware → bounce `$0800` → child: 1 + firmware |

So the per-byte copy work is the same as D1. D1's other saving, 2–4 KB per
mailbox call, needs a larger kernel buffer and is not done here.

* `pdos.c`: `do_read` calls `pd_zone_src(z, inblk)` where it used to call
  `mx_cache_get` (one changed call). `pd_cout` skips the sentinel source
  `PD_IN_XFER`.
* `b59tb.s` `pd_zone_src` (234 B) takes the direct path only when all of
  these hold:
  * the fd is a loader fd (`PD_F_EXEC`);
  * the buffer is `KB_XFER` and the request is exactly 512 B;
  * nothing has moved yet in this call;
  * the read is block-aligned and not a hole;
  * the zone is not in the zone cache (a cached zone may be dirty).

  It then points `up_args`' buffer-page operand (`vfsp1_asm.s up_bufhi`,
  checked by the build) at `$B8`, issues the SmartPort upcall, and restores
  `$08`. Every other case tail-calls `mx_cache_get`.
* Kernel, VRES (`direct.res`), LC bulk engine and flat image are
  byte-identical to the base. Bank-59 text grew by 236 B, leaving 43 B free
  below the fixed page (16 B required).
* **A bug the poison test caught.** The first cut also served a short last
  chunk (for example msh's final 68 B), and the firmware wrote the whole
  512-B block into `$B800`. With aux banks filled with a byte that has bit 7
  set (`$80`/`$AA`/`$A5`/`$FF`), the boot then skipped `/etc/rc`. A zero,
  `$01` or `$55` fill booted normally. The kernel keeps live state in
  `XFER_BUF` past a short chunk, so a READ must write only the bytes it
  transfers. Requiring exactly 512 B fixed it. `test-a22134` now boots with
  five fills and checks that `/tmp/runlevel` exists.

**Result (HOST sim.c, cycle-exact; base `5c44b9bb` vs head):**

| | base | head |
|---|---:|---:|
| cold load, c/B (pp − pz) | 93.47 | **54.42** (−39.06, 1.72×) |
| pp cold spawn | 4,294,043 | 3,231,126 |
| `ls /` cold | 4,832,308 | 3,521,658 |
| `ls /bin` cold | 11,980,865 | 10,673,695 |
| `lsslot` cold | 3,188,754 | 2,613,754 |
| `du /bin` cold | 9,000,865 | 8,523,695 |
| `ls /` warm | 1,139,884 | 1,125,542 |
| `ls /bin` warm | 8,209,841 | 8,192,011 |

Re-profile of the head load (`a22118-exec-acct.py`):

* Stages 1 and 2 (bounce → cache slot, slot → `$B800`; 34.7 c/B before) are
  down to 3.6 c/B. What is left is the operand copies and the classic short
  last chunk.
* `vfs_irq_gap` fell from 6.61 to 4.33 c/B.
* What remains: `COPYOUT_ENTRY` (the one real copy) 13.72 c/B and the
  per-READ structure (2c/2c′/4/4a), about 21 c/B.
* The next lever is §5 item 4 (larger chunks), worth about −12 to −18 c/B.
  It needs `PMLI_XFR_SIZE` > 512 (kernel) or a second kernel buffer.

Warm spawn is unchanged: a single warm spawn's cost moves by up to ±30 % with
the tick phase. Base gives 352 K, 456 K and 339 K for its 2nd–4th `pp`; head
gives 324 K, 371 K and 494 K.

Reproduce:

* `python3 scripts/test-a22134-read-to-bank.py BASE.hdv HEAD.hdv OUT`:
  37 checks. It covers base/head byte-identical output for 16 ls/du/cat/wc/
  head/sort/lsslot command lines, dirty aux fills, the boot under five fills,
  a just-written program, and the counter invariants.
* `test-a22118-fsctr.py`, updated for the new invariant:
  SmartPort reads = VFS block reads + floor(size/512).
* `pdos_test` (`check_xfer_direct`): the same rules, plus a short request
  that leaves the tail of `XFER_BUF` untouched.

## 7. A2-2932: 1 KB loader chunks (§5 item 4)

**The buffer.** The direct kernel never runs ProDOS: `$BF00` is `dv_mli`
into the VFS bank, and `pdos.c` OPEN ignores the io_buffer argument. The
loader still allocates a 1 KB, page-aligned io_buffer (`PRC_ALLC_IBF`, at
`$A800 + 4 × (id − 1)`) for the whole load. Nothing writes to it, it is not
in the OFT, and it can never be parked. The loader now READs 1 KB per call
into that buffer and BankCopies from it. `XFER_BUF` and `PMLI_XFR_SIZE` are
unchanged.

* **Kernel (patch `0054`).** Every `:more` asks for exactly 1024 B into the
  io_buffer (`PRC_IOBUF_ID` → `PRC_IBF_HI_A`). READ stops at EOF, and
  `TRANS` drives the copy and `PRC_REMAIN`. `PRC_PCK_CHUNK` is no longer on
  this path. On the original measured candidate, flat free space was 529 B
  (floor 512). The current budget is in [the memory-map ledger](rc1-memory-map.md).
* **VFS (`b59tb.s`).** The direct path now serves a loader READ when all of
  these hold:
  * the destination `xbuf + xdone` is page-aligned;
  * the read starts at the zone's first block (`inblk` 0);
  * at least 1 KB is still requested;
  * the zone is not cached.

  It then reads both blocks of the zone into that destination. `pdos.c`
  takes the zone in one piece, and the firmware writes only inside the
  requested buffer (the A2-2134 rule).
  * The page byte is in `.bss`, so the loaded bank image never changes
    (`check-direct-boot`).
  * `opnd` takes the source address in X:A.
  * On the original measured candidate, Bank 59 free below the fixed page
    was 51 B minix, 36 B workstation (floor 16).
  * No C change: a C cap on `n` in `do_read` cost about 133 B under LTO.
* **Latent bug fixed (found by the fill test).** The switch path of
  `KRN_EXIT` (`entry.s :lcselx`) picks the incoming process's LC bank from
  that process's own `$FF`. Syscall entry `stz`s it, but nothing initialized
  it for a new process. With an aux fill that has bit 7 set, a process that
  was dispatched through the switch path before its first syscall ran with
  `$C083`. Its first KSEG-dispatched syscall then executed bank-2 bytes at
  `$D006`. `mshwrap`'s `execve` got `ERR_INVAL` from `PRC_FDA_CHECK`, and
  /etc/rc never ran. The faster load only changed which path dispatched
  rc's shell first. `PRC_STMP_BANK` now `stz`s the child's `$FF` while the
  child's ZP is mapped.

**Result (HOST sim.c, workstation card, base `b7748f89` vs head):**

| | base | head |
|---|---:|---:|
| cold load, c/B (pp − pz) | 52.38 | **37.94** (−14.44) |
| VFS READs per 27,013 B | 53 | 26 |
| pp cold spawn | 3,022,718 | 2,595,361 |
| pz cold spawn | 1,607,718 | 1,570,361 |
| `ls /` cold | 5,745,214 | 5,281,686 |
| `ls -1 /bin` cold | 13,349,029 | 12,764,875 |
| warm pp (mean of 2nd–4th) | 380,584 | 379,869 |

**Requalification (A2-3507, HOST sim.c, base `6f81b2e3`/`37497911` vs the
rebased head):** cold load 52.38 -> **38.13 c/B** (-14.25, -27.2%); VFS READs
per 27,013 B 53 -> 26; pp cold spawn 3,061,173 -> 2,664,195 cycles; pz cold
spawn 1,646,173 -> 1,634,195 cycles. Paired `test-a22134-read-to-bank.py`
(base card vs head card): 37 checks, 0 failures.

Re-profile (`a22118-exec-acct.py`):

* `COPYOUT_ENTRY` is still about 13.9 c/B (the one real copy).
* The per-READ structure (2c, 2c′, 4, 4a) fell from about 21 c/B to 11.4 c/B.
* `vfs_irq_gap` fell from 4.33 to 3.12 c/B.

Invariants as `test-a22134` and `test-a22118-fsctr` now state them:

* chunks = VFS READs = ceil(size / 1024);
* SmartPort reads = VFS block reads + 2 × ceil(size / 1024), so every zone
  goes straight in, the last one included.
