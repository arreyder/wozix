# `maux` Proven Optimization Playbook (Living Reference)

> **Purpose:** Codify every optimization pattern that has produced a verified, high-impact win on `maux` (1.023 MHz 65C02 + RamWorks + SmartPort + Uthernet II/CoGS) so every new or refactored tool, daemon, driver, or kernel path reuses them by default instead of rediscovering them.

**Evidence tiers.** Every row in the two tables below states where its numbers
came from. `HOST` = the lab's host harnesses (`a2emu65`, `mos-sim`, `sim.c`,
HOST fixtures and static gates) — reproducible without MAME or hardware;
`EMU` = headless MAME functional qualification; `PHYSICAL` = the owner's real
Apple IIe/RamWorks bench. The a2-1065 card (`eb0db9fb`) is MAME-qualified at
**163/163 checks over three boots (A2-1069, EMU)**; the matched `a2prof` A/B
on that card is **pending (A2-1072, EMU)**. The scheduler numbers in the
A2-1065 section are HOST microbenchmarks, not MAME measurements.

## Proven High-Payoff Patterns

| # | Pattern | Tier | Measured Win | Where Applied | Where to Reuse |
| :--- | :--- | :--- | :--- | :--- | :--- |
| 1 | **`maux_spawn()` instead of `fork()`+`execv()`** | HOST | Cut `a2xterm` longest IRQ-masked stall **1.33 s → 25 ms** (`A2-956`) | `a2xterm`, `msh` | Any tool/daemon launching child processes without needing COW/post-fork state (avoids 64 KB bank copy). |
| 2 | **Kernel-managed direct sockets (`ksock_*`) + `netd` fallback** | HOST | **6.5×** raw throughput (`48.2 / 47.8 KB/s` vs `7.3 / 7.9 KB/s`, `A2-982`); **`httpd` ~17× faster** (`6.66` vs `0.40 KB/s`, `A2-989`) | `w5100.drv`, `cogs.drv`, `httpd`, `httpget`/`nc` (`A2-992`) | Every TCP/UDP client & server (`gopherd`, `inetd`, future SSH/telemetry/tools); keep `netd` for DNS/DHCP/serial fallback. |
| 3 | **`poll()` + `O_NONBLOCK` + `slab.h` fixed-block pools** | HOST | **0 per-request heap allocs**, **183–282 cyc** LLVM alloc (`A2-979`), 240-req 24/7 churn PASS (`A2-984`) | `httpd`, `sdk/maux` (`slab.h`) | Any 24/7 daemon, multi-connection server, or future thread stack/TCB pool inside a 46 KB user bank. |
| 4 | **`tinyfmt` / direct integer formatters instead of `snprintf`/`printf`** | HOST | Cut `httpd /metrics` **674k → 126k cyc** (`A2-956`), trimmed `pppnetd`/`iotop`/daemon stack frames (`A2-979`, `A2-985`) | `httpd`, `tinyfmt.h`, `pppnetd` | Every hot loop, status/metrics formatter, and stack-constrained daemon (keeps 0 `KNOWN-OVER` under `check-tool-stack.py`). |
| 5 | **4×–8× unrolled 65C02 ASM auto-increment I/O & copy loops** | HOST + PHYSICAL | **`94.2 KB/s` PHYSICAL** W5100 UDP burst (owner hardware run; `A2-948`/`A2-950`); **11.5 cyc/B** `cogs.drv` (`A2-949`); 4× `COPYIN_LC` (`A2-909`) | `w5100.drv`, `cogs.drv`, `COPYIN_LC` | Bulk hardware MMIO transfers, bank-to-bank/bank-to-main copies, SmartPort & Ethernet burst paths (keep IRQs enabled across bounded windows when SSC is active). |
| 6 | **Batched IPC / X11 / syscall framing** | HOST | `a2xterm` setup **61 → 14 writes**, keystroke **3 → 1** (`A2-956`), X11 keymap READs **2,196 → 100** (**−38.6%** cycles, `A2-990`) | `a2xterm`, `httpd` (status syscalls `50 → 2`) | Any protocol client/server or TUI/X11 tool doing many tiny `read()`/`write()` syscalls; buffer into one syscall per frame/burst. |
| 7 | **Byte-wise lookup-table CRC / checksums** | HOST | `net.c` CRC **64k → 15.5k cyc** (`A2-956`) | `sdk/maux/common/net.c`, `a2pxe` | Any wire protocol, framing, or storage checksum running on 1 MHz 65C02 (avoid bit-at-a-time loops). |
| 8 | **Small FIFO path / inode caches with explicit dirty invalidation** | HOST + EMU | **−40.5%** `stat`/`open`/`close` cycles & **−75.2%** SmartPort reads (`A2-951`/`A2-953`/`A2-988`) | Bank-59 VFS (`a2-951`), direct Minix (`a2-988`) | Repeated metadata/path/inode lookups; always benchmark with a bypass path for large sequential reads (96 KB/s SmartPort can beat 2-copy bank hits). |
| 9 | **Lightweight allocator fast-paths & union-shared buffers** | HOST | `msh` `free`/`msh_blk_ok` **−33.2% to −72.8%** cycles + `msh.bin` −323 B (`A2-983`); `pppnetd` union sharing +735 B stack spare (`A2-979`/`A2-983`) | `msh`, `pppnetd`, `netd` | High-churn shell/parser allocators and mutually exclusive scratch buffers in tight 2 KB software stacks. |
| 10 | **16-bit target hygiene (`uint16_t` ports, bounded `int`)** | HOST + EMU | Eliminated silent `>32767` signed port wrap in `httpd`/`httpget` (`A2-971`/`A2-989`/`A2-992`) | `httpd`, `httpget`, `nc` | Every network port, block number (`uint32_t`), and X11/protocol ID (`uint32_t`) — never `atoi()` into signed 16-bit `int` for ports or IDs. |
| 11 | **256-byte page-aligned lookup tables** *(65C02 discipline)* | HOST | Eliminates `+1` cycle page-crossing penalty on `LDA table,X` / `,Y` in tight loops | CRC/checksum/scanline tables | Any hot 256-byte lookup table in `w5100.drv`, `cogs.drv`, `net.c`, `tinyfmt`, or TUI/graphics code (align to 256 B in linker/ASM). |
| 12 | **Dirty-cell / frame-coherence diffing for TUI & X11** *(65C02 discipline)* | HOST | Avoids redrawing unchanged 80×24 cells/rows across frames | `a2xterm` row batching (`A2-993`) | `top`, `sysmon`, `a2xterm`, `xsysmon`, and `tui.c` — diff against previous screen buffer and emit only changed runs. |
| 13 | **Structure-of-Arrays (SoA) for hot tables** *(65C02 discipline)* | HOST | Replaces struct-offset math/pointer setup with single-instruction `lda field,x` | Kernel/table design | Scheduler process tables, `ksock_*` socket tables, FD tables, and allocator metadata (`<=256` entries). |
| 14 | **Ready-bitmaps & generation counters (skip unnecessary work)** | HOST | Eliminates full-table scans and redundant bank/cache updates | VFS dirty flags | Scheduler ready-process bitmap, per-device pending-work flags, FD-table generation counters, and VFS dirty-block bitmaps. |
| 15 | **Fixed-address aligned RAM lanes** | HOST | A2-1011 HOST copy **26.77–31.87%** fewer cycles, BankCopy clear model **25.27–27.26%**. | Benchmark generator. | Use for disjoint, page-contained RAM at known addresses. The existing generic entry points still handle arbitrary pointers, counts and bank state. |
| 16 | **Two 16-byte CRC-16/CCITT tables** | HOST | A2-1011 HOST **52.13–57.86%** fewer cycles, **95–97 B** linked against **275–301 B** for the standalone cc65 reference. | Benchmark generator. | Consider for fixed-size, size-constrained paths after measuring with the production compiler and linker. |
| 17 | **Filter a table sweep on a main-RAM shadow that already exists** | HOST | A2-1018 HOST `^C`/`^Z` sweep **−47.7% to −77.7%** cycles with 0-2 foreground processes (14,788 → 3,291 idle), **+12 B** flat, no new write sites. | `PRC_FG_SWP` on `K_PAR_SHD`. | Before adding a shadow array, check whether an existing one already answers the loop's skip test. |
| 18 | **Per-descriptor columns in the direct kernel** | HOST | A2-1023 HOST `PRC_GET_FDOBJ` **221 → 60–62 cycles** with LC RAM mapped. `SK_FDSOCK` saves **57.8–62.1%** across open and closed descriptors. | Direct boot, eight FD columns in aux bank 0. | Keep the small, bank-qualified read helper in common LC RAM. Preserve the page-one copy fallback when ROM is mapped and clear the eight cells on PID reuse. |
| 19 | **Reuse transfer scratch for Bank 59 pathnames** | HOST | A2-1022 HOST reclaimed **262 B** below $BBD0 with three root cache slots. | Direct Minix pathname operations. | Keep both resolved paths live in disjoint ranges for rename and link. |
| 20 | **Tableless reflected CCITT byte fold in `ppp_fcs16` (ASM)** | HOST | A2-1027 HOST (mos-sim, real sources) **57.5–58.5%** fewer cycles at 64/256/576 B (35.7% at 1 B); `ppp_fcs16` **+13 B**. | `os/maux/netd/checksum65.s` (`pppnetd`). | No table: `d = lo^byte; d ^= d<<4`. Exhaustive 65,536-state test. |
| 21 | **CCITT byte fold in ASM: `slip_crc16` and SDK `crc16()`** (replaces the C fold) | HOST | A2-1030 HOST mos-sim vs the C fold: `slip_crc16` **48–50%** fewer cycles at 64–576 B (16% at 1 B); `crc16()` (`-Os`) **41–42%** at 64–204 B (32% at 12 B). `netd.bin` +10 B; net tools **−90 to −142 B**. | `os/maux/netd/checksum65.s` (`netd`), `sdk/maux/llvm-mos/crc16.s` (libmaux; cc65 keeps the C). | Declare asm helpers `__attribute__((leaf))`. Without it LLVM-MOS assumes a call-back, moves callers' frames off the static stack, and `netd` lost 574 B of heap. |
| 22 | **One section per asm function** | HOST | A2-1030: `netd.bin` **−79 B** (unused `ppp_fcs16` dropped). | `os/maux/netd/checksum65.s` | `.section .text.<fn>,"ax",@progbits` so `--gc-sections` can work. |
| 23 | **Indexed eight-store clear with bounded interrupt gaps** | HOST | A2-1037 HOST `mx_zero`: **79.66–80.90%** fewer cycles for 64–256 B tails and **81.07%** for a full 1 KiB zone. Bank 59 reclaimed **72 B** after linking. | Direct Minix Bank 59. | Clear only the requested interval and keep the interrupt gap before each group of up to 128 B. |
| 24 | **Consume a validated raw frame in place** | HOST | A2-1037 HOST `netd`: **56.58–84.77%** fewer cycles for 64–256 B ICMP packets needing no reply and **32.64–44.34%** for UDP packets needing no reply. ICMP echo calls saved **6.44–7.38%** with modeled transmit. The linked binary shrank by **265 B**. | Raw IPv4 receive in `netd`. | Borrow the framer's buffer only until the next byte is fed to it. Keep a separate output buffer for decompression and replies. |
| 25 | **Outline cache refill and carry the victim pointer** | HOST | A2-1039 HOST Bank 59 cache hits saved **26.19–32.68%** across three slots, reads and mutable hits, including low-byte collisions. The infrequent LRU renumber path saved **10.88–11.88%**. Bank 59 reclaimed **56 B**. | Direct Minix Bank 59. | Preserve the full zone key, invalid-slot preference, last-slot age ties, and ordered writeback before the refill. |
| 26 | **Assumed-standard protocol tables with a query opt-in** | HOST + EMU | A2-1047 HOST `a2xterm` startup **1,572 → 224 B** incl. setup (−85.8%), keyboard query **3,680 → 0 B**, **1,027,728 → 62,382 cyc** (−93.9%) | `a2xterm` (evdev US-ASCII builtin, fixed 8x13; `-q` live queries) | X11/text clients on standard evdev servers; keep a live-query flag for nonstandard servers. |
| 27 | **CCITT byte fold in C: `lss_crc_update`** | HOST + EMU | A2-1050 HOST mos-sim vs the bit loop (`scripts/bench-lsslot-crc.py`, real header extracted from git HEAD): **50.19–51.64%** fewer cycles at 64–576 B; object −100 B; CRCs identical. | `apps/maux/lsslot_core.h` (`lsslot -v` 256 B bus pages) | Same algebra as #21; keep the `volatile` pointer so ROM/slot reads stay ordered. |
| 28 | **Dirty-row cache for console TUIs (`tui_diff.h`)** | HOST | A2-1082 (`scripts/bench-tui-redraw.py`): top-like 6-frame wire **3,361 → 1,239 B (−63.1%)**, sysmon-like 10-frame wire **3,160 → 1,248 B (−60.5%)** at a fixed origin, `less` pty session **6,669 → 3,354 B (−49.7%)**, `evi` pty session **2,108 → 1,523 B (−27.8%)**, final screens identical (VT-parser compare); `top fmt_time` manual formatter **588,691,407 → 227,709,409 cyc (−61.3%, mos-sim, 12 vals ×2000)** and drops `sprintf` from `top`. Unchanged rows emit 0 bytes; >75% churn falls back to the old full repaint so full-change frames never regress on the wire. Costs ~1.9 KiB BSS per user plus the frame buffer (`top` room 24,334 → 15,720 B, still 0 `KNOWN-OVER`). | `apps/maux/tui_diff.h`, `top.c`, `sysmon.c`, `less.c`, `evi.c` | Cache key must include geometry/origin (sysmon burn-in drift, less rows/cols/`-N`); rows past 24 or cols past 80 stay on the old path or always emit. Batch (`top -b`, non-tty `less`) byte streams are unchanged. |
| 29 | **Division-free decimal conversion in hot formatters** | HOST | A2-1083 mos-sim (real `gopherd.c`, `git show HEAD` vs tree): `go_u` **9,306 → ~3,000 cyc** (6-digit) and **25,946 → 3,786** (9-digit); `gopherd.bin` **−8,448 B** because the inlined 32-bit `%10`//10 sequences in `serve_conn` (0x3596 → 0x0f50) vanish. Output byte-identical over all 65,536 16-bit values + 60k 32-bit fuzz. | `gopherd.c` (`go_u`; `/status` had ten calls) | Any formatter on 65C02: the LLVM-MOS `__udivsi3`/`__umodsi3` pair costs ~2,000 cyc/digit. Subtract 8/4/2/1 place-value tables (16-bit path for ≤0xFFFF) instead. |
| 30 | **Batch a per-byte bridge into per-chunk writes** | HOST | A2-1083 mos-sim (real `inetd.c` loops): 128-byte chunk `write()`/`net_write()` calls **128 → 1** (raw) / **13** (telnet text) / **126 → 1** (filtered path); modeled total at 300 cyc/syscall **−76..−90%**, worst CR/IAC-present chunk still **−25..−39%**; outputs byte-identical on 11 cases. | `inetd.c` bridge (`serve`) | 24/7 line-protocol bridges and any loop that writes one syscall per byte. Keep an identity fast path and *collect* the filter's output per flush, or the fallback still pays per byte. |
| 31 | **Omit proven-dead hosted subsystems from the direct kernel (0 stubs)** | HOST | A2-1081: flat **122 → 1,042 B free** (+920 B; `MAUXPLAY.SYSTEM` 34,670 → 33,750 B; tmpfs 118 → 1,038). `procdev.s` −813 B, `procbye.s` −107 B, KSEG −1,147 B. | Direct kernel: the hosted KSEG-file loader, post-cutover VFS wrappers, ProDOS case engine, the `bye` round-trip helpers, and the `cutseg.s`/`cutstage.s`/`kbye.s`/`byelaunch.s`/`procbye.s` cluster. | Before stubbing a dead entry, check whether its whole subsystem is unreachable in the direct build; delete its last referrers with it and keep the hosted tree untouched (direct-only patch). |
| 32 | **Versioned LC bank-1 island + `B1_CALL` trampoline** | HOST | A2-1085: `procdev.s` −110 B (the `procmli2.s` cluster moves to a 119 B island at `$D000-$D077` in the free Apple bank 1); flat **1,042 → 1,088 B** free; a2boot's A2K1 image carries a version-2 `lcb1:` record. | Direct kernel: `os/maux/direct/bank1.s` (ca65) + `B1_CALL` (procdev.s) + the `kdisp.s` vectors; a2boot's versioned LC loader. | When a cold cluster has no IRQ-reachable callers and no LC-bank assumptions, give it a bank-1 island: a versioned loader record, a fixed vector table pinned by the gate, and a trampoline that restores the entry bank. |
| 33 | **Expand the island: procpool + procsig2 + the procsig subset + PSTAT (A2-1090)** | HOST | A2-1090: 1,173 B of flat code moves to the island (1,317 B total); the moved entries keep flat `jmp (cell)` stubs (register ABI) or use `kdisp` vectors; flat **1,088 → 2,229 B** free and the ABI gate's flat reserve floor rises **63 → 512 B**. | Direct kernel: `bank1_pool.inc`/`bank1_sig.inc`/`bank1_pstat.inc`, `sched.s` `PCB_BANK0`/`PCB_ANX_OFF`, `direct-kbind.py` (+65 symbols), the expanded gates. | Bank-1 relocation pays for itself three ways: dispatch-table entries need no stub, register-passing entries keep a 5-byte `jmp (cell)` stub, and the IRQ rule only keeps the actually-reachable helpers flat. Raise the floor the moment the recovered headroom would otherwise be spent by default. |
| 34 | **Batched annex state scan in the kernel cold segment (`KSTAT_MASK` op 2)** | HOST | A2-1103 HOST a2emu65: op 1 body **2,037 cyc/call** (48 = 97,786) vs op 2 **3,055 cyc once** (**96.9%** less kernel time). Matched mos-sim consumer scans + the measured bodies and a 250 cyc/syscall trap: gopherd `/status` 179,887 → 71,783 (**−60.1%**), httpd `/status` 111,797 → 3,567 (**−96.8%**), top scan 112,085 → 25,667 (**−77.1%**), outputs byte-identical. Flat 1,088 → 1,074 B free; KSEG 1,148 → 1,060 B free. | Direct kernel `src/kernel/kstmask.s` (KSEG) + `prockstat.s` op 2; SDK `maux_kstat_mask`; top/httpd/gopherd/sysmon/iotop/mem. | One 48-slot syscall beats 48 per-slot calls for whole-table scans: keep the caller-copy tail flat, mask the RAMRD window, mask IRQs around `KSEG_CALL`, and keep the per-slot loop as the pre-patch fallback. |
| 35 | **16× literal unroll of a fixed-address, fixed-length kernel page copy** | HOST | A2-1186 HOST a2emu65 (`scripts/bench-spawn-stamp.py`, production bodies byte-compared to the built listing): `PRC_STMP_BANK` 256 B body **3,655 → 2,935 cycles (19.49% fewer)** / 14.28 → 11.46 cyc/B, routine 3,694 → 2,974, on every spawn and fork-deep copy; +105 B flat (headroom 1,871 → 1,766 B on the combined tree, floor 512 intact). | Direct kernel patch `0031` (`src/kernel/procspawn3.s` `PRC_STMP_BANK`). | Fixed template address + fixed 256 B: the unroll needs no self-modification and no page-advance code, so the patch cost of the A2-1057 copy candidates disappears. Amortise the 2-cycle `iny` over 16 bytes; keep the loop order and the wrap exit. |
| 36 | **Per-pid occupancy bitmap maintained at the single writer** | HOST | A2-1198 HOST a2emu65 on the built kernel (`scripts/test-fd-bitmap.py`): `PRC_FND_FR_FD` lowest-free-fd 121.8 / 305.8 / 489.8 / 526.8 → **76.9 / 124.9 / 172.9 / 208.9 cyc/call** (free@3/5/7/none, −37% to −65%) by reading `K_FD_BMAP[pid]` bits 3..7 instead of probing `PRC_GET_FDOBJ` per slot (~92 cyc/probe); +112 B flat (1,766 → 1,654 B, floor 512). | Direct kernel patch `0032`: `K_FD_BMAP` in `sched.s`, maintained in `PRC_SET_FDOBJ` (`procfd.s`, the only runtime FDOBJ writer), zeroed in `SCH_CREATE`. | When every mutation funnels through one writer, a bitmap maintained there (plus zeroing at pid birth) replaces repeated indirect probes with one indexed load — the same shape as `K_BLK_N`/`K_PAR_NCHILD`, with the writer case as the completeness pin. |
| 37 | **Eight stride-32 `stz abs,x` lanes clear the sec-21 zero page** | HOST | A2-1200 HOST a2emu65 (production `PRC_ZERO_PG` + `BankCopyZ` zero path, two dest alignments; re-proved on the combined `0029`–`0034` tree at A2-1207): routine **2,333 → 1,863 cyc (20.15% fewer)**, fill body 8.375 → **5.875 cyc/B**; `MAUXPLAY.SYSTEM` +136 B (flat 1,654 → **1,518 B**, floor 512). Two lane counts measured and rejected: stride-64 **14.40%** (<15%) and stride-16 **17.45%** (its ~346 B patch eats the fill saving). | Direct kernel `src/kernel/bankcopy.s` `BC_ZPAGE` via `os/maux/direct/kernel/0034-A2-1200-zero-page-fill.patch`; `scripts/bench-zero-page.py`. | Give each lane its own patched `stz abs,x` base and share one `inx`/`cpx #32` across 32 bytes. Patch the bases while RAMWRT is still **main** — under the child's window a patch store lands in the child bank, not in this code. Keep the `$C000` guard and the 80STORE bracket untouched. |
| 39 † | **Negative-entry caching in the `pdos` `resolved[]` path cache (0 slot trade)** | HOST | A2-1568 HOST: a `0xFFFF` sentinel in `resolved[i].ino` latches missing short paths (≤27 chars) and `drop_paths()` clears it with the positives. Card bench (`bench-b59-cache.py`, ×2 byte-identical JSON): `path-miss` 10,228,469 cyc / 280 rd → **6,942,910 / 82** (**−32.1% cyc, −70.7% reads**); every other workload's reads equal (invalidate −3.8%) and cycles within ±0.8% layout noise; `PROBE-INV` passes. Cost **+18 B** (B59 end `$BB9E` → `$BBB0`, 32 B margin / 16 B usable; plain `$BA05` → `$BA17`); soft stack 677 → 680 B; all ABI floors unchanged. | Direct Minix `os/maux/direct/pdos.c` `find()` (`RC_NEG`); A2-1022's `resolved[RC_SLOTS=4]`; A2-1558's `path-miss` finding. | One sentinel in an existing cache beats any new table: the negative case is what the positive cache could not express, and every mutating VFS call already drops the whole table (`drop_lookup()` → `drop_paths()`). Keep the `RC_LEN` short-path limit. |

| 40 | **Two decimal digits per 100-division with a "00".."99" pair table** | HOST | A2-1696 HOST a2emu65 digit microbenchmark over 1..100 (600k values): **1,295 → 312 cycles/value (4.2x)**; in the `seq 1 100`/`-w`/`-s` workload the whole tool goes 15,538,053 → 8,816,768 cyc (**−43.3%**) with a byte-identical 32 KiB output stream, and the same change batches the output so the guest `write()` count drops **9,552 → 96** (`seq.bin` +883 B, `$BF00` room 37,864 B; `check-tool-stack` PASS). | `apps/maux/seq.c` (`udigits`, `och`/`oflush`/`oputs`) | Any decimal formatter on 65C02 whose per-digit `%10`//`10` pair costs a full `__udivmodsi4` (~250 cyc): divide by 100 instead and take two digits from a 200-byte table. Batch short output — `fputs(sep, stdout)` cost seq one real maux `write()` per number. |
| 41 | **Batch a per-field `printf` row into one buffered `write()`** | HOST | A2-1696 HOST a2emu65 `hexdump` over all 7 modes with full and short rows: 18,300,836 → 6,649,423 cyc (**−63.7%**), byte-identical 15,408-byte stream, guest `write()` calls **800 → 224**. Direct `rb_hexw`/`rb_oct`/`rb_dec` digit emission into a 128-byte row buffer replaces a `printf` per 2-byte group plus `putchar`/`fputs` per byte (`hexdump.bin` +2,127 B, `$BF00` room 27,760 B; `check-tool-stack` PASS). | `apps/maux/hexdump.c` (`print_row`, `rb_*`) | Any row/record formatter that calls `printf` per field: re-parsing the format string and pushing through ministdio costs more than the digits themselves. |
| 42 | **Incremental digit maintenance for `+1` sequences** | HOST | A2-1763 HOST a2emu65 (`bench-userland-cycles.py --base d29aa0a6`, ×2 identical): `seq 1 100`/`-w`/`-s` workload 8,816,768 → 7,265,518 cyc (**−17.6%**) on top of pattern #40, byte-identical stream, writes 96 → 48 (`seq.bin` 8,188 → 9,304 B; stack room 36,546 B, PASS). Carry-incremented LSB-first digits replace a pair-table division per number when `incr==1` and `first>=0`; direct stores into the 512-byte output buffer (one capacity check per number). | `apps/maux/seq.c` (incremental path in `main`) | Monotone unit-step generators/formatters: maintain the digit array and carry instead of re-dividing every term. |
| 43 | **Accumulate formatted rows and read ahead in blocks** | HOST | A2-1763 HOST a2emu65 ×2: `hexdump` all modes 6,669,784 → 5,535,266 cyc (**−17.0%**) on top of pattern #41, byte-identical stream, writes 224 → 31 (`hexdump.bin` 17,698 → 17,110 B, PASS). 512-byte row accumulation (one `write()` per ~7 rows), 256-byte read-ahead slicing 16-byte rows, constant-shift digit emission, hoisted mode dispatch, direct pad runs. | `apps/maux/hexdump.c` (`print_row`, `rb_*`, `read_chunk`) | Stream formatters with small fixed records: buffer several records per `write()`, read blocks not records, and hoist mode branches out of per-field loops. |
| 44 | **Fold normalization into the backward emit pass; batch reversed lines** | HOST | A2-1763 HOST a2emu65 ×2: `tac` 2 KiB fixture ×16: 20,662,110 → 18,628,443 cyc (**−9.8%** stub-measured — the per-byte capture stub dominates; real maux `write()` costs far more per call) with output calls **32,720 → 32** (≈1000× fewer guest writes; ≥2× syscall-throughput win) and 2 KiB reads vs 512 B (`tac.bin` 13,350 → 13,306 B, PASS). Raw bytes are stored once; high-bit strip + CR→LF happen while each reversed line is copied into the 1 KiB output batch, removing one full normalization pass and the per-line `fwrite()`. | `apps/maux/tac.c` (`tac_fd`, `oflush`) | Reverse-order line tools: read in large blocks, scan backwards once, and normalize on emit instead of in a separate pre-pass. |

| 45 | **8-bit group decomposition + decode table for base64** | HOST | A2-1766 HOST a2emu65 ×2 (`bench-userland-cycles.py --base ebde2d91`): encode+decode 58,256,972 → 54,291,902 cyc (**−6.8%** stub-measured; the volatile per-byte capture stub dominates both builds) with guest writes **2,606 → 225** and reads 255 B → 1 KiB blocks (`base64.bin` 13,676 → 14,280 B, PASS). Supersedes the A2-1696 buffering-only rejection (−2.2%): buffering plus byte-sized encode decomposition (no 32-bit shifts), a lazily built 128-entry decode table, and byte-wise decode reconstruction. | `apps/maux/base64.c` (`emit3` inline group, `b64dec`, `do_decode`) | Bit-packing codecs on 65C02: decompose groups in native 8-bit ops and table-drive the inverse map; batch output in ≥512 B blocks. |
| 46 | **Batch selected-line output; cache fixed-pattern lengths; pre-lower icase patterns** | HOST | A2-1766 HOST a2emu65 ×2: mixed regex/fixed/icase/count workload 156,414,148 → 156,235,013 cyc (**−0.1%** — `regexec`/`regcomp` dominate this mix per the A2-1080 profile: addthread 51%, regexec 38%) with guest writes **2,336 → 128** (18×) and reads 256 B → 1 KiB (`rgrep.bin` 33,591 → 34,436 B, PASS; tightest room 8,832 B). Segment writes (name/colon/number/line/newline) accumulate in a 512 B buffer flushed at every `scan()` exit; `fixed_lens[]` removes per-line `strlen(pat)`; icase fixed patterns are lowered once at `add_pattern` so the scan lowercases only the line side; `outnum` uses the /100 pair table. The fixed-string paths carry the cycle win; the regex path is engine-bound. | `apps/maux/rgrep.c` (`out`/`oflush`, `fixed_match`, `add_pattern`, `outnum`) | Line filters: one buffered output stream per scan, never re-measure or re-case a pattern per line. |
| 47 | **Format a whole status line, then one write()** | HOST | A2-1766 HOST a2emu65 ×2 on the `print_total` path: 1,315,038 → 1,105,240 cyc (**−16.0%**), writes **672 → 96** (one per line; `du.bin` 11,786 → 12,506 B, PASS). tinyfmt's `tf_u32` issued a 1-byte `write()` per digit plus separate tab/path/newline writes; the line is now assembled in a static 224 B buffer with pair-table digits and written once (over-long argv paths fall back to a prefix flush + slow tail). Directory-walk syscalls (`lstat`/`readdir`) are unchanged and remain du's real cost on device. | `apps/maux/du.c` (`print_total`) | Any tinyfmt/report tool: never let a per-digit helper reach `write()`; format into a line buffer first. |

| 48 | **Manual field formatting instead of printf per row** | HOST | A2-1770 HOST a2emu65 ×2 (de-biased harness): `vmstat` 9,114,559 → 3,963,766 cyc (**−56.5%**), writes 160 → 80, byte-identical rows at every width. Pair-table right-aligned fields into one row buffer + one `write()` per row; headers are single writes. The `printf` format re-parse dominated the whole row cost. | `apps/maux/vmstat.c` (`vs_u`, `vs_flush`) | Any periodic reporter built on `printf` with fixed numeric columns: render fields directly, keep the exact widths, flush once per row. |
| 49 | **Batch a tree-walk report's whole output into one write()** | HOST | A2-1770 HOST a2emu65 ×2: `df` `print_rows` 2,390,589 → 1,951,444 cyc (**−18.4%**), writes **1,392 → 48** (one per report; extends pattern #47 from per-line to per-report). All tinyfmt fragments and per-digit writes replaced by pair-table formatting into a 512 B static buffer. | `apps/maux/df.c` (`print_rows`, `df_num`) | Short multi-line reports (df/du/stat family): one buffer for the whole report, one write. |
| 50 | **Batch callback-per-char output + block input for jq** | HOST | A2-1770 HOST a2emu65 ×2: `jq` (parse+query+print over `run_one`) 12,015,127 → 9,287,147 cyc (**−22.7%**), writes **416 → 80**. The `jq_print` per-char callback and raw-string `putchar` loop now append to a 512 B buffer flushed per document; input reads via `fread()` blocks instead of `fgetc()` per byte (same ≤4096 B / empty-input semantics). `jq_host_test` 44/44 both builds. | `apps/maux/jq.c` (`put`, `put_raw`, `read_all`) | Recursive-descent printers with char callbacks: buffer behind the callback, block-read the input. |
| 51 | **De-biased bench capture: memcpy + escape/readback drain** | HOST | A2-1770 HOST a2emu65: harness capture stubs now `memcpy` into non-volatile buffers and drain via volatile-sink assignment + memory barrier + one readback byte, so the capture copy no longer dominates I/O-heavy tools. Re-verified A2-1766 under the de-biased harness (`631e227e` vs `ebde2d91`): base64 −6.8% → **−8.1%**, du −16.0% → **−26.1%**, rgrep −0.1% (unchanged; regex-engine-bound). A plain `memcpy` capture without the readback is eliminated as dead by the compiler (symbols vanish) — the readback is load-bearing. | `scripts/bench-userland-cycles.py` (all workloads) | Any a2emu65 harness capturing guest output: escape + readback keeps the buffer alive at memcpy cost instead of per-byte volatile cost. |

| 52 | **Format the whole stat record, then one write()** | HOST | A2-1775 HOST a2emu65 ×2: `stat` (default + `-c` forms) 5,981,334 → 2,143,070 cyc (**−64.2%**), writes 272 → 80 (one per file). `printf`/`fputs`/`putchar` per field replaced by pair-table decimal/octal/hex rendering into a 512 B buffer (flush-on-full preserves long names); `%-10lu`/`%-6lu` left-justified widths and `%03o` access bits byte-identical. | `apps/maux/stat.c` (st_u/st_oct/st_hex, print_fmt, print_default) | Single-record formatters (`stat`, `file`, `id`): render the entire record locally, write once. |
| 53 | **Batch tinyfmt listings; cache the formatted minute** | HOST | A2-1775 HOST a2emu65 ×2: `lsx` long/short/color/inode entries 8,827,712 → 6,252,478 cyc (**−29.2%**), writes **3,584 → 160** (one per entry). All fd-1 tinyfmt fragments/per-digit writes replaced by a 512 B append buffer (flushed per entry, before fd-2 diagnostics, and at exits); the civil-date conversion is cached per displayed minute because listing entries cluster. | `apps/maux/lsx.c` (lx_ch/lx_str/lx_u, print_entry date cache) | Directory listers: batch per entry and cache per-minute formatted timestamps. |
| 54 | **Emit tree prefixes straight into the output buffer** | HOST | A2-1775 HOST a2emu65 ×2: `tree` walk+summary 1,663,148 → 1,545,267 cyc (**−7.1%**), writes **592 → 16** (37× fewer; ≥2× syscall-throughput win — remaining cost is `opendir`/`readdir` and path pushes). Prefix segments append directly to the 512 B output buffer instead of building `pre[]` then copying; summary digits use the pair table. Segment widths are 4 chars (`"\|   "` / `"    "`), matching `tr_prefix`. | `apps/maux/tree.c` (tr_ch/tr_str/tr_u, tr_walk) | Recursive printers: never materialize a prefix string just to copy it into output. |

| 55 | **Render the whole free(1) table in one buffer** | HOST | A2-1779 HOST a2emu65 ×2: `free` (-b/-k/-m) 11,784,386 → 4,696,853 cyc (**−60.1%**), writes **480 → 48** (one per report). `printf("%10lu")` per field replaced by pair-table width-10 rendering into a 512 B buffer; header `%10s` columns and `(u/t banks)` suffixes byte-identical. | `apps/maux/free.c` (fr_u/fr_u_str, print_val) | Fixed-table reporters: one buffer, one write, pair-table numbers. |
| 56 | **Batch bc output behind its emit callback; decimal fast path in bc_print** | HOST | A2-1779 HOST a2emu65 ×2: `bc` arithmetic workload 10,334,495 → 7,905,856 cyc (**−23.5%** combined; driver-only matched delta −12.6% under the shared new header, header-only −12.5% — see note). Per-char `putchar` callback now appends to a 512 B buffer flushed per statement and before stderr diagnostics; `bc_print` base-10 path uses /100 pair-table integer digits and direct padded decimal fraction digits instead of per-digit uint32/uint64 divisions. `bc_host_test` 41/41 both builds. Note: the bench harness compiles the base `bc.c` against the working-tree `bc_core.h`, so the x2 suite delta (−12.6%) under-measures the header half; the combined figure comes from the three-point chain (orig/orig 10,334,495 → orig-driver/new-header 9,047,652 → new/new 7,905,856), each point byte-identical. | `apps/maux/bc.c` (put buffer), `apps/maux/bc_core.h` (bc_print base-10 path) | Calculator/printer tools: buffer behind the emit callback; special-case base 10 in number printing. |
| 57 | **Unit-step-down digit maintenance for seq** | HOST | A2-1779 HOST a2emu65 ×2 on the extended workload (upward + downward + general cases): `seq` 10,499,912 → 9,647,576 cyc (**+8.1%**; seq was already optimized upward in A2-1763/#42). `incr==-1` now maintains magnitude digits with borrow (non-negative range) or carry (non-positive range, sign per value) in a loop kept separate from the `incr==1` loop so the hot upward path pays no sign/index overhead — a merged sign-aware loop measured −2.1% (slower) and was split. | `apps/maux/seq.c` (incr==-1 maintained-digit loop) | Unit-step generators: separate the step-direction loops; never add per-digit sign math to the hot direction. |

| 58 | **Snapshot base headers into bench base builds (-iquote)** | HOST | A2-1783: `bench-userland-cycles.py` now snapshots `apps/maux/*.h` from the base sha into `tmp/base-headers` and passes `-iquote` for base builds only, so quote-includes resolve to base headers ahead of `-I apps/maux`. Verified on bc vs `b72c5242`: one-pass delta became the true combined **−23.5%** (10,334,495 → 7,905,856), matching the A2-1779 three-point chain exactly. Angle includes are unaffected by `-iquote`, as intended. | `scripts/bench-userland-cycles.py` (`snapshot_base_headers`) | Any harness comparing against a base sha while headers evolve: snapshot the base's headers, never share the working tree's. |
| 59 | **Streaming backward-block tail for dmesg (no whole-file malloc)** | HOST | A2-1783 HOST a2emu65 ×2: `dmesg`/`lf_tail` 20,628,178 → 8,004,878 cyc (**−61.2%**), byte-identical tail output on all shapes (empty/one-line/no-trailing/blank/5000-line/clear/missing). `lf_tail` scans backward in 512 B blocks for the tail start and emits `[start,size)` forward in blocks instead of malloc+fread+fputs of the whole file — tail requests touch only the last blocks, and multi-MiB logs no longer need an equal-sized heap block. `logger_host_test` 29/29 under both headers. | `apps/maux/logfmt.h` (`lf_tail`) | File-tail printers on constrained heaps: seek from the end, never materialize the whole file. |
| 60 | **One buffered line per lsblk device; pair-table size digits** | HOST | A2-1783 HOST a2emu65 ×2: `lsblk` 2,493,890 → 1,224,626 cyc (**−50.9%**), byte-identical streams. `printf` per device replaced by buffer appends + one `write()`; `lsblk_size` uses /100 pair-table digits. Caution recorded: ministdio `printf("%-14s")` emits **no padding** (verified in the bench stream), so the buffered version replicates the unpadded bytes for target fidelity — host glibc printf pads, and host-side comparisons must expect that libc difference. | `apps/maux/lsblk.c` (report), `apps/maux/lsblk_core.h` (lsblk_size) | Device-table reporters: match the target libc's actual format behavior byte-for-byte, not the C standard's. |
| 61 | **Literal-prefix prefilter before regexec (rgrep)** | HOST | A2-1787 HOST a2emu65 ×2 vs `6c199a2d`: `rgrep` 150,717,698 → 87,440,845 cyc (**−42.0%**), byte-identical streams, writes 128 → 128. At `add_pattern` time the guaranteed literal prefix is extracted (leading literal run up to the first metacharacter or optionally-quantified char: `*`/`?`/`{0` after a char stops the prefix *before* that char; `+` keeps the char; a leading `^` is skipped; `\`, `[`, `.`, `|` etc. stop it). Any match must contain the prefix as a substring, so lines failing a `strstr` (or the icase search, prefix pre-lowered for `REG_ICASE`) skip `regexec` entirely; the color path gates identically. Empty prefix ⇒ no prefilter (e.g. `a*`, `^a*` stay correct). SDK `regexec` was the whole cost (A2-1080 profile); fixed-string modes already used `strstr`. | `apps/maux/rgrep.c` (`build_prefix`, `pref_ok`) | Regex line filters: extract a *necessary-condition* literal prefix at compile time and substring-test before invoking the engine; quantifier semantics (`*`/`?`/`{0}` make a char non-guaranteed) are the correctness trap. |
| 62 | **base64: decode quantum fast path + group-counted wrap** | HOST | A2-1787 HOST a2emu65 ×2 vs `6c199a2d`: `base64` 42,078,281 → 34,176,812 cyc (**−18.8%**), byte-identical streams, writes 225 → 225. Decode: when `qn==0` and the next 4 input bytes are all alphabet chars, emit the quantum directly (no per-char whitespace/`=`/pad/qn branches); every other shape falls through to the unchanged per-char path. Encode: when `wrap%4==0` and `col` starts group-aligned, count groups-to-wrap (`gleft`) with one test per group instead of four per-char wrap checks. Traps recorded: the chunk-boundary `emit3` group advances `col` outside the counter, so `gleft` must be resynced from `col` after `emit3` (first attempt measured −17.0% with `output=DIFFER` — drifted newlines at every 1024-byte read boundary). | `apps/maux/base64.c` (`do_decode` fast path, `do_encode` gleft) | Block codecs with periodic insertion (wrap): count *groups* between insertions when the period is group-aligned, and resync any counter that a side path (remainder completion) can advance. |
| 63 | **ed substitute search: cached length + first-byte skip** | HOST | A2-1792 HOST a2emu65 ×2 vs `ddfe8068` (new `ed` bench workload driving `insert_file_lines_norm` + `substitute_line` + `print_line`): `ed` 48,104,959 → 33,583,929 cyc (**−30.2%**), byte-identical streams, writes 3,648 → 3,648. `find_sub` took the line length as a parameter instead of `strlen(s)` on every call (the global-substitute counting pass rescans once per match, so the old code paid a full strlen per match), and positions whose first byte differs from `old[0]` skip the `memcmp` call. `oldlen==0` keeps the old return-`from` semantics via an explicit guard. (A2-1792 substitutes `ed` for the nonexistent `diff`/`sed`/`split` — see report.) | `apps/maux/ed.c` (`find_sub`, `substitute_line`) | Substring search inside a counted multi-pass replace: hoist strlen out of the per-match loop and gate the memcmp on a first-byte test. |
| 64 | **pgrep: cmd-substring prefilter, lazy name, buffered hits** | HOST | A2-1792 HOST a2emu65 ×2 vs `ddfe8068` (new `pgrep` workload stubbing `maux_pstat`/`maux_pstat_cmd` over a 41-slot fake table): `pgrep` 3,604,786 → 2,715,137 cyc (**−24.7%**), byte-identical streams, writes **1,095 → 16**. In name mode a match implies the pattern occurs in the full cmdline (name ⊆ cmd), so `strstr(cmd, pat)` gates `pg_name` extraction + match (also valid for `-x`); in `-f` mode the name is no longer extracted unconditionally. Hit lines (`pid`, optional space+name/cmd, newline) accumulate in a 512 B buffer flushed at 384 B and at end instead of 3–4 `tf_` writes per hit. `pg_match` in `pgrep_core.h` gained the same first-byte skip (shared with `pkill`; `pgrep_host_test` still 10/10). | `apps/maux/pgrep.c` (scan loop), `apps/maux/pgrep_core.h` (`pg_match`) | Table-scan reporters: prefilter on the cheap superset string (full cmdline) before extracting/matching the derived field (name), and buffer per-hit formatted output. |
| 65 | **wall: block stdin read + one send per terminal** | HOST | A2-1792 HOST a2emu65 ×2 vs `ddfe8068` (new `wall` workload stubbing `read`/`open`/`maux_pstat`/`maux_fdstat`/`getuid`/`getpwuid` over a 2-record utmp fixture): `wall` 5,496,198 → 4,129,555 cyc (**−24.9%**), byte-identical per-terminal streams, reads **4,864 → 80**, writes 128 → 64. Stdin was read one byte per `read()` syscall (300 B message = 300 syscalls/round); now block reads fill the 317 B body hole, stopping at EOF/error/full exactly as before. Header+body per terminal went from two open/write/close triples to one combined 512 B write; counted-as-sent semantics preserved (success iff the whole combined buffer was written). | `apps/maux/wall.c` (stdin branch, `send_both`) | Broadcast-to-fd tools: never read stdin byte-wise when a bounded body buffer exists; coalesce header+body into one write per destination. |
| 66 | **unzx02: ring-index walk + per-run bounds in the ZX02 hot loops** | HOST | A2-1795 HOST a2emu65 ×2 vs `7acd40f7` (new `unzx02` workload: in-tree Go encoder fixture, 4,113 B raw → 144 B stream, decoded via core callbacks): `unzx02` 27,595,357 → 22,345,488 cyc (**−19.0%**), byte-identical output, puts 65,808 → 65,808. `uz_copy` walked the source with an incrementing 16-bit ring index (was a 32-bit `(dpos-off)&mask` recompute per byte); both copy and literal loops emit through a cached 16-bit `wpos` and advance the 32-bit `dpos` once per run (was a 32-bit increment + `>= UZ_MAX_OUT` compare per byte). Runs crossing `UZ_MAX_OUT` keep the original per-byte `uz_out` loop so partial-emission-then-error side effects are unchanged; on put failure the window/`wpos`/`dpos` state matches the old loop exactly. Host test (full + in-test truncated/one-byte/empty checks) 4/4 on base and new cores. | `apps/maux/unzx02_core.h` (`uz_copy`, literal run, `wpos`) | LZ copy loops on 16-bit targets: carry ring indices as incrementing 16-bit state, hoist 32-bit position/bounds arithmetic to per-run checks, and keep the slow path for the boundary case only. |
| 67 | **fatcp: one-sector FAT cache + buffered ls lines** | HOST | A2-1797 HOST a2emu65 ×2 vs `b515d015` (new `fatcp` workload: procedural FAT16 image served by the read stub — BPB/FAT/root/subdir/data sectors generated on demand, ~4,100 clusters): `fatcp` 236,819,791 → 157,571,506 cyc (**−33.5%**), byte-identical streams, reads **3,784 → 3,004**, writes 944 → 932. `fat_next` re-read the FAT sector (lseek+read) on every chain hop; a one-sector cache in its own buffer (invalidated by `mount()`) serves the ~256 entries sharing a sector. `list_dir` lines assemble in a 512 B buffer flushed via `fwrite(stdout)` instead of `printf` per entry — `fwrite`, not raw `write(1)`: main's `printf("\\%s\n")` header is still in the stdio buffer when `list_dir` runs, and a raw write jumps ahead of it (caught by host difftest; the bench's write-through ministdio hid it). | `apps/maux/fatcp.c` (`fat_next` cache, `list_dir`/`ls_flush`) | Image readers: cache the FAT/allocation-table sector across chain hops (in a buffer separate from the shared sector buffer); when mixing buffered formatting with stdio, flush through the same stream (`fwrite`), never raw `write(1)`. |
| 68 | **pdcp: buffered ls entry formatting** | HOST | A2-1797 HOST a2emu65 ×2 vs `b515d015` (new `pdcp` workload stubbing the kernel `prodos_ro` core over a canned 40-entry table — `nfscp` was substituted per its network-stub clause, see report): `pdcp` 13,002,714 → 5,256,433 cyc (**−59.6%**), byte-identical streams, writes 400 → 104. `print_entry`'s `printf("%-3s %7lu  $%04X  %s%s\n")` per entry replaced by manual field formatting (type pad, width-7 decimal, 4-digit hex) into a 512 B buffer flushed before every `cmd_ls` return and when near-full; raw `write(1)` is safe here because `print_entry` was pdcp's only stdout `printf`. Width-padding loop trap recorded: incrementing the digit count while padding corrupts the digit emission (caught as bench `output=DIFFER`). | `apps/maux/pdcp.c` (`print_entry`/`pflush`, `cmd_ls` flush sites) | Catalog/list formatters on ministdio: hand-format fields into a local buffer and write once per flush; keep the digit count and pad count in separate variables. |
| 69 | **df: byte-popcount free-bit counting** | HOST | A2-1800 HOST a2emu65 ×2 vs `8d476cb9` (`df` workload extended with `df_count_free` over a generated 8 KiB bitmap, 60,000 + 65,535 bits): `df` 53,422,603 → 28,690,407 cyc (**−46.3%**), byte-identical streams/counters. `df_count_free` tested bits one at a time via `df_bmap_bit` (index+shift+compare per bit over up to hundreds of thousands of bits); now full bytes contribute `8-popcount[byte]` from a 256-entry table and only the <8-bit tail loops per bit. Brute-force oracle driver (14 nvalid values incl. 0/7/8/9/boundaries + NULL) passes on both cores. | `apps/maux/df_core.h` (`df_count_free`, `df_pop8`) | Bitmap counters: count per byte with a popcount table, never per bit; keep the tail on the original per-bit test. |
| 70 | **lsslot: byte-table CRC-16/CCITT-FALSE** | HOST | A2-1800 HOST a2emu65 ×2 vs `8d476cb9` (new `lsslot` workload: stubbed `lss_read_page` pattern pages, verbose+plain rounds; ROM CRC covers 12 KiB/round): `lsslot` 30,734,545 → 23,560,517 cyc (**−23.3%**), byte-identical streams, writes 1,784 → 1,784. The A2-1050 byte-fold update replaced by the standard 256-entry table (`crc = (crc<<8) ^ tab[((crc>>8)^b)&0xFF]`, one volatile read per byte as before). `lsslot_host_test` PASS on both cores (check value `123456789` → $29B1, empty → $FFFF). (`awk` was substituted by `lsslot` per clause: awk needs the LC link (`crt0-lc.o`/`link-lc.ld`) and overflows the plain bench link by ~1.2 KiB even with an empty workload.) | `apps/maux/lsslot_core.h` (`lss_crc_update`, `lss_crc_tab`) | CRC loops over ROM/pages: byte table beats the algebraic fold on 65C02; verify against the standard check value before/after. |
| 71 | **who: buffered lines + pair-step wc_num (syscall-throughput win)** | HOST | A2-1800 HOST a2emu65 ×2 vs `8d476cb9` (new `who` workload: encoded utmp fixture served on fd 42, stubbed `maux_pstat`/`maux_kstat_proc`; `stat` substituted by `who` per clause — stat was already buffered in A2-1775, −64.2%): `who` 1,500,275 → 1,372,527 cyc (**−8.5%** cycles, below the cycle bar) with writes **688 → 16 (43×)** — the ≥2× syscall-throughput criterion. Lines assemble in a 256 B buffer (column do-while padding replicated exactly, incl. the at-width trailing space); `wc_num` in `who_core.h` emits two digits per /100 division via pair table (shared with `w`, guest-build-verified). Remaining cycles are the utmp/proc stub traffic, which dominates this workload. | `apps/maux/who.c` (line buffer), `apps/maux/who_core.h` (`wc_num`, `wc_dec2`) | Tiny reporters: buffer whole lines even when formatting is not the bottleneck — the write-count win is the deliverable; replicate column padding quirks byte-for-byte. |
| 72 | **fsck: indirect-block zone-read caches in fc_zone_at** | HOST | A2-1809 HOST a2emu65 ×2 vs `0002fc7c` (new `fsck` workload: procedural Minix-v2 image, 33 inodes incl. a 303-block file behind single+double indirect; drives `fsck_run`): `fsck` 322,741,010 → 186,839,270 cyc (**−42.1%**), zone reads **6,528 → 1,200** per 16 rounds, verdict counters identical (clean image). `fc_zone_at` caches the last single-indirect block (`zone_buf`/`ind_key`), double-indirect master (`ind_key2`) and sub-block (`dir_buf`/`ind_key3`); every other `zone_buf`/`dir_buf` writer clears the keys first, and keys reset per `fsck_run`. The tally loop is unchanged, so the fault multiset matches by construction. Bitmap zero/copy loops became `memset`/`memcpy`. Key fields only, no new buffers: the fsck stack-gate spare was 563 B at base and is 137 B now. | `apps/maux/fsck_core.h` | Cache inside the resolver (`fc_zone_at`), not the caller; count ctx bytes against the recursion gate before adding buffers. |
| 73 | **pkill: strstr prefilter + skip pg_name in -f mode** | HOST | A2-1809 HOST a2emu65 ×2 vs `0002fc7c` (new `pkill` workload: stubbed `maux_pstat`/`maux_pstat_cmd`/`kill`/`getpid`, name/`-f`/`-x`/`-9` rounds): `pkill` 1,519,228 → 1,205,932 cyc (**−20.6%**), kill attempts identical (140), output same. Mirrors the A2-1792 pgrep gate (#64): in name mode `strstr(cmd, pat)` gates `pg_name` extraction + match (sound under `-x`: `name == pat` implies the pattern occurs in `cmd`); in `-f` mode the name is never extracted. | `apps/maux/pkill.c` | Same loop shape as pgrep: apply the pgrep gate verbatim rather than re-deriving it. |
| 74 | **tar: 4 KiB data chunks (syscall-throughput win)** | HOST | A2-1809 HOST a2emu65 ×2 vs `0002fc7c` (new `tar` workload: procedural ustar stream on fd 42, list/extract/filter rounds): cycles 259,811,476 → 257,157,240 (**−1.0%** only — stub memcpy dominates the harness) but `read()` calls **3,888 → 1,440 (2.70×)** and `write()` **1,509 → 744 (2.03×)** per matched rounds — the ≥2× syscall-throughput criterion. Two changes: `read_full`/`write_full` lose their internal 512-byte caps (callers bound `n`; headers stay 512 into `tar_hdr`), and the extract/list data loop moves the padded member size in 4 KiB chunks through `tar_blk[4096]` instead of one block per call. Host round-trips byte-identical (create/list/extract/truncated/bad-checksum). | `apps/maux/tar.c` | Raising the request size does nothing while a helper caps chunks internally — read `read_full`/`write_full` before chunking callers; harness cycles understate syscall wins when stubs memcpy per byte. |
| 75 | **tr: native table-driven byte stream (port of A2-1757)** | HOST | A2-1757 HOST a2emu65 ×2 vs the matched sbase baseline (2,048 B class fixture, 1 KiB chunks): `tr` 7,995,850 → 1,416,172 cyc (**−82.3%**), writes 2,048 → 2, reads 2,049 → 3, byte-identical stream. Ported to the A2-1809 cycle-opt line at A2-1816 (source unchanged from `30ee8ed6`); the audit's maux-decode fix is a correctness gate costing ~8% (1,530,830 cyc) and is retained. 15,160 → 15,462 B. | `apps/maux/tr.c` | 256-byte delete/translate/squeeze tables, one lookup per byte over 1 KiB chunks; a repeated string1 character pairs by order and last-wins (GNU), and `[c*]` may not appear in string1. |
| 76 | **cut: native range-intersection stream (port of A2-1757)** | HOST | A2-1757 HOST a2emu65 ×2 vs the matched sbase baseline (96-line `userNNNN:...` fixture): `cut -d: -f2` 2,754,229 → 1,647,435 cyc (**−40.2%**), writes 74 → 1, reads 27 → 4, byte-identical stream. Ported at A2-1816; decode fix ~7% (1,763,607 cyc) retained as a correctness gate. 21,626 → 21,754 B. | `apps/maux/cut.c` | byte/char mode intersects ranges with each line segment (no line buffer); field mode memchr-splits one line and re-inserts the delimiter; POSIX/GNU field semantics (sbase omits the delimiter). |
| 77 | **paste: native per-file line fan-in (port of A2-1771)** | HOST | A2-1771 HOST a2emu65 ×2 vs the matched sbase baseline (2,048 B even-line fixture, `paste - -`): 4,879,963 → 1,992,359 cyc (**−59.2%**), writes 86 → 2, reads 23 → 6, byte-identical stream. Ported at A2-1816; decode fix ~6% (2,119,488 cyc) retained as a correctness gate. 17,317 → 17,373 B. | `apps/maux/paste.c` | per-input 512 B readers, one buffered line per input, a cyclic delimiter list (`\n \t \r \\ \0`), `-s` serial mode, all inputs opened before output. |
| 78 | **bc: raw fd input + tinyfmt diagnostics (drop stdio/`fopen`)** | HOST | A2-1822 HOST a2emu65 x2 (`bc` core workload, `output=same`): `bc.bin` 35,751 -> **26,686 B** (**-9,065 B, -25.4%**; stdio's `fopen`/`fgets`/`fprintf` pull-in gone), soft-stack room 8,684 -> **17,994 B**, `check-tool-stack` PASS.  Also fixes the real bugs: `fopen`+`fgets` read fd>=3 card files with the storage bytes (rw.c decodes fds 0-2 only) and needed guest heap (the A2-1744 class). | `apps/maux/bc.c` (`run_fd`/`rd_getc`, `tf_puts(2,...)`) | Any remaining stdio holdout: one `fopen` or `fprintf` keeps the whole pull-in; a chunk reader that decodes once per 256 B is cheaper than the library it replaces. |
| 79 | **tree: dot-entry-aware last-child detection (connector fix, +10.1% side effect)** | HOST | A2-1822 HOST a2emu65 x2 vs `9d93d3db` (tree workload): **1,545,267 -> 1,389,042 cyc (+10.1%)**, writes 16 unchanged; the stream changes by design (nested last children now print `` `-- `` like `tree --charset=ascii`; the workload run has such entries, so `output=DIFFER` is the fix, and the 90-case host differential pins the new format).  The old raw `readdir` peek counted `.`/`..` as entries, so `last` depended on per-directory hash order and nested last children printed `|--`. | `apps/maux/tree.c` (`tr_walk`) | Any walker that peeks `readdir` for "last": skip `.`/`..` before deciding, or the connector depends on directory hash order. |
| 80 | **lsx: multi-column default + dirent-carried kinds (no per-entry stat)** | HOST + EMU | A2-1841 HOST a2emu65 x2 vs `cb37ef38` (new /bin-sized listing workload: fake `opendir`/`readdir` + stubbed `lstat`, 16 rounds): `lsx` 27,847,251 -> 18,156,302 cyc (**-34.8%**), stream byte-identical (`x_len`/`x_out`/`x_ret` same), writes **2,848 -> 64**, per-entry lstat **2,688 -> 0**.  A plain listing defaults to column-major multi-column on a tty (`-C` forces it on a pipe; `-1`/`-l` keep one per line) with `$COLUMNS` (80 default, clamped 255) as the width; the color/recurse kind comes from the dirent (`d_type` + the ProDOS `d_ptype` exec convention), so no entry is stat'ed, and `-l`/`-i` still stat exactly once per entry.  The 512 B buffer no longer flushes per entry, so a directory leaves in directory-sized write() chunks.  `lsx.bin` 22,167 -> 26,309 B, `$BF00` room 9,837 -> 3,641 B, soft-stack frame 112 B (`list_dir`). | `apps/maux/lsx.c`, `apps/maux/lsx_core.h` (`lsx_cols`, `lsx_parse_width`, `lsx_sort_cells`) | A directory walker already receives the entry kind from `readdir`: color and recursion must use it instead of re-stat'ing every entry.  Layout math: pick the largest column count whose `ceil(n/cols)` grid fits **and render rows from the same grid the widths came from**. |
| 81 | **cut: bulk per-line assembly (port of the A2-1833 trial)** | HOST + EMU | A2-1851 HOST a2emu65 x2 vs `5bba68de` (field-mode `cut -d: -f2` workload): 1,763,607 -> 1,460,354 cyc (**-17.2%**), stream byte-identical, reads 4 / writes 1 unchanged.  `read_line` assembles whole runs (`memchr` + `memcpy`) out of the existing 512 B decoded `rbuf` instead of storing one byte per call, and `line_room()` grows once per run behind a 0x8000 guard -- which also closes the A2-1844 16-bit `cap * 2` wrap class (`realloc(line, 0)` frees the live buffer) on this line.  22,076 B. | `apps/maux/cut.c` (`line_room`, `read_line`) | A per-byte line store is the whole reader cost on 65C02; move runs with memchr/memcpy and grow once. |
| 82 | **paste: per-input bulk line reader (port of the A2-1837 trial)** | HOST + EMU | A2-1851 HOST a2emu65 x2 vs `5bba68de` (`paste - -` workload): 2,119,488 -> 1,748,355 cyc (**-17.5%**), stream byte-identical, reads 6 / writes 2 unchanged.  The same run-based reader per input stream (`line_room(s, need)`, `memchr`/`memcpy`) with the 0x8000 guard; one `line_room` call per run, not per byte.  18,172 B. | `apps/maux/paste.c` (`line_room`, `read_line`) | The cut reader shape applies per input stream; carry its wrap guard with it. |
| 83 | **vmstat: 16-bit digits, shifted KiB fields, bounded row builder, strict delay/count** | HOST + EMU | A2-1851 HOST a2emu65 x2 vs `5bba68de` (fixture-driven kstat workload, 3 rows x 16 rounds): 3,632,001 -> 2,123,509 cyc (**-41.5%**), stream byte-identical, writes 80 -> 80.  `vs_u` takes a 16-bit `unsigned / 100` + `% 100` path below 0x10000 and drops the 32-bit `q * 100UL` multiply (once the workload stopped doing its own 32-bit math, the div/mul helpers were the largest libcall group: __udivmodhi4 11.5% + __udivmodsi4 6.7% + __udivsi3 6.1% + __mulsi3 5%); the four KiB memory fields use `<< 6` instead of `* 64UL`; `vs_ch` is always_inline and flushes at the buffer edge (192 B); percentages go through `vs_pct` (no `dus * 100` overflow above 42,949,672 ticks); delay/count are strictly parsed into 32-bit unsigned (atoi garbage, the 16-bit count wrap and the sleep() 16-bit bound), and `-h`/`--help` plus tinyfmt diagnostics remove stdio (15,337 -> **14,042 B**, 0 printf symbols). | `apps/maux/vmstat.c` | Pair-table digits are the cost: 16-bit divmod for the common case, shift instead of a 32-bit multiply for KiB fields, and validate numeric args instead of atoi. |
| 82 | **cmp: block reads + memcmp equal-span skip (port of A2-1759)** | HOST | A2-1839 HOST a2emu65 \u00d72 vs `a2b1b161` (per-byte native baseline; two 4 KiB decode-neutral fixtures differing only in the last byte, 16 rounds): `cmp` 88,230,074 \u2192 41,293,093 cyc (**\u221253.2%**), `output=same`, reads **131,072 \u2192 32**. The revision also carries the A2-1782 maux text decode (mask 0x7F, CR\u2192LF per block) and an audit fix: the byte/line counters were `size_t`, which is **16-bit on maux** (`__SIZEOF_SIZE_T__` 2), so a difference past byte 65,535 wrapped; they are `unsigned long` like hexdump/bsort. `cmp.bin` 8.5 KiB. | `apps/maux/cmp.c` | Fixture must be decode-neutral (\u003c 0x80, no CR) when A/B-ing against pre-A2-1782 revisions or the line counts legitimately differ and the harness reads `output=DIFFER`. Host `cmp` says `differ: char N` (GNU 9.x) where sbase says `byte N`. |
| 83 | **comm: 4 KiB block reads + heap line assembler (port of A2-1759)** | HOST | A2-1839 HOST a2emu65 \u00d72 vs `a2b1b161` (two sorted ~4 KiB fixtures, shared plus per-side lines, 16 rounds): `comm` 87,661,725 \u2192 72,964,083 cyc (**\u221216.8%**), `output=same`, reads **87,584 \u2192 64**. Carries the A2-1782 per-block decode; line buffers grow from 256 B on the heap so the 2\u00d74 KiB read blocks stay file-scope (the baseline\u2019s stack frame would not). `comm.bin` 11.0 KiB. | `apps/maux/comm.c` | When porting a per-byte stdio revision, keep the block buffers file-scope and the line buffer on the heap; `readline` returns the partial last line verbatim (no newline appended), unlike GNU. |
| 84 | **stat: 16-bit fast decimal path (`__udivhi3` vs `__udivsi3`)** | HOST | A2-1842 HOST a2emu65 ×2 vs `a22a1de4` (`stat` workload: default + `-c` records, 16 rounds): `stat` 2,143,070 → 1,759,466 cyc (**−17.9%**), `output=same`, writes 80 unchanged. `st_u` now renders `v ≤ 65,535` with `unsigned` (16-bit) `/100` loops and `65,536..6,553,599` with one `unsigned long` `/10000` plus pair-table lookups; above that the old long loop stays.  Digits are still stored little-endian for the reverse flush (see the case study for the ordering trap). | `apps/maux/stat.c` (`st_u`) | Decimal renderers on 16-bit targets: branch small values into 16-bit division and turn one 32-bit divide into a whole 4-digit block; pin the output at 65535/65536 with a host differential. |
| 80 | **wc: native byte-stream port with maux decode + GNU width/total parity** | HOST | A2-1831 HOST a2emu65 ×2 (`--base 3cb965f5`; baseline is the sbase `wc` port source, the A2-1771 pattern): `wc -l` over the matched 2,048 B fixture 2,904,252 → **912,071 cyc (−68.6%)**, output=same, reads 27 → 3, writes 2 → 1; `wc.bin` 18,701 B, `$BE00` margin 29,939 B, `check-tool-stack` PASS. The A2-1771 implementation is re-ported with the missing maux decode (mask 0x7F, 0x0D/0x8D → LF) plus audit fixes: a `-` operand among 2+ operands (or stdin alone with several counts) pads to width 7, and the `total` row is keyed on the operand count so failed opens still print it. | `apps/maux/wc.c` (`mx_decode`, width/total block) | The native one-pass counter beats the sbase port ~3.2× on cycles and 9× on reads; the oracle contract traps are field width and the total row, not the counting. |
| 81 | **tr: fused decode+translate fast path for `tr SET1 SET2`** | HOST | A2-1831 HOST a2emu65 ×2 vs `3cb965f5`: `tr a-z A-Z` over the matched 2,048 B fixture 1,530,830 → **1,214,020 cyc (−20.7%)**, byte-identical stream, reads/writes unchanged; `tr.bin` 15,462 → 15,655 B (+193 B). The no-`-d`/`-s` form fuses the maux decode and table lookup into one pass (a CR input byte indexes the translate table directly) and bulk-writes each chunk through the existing partial-write loop. | `apps/maux/tr.c` (`owrite`, fused loop) | The general path paid two passes over every chunk plus per-byte flag tests through `och()`; one indexed transform per byte and one `write` per 1 KiB chunk is the whole win. |
| 82 | **iostat: row-batched pair-table formatting (printf elimination)** | HOST | A2-1831 HOST a2emu65 ×2 vs `3cb965f5` (stubbed SYS_KSTAT ramps, 3 iterations): `iostat` 11,802,306 → **5,414,623 cyc (−54.1%)**, byte-identical 4,096 B stream, writes 336 → 96; `iostat.bin` 13,653 → 18,254 B (+4,601 B), `$BE00` margin 28,386 B. The per-field `printf` engine (vfprintf + `%lu` __udivsi3 pairs) is replaced by 512 B row assembly with the /100 pair table; the header and `%-12s` prefixes are `snprintf`-formatted once at startup and replayed because LLVM-MOS printf drops the width of a left-justified `%s` (host glibc pads). | `apps/maux/iostat.c` (`oflush`/`och`/`ou`/`omem`, main) | Fixed-column periodic reporters are the #48/#55/#58 shape: render fields into one row buffer, write once per row, never re-parse a format string per field. |
| 83 | **Bounded host captures in the A2-1831 differential harness** | HOST | A2-1831 incident: an iostat case whose `--fail` never reached the driver ran with count=0 and untimed `subprocess.run(..., capture_output=True)` buffered **~40 GiB** and OOM-killed the worker twice. `run()` now drains both pipes under a 5 s deadline with a 64 MiB kill cap and a 4 MiB kept window, reporting a visible `TIMEOUT`/`OUTPUT-CAP` line; verified with `yes` (killed at 64 MiB in 0.02 s) and `sleep 30` (killed at 5.01 s). | `scripts/test-a21831-tools.py` (`run`) | Bound time *and* captured bytes for every spawned guest tool: a timeout alone still buffers whatever a spinning writer produced before it fires. |
| 80 | **grep: sbase port + maux file line reader (`maux_getline`)** | HOST | A2-1829 HOST a2emu65 x2 vs pristine sbase `grep.c` (new workload: 8 KiB LF fixture through the real `grep()` line loop, `output=same`, g_ret/g_reads/g_writes identical): 130,486,503 -> 131,776,405 cyc (**+0.99%**, the correctness cost of the fd>=3 decode).  New port (no prior 65C02 baseline): `PORTS_SBASE += grep` + libutil `strcasestr`/`eregcomp`, `grep.bin` 29,036 -> 29,382 B.  Fixes the real bug: a `fopen`ed card file arrived raw (rw.c decodes fds 0-2 only) AND a post-`getline()` decode cannot work because `getline` splits on LF before the caller sees CR bytes -- so the reader decodes per byte with `getc()`.  Host differential vs GNU grep 54 checks x2 plain+ASan, 0 failures. | `ports/sbase/patches/0008-...patch` (`util.h` `maux_getline`, `grep.c`, `libutil/getlines.c`) | Decode at the read layer, not after the split; idempotent for fd 0-2 (already translated). |
| 81 | **sort: sbase port to 65C02 (numcmp, ASCII rune fold, maux reader)** | HOST | A2-1829: `sort.bin` 33,4xx B builds flat -- with libutf's Unicode case tables the link overflowed the 0xB700 RAM region by 287 B; `-n` uses a digit-run `numcmp()` (no `strtod`/double on 65C02); `maux_getline` reads file/stdin lines; ASCII `is*rune`/`toupperrune` drop the multi-KiB tables.  Host differential vs GNU sort (`LC_ALL=C`) 54 checks x2 plain+ASan, 0 failures; 65C02 build reproducible.  No pre-port baseline exists (pristine `sort.c` does not compile for 65C02), so no cycle delta is claimed. | `ports/sbase/patches/0008-...patch` (`sort.c`) | libutf declares the *rune case functions as `int` but they return `Rune` (int32_t on 65C02) -- a patch-0005 follow-on. |

† #38 is A2-1549's Bank-59 1-slot slot-trade row on the `a76995ce` lineage; this branch is based on the `a74d8213` 2-slot baseline.

**Candidate pattern, no retained measurement.** *Pipelined I/O + compute overlap* —
hide peripheral/serial/SmartPort/W5100 wait latency behind useful CPU work
(`a2flash`/`netd` candidates). The A2-1011 device-wait overlap probe was deferred:
the fixture could not model W5100 completion or the SmartPort firmware's synchronous,
IRQ-masked call. Add it to the Proven table only after a matched benchmark.

## Rejected / Dead-End Optimizations (Do Not Retry Without New Evidence)

| Attempt | Tier | Why It Failed / Was Rejected | Task / Evidence |
| **Flat `K_STATE_SHD` column as the active-PID mask** | HOST | Rejected on inspection (not built): it has no clear on reap, so freed slots keep stale nonzero bits (a count-only popcount would overcount), and idle pid 0 is never RUNQ_PUSHed, so a live slot reads zero. The one-pass annex read in KSEG is authoritative. | A2-1103 (HOST; `check-direct-kstat-mask.py` fixtures) |
| :--- | :--- | :--- | :--- |
| **`--netgw` `reply_window > 1` on 6551 SSC** | EMU | Even without ProDOS, MAME 6551 overruns 1 byte on contiguous bursts at `window=2/8`; keep `window=1` on serial and use native W5100/W5500 (`ksock_*`) for speed. | `A2-927` (EMU FAIL) |
| **Millisecond-scale `SEI` masked Ethernet bursts with active SSC** | HOST | At 115,200 baud (86.8 µs/byte), masking IRQs for a 64 B burst (~1.09 ms) drops 12–13 serial bytes; use IRQ-enabled bounded windows with deferred task preemption instead. | `peer-review-2026-12-13.md` |
| **Blind `-Oz` sub-2 KiB micro-tweaks** | HOST | Closed (`N17`): hard floor is ≥2 KiB (≥4 ProDOS blocks) or genuine `$BE00`/stack headroom protection; `-Oz` can also spill >255 B soft-stack frames (`A2-896`). | `OWNER.md`, `A2-896` |
| **Undocumented NMOS 6502 illegal opcodes** | HOST | Incompatible with our Enhanced Apple //e `W65C02S` target (where they are NOPs or different CMOS instructions); strictly banned. | `lest-tooling-ideas-2026-12-13.md` |
| **Two-copy RamWorks cache hits at a 96 KB/s SmartPort target** | HOST | An isolated 512 B guest copy probe using the built primitives measured 7,071 cycles from the disk bounce buffer to Bank 59 and 14,035 cycles via a RamWorks bank and that same bounce buffer. The extra 6,964 cycles exceed the roughly 5,440 cycles available at 96,000 B/s and 1.0205 MHz, before cache lookup overhead. Reject this transport for the fast-device case. | A2-1006 (HOST copy microbenchmark) |
| **Treat RAM-backed temporary paths as sufficient for a clean root after power loss** | HOST | A boot-to-prompt snapshot without shutdown had `s_state=0` and failed `a2minix fsck` on the clean-state check alone. The mount itself marks persistent root dirty. The clean-state policy needs a separate decision. | A2-1006 (HOST boot snapshot) |
| **6-byte free-PID bitmap / `K_STATE_SHD` to speed spawn** | HOST | The kernel has no free-slot scan: PID is the bank number, popped from `PRC_FREE_LIST` in O(1). The A2-1009 29.9x figure measured a synthetic loop. | A2-1018 (source audit) |
| **Reclaim flat into LC bank 2 `$D400-$DFFF`** | HOST | That range is `KSEG` (1 B spare). Bank 2 has only `LSEG2`'s 249 B, which the ABI gate reserves. **Update (A2-1077 → A2-1085/A2-1090):** Apple LC **Bank 1** (`$D000-$DFFF`, `$C08B`) held the room — the Phase-0 audit (GO) measured **≈2,387 B** of cold flat code net-reclaimable through 15-byte stubs, and the A2-1085/A2-1090 island now holds **1,317 B at `$D000-$D524`** (2,779 B free to `$E000`). Bank 2 itself stays closed. | A2-1018 (built headroom) · A2-1077 (LC Bank 1 audit) · A2-1085/A2-1090 (island landed) |
| **Flat scheduler state column for the ready-queue pop** | HOST | The FIFO already supplies candidate PIDs. A fixture-seeded 49-byte state column skips the annex read and saves 22.95–34.73% across four matched `SCH_SWITCH` cases, but leaves only 36 B flat against the 63 B floor even before adding lifecycle writes. Existing indexed socket lookup stays at 126 cycles for an open socket. **Landed by A2-1059** (below): folded tails paid for the column; with the coherence writes the four cases save 21.9–34.1% at 126 B flat. | A2-1032 (HOST profiling and linked ABI rejection) · A2-1059 (landed) |
| **Widen the W5100 burst from four to eight ways** | HOST | The linked driver grew by 166 B and overlapped the CoGS image at `$F000`. With ring setup and pointer advancement included, 64 B bursts slowed by 1.31–1.47% and 128–256 B improved by only 1.28–2.23%. The device model passed the same 126,351 checks, including ring wrap, slot patching and IRQ contention. | A2-1037 (HOST profiles, device oracle and resident arena guard) |
| **Check the low zone byte before comparing the full cache key** | HOST | The linked image added 121 B and left 340 B below the Bank 59 boundary. Ordinary hits ranged from a 4.65% regression to a 6.08% gain. Collisions regressed. | A2-1039 (HOST linked profiles) |
| **Outline cache refill while retaining the victim index** | HOST | Ordinary hits saved over 15%, but linking added 221 B and left 240 B of Bank 59 headroom. Carrying the slot pointer through refill removed the repeated index-to-address calculations and brought the linked image below the base size. | A2-1039 (HOST linked profiles) |
| **Mirror scheduler readiness in a flat PID bitmap** | HOST | A six-byte bitmap reuses the existing poll masks. The fixture-seeded lookup saved 20.88–31.94% and left 69 B flat below `PT_HOLD`. That leaves 6 B for lifecycle code within the 63 B floor. The lookup fixture excludes bitmap maintenance. The existing `LSEG2` call path cannot serve the tick-context writers. | A2-1039 (HOST linked profiles and writer audit) |
| **Manual `sysmon_uptime` formatter replacing `snprintf`** | HOST | A2-1082 HOST mos-sim proved the hand-written `%lu:%02u:%02u` **42% slower** than the SDK libc `snprintf` (1,289,240,466 vs 905,493,123 cycles, 12 vals ×20000, identical output): the bounds-checked manual loop loses to the optimized libc formatter on this once-per-frame path. Reverted before commit; do not retry a bounds-checked manual uptime formatter without a leaner design. | A2-1082 (HOST, `scripts/bench-tui-redraw.py` guard row) |
| **Operand-unrolled `bulkio.s` copy loop** | HOST + EMU | The A2-1033 `_shape` hotspot is 3,267 single-page copies of 91–102 B average (the page-advance `inc` count equals the call count in all five windows). A ×4/×8 self-modified `lda/sta abs,x` unroll needs 16–32 extra operand stores (~64–128 cycles) and 8–16 operand increments per page, so the 12.25–12.75 cyc/B steady state is largely eaten by per-call patching: modeled ≈ 7–12% for the observed sizes (a regression below ~32 B), below the 15% bar. The 256-B LC page cannot hold even the ×4 body without relocating the pre-flip callers, and `LSEG2` is ABI-floor reserved. | A2-1057 (measured 15.0 cyc/B + ~177 cycles/call baseline with `scripts/bench-bulkio-copy.py`; A2-1033 `ranked`/`annotated` windows); **retried and withdrawn by A2-3995** (x8, loop in the Bank-1 island, PR #166): faster from about 224 B, but every workstation command measured was slower (see below) |
| **`base64` encode output buffering** | HOST | A2-1696 HOST a2emu65 with the real ministdio path (only `write`/`read` stubbed): encode+decode of a 512 B fixture ×16 rounds went 9,337,023 → 9,128,189 cyc (**−2.2%**, under the 15% bar) even though the guest `write()` count fell 320 → 80 and the 32 KiB stream stayed byte-identical. The per-character `putchar` is already cheap inside ministdio's 64-byte buffer and the base64 arithmetic dominates, so the design was reverted and no `base64.c` bytes changed. (Superseded in part by pattern #45/A2-1766, which kept the buffering and added 8-bit decomposition + decode table.) | A2-1696 (HOST, `scripts/bench-userland-cycles.py` with the then-patched `base64.c`; the patch was reverted, so the measurement is recorded in `reports/agent-9/evidence/A2-1696/README.md`) |
| **`bsort` sort-algorithm replacement (custom quicksort / mergesorts / inlined compare)** | HOST | A2-1770 HOST a2emu65: SDK `qsort` + `memcmp` comparator beat every replacement on the matched workload — inlined-comparison quicksort **lost records** (pivot-slot swap bug; host-correct but mos-wrong variant also lost records via struct-copy idioms), bottom-up mergesort **+26.6% slower**, keyed mergesort (packed 4-byte prefix keys) **+42.3% slower** once correct, hand byte-loop comparator **−5.0% slower** (SDK `memcmp` is asm-tuned). All reverted; bsort keeps only the 512 B → 2 KiB read block (reads 144 → 48, cycles +1.2%). Do not retry sort replacement without new evidence; `df` was substituted per A2-1770. | A2-1770 (HOST, `scripts/bench-userland-cycles.py --tools bsort`) |

| **`vmstat` formatter forced inlining (`always_inline` on the field renderers)** | HOST | A2-1783 HOST a2emu65: marking `vs_u`/`vs_ch` `always_inline` made the already-optimized vmstat row **29.2% slower** (3,963,766 → 5,120,507 cyc; code growth/register pressure on 65C02 -Oz outweighs call overhead at 16 fields/row). Reverted; vmstat has no further measured headroom at this workload (A2-1770 pattern #48 stands). | A2-1783 (HOST, `scripts/bench-userland-cycles.py --tools vmstat`) |
| **`bsort` run-copy read + single-run streaming merge (no ≥15% headroom left)** | HOST | A2-1787 HOST a2emu65 ×2 vs `6c199a2d`: `bsort` 37,769,907 → 37,741,504 cyc (**−0.1%**, reads 48 → 48, writes 32 → 32, streams identical). The bench workload drives `readfd`+`qsort`+`emit` directly and never calls `merge()`, so (a) run-copy `readfd` (scan to next `\n`/`\r`/high-bit byte, `memcpy` the plain run) is bench-neutral on 6–28-byte lines — kept as principled-neutral with identical die points, and (b) the single-run streaming merge (records emitted straight from 512 B fetch blocks, block-straddling records carried + topped up) is **not measured by the harness at all** — host-verified correct only (incl. 1500-line multi-run and 200-byte straddle cases). Sort space remains exhausted per the A2-1770 row above; do not retry bsort micro-opts without a bench workload that drives `merge()`/`main()`. `iotop`/`netstat` substitution was considered and not taken: neither has a bench workload and both are dominated by SDK syscall stubs (`maux_syscall`/`maux_kstat_*`) plus ministdio fixed-text output, so no matched a2emu65 measurement exists to prove ≥15%. | A2-1787 (HOST, `scripts/bench-userland-cycles.py --base 6c199a2d --tools bsort`) |
| **`hexdump` unchecked row stores / chunked `rb_s` / hex-pair table (post-A2-1763 space exhausted)** | HOST | A2-1795 HOST a2emu65 vs `7acd40f7`: (a) macro `rb_ch` + 128 B entry-headroom flush + chunked-`memcpy` `rb_s` measured **+0.9% slower** (4,096,364 → 4,134,015 cyc, writes **31 → 36** — the entry flush splits row accumulation earlier than the old flush-at-512, and `strlen`+`memcpy` per 2–4-char literal costs more than per-char stores); (b) hex-pair table alone in `rb_hexw(digits==2)` measured **−0.2%**. Both reverted; hexdump keeps its A2-1763 form (row builder, constant shifts) with no further measured headroom. Named substitutes `df`/`stat` were already buffered-formatted in A2-1770/A2-1775 (#48/#52). | A2-1795 (HOST, `scripts/bench-userland-cycles.py --base 7acd40f7 --tools hexdump`) |
| **`du` memcpy path building (hoisted prefix length)** | HOST | A2-1795 HOST a2emu65 vs `7acd40f7`: hoisting the parent-prefix length out of the `readdir` loop and building child paths with `memcpy` (plus bounded `memcpy` in `print_total`) measured **−0.6%** (972,954 → 979,102 cyc, writes 96 → 96, streams identical) — on the bench fixture's short paths the `memcpy` call overhead exceeds the per-byte copy loop it replaces, and `lstat`/`readdir` stub traffic dominates the walk. Reverted; du keeps its A2-1766 form. | A2-1795 (HOST, `scripts/bench-userland-cycles.py --base 7acd40f7 --tools du`) |
| **`du` decimal 16-bit fast path** | HOST | A2-1842 HOST a2emu65 vs `a22a1de4`: the same 16-bit `/100` fast path in `du`'s `print_total` measured **+2.0%** (972,954 → 953,513 cyc, **`output=same`**): the du workload's 4,000,000,000-KiB value stays on the long path and dominates the six-value mix, while the workload's small values were already cheap.  Reverted; `du` keeps its A2-1766 form.  (The identical change was kept in `stat` at −17.9% -- row 84; the difference is which values each workload feeds the formatter.) | A2-1842 (HOST, `scripts/bench-userland-cycles.py --base a22a1de4 --tools du`) |
| **`dos33cp` extract micro-opts (pointer-walked T/S list, sequential-seek skip)** | HOST | A2-1797 HOST a2emu65 vs `b515d015`: kept win is the buffered `-l` list + single-pass `name_of` (**−11.2%**, 71,399,493 → 63,392,349 cyc, writes 2,160 → 1,624, reads 1,720 → 1,720, streams identical — below the 15% bar, disclosed). Two further variants measured worse and were reverted: pointer-walked T/S entries + sequential-sector seek-skip in `getsec` dropped the win to −9.1% (71,399,493 → 64,898,445 cyc; the bench lseek stub is cheap and the pointer walk did not help mos codegen). Extract is dominated by per-sector seek+read (256 B units, fragmented by design) and the fixture generator; do not retry extract micro-opts without a workload whose read stub is not the bottleneck. | A2-1797 (HOST, `scripts/bench-userland-cycles.py --base b515d015 --tools dos33cp`) |
| **Post-`getline()` maux text decode for `fopen`ed files** | HOST | A2-1829: rejected by test.  `getline` splits on `\n` only, so a CR-terminated maux file (fd>=3) is returned as **one** line; decoding the buffer after the call converts the CRs but the line boundary is already wrong (`grep -x alpha` red on a 4-line CRLF fixture, and sort saw one line).  The rule must be applied per byte at the read layer. | A2-1829 (`scripts/test-a21829-sbase-tools.py`, `crlf` cases) |

The A2-1033 `mx_cache_fetch` hotspot is a slot search. Cache hits return a
pointer and misses refill through the block-read hooks. Neither path
contains a fixed-address RAM copy. The Bank 59 copy helper also accepts
arbitrary offsets and lengths, with callers bounding their interrupt gaps.
The A2-1037 clear targets the separate zone initialization and truncate
paths, using the same interval and interrupt cadence as the C reference.

A2-1006 replayed real Bank-59 SmartPort read traces through a hypothetical
second-level LRU. After a 128 KiB stream, the metadata trace missed 56 sectors
with unconditional admission and zero when the 256 stream data sectors
bypassed the cache. The result held at 95 and 128 slots. This measures policy
only. Guest copy costs are recorded separately above.

## Detailed measurements and case studies

### A2-1011 fixed-size transfer experiments (HOST)

The [generator](../../scripts/gen-microkernels.py) emits ca65 65SC02
fixtures for 64, 128 and 256 bytes. Build the direct kernel at the pinned
A2-1005 revision and run `python3 -B scripts/bench-microkernels.py build/microkernels`
with that build's kernel, listing and binding. The harness rebuilds
the baseline COPYIN and CRC from the pinned Git tree. It also emits
sources, binaries, JSON PC profiles and a cycle/size table. All timed
runs start with matched data, alignment and bank state. The harness
checks CRC against Python's CCITT oracle, transfer bytes and guards
against host expectations, and stack and softswitch state at exit.

| Candidate | HOST disposition |
|---|---|
| Fixed-address SmartPort bounce and pipe payload legs | Measured **28.14–32.92%** and **27.56–32.76%** fewer cycles against built COPYOUT and paired COPYIN/COPYOUT respectively. The isolated legs omit firmware latency, pipe wrap, capacity, blocking, wakeups and scheduler/IRQ ownership. A 256 B pipe probe is two baseline calls per leg; the live ring holds at most 255 B. Keep these as measurements of payload legs only. |
| 16-byte W5100 inner burst | The instruction model saves **19.16–21.44%** but grows by **73 B per direction**. RX uses a constant flat port and TX checks the ordered byte trace. An injected IRQ checks a register-neutral ISR during the burst. Actual slot patching, wrap, ownership, pointer restoration and command completion remain unqualified. Reject driver integration on this evidence. |
| Full 512 B CRC tables | **91.47–92.91%** fewer cycles against the cc65 byte-fold reference. The linked fixture grows by **467–493 B** after alignment. Reject for constrained resident placement. The nibble variant uses 32 B of tables. The 256 B reference widens the upstream 8-bit count. |
| Fused CRC and copy | **10.74–11.35%** fewer cycles than the same table CRC after a separate aligned copy. Reject below the 15% threshold. |
| Device-wait overlap | Defer W5100 overlap until a fixture models completion and accounts for serialized indirect-pointer access. The SmartPort firmware call is synchronous and IRQ-masked, so the caller cannot run payload compute during it. Pipe back-pressure needs a wakeup/scheduler fixture. |
| Nibble-table `ppp_fcs16` ASM (A2-1019) | **Superseded:** **28–29%** fewer cycles than the bit loop (not 52%, which was against cc65 C), +79 B. The tableless byte fold (#20) is 41% faster again and 66 B smaller. | A2-1027 |
| Fixed-size copy/clear kernels into production (A2-1019) | **Skipped:** the hot generic paths are already unrolled (`COPYIN_LC` 4× at 12.25 cyc/B A2-909, `COPYOUT_ENTRY` A2-890, `w5100.s` 4×, `cogs.s` 8×). The A2-1011 candidates are fixed-address, page-aligned specializations and no production site with that shape was identified. Pipe loops: next row. **Update (A2-1186):** `PRC_STMP_BANK` *is* such a site — fixed `FFP_SYSC_ENT` template (`$2348`), fixed 256 B — and the 16× literal unroll kept the loop order and saved **19.49%** of the routine on every spawn/fork-deep copy without any self-modification (Proven row #35). **Update (A2-1200, folded as A2-1207):** the sec-21 zero page (`PRC_ZERO_PG` → `BankCopyZ` `BC_ZPAGE`) is the other fixed-size site — eight stride-32 patched `stz abs,x` lanes landed at **20.15%** (Proven row #37). | A2-1019, A2-1027 · A2-1186, A2-1200 |
| Wider unroll of the kernel pipe copies (A2-1030) | **Skipped:** pipes move through `BankCopy` (`COPYIN` then `COPYOUT` via a Main bounce buffer), both already 4×. `a2emu65` on the built direct kernel, JSR to RTS: `COPYIN` 14.23 / 13.24 / 12.82 and `COPYOUT` 14.47 / 13.48 / 13.06 cyc/B at 64 / 128 / 254 B. 8× would save about 0.6 cyc/B (under 5%, below the 15% bar) and needs new flat/LC bytes. **Re-checked (A2-1200, folded as A2-1207):** unchanged on the combined build; a full pipe transfer is the summed pair (1,837 / 3,421 / 6,574 cyc at 64 / 128 / 254 B) and an 8× unroll can only halve the 4× loop's single `bne` per 4 bytes — **≤0.4 cyc/B ≈ 3%** — and the 256-B LC page cannot hold it (A2-1057). Still rejected. | `scripts/bench-pipe-copy.py` · A2-1200 |
| 8x unroll of SmartPort/pipe legs on the unified build (A2-1231) | HOST | **Rejected (below the 15% bar, LC page breach):** `spblk.s` has no copy loop (the firmware fills the buffer); the 512 B kernel leg is `COPYOUT_ENTRY` calls of 254+254+4 and a pipe transfer is the `COPYIN`+`COPYOUT` pair, both already 4x. Assembled 8x clones of both routines (identical zp ABI, trampolines added where the wider body broke branch range) measured on `30ebfe0` at **+1.48% to +3.41%** per leg (512 B: COPYIN 6,872->6,770, COPYOUT 6,999->6,776 cyc; pipe pair 13,871->13,546, **+2.34%**) and **negative at 64 B** (patch overhead). `copyin8` is **252 B** against the 192 B `$E000` window / `$E0C0` socket-mailbox wall in `copyin.s`; `copyout8` is 261 B against the 175 B baseline. Baseline reproduce: pipe pair 1,837 / 3,421 / 6,574 cyc at 64/128/254 B, matching A2-1200. | `scripts/bench-p24-sp-pipe.py` · A2-1231 |
| Stride-64 zero-page fill (A2-1200) | HOST | **Rejected (below bar):** four patched `stz abs,x` bases, X = 0..63: routine **1,997 cyc (14.40%)** against the shipped fill's 2,333; the `cpx #64` terminator costs more than the two extra lanes save. | A2-1200 (`scripts/bench-zero-page.py`) |
| Stride-16 zero-page fill (A2-1200) | HOST | **Rejected (dominated):** sixteen patched bases: routine **1,926 cyc (17.45%)** — over the bar, but the 16-operand patch (~+346 B against stride-32's ~+170 B) loses to stride-32's **20.15%**, which is what landed. | A2-1200 (`scripts/bench-zero-page.py`) |
| tr mode-specialized stream loops (A2-1816) | HOST | **Rejected (below the 15% bar):** hoisting the loop-invariant `dflag`/`sets[1]`/`sflag` checks out of the byte loop into five mode-specialized loops measured 1,530,830 → **1,473,927 cyc (+3.7%)** on the matched `tr` workload with byte-identical streams and 0 audit failures — a strict improvement, but the Proof-First rule retains only ≥15% cycle or ≥2× syscall wins, so it was reverted cleanly and this row records the shape. | A2-1816 (`scripts/bench-userland-cycles.py --tools tr`) |
| Fusing the maux decode pass into the tr/cut/paste stream loops (A2-1816) | HOST | **Rejected on inspection (not built):** the mandated decode is a separate pass over each raw chunk; measured cost is 6.4–8.1% of the audited total (tr +124 cyc/B, cut +116, paste +127 per byte). Fusing it into the byte loops of the *specialized* form (above) can recover at most that pass cost minus the per-byte mask/branch it adds to every loop, i.e. <11% even in combination — under the bar. **Superseded by #81 (A2-1831):** the fused decode+translate fast path for `tr SET1 SET2` was built and measured 1,530,830 → 1,214,020 cyc (**−20.7%**), so this not-built estimate was too pessimistic. | A2-1816 (measured decode deltas + the specialization trial above) |
| jq branchless ASCII scan before the decode rewrite (A2-1819) | HOST | **Rejected (measured regression):** a two-accumulator scan (`hi |= b; cr &= b^0x0D`) gating the decode rewrite measured 11,425,033 -> **11,697,668 cyc** on the extended `jq` workload -- **worse than the plain decode pass** (11,512,573, -0.8%): the scan's two shift/and accumulator updates per byte cost more on 65C02 than mask+compare+branch+store. Reverted. | A2-1819 (`scripts/bench-userland-cycles.py --tools jq`) |
| hexdump/stat further core trials (A2-1819) | HOST | **Not retried (space already measured):** A2-1795 measured hexdump's post-A2-1763 candidates (unchecked row stores + chunked `rb_s` **+0.9% slower**; hex-pair table -0.2%) and stat's formatter was single-record buffered at A2-1775 (-64.2%); both tools' remains are row/store loops already at constant shifts and direct stores, so no >=15% or >=2x candidate exists without retrying dead ends. | A2-1795/A2-1775 rows; A2-1819 audit |
| bc/seq/tree further core trials (A2-1822) | HOST | **Not retried (space already measured):** the three tools own prior rows (bc A2-1722 per-digit guard + `bc_div64` fast paths; seq A2-1696/A2-1763 pair-table/incremental digits; tree A2-1775 buffered per-line emission).  The measured import-vs-head deltas are +0.2%/-0.0%/-10.1% for bc/seq/tree, and the tree +10.1% is the connector fix (output intentionally changed), not an optimization; no >=15% or >=2x syscall candidate exists in the remaining loops. | A2-1722/A2-1696/A2-1763/A2-1775 rows; A2-1822 bench |
| fsck inode-table cache + rewritten `fc_count_inode_zones` (dedicated `itab_buf`/`ind_buf`, then `zone_buf` variant) | HOST | **Rejected (stack gate):** +2,048 B ctx buffers → `check-tool-stack` FAIL (room 2,032 vs need 4,673); the buffer-free rewrite still grew `fc_count_inode_zones` 770 → 2,310 B of text → FAIL (room 3,802 vs need 4,622). Landed instead: key-only indirect caches inside `fc_zone_at` (#72), which keep the same read counts. | A2-1809 (HOST a2emu65 + `check-tool-stack.py`) |

The generated bank cases assume a controlled caller and fixed buffers.
Their timing includes the baseline parameter setup and candidate calls.
They carry no proof that a live SSC can tolerate their bank windows.
No generated bytes enter flat RAM, LSEG, KSEG, CSEG or Bank 59 in the
built system. Retain the benchmark generator and compact measured
strategies for follow-up. All variants can be regenerated to reproduce
the rejected results.

### A2-1022 Bank 59 scratch reuse and P1.3 closure (HOST)

Bank 59 now reuses its 512-byte transfer block for the input pathname
and two resolved paths. Rename and link keep both paths live in disjoint
ranges. The map showed 260 B less BSS and 2 B less linked code, raising
free space below $BBD0 from 118 to 380 B with all three root cache slots.
The equal-packing 128 KiB read went from 17,324,869 to 17,317,722 cycles.
Both images issued 302 SmartPort reads and zero writes during that
read. The scratch change is independent of tmpfs.

The direct build now audits the LC staging package. The checker binds the
linked COPYIN prefix and bulk I/O bytes to the staged pages and checks
that A2K1 embeds those same pages. A 19-byte extension ending at $E0BF
passed. Moving it one byte later failed at $E0C0, the first byte of the
socket ABI.

The Bank 58 execution gateway fit with 1 B free at $E100 and 1 B free
before the socket ABI. The test descriptor route and real banked
parameter copies consumed all 380 B of Bank 59 space before exposing
any namespace. Adding a fixture unlink route exceeded $BBD0 by 15 B.
These bounds exclude a real open/create path, permissions, and a
filesystem handler. Close this P1.3 placement with the shared scratch
and audit retained. The tmpfs trials remain outside the guest build.

### A2-1013 (2026-12-14) — a2xterm fast startup & dirty-span diffing — RETAINED (HOST)

Two HOST-only changes to the X11 client/terminal (`a2xterm`), measured
before/after on identical harnesses (mos-sim `--cmos --cycles`, the
`a2emu65` family runner; baseline sources are `dc9b943`):

1. **Fast startup:** `x11_keyboard_map()` (`os/maux/x11/x11_client.c`)
   queried the server's full `min_keycode..max_keycode` range in chunks
   of 16. It now caps the range at keycode 127 when the server range
   extends past it. The only consumer, `a2xterm`, translates just the
   `xt_key` keysyms (ASCII/control, BackSpace, Tab, Return, Escape,
   arrows, Page_Up/Down), which sit at evdev/Xwayland/Xorg keycodes
   9..117 on every real server; keycodes 128+ are media keys whose
   keysyms were downloaded at `keysyms_per_keycode` rates and discarded
   (the client only ever kept columns 0-1 anyway).
2. **Dirty-span redraw:** `draw()` (`apps/maux/a2xterm.c`) previously
   re-sent a full-width clear rectangle + 80-char `ImageText8` for every
   changed row *and* for the cursor row on every frame (the cursor row
   was redrawn even when only the cursor cell mattered). It now diffs
   each row against the row as last drawn and emits a clear + text for
   exactly the first..last changed cell span; the old cursor cell is
   folded into the span when the cursor moves away, and the `_` overlay
   is emitted only when the cursor cell was overwritten or moved.
   Unchanged rows emit 0 bytes, and a frame with no terminal output at
   all emits 0 bytes. The first frame and every `Expose` still take the
   full-redraw path (`first_frame`) unchanged.

Matched measurements:

| Harness | Metric | Before (`dc9b943`) | After | Delta |
|---|---|---:|---:|---:|
| Startup, keycodes 8..255, 7 keysyms/code, 128 B gateway cap (`scripts/test-x11-startup-bench.sh`, same bench on baseline source) | Queries | 16 | 8 | -50.0% |
| | Wire bytes (req+reply) | 7,584 (128 + 7,456) | 3,680 (64 + 3,616) | -51.5% |
| | mos-sim cycles | 2,093,287 | 1,026,450 | -51.0% |
| Drawing bench (first frame + scroll + view switch + 1-char echo + no-change redraw; `scripts/test-x11-drawing-bench.sh`, baseline via `dc9b943` ref with the same bench source) | X11 bytes | 11,332 (WRITE=101, crc 0671) | 8,524 (WRITE=98, crc 2f65) | -24.8% |
| | mos-sim cycles | 20,217,094 | 16,433,409 | -18.7% |
| Keyboard bench, keycodes 8..63 (below the cap; regression check) | mos-sim cycles | 2,554,359 | 2,554,359 | 0 (identical) |

Spot checks inside the drawing bench: the 1-char echo frame drops from
136 bytes (full 80-cell row clear+text 116 B + cursor overlay 20 B) to
60 bytes (1-cell span 40 B + overlay 20 B), and the trailing no-change
redraw drops from 136 bytes to 0 bytes. Scroll-heavy frames keep most of
their bytes by construction (every row genuinely changed), which bounds
the bench-level win; interactive prompt echo is the common case the
span diff optimizes.

Correctness evidence: `scripts/test-x11-keyboard-bench.sh` passes
unchanged (map contents identical for 8..63 at widths 2/5/32); the new
startup bench verifies every consumed keysym (Escape/BackSpace/Tab/
Return/arrows/Page_Up/Page_Down at evdev codes 9..117) against the
narrowed map; `scripts/test-a2xterm.sh` HOST mock passes (its PolyFill
rectangle assertion now accepts whole-cell span widths and still
requires a full-width first frame); `Expose` still sets `first_frame`
for a full redraw.

Binary size: `a2xterm.bin` grows modestly with the span logic (exact
before/after sizes in the A2-1013 handback); the workstation card size
is otherwise unchanged in structure and all HOST gates pass.

Rejected sub-idea: skipping `GetKeyboardMapping` entirely and
hard-coding an evdev keycode table would take startup wire bytes to 0,
but it silently breaks non-evdev servers (and the mock-server test,
whose keycodes are server-assigned). The narrowed server-driven query
keeps mapping authoritative while halving the download, so the skip was
not retained.

### A2-1013 rejected

| Idea | Evidence | Disposition |
|---|---|---|
| Skip `GetKeyboardMapping` with a hard-coded evdev table (A2-1013) | Startup wire bytes would be 0, but keycode assignment is server-defined; a wrong table loses all input on non-evdev servers with no HOST way to distinguish | Not retained; narrowed query (above) halves bytes while staying server-driven |

### A2-1029 / A2-1048 zero-page scalar promotions (HOST)

Proven (material Bank 59 headroom): moving hot, never-address-taken
scalars to `.zp.bss` takes `b59.bin` **-70 B** and Bank 59 free before
`$BBD0` from **118 to 198 B** (10 ZP bytes, `$A0-$A9`; the image and
the 10 B of bss both shrink). `msh` -91 B (9 ZP B), `httpd` -47 B,
`netd` -22 B (4 ZP B). Cycles are flat (within 1% on whole-card runs):
this is a size technique.

Traps:

| Trap | Note |
|---|---|
| Promoting a scalar in a shared SDK file (`net.c`) | Programs with few references can grow: `host` +11, `logger` +10, `ping` +12 B, against 20-50 B saved in most other net tools. `a2zp-advisor.py` scores one ELF at a time, so check every binary that links the file. |
| Bank 59 ZP at `$60` | SmartPort clobbers `$60-$9F` there; `b59.ld` starts at `$A0`. A process's `$60+` is in its own aux ZP. |
| Blaming a serial-gateway gate failure on a ZP promotion | A2-1029 suspected the `net.c` promotions. The `httpget`/no-chip and `httpd`/nodev checks then passed 40/40 each on both builds. Measure base and head failure rates before reverting. |

### A2-1047 (2026-12-14) — a2xterm zero-query startup & pipelined netgw default — RETAINED (HOST)

`a2xterm` now defaults to a built-in standard X11 evdev US-ASCII keymap
(`xt_builtin_keymap`, `apps/maux/a2xterm_core.h`) and fixed 8x13 metrics
(ascent 10), loading `fixed` with `OpenFont` only — no
`GetKeyboardMapping`, no `QueryFont`. `-q` restores the legacy live
queries (`x11_keyboard_map` + `x11_fixed_font`) for non-evdev servers;
the A2-1013 narrowed query stays the `-q` path. This supersedes the
A2-1013 rejected-row below: the owner accepted the evdev default with
the explicit `-q` escape hatch (P2.5b).

Matched measurements at base `11488f5` (same harnesses before/after;
before = `-q`/legacy path):

| Harness | Metric | Before | After (default) | Delta |
|---|---|---:|---:|---:|
| HOST mock probe, setup reply → MapWindow inclusive (`scripts/a2xterm-host/test.py`) | Startup wire bytes | 1,572 (req 200 + reply 1,372) | 224 (req 128 + setup reply 96) | −85.8% |
| Keyboard wire bench, keycodes 8..255, 7 keysyms/code (`scripts/test-x11-startup-bench.sh` vs `scripts/test-x11-fast-startup-bench.sh`) | Query wire bytes | 3,680 | 0 | −100% |
| Same benches, mos-sim `--cmos --cycles` | Cycles | 1,027,728 | 62,382 (packed-table build) | −93.9% |

Pipelined `--netgw` default: `-max-credit` defaults to 8
(`cmd/a2netgw`) and the guest `reply_window` defaults to 8
(`sdk/maux/common/net.c`); `A2_NETGW_CREDITS` / `NET_REPLY_WINDOW`
explicit overrides and the on-timeout fallback to a 1-byte window stay
intact. HOST-only: loopback Go tests + `scripts/test-net-window.sh`.

### A2-1103 batched process-table scan (`KSTAT_MASK` op 2) (HOST, agent-8)

Every P4.8/P4.10 consumer learned which PCB slots are occupied by
calling SYS_KSTAT op 1 up to 48 times per refresh. Op 2 answers it
in one call: `KST_MASK_K`, a KSEG (LC bank 2) routine reached
through `KSEG_CALL`, makes one ascending pass over the 48 annex
PCB state bytes (aux bank 0, `$0800 + 16*pid + PCB_STATE`) and
stages `{mask[6], count, 0}` in KST_OUT for the existing flat
`KST_COPYOUT` (8 bytes). Bit `slot & 7` of byte `slot >> 3`; the
count is its popcount. Op 0/1 are untouched and op 3+ still fails
`ERR_INVAL`, so callers keep the per-slot loop as the pre-patch
fallback (direct-only patch 0023; hosted pins byte-identical).

Segment discipline (docs/KSEG.md): rule 2's RAMRD flip is the read
mechanism (LC fetch is ALTZP-governed, not RAMRD-governed), the
aux window runs under `php/sei/.../plp`, the accumulator and count
live in ZP (ALTZP main), every KST_OUT store lands in main (RAMWRT
stays main), the file has no `ds`, and the routine `rts`es out.
The flat op-2 path masks IRQs around `KSEG_CALL`: the trampoline
patches its own JSR operand and the fixture's interrupt sweep
proved an unmasked call can be redirected (the first flat dispatch
left IRQs on and the sweep failed at every offset).

Measured (`scripts/check-direct-kstat-mask.py`, a2emu65, 43
checks: six fixtures, op-1 equivalence, the op-3 capability map, an
unknown-op error tail and an IRQ sweep): op 1 body **2,037.2 cyc/call**
(48 calls = 97,786) vs
op 2 **3,055 cyc** -- **96.9%** less kernel time.
`scripts/bench-kstat-batch.py` compiles the real consumer scans
from base `7edffe7` and the tree under mos-sim (byte-identical
outputs) and adds the measured bodies plus a 250 cyc/syscall trap:
gopherd `/status` 179,887 → 71,783 (−60.1%), httpd `/status`
111,797 → 3,567 (−96.8%), top scan 112,085 → 25,667 (−77.1%).
Flat 1,088 → 1,074 B free (the op check and the masked
trampoline); KSEG 1,148 → 1,060 B free; all other floors
unchanged.

`maux_kstat_live` stayed a macro: top tests 48 slots per refresh
and a per-slot call costs more than the bit test it wraps.
### A2-1042 dedicated tmpfs placement trials (HOST)

The A2-1039 base ends at `$B9CB` in Bank 59 and has 517 B free below
`$BBD0`. Replaying A2-1022's narrow descriptor and fixture-unlink RPC
leaves 108 B, 10 B short of the 118 B reserve. Routing the two pathname
prefixes through the same parameter-copy design exceeds the boundary by
32 B. Adding the normalized path payload increases the overrun to 78 B.

A compact router ends at `$BB0A`, leaving 198 B. It uses a coarse Bank 59
prefix check, leaves precise classification to Bank 58, and passes the
original Main parameter-list address. The linked probe assumes a disjoint
high-bit reference range and an available backend. Mount activation,
reference allocation and pathname semantics remain unimplemented.

The fast descriptor reader occupies the old COPYIN extension location.
The 19-byte A2-1022 extension overflows the three current free bytes by
16 B. A separate transport probe uses 255 B of the common bulk page
with stock COPYIN. In a controlled `a2emu65 --profile` fixture it called
Bank 58 from Bank 59, copied 16 B in each direction between Main and
Bank 58, and restored Bank 59 selection and its Main hardware stack
state. At 1,205 injection points, 522 delivered an IRQ. The injected
handler changed BANKSEL before the real bulk IRQ exit restored it.
The fixture temporarily patches two bank operands and uses controlled
substitutes for the ordinary Main IRQ work and the page-one gap.

An isolated a2emu65 round trip reached both auxiliary D banks and the
common LC area in four-byte slices while restoring Main's vectors, stack
and mapping. The ordinary Bank 58 window is `$0200–$BFFF`, 47.5 KiB
before code and metadata. The LC fixture establishes addressability.
Production allocation and IRQ timing across the whole storage range
still need qualification.

An inline reservation subtracts one bank from the pool on both 61- and
64-bank boots while preserving Bank 59 and 39 free process banks at
the prompt. It leaves 71 B flat. Joining adjacent LSEG staging segments
allows a Bank 58 payload within the eight-descriptor A2K1 header.

The bootable integration fixture preserves 181 B below the Bank 59
boundary and retains the three root zone slots. It reserves one
512-byte file slot per directory. References `$10–$17` let the fixture
use the direct kernel's file operations. The high-bit reference trial
could create with zero device writes, but failed the readback workload.
Fixture pathname routing, extent allocation and mode/ownership
enforcement are incomplete.

| Lifecycle | Minix cycles | Fixture cycles | SmartPort reads (Minix / fixture) | SmartPort writes (Minix / fixture) | Lookup-dirty sets (Minix / fixture) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `/tmp/a21042` | 11,259,262 | 9,521,420 | 178 / 94 | 28 / 0 | 14 / 0 |
| `/var/run/a21042` | 12,060,270 | 9,967,524 | 200 / 94 | 28 / 0 | 14 / 0 |

The workstation simulator measured identical command sequences from
Return to the completion marker with PC profiling enabled and
instantaneous media. Each run created a file, checked readback, obtained
file metadata, listed the containing directory, unlinked the file and
confirmed absence. A Bank 59 write watch counted nonzero dirty-flag
writes in the same window. The fixture kernel was repacked with an
extra segment. The evidence covers this workload in the isolated
fixture. The production image still uses Minix for both directories.

### A2-1043 workstation tmpfs (HOST)

The workstation build stages a Bank 58 backend and reserves that bank
in the direct process census. The flat table holds 32 regular files.
Its 137 data pages share 35,072 bytes between both mount roots.
The ordinary direct-Minix build and hosted build use the disk path.
Low-bank configurations still face the direct loader's existing
separate VFS and staging-bank requirement.

| Lifecycle | Minix cycles at `11488f5` | Bank 58 cycles | SmartPort writes (Minix / Bank 58) | Lookup-dirty sets (Minix / Bank 58) |
| --- | ---: | ---: | ---: | ---: |
| `/tmp/a21042` | 11,259,262 | 9,815,753 | 28 / 0 | 14 / 0 |
| `/var/run/a21042` | 12,060,270 | 10,266,684 | 28 / 0 | 14 / 0 |

The disk-backed workstation simulator recorded profiles with matching
commands, instantaneous media and the same completion-marker window.
Each workload creates, reads, stats, lists and unlinks the file.
Separate guest checks exercised a multi-page copy, in-mount rename,
sticky unlink, concurrent owners, and a non-root create denied under
`/var/run`. The workstation fixture captures ephemeral bytes before
saving the Minix card and checks that the source files are absent there.

The early boot span that maps LC ROM uses the original Minix branch.
The Bank 59 upcall reads the LC status before using the extended
dispatch. With LC RAM active, the common bulk page occupies 255 B,
COPYIN still ends at `$E0BD`, and Bank 59 leaves 172 B below `$BBD0`.

### A2-1044 verification (HOST, agent-5)

Re-ran all HOST gates on `f17860c`. Gates 4-6 and the tmpfs guest
fixture passed as committed; the first unsandboxed run exposed one
fixture coupling: `check-direct-ssc-burst.py` used `netd -t -n 6`, and
netd counts idle poll rounds. Minix `/var/run` stat writes used to
stretch each round past the simulated peer delay; Bank 58 tmpfs
writes are fast, so at a 3,000,000-cycle delay netd exited after six
rounds having taken only the first 50-52 wire bytes (parent `b5f7cef`
passes the same fixture; `-n 60` restores 2943/2943 arrived, 60/60
replies). The fixture now scales SLIP rounds with the delay
(`max(6, delay // 25000)`); no production code changed. Lesson: any
HOST fixture that leans on Minix write latency to stretch a daemon's
idle rounds must be re-checked when a path moves to tmpfs.

Second A2-1044 fixture coupling: `ksockt bulkirq` kept its disk-phase
scratch file at `/tmp/bi`. On the workstation card that path is now
Bank 58 tmpfs, so the phase never opened a Bank 59 SmartPort bulk
window and the simulator's per-direction SSC byte for that direction
 was injected only during a later bounce window, after the guest read
had returned five bytes (tap: `A0` taken about 900k cycles late;
parent `b5f7cef` passes unchanged). The scratch file now lives at
`/root/bi` (Minix), which is what the phase intends to exercise;
tmpfs file I/O stays covered by the workstation tmpfs fixture. Two
kernel-side experiments were tried and rejected with evidence:
masking IRQs across `backend_entry` ZP save/restore (no change) and
enabling IRQs across the backend call (card fails at once).

Third A2-1044 fixture coupling: `check-direct-drv.py` stamped
`/tmp/stamp` in the guest and read its time back from the saved
Minix image; on the workstation card `/tmp` is Bank 58 RAM, so the
stamp never reached the image. The stamp now lives at `/root/stamp`.
Same rule as the two entries above: fixtures that need Minix
persistence must not use `/tmp` or `/var/run` on the tmpfs card.

### A2-1053 unified card: tmpfs + a2xterm + ZP promotions + lss_crc_update (HOST, agent-7)

One clean HOST card built from the MAME-qualified Bank-58 tmpfs base
(`a2-1042` @ `5034e63`) by cherry-picking the three verified branches
(A2-1047 a2xterm/netgw, A2-1048 zero-page promotions, A2-1050
`lss_crc_update`). The earlier A2-1027/A2-1030 CRC commits were
already patch-identical in the base; the only merge resolutions were
the A2-1029 `parms` promotion on the tmpfs-aware `pdos.c` and playbook
row numbers. No production code was re-authored.

| Metric | Base `5034e63` | Unified | Delta |
|---|---:|---:|---:|
| Bank 59 free below `$BBD0` (tmpfs/workstation, `__heap_start`) | 172 B (`$BB24`) | **254 B (`$BAD2`)** | **+82 B** |
| `b59.bin` (tmpfs) | 42,925 B | 42,853 B | −72 B |
| `msh.bin` | 46,128 B | 46,037 B | −91 B |
| `netd.bin` | 30,184 B | 30,158 B | −26 B |
| `httpd.bin` | 36,370 B | 36,455 B | +85 B |
| `a2xterm.bin` | 36,445 B | 36,590 B | +145 B |

`httpd` +85 B = the A2-1029 ZP promotion (−47 B, reproduced exactly by
reverting only that hunk) plus the A2-1047 `reply_window = 8` default
(+132 B in `exchange`; base + ZP-only and ZP + window-1 rebuilds
isolate the split, so LLVM-MOS `-Os` codegen is sensitive to the
window constant). `a2xterm` +145 B is the builtin evdev keymap from
A2-1047. Every card still passes `check-tool-stack.py` (107 tools,
0 `KNOWN-OVER`).

The `b59.ld` zero-page region moves `$60-$9F` to `$A0-$FE` (outside
the SmartPort clobber zone) and `.zp.bss` holds the 10 promoted bytes.
`lss_crc_update` re-measured on the unified tree: 23,121→11,181 /
88,735→44,200 / 199,262→96,372 cycles at 64/256/576 B (CRCs
identical; `$29B1` check value). All 7 HOST gates pass; `ws.hdv`
`9d914a3d…` (2× bit-identical); ProDOS/hosted pins unchanged.

### A2-1059 scheduler state column landed (HOST, agent-7)

A2-1032's flat 49-byte `K_STATE_SHD` column is retained on top of
the unified `2ce2813` card. The flat budget was paid for by
folding two repeated instruction tails into shared stubs:
`PRC_PBUF_PARM` ("point the MLI parms path at `PRC_PATHBUF`", 11
sites across procfile/procfile3/procdev) and `PRC_BCDST_USER`
(`BC_SRCHZ` plus the caller-buffer BankCopy destination setup, 4
sites). The fold reclaims 128 B of code for 15 `jsr`/`rts` pairs
(+12 cycles per call, file/BankCopy paths only; A, X, Y and the
flags are unchanged by construction). The column is written by
`RUNQ_PUSH`/`RUNQ_PUSHF` (RUNNABLE), `PRC_ZOMB` (ZOMBIE),
`PRC_STOP` and the `PRC_FG_SWP` stop sweep (STOPPED) and
`SCH_SLEEP` (BLOCKED), and zeroed by `SCH_INIT`; every other
transition into RUNNABLE pushes through the queue, so it stays
coherent by construction.

Matched `a2emu65` fixtures (base `2ce2813` vs result `803fef28`):
`ready` 867→677 (−21.9%), `stale` 1,146→755 (−34.1%),
`idle_first` 1,259→877 (−30.3%), `cancel` 593→391 (−34.1%); the
four socket control cases are unchanged (126/107/119/27). Flat
headroom 75 → **126 B**; `MAUXPLAY.SYSTEM` 34,717 → 34,666 B. All
7 HOST gates pass; direct `KSEG`/`LSEG`/`LSEG2` hashes change
because flat symbol addresses moved with the shrink (expected).

### A2-1052 scheduler wakeup scan & PCB_PTR_FOR (HOST, agent-5) — RETAINED (partial)

Audit: the FD table was already SoA-transposed by A2-1023 (kernel patch
0018, eight 64-byte-stride columns) and `K_WAIT_SHD` is already a SoA
per-pid shadow (WAKE-1), so the remaining P2.3 target was the O(48)
`SCH_WAKEUP` scan in `sched2.s` plus the `PCB_PTR_FOR` pointer chain in
`sched.s`.

Retained (kernel patch 0020 after the A2-1065 rebase onto A2-1059's
0019; funded by the `PCB_PTR_FOR` shrink):

- `PCB_PTR_FOR`: `PCB_ARRY_ADDR` is `$0800` (page-aligned), so pid*16
  splits into an 8-bit `<<4` low byte and a `>>4` high addend. 76 -> 41
  cycles per call (−46.1%, 65C02 cycle table; values identical for all
  256 pid inputs) and 36 B less flat code. Clobbers A only, as before.
- `K_BLK_N`: blocked-sleeper count (flat `ds 1`). `SCH_SLEEP`
  saturating-inc inside an `SEI` window together with the shadow
  store (a tick wakeup landing between the store and the inc would
  read the old count and lose the wake); `SCH_WAKE1` early-exits
  when it is 0 and recounts it exactly in place during every scan.
  There is deliberately **no decrement path**: the first cut paired
  saturating-inc at the 48 cap with hit-decrements, and the cap-skip
  asymmetry ratcheted the count to a false 0 (`check-direct-boot`
  `cols=40`/`bye` hangs), because stale signal/kill/stop clears and
  skipped incs are indistinguishable from real sleepers between
  scans. Recount-at-scan makes `K_BLK_N >= (# nonzero K_WAIT_SHD
  cells)` hold between scans by construction, so stale-high only
  costs the old scan. Bench (`scripts/bench-wakeup-blocked.py`):
  mos-sim proves hit equivalence (20,000 random states); asm
  scan-loop cycles from the 65C02 table for the exact instruction
  forms (hit bodies identical, excluded): empty-set miss
  534 -> 5 (−99%), sparse-hit/miss +~57 cycles on a ~530-cycle scan
  (the recount `inc` per nonzero cell plus `lda`/`beq` form change),
  dense-48 +~530 cycles. The retained trade is the empty-set tick
  wakeups (ser/tty tick hooks wake constantly with nobody blocked)
  against a bounded recount tax when sleepers exist. Bytes funded by the `PCB_PTR_FOR` shrink
  plus a `CWD_PTR_FOR` shrink (64-byte stride, same page-aligned
  split on `$6000`; X now preserved, a superset of the old contract)
  and a shared `SCH_WAKECHK` for `SCH_TICK`/`SCH_EXIT_WAKE`.

Deferred: a full 48-bit blocked bitmap walked instead of scanned.
A2-1039 already rejected the flat readiness bitmap (fixture lookup
saved 20.88–31.94% but left 69 B flat against the 63 B floor with no
room for lifecycle writers; `LSEG2` cannot serve tick-context
writers). A2-1052 re-derives the same wall: bitmap iteration plus
maintenance at the six `K_WAIT_SHD` writers is roughly +100 B against
8–12 B of flat slack over the floor. Revisit only after a further
≥100 B flat reclaim lands; the `K_BLK_N` counter is the self-healing
subset that fits today. Future candidate with the same shape:
`CWD_PTR_FOR` (64-byte stride loop) if its X-clobber contract allows.

### A2-1176 blocked-sleeper bitmap for SCH_WAKE1 (HOST, agent-5) — RETAINED

The deferred A2-1052 bitmap lands now that flat headroom is
~2,190 B (floor 512).  Audit first: the FD table is already SoA
(0018), `SCH_SWITCH` already reads the `K_STATE_SHD` column
(0019), `KSTAT_MASK` is in KSEG (0025), and the `ksock_*` lookup
is already indexed (126 cycles, A2-1032); the one remaining O(48)
hot scan was `SCH_WAKE1` whenever `K_BLK_N > 0` but no sleeper
sits on the woken channel (the per-tick SER/TTY wakeups).

Kernel patch `0029`: a 6-byte `K_BLK_BMAP` (pid = byte pid>>3,
bit pid&7).  `SCH_SLEEP` — the only writer of a nonzero
`K_WAIT_SHD` cell — sets the bit inside its existing SEI window;
`SCH_WAKE1` clears it on each hit and walks set bits in ascending
pid order (the documented wake order).  Signal/kill/stop shadow
clears leave stale bits; the cell test skips them and the
in-place `K_BLK_N` recount drops them, preserving the A2-1052
invariant (`K_BLK_N >= #nonzero cells`; recount-at-scan, no
decrement path).  A `K_WALKING` guard defers a tick-context
`SCH_WAKEUP` nesting inside a walk (walk state lives in
`K_PCB_SCRATCH+3/+5/+6`, which IRQ entry does not save); the
tick poll re-wakes next tick.  At >=24 blocked sleepers the
A2-1052 scan runs verbatim, bounding the dense worst case at
baseline cost.  Flat headroom 2,190 -> 1,955 B (floor 512);
`MAUXPLAY.SYSTEM` 32,602 -> 32,837 B.

Matched `a2emu65` bench (`scripts/bench-wakeup-bitmap.py`, both
scan bodies transcribed from `sched2.s`, 200 seeded calls per
case, hit lists identical including the new mixed hit/miss and
stale-bit cases; the empty case is the seed+early-exit cost both
sides share, subtracted for the scan-only column):

| Case | Base (incl. seed) | Cand (incl. seed) | Scan-only delta |
|---|---:|---:|---:|
| sparse-hit (1 sleeper) | 1,599 | 1,282 | −47.6% |
| sparse-miss | 1,571 | 1,242 | −51.6% |
| sparse3-hit | 1,675 | 1,418 | −34.6% |
| sparse3-miss | 1,591 | 1,265 | −49.5% |
| mixed hit/miss | 1,647 | 1,483 | −23.0% |
| dense48-hit (legacy) | 3,385 | 3,390 | +0.1% |

All sequential HOST gates pass (`test-direct-minix.sh` incl.
boot/`bye` reboot, `test-host-scripts.sh`,
`check-banked-kernel-abi.py`, `check-dead-code.py`); flat 1,955 B,
`__init` 9 B, ZP 3 B, KSEG 1,058 B, LSEG2 249 B (all at/above
floor).  Two bench/guest cycles were spent on a lost wakeup the
first cut shipped: the non-hit resume kept the pid in X where
the byte index belonged, so the bit after a miss was tested at
the wrong pid — the mixed hit/miss bench case and the guest
boot gate now pin that shape.  (HOST only; no MAME.)

### A2-1184 PRC_WAIT_CORE child-count fast path (HOST, agent-5) — RETAINED

Audit of the remaining linear scans: `PRC_FG_SWP` and
`PRC_ADOPT` walk `K_PAR_SHD`/annex but are cold
(job-control stop sweep, orphan adoption on parent death);
`NET_PASS` is a cold unlock handoff; `SYS_KSTAT` op 1 is the
retained compat path (op 2/mask already landed).  The one
repeatable scan left is `PRC_WAIT_CORE`'s 47-cell `K_PAR_SHD`
filter, paid by every `wait()` return and every `WNOHANG`
poll even when the caller has no children at all.

Kernel patch `0030`: `K_PAR_NCHILD` (49 B flat, straight-indexed
by pid) is a saturating child count.  `PPCB_WR_PAR` — the only
writer of a nonzero `PCB_PARENT` (spawn, fork, adopt) — incs it;
`PRC_WAIT_CORE` recounts it exactly at `:done` from `P_COUNT`
after a full scan.  Mirroring `K_BLK_N`, there is no decrement
path, so the count never reads below the true child count and
a zero cell proves childlessness: `wait()` then returns
`ERR_CHILD` without scanning.  Stale-high (reap, reparent,
pid reuse) only costs the scan that recounts it.  Flat
1,955 -> 1,871 B (floor 512).

Real-binary `a2emu65` (`scripts/test-waitcore-childcount.py`,
15 checks: no-child fast `ERR_CHILD`, stale-high recount to
exact, live-child block path with `P_COUNT`=1/recount=1,
`PPCB_WR_PAR` inc + saturation at 48): no-child wait
591.3 -> 76.0 cycles/call (−87%).  All sequential HOST gates
pass (direct-minix, host-scripts incl. both bitmap gates,
banked-ABI, dead-code, rc1 doc-drift with Bank-59 ledger rows
re-measured at `$BA98`/`$B919`).  (HOST only; no MAME.)

### A2-1198 `ksock_*` / FD-table audit + per-pid FD bitmap (HOST, agent-5) — RETAINED

Audit at `0fa2e394`: per-process FDOBJ columns are already SoA
(patch `0018`, `FD_COL_INDEX` + LC `FD_COL_READ`, O(1) indexed);
`ksock_*` is SDK wrappers over `SYS_NET` with `SK_FDSOCK` indexed
by OFT entry and `NET_WAITERS` pid-indexed; the global OFT scan
(`OFT_SCAN`) is bounded by `OFT_COUNT`=16 with early exit; pipe
entries are SoA columns (`PIPE_RREFS` etc. indexed by pipe id).
Rejected without prototyping: an OFT free-slot bitmap (≤16-entry
early-exit scan inside multi-thousand-cycle open paths — no
routine clears 15%), pipe-entry SoA conversion (stride is a
4×`asl` at lookup, already columnised), and `NET_PASS` (cold
unlock handoff).

The one proportional cost was `PRC_FND_FR_FD`: up to five
`PRC_GET_FDOBJ` probes (fd 3..7) at ~92 cycles each, paid by
every file open, socket and pipe allocation. Patch `0032` adds
`K_FD_BMAP` (49 B flat): bit fd set iff `FDOBJ[pid][fd] != 0`.
`PRC_SET_FDOBJ` is the only runtime FDOBJ writer (open, close,
dup, fork-dup, spawn defaults and socket bind all funnel
through it — audited callers in `lseg2`/`process2`/`procfile3`/
`procfork`/`procspawn2`), so the bitmap is maintained there with
an 8-entry mask table; `SCH_CREATE` zeroes the pid's byte beside
its `FD_COLS` zeroing (pid birth incl. reuse is the only other
writer). `PRC_FND_FR_FD` then walks bits 3..7 of one indexed
load. Real-binary `a2emu65` (`scripts/test-fd-bitmap.py`, 18
checks): 121.8/305.8/489.8/526.8 → 76.9/124.9/172.9/208.9
cyc/call for free@3/5/7/none (ERR_INVAL preserved); writer
set/clear, the bitmap-authority negative control, and
`P_TMP2` preservation across the allocator (the dev-open path
holds its handle there) are pinned. Flat 1,766 → 1,654 B. (HOST only; no MAME.)

### A2-1057 bulk copy hotspot: measured, not retained (HOST, agent-8)

A2-1033's top hotspot `lc.main:_shape` is the A2-1003 bulk copy
engine (`os/maux/direct/bulkio.s` copy:), not console rendering.
`scripts/bench-bulkio-copy.py` builds the real page from two git
revisions, assembles a fixed-address `a2emu65` driver, and measures
one copy per case with byte-exact `--dump` oracles (2× byte-identical
profiles). The measured baseline is ~15.0 cycles/byte plus ~177
cycles/call, matching the MAME trace (413,665 B in 4,035 calls in
window 0, 91–102 B average in all five windows, and the page-advance
`inc` count equals the call count everywhere: no multi-page traffic).

Candidate A (copyin-style ×4, one shared Y index + four operand
pairs) steadies at 12.75 cyc/B but pays 16 operand stores (~64 cycles)
and 8 operand increments (48 cycles) per call; modeled against the
measured baseline it lands ≈ 9% at 100 B, ≈ 12% at 255 B and a
regression under ~32 B. The ×8 variant doubles the patch cost and
does not fit the 256-byte LC page (nor the LSEG2 249-B ABI floor).
The baseline microbench and per-case table are retained under
`internal-logs/`; no production code changed.

### A2-3995 x8 bulk copy in the Bank-1 island: withdrawn (HOST, agent-3)

Commit `6b82ba50` (PR #166) moved the `bulkio.s` copy loop to the Bank-1
island and unrolled it x8. `a2emu65` on the built bytes against
`1caa9101`, cycles per copy: 1 B +516, 64 B +359, 100 B +307, 192 B +55,
224 B -21, 256 B -119, 257 B +58, 512 B -577, 1024 B -1,493. It cost 571 B
of island. Those copy figures came from a scratch adaptation of the bench.

The workload run decided it. `scripts/bench-direct-workstation.py` (sim.c,
one cold boot per command, block counts identical), base against unroll,
cycles:

| command | `1caa9101` | unroll | delta |
|---|---:|---:|---:|
| `ls /bin` | 10,896,789 | 11,022,088 | +1.1% |
| `df /` | 2,699,936 | 2,770,235 | +2.6% |
| `cat /etc/motd` | 2,196,159 | 2,222,962 | +1.2% |
| `echo $(echo sub)` | 6,119,131 | 6,360,109 | +3.9% |
| `man ls \| head -3` | 3,999,131 | 4,090,109 | +2.3% |
| `msh -c true` | 5,725,771 | 6,062,160 | +5.9% |
| `ls -l /etc` | 7,913,650 | 8,144,597 | +2.9% |
| `ls /bin; ls /bin` | 19,064,131 | 19,245,109 | +0.9% |

Large-file cases on the same harness (27,696 B `/bin/msh`) were also
slower: `cat >/dev/null` +3.2%, `wc -c` +2.5%, `sha256sum` +0.3%, `cp` to
`/tmp` +3.6%, `cp` then two `cat`s +3.8%. A micro-benchmark win at 512 B
and above is not evidence for this engine. Measure the workload first.

### A2-1078 `msh` PATH-cache: retained (HOST, agent-5)

`find_cmd` re-walked `PATH` (vget scan + mkpath + MLI_GET_FILE_INFO per
directory) on every external command, every `exec`, and every fork-child
LC reload (`find_cmd("msh")`).  A one-entry cache keyed on `path_gen`
(bumped by `path_touch` in `vset_kv`/`vunset` when the name is `PATH`)
skips all of that on a hit; only positive hits are cached, and a hit does
not re-stat (bash-hash semantics: `PATH` assignment/unset is the
invalidation; delete-and-recreate at another PATH entry needs a `PATH`
reset).  Matched `a2emu65` bench (`scripts/bench-msh-findcmd.py`, stubbed
`$FF00` GFI gate, 200 calls, byte-verified): deep 4-entry `PATH`
9,791.6 -> 1,270.9 cycles/call (**-87.0%**), single-entry `/bin`
3,527.6 -> 1,171.7 (**-66.8%**).  `msh.bin` 46,037 -> 46,290 B (302 B
under the `$BE00` payload limit), 0 kernel bytes changed.  Regression:
`path-cache-{first,invalidate,unset}` in `scripts/test-msh-scripts.py`
(43/43 HOST, ASan/UBSan).

80-col console note: the A2-1033 `_shape` hotspot remains the
`bulkio.s` copy engine, not rendering (A2-1057: ~15.0 cyc/B + ~177
cyc/call, ×4 unroll rejected <15%).  Source inspection of the true
console paths: UltraTerm scroll is a CRTC display-start register write
(`ultraterm.s`, no row copies), and the internal //e 80-col path is a
jump scroll (`tty.equ` `TTY_JSCROLL`), so neither pays a per-line copy.
`scripts/bench-bulkio-copy.py` currently FAILs its byte oracle at
`baseline-file-write-256` on `eb0db9f` (pre-existing, reproduced with
`--base-rev eb0db9f`); left for the bench owner, no numbers taken from
the failing run.

### A2-1065 unified scheduler card (HOST, agent-7)

The A2-1059 state column (0019) and the A2-1052 wakeup/PCB_PTR_FOR
work (0020) are merged on the MAME-qualified `2ce2813` card. The
only kernel conflict was the `SCH_SLEEP` hunk in `sched2.s`: A2-1052
rewrote the same lines A2-1059's `K_STATE_SHD=BLOCKED` write touches.
The rebased 0020 puts the `K_WAIT_SHD` store, the state-column write
and the `K_BLK_N` saturating inc inside one `php`/`sei` window, so a
tick-context `SCH_WAKEUP` can neither lose the wake nor push a pid
that is then marked BLOCKED. `MAUXPLAY.SYSTEM` 34,717 -> 34,670 B;
flat headroom 122 B (floor 63).

Matched `a2emu65` fixtures (base `2ce2813` vs merged; the base
SCH_SWITCH numbers reproduce A2-1059 exactly):

| Case | Base | Merged | Delta |
|---|---:|---:|---:|
| `SCH_SWITCH` ready / stale / idle / cancel | 867 / 1,146 / 1,259 / 593 | 606 / 684 / 806 / 356 | -30.1 / -40.3 / -36.0 / -40.0% |
| `SCH_WAKE1` empty scan | 598 | 37 | **-93.8%** |
| `SCH_WAKE1` hit / stale-high / 8 waiters | 800 / 598 / 2,193 | 843 / 656 / 2,131 | +5.4 / +9.7 / -2.8% |
| `PCB_PTR_FOR` (any pid) | 86 | 51 | -40.7% |

`SCH_SWITCH` is faster than A2-1059 alone (677/755/877/391) because
the switch path also pays `PCB_PTR_FOR`; the hit/stale `SCH_WAKE1`
costs are the documented recount, and the 8-waiter case still wins
because each wake's `PCB_PTR_FOR` is 35 cycles cheaper. Coherence
fixtures halt right after each write and read the column back:
`PRC_ZOMB` -> ZOMBIE, `PRC_STOP` -> STOPPED, `SCH_SLEEP` -> BLOCKED
with `K_BLK_N=1`. Socket controls unchanged (126/107/119/27). All 7
HOST gates pass sequentially; `ws.hdv` 2x bit-identical.

### A2-1073 second-wave zero-page promotions (HOST, agent-7)

Wave 2 on the MAME-qualified `eb0db9fb` card, following the
A2-1029/A2-1048 discipline: only state whose address never reaches a
bounded copy hook moves, and each bank's clobber/zeroing rules decide
what is safe.

| Target | Promoted (ZP bytes) | Artifact | Delta |
|---|---|---:|---:|
| Bank 59 `pdos.c` | `ino` 2, `ref_ino` 2, `dircur` 8, `rc_next` 1 | `b59.bin` | **-76 B** |
| Bank 59 VFS (0017) | `mx_uid` 2, `mx_now` 4, `mx_lookup_dirty` 1 | (same `b59.bin`) | |
| `msh` | `hcnt` 1, `pos_av` 2, `is_tty` 1, `brk_n` 1, `cont_n` 1, `last_rc` 2 | `msh.bin` | -62 B |
| `ed` | `nlines` 2, `cur` 2, `dirty` 1, `warned` 1 | `ed.bin` | -86 B |
| `netd` | `dbg_loops`..`dbg_perr` 10, `dbg_rbytes` 2 | `netd.bin` | -41 B |
| `httpd` | `pool` 10, `active` 6, `docroot` 2 | `httpd.bin` | -46 B |
| `a2xterm` | `cell_w` 2, `cell_h` 2 | `a2xterm.bin` | -20 B |

Total **-331 B** over 6 artifacts; no binary grows. Bank 59 free below
`$BBD0` 262 -> **358 B**; its ZP data sits at `$A0-$BD`, clear of the
`$F7-$FC` kernel copy scratch. The VFS bytes ride
`os/maux/direct/vfs/0017-A2-1073-zero-page-promotions.patch`
(applies on top of 0003-0016 + `b59-patches`).

**Trap this wave found: the bounded copy hooks pin their arguments to
RAM.** `b59_copy_in/out` (b59stub.s) require `$0200 <= p <= $C000`, so
any buffer whose address reaches `pd_cin`/`pd_cout` must stay out of ZP.
The first cut promoted `arg`, `caller`, `mx_gid` (Bank 59) and `args`
(Bank 58) and died at boot with `MAUX: CANNOT MOUNT ROOT` — the mount's
`pd_cin(arg, ...)` range-faults. The advisor's static escape check does
not model that runtime contract: a candidate is only safe if no `&sym`
reaches the copy hooks (`pd_cin(&t, ...)` soft-stack locals are fine —
they live in RAM). Also: Bank 59/58 ZP is **not zeroed at load** (no
crt0 there), so only write-before-read state moves; app `.zp.bss` *is*
zeroed by the SDK crt0, so app statics keep their `.bss` semantics.

**Rejected in this wave: Bank 58 `dispatch.c` `uid` (2 ZP B, -14 B).**
Promoted alone it flipped exactly one `check-direct-ssc-burst` case
(`jumper-off slip 9600 baud payload=176 delay=340000`) from 0 drops /
60/60 to 8 drops / 59/60 — a real SSC ring overflow, not a check
tolerance (the identical card without only that 2-byte move passes).
A timing-marginal candidate worth 14 bytes is not worth a serial-drop
regression; `dispatch.c` is unchanged.

Matched `sim` runs (same harness/clock; base `8f9e519e` vs head
`cb8cdca6`): 8 workstation commands -0.74%..+0.22% except `man ls`
+32,596 cycles (+0.99%, 78->80 simulated block reads — timing-coupled
I/O, not code: an `msh`-only rebuild reproduces the baseline at
3,297,074 cycles, and the b59 CPU cost excluding the two blocks is
+0.26%). 5 VFS workloads -0.74%..+0.15%. All 7 HOST gates pass;
`ws.hdv` 2x bit-identical.

### A2-1080 P4.8 Batch A (text & archive tools) — tar header/block path RETAINED (HOST, agent-8)

`scripts/bench-core-cycles.py` compiles the base commit's source and the
working tree's source with the same appended workload (statics stay
callable, production codegen preserved), runs each in `a2emu65` with
`--halt-pc $0780`, and compares both the exact cycle count and the
byte-exact accumulator/fixture dumps between builds. Baselines at 16
rounds (matched base == working tree where no change was retained):

| Tool | Workload (tool-owned code) | Base cycles | Final | Delta |
| :--- | :--- | ---: | ---: | ---: |
| tar | per-member checksum + zero-check + octal + fill, per-block zeroing | 4,010,495 | 2,252,377 | **-43.8%** |
| bsort | `cmp` + `qsort` over 256 bounded lines | 12,424,794 | 12,424,794 | 0% |
| rgrep | `regexec` (`REG_NOSUB`) + fixed scan over 24 lines | 22,945,036 | 22,945,036 | 0% |
| awk | `dosplit` (default + comma FS) + `str2num`/`looksnum` | 1,901,504 | 1,901,504 | 0% |

Symbol profiles (`a2emu65 --profile` JSON aggregated by ELF range):
tar `header_checksum` 65%, `is_zero_block` 15%, per-block `memset` 15%;
bsort `memcmp` 28%, `cmp` 23%, qsort-in-`main` 42%; rgrep
`addthread_nosub` 51%, regexec-in-`main` 38%; awk `dosplit` 46%,
`memcpy` 46% (the per-record copy `setrec` also does).

**Retained (tar).** Three changes, host-differential tested by
`scripts/test-tar-equivalence.sh` (base vs new gcc builds on one fixture
tree; archives, `-t`/`-t -v` listings and extracted trees byte-identical,
plus a Python oracle re-deriving every ustar checksum):
1. `header_checksum` sums even/odd bytes into two 16-bit accumulators
   (max 256x255 = 65,280 fits) and fixes up the width-8 checksum field
   once, instead of a 32-bit accumulator with a per-byte range branch.
2. `is_zero_block` ORs four bytes per branch instead of one.
3. The data loop zeroes only the short tail of the last block
   (`zero_tail`) instead of `memset`-ing all 512 bytes before every read.

**Rejected (bsort).** An in-place byte loop in `cmp` was 60% slower —
LLVM-MOS's hand-written ZP `memcmp` beats C codegen here. A first-byte
fast path before `memcmp` saved only 6.3% (below the 15% bar; qsort's
correlated comparisons tie more often than random data). A Shell sort
over Knuth gaps replacing qsort (inline `cmp`, no function pointer) was
57% slower: the 16-bit index/pointer arithmetic in the C inner loop
costs more than qsort's call overhead. **Rejected (awk).** A 256-byte
`sp_tab` lookup for the default-FS scan was 6.4% slower than the three
compares. All reverted; no bsort/awk production bytes changed.

### A2-1081 direct-kernel dead-code omission (HOST, agent-7)

The direct image never cuts over (`CSEG_ENTER` is `ERR_NOSYS`), never loads
KSEG/LSEG from disk (A2K1 stages them), and wires `SYS_BYE` straight to
`DV_REBOOT`, so four whole subsystems are unreachable there: the hosted
KSEG-file loader, the post-cutover VFS wrappers, the ProDOS case-word engine,
and the `bye` round-trip machinery. A2-1081 removes them and their last
referrers in the direct build only (hosted `MAUXPLAY.SYSTEM`/`play.po` pins
byte-identical; the change is `os/maux/direct/kernel/0021-*.patch` plus one
image-build pad for the fixed 12-page KSEG window).

Reachability proof (HOST): a comment-stripped call graph over the linked
Merlin listing from the real roots (kdisp dispatch table, IRQ vectors, boot)
plus the direct glue's references, cross-checked against the A2-1077
`a2emu65` boot profile (the removed spans execute 0 cycles) and an explicit
`/dev`/`SYS_DEVLIST`/`bye` audit: `SYS_DEVLIST` -> `PRC_DEVLIST` ->
`KSEG_CALL PRC_SYN_DISP`, `/dev` opens through `VR_DEVCALL`/`PRC_DEVFS_G`,
`bye` -> `PRC_BYE_STUB` -> `jmp (K_BYE_VEC)` = `DV_REBOOT` -- none touch the
removed code, and direct `PCASE_CREAT`/`PCASE_RENAME` were already no-op
`jmp PRC_RET_MLI_A` stubs.

| Region | Bytes | Why dead in direct |
|---|---:|---|
| `procdev.s` `KSEG_LOAD`+`KL_DESTHI/MAXPG/REF` (keeps `KL_PGCNT`) | 162 | KSEG file loader; direct stages KSEG in the image |
| `K_BOOTPFX` + `KSEG_RELOAD` + `KSEG_LD3` | 22+18+39 | same loader; only callers were `kbye.s`/`cutstage.s`/`VFS_BOOT` |
| `SF_LK_*` + `VFS_PROBE` | 37 | hosted VFS link helpers; direct `CSEG_LK` is an MLI lane |
| `K_VFSERR` + `VFS_BNAME` + `VFS_BOOT` + `VFS_DISP` | 1+6+63+52 | hosted VRES loader; `K_VFSVEC` stays `VFS_NO` |
| `VFS_CLS` + `VFS_EOF/TRNC/MOD/RDCH/WRCH` + `CSEG_XFER` | 144 | post-cutover VFS wrappers (CSEG_CLSA/OPGO/RNEW and VFS_GO/HOOK stay: reachable) |
| `PC_W/PC_SLOT/PC_ENT/PC_DIR` + `PCASE_DO` + `PCASE_WR` | 261 | ProDOS case engine; direct CREATE/RENAME keep case |
| `CSEG_RN_TRAMP` simplification | 8 | `K_CUTDONE` is never set in direct |
| `procbye.s` (whole file) | 107 | `K_BYE_VEC` = `DV_REBOOT`; no caller of `K_BYE_TRAMP`/`PBY_*` |
| **flat total** | **920** | `MAUXPLAY.SYSTEM` 34,670 -> 33,750 B |

The closure also removed `kdevblk.s`'s `PCASE_MASK` (69 B, KSEG) and the
`kbye.s`/`byelaunch.s`/`cutstage.s` puts (1,078 B, KSEG). `cutseg.s` stays
assembled (the image never stages it; its `VFS_SYNC`/`KL_PGCNT` references
keep those two symbols alive). Headroom (`check-banked-kernel-abi.py`): plain
**122 -> 1,042 B** free below `$A7E8` (floor 63), tmpfs **118 -> 1,038 B**;
KSEG 1 -> 1,148 B free. Ledger: `procdev.s` 1,778 -> 965 B, `procbye.s`
107 -> 0, `kdevblk.s` 1,993 -> 1,924. A2-1077's T0 estimate (691 B) counted
the live `CSEG_OPGO`/`CSEG_RNEW` fall-through island and a comment-polluted
edge that kept the 245 B hosted KSEG loader 'live'; this measured 920 B
supersedes it. A2-1077's T1/T2 clusters remain for future passes.

## A2-1082 (2026-12-14) — P4.8 Batch B TUI dirty-row diffing & `top` formatter — RETAINED (HOST)

Interactive `top`/`sysmon`/`less` now share `apps/maux/tui_diff.h`: each
frame is formatted first, unchanged rows emit 0 bytes, and near-total
churn (>75% rows) falls back to the previous clear+sequential repaint.
`evi` keeps its buffered renderer but skips exact-repeat cursor-line and
status emits. `top` drops both `sprintf` calls for a manual padded
decimal formatter (batch-mode byte stream unchanged).

Evidence: `scripts/bench-tui-redraw.py` (HOST): `fmt_time` −61.3%
mos-sim cycles; top-like wire −63.1%; sysmon-like wire −60.5%; host pty
`less` −49.7% and `evi` −27.8% session bytes with VT-parser final-screen
equality; `apps/maux/tui_diff_host_test.c` ASan/UBSan pass. Rejected in
the same task: a manual `sysmon_uptime` formatter (42% slower than libc
`snprintf`; see Rejected table). Stock `/bin/vi` (assembly) was not
modified; the C editor `evi` carries the `vi`-family win.

These numbers are **HOST** (`a2emu65` fixtures and the sequential gates).
The card itself is **MAME-qualified (EMU)**: A2-1069 ran three boots
(64-bank split smoke, `--netgw` network, `--slip`) and passed **163/163
checks** with dual `fsck` rc=0 on `ws.hdv` `8f9e519e…`; the matched
`a2prof` A/B on the same card is pending (A2-1072, EMU).

### A2-1083 P4.8 Batch C 24/7 daemons (HOST, agent-6)

The P4.8 Batch C inventory found no busy-wait, no heap use (`gopherd`/
`inetd`/`crond` are static-buffer only, so `slab.h` has nothing to fix),
no `fork()` (all three use `maux_spawn`), and no `O_NONBLOCK` misuse:
`gopherd`'s standalone accept loop blocks in `maux_poll(...,0)` (0 =
no timeout) and `crond` sleeps on an absolute tick deadline. Two real
wins landed and were proven with `scripts/bench-daemons.py` (the A2-1050
extract-both-revisions pattern, checked for byte-identical output before
any cycle number is trusted):

- **gopherd builders** (rows 29): local-pointer append and 8/4/2/1
table conversion. `mos-sim -Os`: `/` 40,046 → 27,324 (−31.8%), `/status`
71,517 → 50,379 (−29.6%), `/fortunes` 5,343 → 3,871 (−27.6%), file fetch
5,544 → 4,951 (−10.7%). `gopherd.bin` 28,810 → 20,362 B (−8,448) and the
soft-stack room 12,050 → 20,502 B, because the 32-bit divide helpers no
longer inline into `serve_conn` (0x3596 → 0x0f50 bytes there). `go_u` is
exhaustively equivalent (all 16-bit + 60k 32-bit fuzz); the `/status`
kernel scan stays at 48 `maux_kstat_proc` calls, matching the SDK-wide
`top`/`httpd`/`iotop`/`sysmon` pattern (a count op would be a kernel
change; 0 kernel bytes is a hard gate).

- **inetd bridge** (row 30): identity chunk → one write; filtered path →
`td_feed` per byte but collected output flushed per buffer; child→client
→ run-batched `td_escape`. The syscall counts are exact; the cycle totals
charge 300 cyc/call (`--syscall-cost`). Binary +1,455 B (33,639), 12,953 B
`$BE00` margin, `check-tool-stack.py` PASS.

Not retained (measured): `strlen`+`memcpy` appending (33,872 vs 26,329
cyc for six strings — two passes lose to the local-pointer loop); a
16-bit `%10`//10 converter (4,397 cyc for five digits — the divide
routines are the cost, not the width); the first 5/2/1 subtract-powers
decomposition (wrong for digit 9; caught by the equivalence check — use
8/4/2/1); runtime `pw*5`/`pw*2` multiplies (precomputed tables). All
daemon host tests pass under ASan+UBSan; the supplementary 65C02 audit
(`build/65c02-code/daemons.json`) reports 0 failures for the three tools.

### A2-1085 Apple LC bank 1 island and the `B1_CALL` ABI (HOST, agent-7)

The first relocated cold cluster, on top of A2-1081. Apple bank 1
(`$D000-$DFFF`, `$C08B`) was free in the direct build before A2-1085 and is
still the default selected bank (the timer leaves `$C08B` latched), so the
island there is visible without a switch and the direct IRQ path -- which
never touches an LC bank -- is transparent to it.

- **Loader.** a2boot's A2K1 format grows a version-2 `lcb1:` record. The
  `has_lc` probe runs before the load; `core.c` refuses an LC record
  without it, addresses it inside `$D000-$DFFF`, and `aux_copy` latches
  `$C08B` with **reads** (a store does not throw the switch) and restores
  `$C082` before the next sector and the jump. A version-1 image still
  loads and an old stage 2 rejects version 2, so `/boot/maux.old` rollback
  stays clean. The stage 2 cap is 17 sectors (the loader grew past 16) and
  the A2K1 segment cap 12.
- **ABI.** `B1_CALL` (procdev.s) is `KSEG_CALL` with the bank select
  swapped: save `RDLCBNK2`, `$C08B`, call the inline pointer, restore the
  entry bank. The dispatch table points SYS_DUP2/SYS_FDSTAT at the fixed
  island vectors (`$D003`/`$D006`); `PRC_FDACTIONS` reaches
  `PRC_DUP2_SET` through `B1_CALL`; `inc/direct.equ` pins
  `$D000`/`$D003`/`$D006`.
- **Island.** `os/maux/direct/bank1.s` (ca65, `bank1.cfg`, 119 B) is the
  A2-1077 T1 `procmli2.s` cluster, bound to the flat kernel through
  `kbind.inc`. Flat headroom **1,042 -> 1,088 B**; `MAUXPLAY.SYSTEM`
  33,750 -> 33,704 B.
- **Gates.** `check-bank1-map.py`: island extent, vector/constant
  agreement, A2K1 record bytes, caller whitelist, probe order, 9 negative
  controls. `check-banked-kernel-abi.py`: byte-exact `B1_CALL` and a
  bank-1 instruction audit (no `$C0xx` operand, no `$DFF0-$DFFF`, no IRQ
  opcodes, every byte reviewed) + 5 negative controls.
  `check-direct-bank1.py`: a2emu65 drives the island through `B1_CALL`
  from bank 1 and bank 2, checks the fd-column write, and injects
  interrupts while an IRQ handler in the LC common saves/restores
  RAMRD/RAMWRT and re-enters the island -- 16 of 141 injections land
  inside it, all clean.

### A2-1090 expanding the bank-1 island and raising the flat floor (HOST, agent-7)

The P4.10c increment on top of A2-1085. Four A2-1077 T1 clusters move --
`procpool.s`'s code (POOL_INIT/ADDBANK/SYSCALL/CHK/RANGE/RANGES/RD/WR/CP/
GO/STATOP/RELEASE; POOL_N/BANK/OWNER/T/ST stay flat), `procsig2.s`
(PRC_SIGNAL/PRC_SIGPEND/PRC_SIG_DSP), the IRQ-clean `procsig.s` subset
(PRC_SIG_TST/PRC_SIG_ZRO/PRC_SIG_INH) and `PRC_PSTAT` -- 1,173 B of flat
code. Flat headroom **1,088 -> 2,229 B** (32,563 B plain kernel); the
island is 1,317 B of the 4,096 B bank.

- **Three reach paths, priced to the caller.** kdisp's SYS_PSTAT/
  SYS_SIGNAL/SYS_SIGPEND slots hold the island vectors (0 stub bytes; the
  process traps in bank 1); the register-passing entries (POOL_INIT,
  PRC_SIG_TST/ZRO/INH/DSP) keep their old addresses as 5-byte
  `jmp (cell)` stubs, so the callers and the A/X/Y ABI are untouched;
  `B1_CALL` stays for the no-argument callers. The `B1_CALL` contract
  clobbers X/Y -- which is why the argument entries do not use it.
- **The IRQ rule is what keeps the map honest.** `procsig.s`'s helpers
  (PRC_SIGROW/PRC_SIGBIT/PRC_SIG_RD/PRC_SIGWRB/PRC_SIG_SND) are reachable
  from the ^C/^Z tick sweeps (`K_INTR_HOOK` -> `PRC_INTR_SWP` ->
  `PRC_SIG_SND`), so they stay flat; PRC_SIG_TST/ZRO/INH call them
  absolutely. PSTAT's `stz BANKSEL` and PRC_SIG_ZRO's `sta RAMWRTMAIN`
  become calls to the new flat `PCB_BANK0`/`PCB_ANX_OFF` helpers so the
  island carries no `$C0xx` operand.
- **Conversion.** The Merlin routines were mechanically translated to
  ca65 (a listing-driven converter; every routine's instruction stream was
  compared against the pre-move listing -- same mnemonics, lengths,
  opcodes and non-relocated operand bytes) and bound to the flat kernel
  by ~65 more `direct-kbind.py` symbols.
- **Floor.** `check-banked-kernel-abi.py`'s flat reserve floor rises
  **63 -> 512 B**, so the recovered headroom cannot be consumed silently.
- **Gates.** `check-bank1-map.py` (11 vectors, the 5 stubs and their
  cells, callers, A2K1 record, probe order; 10 negative controls),
  `check-banked-kernel-abi.py` (11 vectors + the bank-1 audit + 5
  negative controls), `check-direct-bank1.py` (a2emu65: POOL_INIT
  writes the island addresses into the flat cells, the stubs drive
  ZRO/TST/INH/DSP against annex state, the SIGNAL/SIGPEND/PSTAT vectors
  run against SIG/PCB state with results read from K_RESULT, and an
  injection sweep -- **51 of 376** interrupts land inside the island with
  the handler's nested calls, all clean).

### A2-1186 `PRC_STMP_BANK` 16× page-copy unroll (HOST, agent-8)

`PRC_STMP_BANK` (`third_party/src/maux-patched/src/kernel/procspawn3.s`)
stamps the new spawn's (and fork-deep copy's) `$FF00` syscall page from the
kernel's 256-byte `FFP_SYSC_ENT` template at `$2348`, with the child's
RamWorks bank selected and ALTZP aux; it runs on every spawn (`process2.s`
after `PRC_ALLC_BANK`) and every `procfork.s` copy. The shipped loop is
`lda FFP_SYSC_ENT,y / sta $FF00,y / iny / bne` — 14.28 cyc/B, 3,655 cycles
for the body, 3,694 for the routine.

The direct kernel patch `0031-A2-1186-spawn-bank-stamp-unroll.patch`
unrolls the body 16× with **assembly-time base operands**:
`lda FFP_SYSC_ENT+15,y / sta $FF00+15,y`, sixteen `iny`s, one `bne`. Both
bases are constants in the instruction stream, so unlike the A2-1057
`bulkio` candidates there is no self-modification and no page-advance path
to pay for; the only cost is **+105 flat bytes**. The loop order, the
256-byte length and the `bne` exit when Y wraps are unchanged, and
`procfork.s`'s copy gets the same bodies.

`scripts/bench-spawn-stamp.py` assembles
`os/maux/direct/test/spawn_stamp_bench.s` (the production prologue and
epilogue plus either body; the driver re-reads the copied page through the
child bank's `$FF00` window for a 16-bit sum oracle and runs under
`a2emu65`), runs both variants twice, sums the profile cycles per routine,
and byte-compares each measured body with the built Merlin listing
(`--baseline-listing` pre-patch, `--candidate-listing` post-patch):

| variant | routine cyc | body cyc | cyc/B | body sha256 |
|---|---:|---:|---:|---|
| baseline | 3,694 | 3,655 | 14.28 | `be162126…` |
| 16× unroll | 2,974 | 2,935 | 11.46 | `152b9be4…` |

Reduction **19.49%** for the routine (every spawn and fork-deep copy).
`check-banked-kernel-abi.py` reports flat **1,766 B free (floor 512)** on the combined `0029`+`0030`+`0031` tree;
the built `MAUXPLAY.SYSTEM` is 33,026 B (was 32,921 B).

### A2-1200 (folded as A2-1207) — sec-21 zero-page fill: eight stride-32 `stz abs,x` lanes (HOST, agent-8)

The warm-respawn path's only child-memory write is `PRC_ZERO_PG`
(`procspawn.s`): it computes `LOAD_BASE + image_len` and calls `BankCopyZ`
with a zero length, so `BC_ZPAGE`'s 256-byte fill is the whole call. The
shipped fill is eight `sta (K_CPY_PROC),y / iny` pairs (`A=0`), 8.375 cyc/B;
the 65C02 has no `stz (zp),y` and an absolute `stz base,x` needs its base
patched into the instruction. Eight lanes patched +32 apart share one `inx`
and one `cpx #32` across 32 bytes, and the patch is safe because it runs
*above* `sta RAMWRTAUX` — with RAMWRT on aux, a store to the code would land
in the CHILD's bank (the fetch stays in main), leaving the operands stale and
the child corrupted.

Fixture `os/maux/direct/test/zero_page_bench.{s,cfg}` + harness
`scripts/bench-zero-page.py` (a2emu65, main `$0300` driver, one call per run,
production `PRC_ZERO_PG` and `BankCopyZ` entry/restore, two destination
alignments: `$08A5` and `$08F0`):

| variant | routine cyc | body cyc | cyc/B | reduction |
|---|---:|---:|---:|---:|
| shipped `sta (zp),y` | 2,333 | 2,143 | 8.37 | — |
| stride-64 (4 bases) | 1,997 | 1,727 | 6.75 | 14.40% |
| **stride-32 (8 bases)** | **1,863** | **1,503** | **5.87** | **20.15%** |
| stride-16 (16 bases) | 1,926 | 1,391 | 5.43 | 17.45% |

Every case ran twice with byte-identical dumps and profile bytes; after each
run bank 59's 256 bytes at dest are zero and every guard byte survived, for
all four variants and both alignments. Byte provenance: the baseline body
(`e0874cf8…`) is byte-compared with the pre-patch Merlin listing's BC_ZFILL
block, and the stride-32 body (`c39181c3…`) with the listing of the build
that applies patch `0034` — the measured bytes are the production bytes. The
`$C000` guard (dest page < `$BE00`) and the 80STORE bracket are unchanged;
the guard's `bra BC_RESTORE` becomes a `jmp` because the patched fill pushes
the restore past `bra` range.

Re-proved on the combined `0029`–`0034` tree at A2-1207: the a2emu65 numbers
are identical, both listings byte-check, the page shas
(`ab62e855…` / `36b68bb6…`) match the A2-1200 run, and `__bank59_end` stayed
`$B919` plain / `$BA98` tmpfs, so the B59 ledger rows did not move.

Byte budget: `MAUXPLAY.SYSTEM` 33,138 → **33,274 B (+136)**, flat free
1,654 → **1,518 B** (floor 512), LSEG2 249 B (floor 249), KSEG 1,058 B free,
kernel ZP 3 B free — every ABI floor unchanged.

Also re-measured and rejected: the kernel pipe copies. A pipe transfer is
`BankCopy` through the Main bounce (`COPYIN_ENTRY` + `COPYOUT_ENTRY`, both
already 4×), re-measured on this build at 14.23/13.24/12.82 and
14.47/13.48/13.06 cyc/B at 64/128/254 B (`scripts/bench-pipe-copy.py`); the
8× unroll can only halve the single `bne` per 4 bytes (**≤0.4 cyc/B ≈ 3%**)
and does not fit the 256-B LC page (A2-1057).

### A2-1568 — negative-entry `resolved[]` cache (HOST, agent-9) — RETAINED

A2-1558's 3-way bench left `path-miss` as the only card-level win, so this
task captured it without the 1-slot trade: the existing positive path cache
in `pdos.c` (`resolved[RC_SLOTS=4]`, ≤27-char paths, A2-1022) gains a
`RC_NEG = 0xFFFF` sentinel in `ino`. On `mx_lookup` `E_NOTFOUND` the miss is
stored like a hit; a matching entry returns `E_NOTFOUND` with no VFS walk.
`drop_paths()` already zeroes every `ino` on each mutating VFS call, so the
negative entries have exactly the positive entries' invalidation contract —
no new flush path. `do_create` already reads `E_NOTFOUND` as "free to
create", so create-after-negative proceeds. The `RC_NEG` check sits before
the `ref_ino` shortcut; paths ≥ `RC_LEN` are not cached (unchanged).

The 30 B of code the feature first cost was trimmed by making one guard
provably removable: the comparison loop dropped `n < RC_LEN` because a
stored path is always NUL-terminated within the 28-byte field, so the loop
can never run past index 27. Net cost **18 B** (the loop and store changes).

| workload | base a74d8213 cyc/rd | candidate cyc/rd | Δ cyc | Δ reads |
|---|---:|---:|---:|---:|
| rep-stat-same | 6,745,002/76 | 6,765,559/76 | +0.30% | 0.0% |
| rep-stat-motd | 6,703,176/68 | 6,688,247/68 | −0.22% | 0.0% |
| rep-stat-mixed | 9,387,361/144 | 9,411,901/144 | +0.26% | 0.0% |
| rep-open-same | 5,840,002/76 | 5,860,559/76 | +0.35% | 0.0% |
| **path-miss** | 10,228,469/280 | **6,942,910/82** | **−32.1%** | **−70.7%** |
| shared-parent | 7,935,066/78 | 7,918,365/78 | −0.21% | 0.0% |
| readdir-stat-etc | 24,621,444/352 | 24,210,526/352 | −1.67% | 0.0% |
| readdir-stat-bin | 302,526,444/6,000 | 304,840,526/6,000 | +0.76% | 0.0% |
| invalidate | 9,232,190/210 | 9,115,063/202 | −1.27% | −3.8% |

Every other workload's reads are identical (the cache only changes the
negative case) and the ±0.8% cycle spread is code-layout noise; the two
largest non-target cycle moves are improvements. `PROBE-INV` passes, the
soft stack went 677 → 680 B (limit 800), and every ABI floor is unchanged.
The retained state is the `a74d8213` 2-slot baseline plus this cache; the
a76995ce 1-slot trade on the A2-1549 lineage is not part of it (and A2-1558
measured that trade as a loss on 8/9 workloads).

### A2-1696 userland cycle optimization: `seq` digits + output batching, `hexdump` row batching (HOST, agent-9) — RETAINED ×2

`scripts/bench-userland-cycles.py` compiles the base commit's source and the
working tree's with the same appended workload (a2emu65, `--halt-pc $0780`),
keeps each tool's stdout path real (ministdio `putchar`/`fputs`) and replaces
only `write`/`read` with stubs that capture the byte stream into a 32 KiB
.bss buffer.  The whole stream and its length must match byte for byte; the
`write` counter is the guest syscall count.  This is the honest form of the
A2-1080 harness for I/O-heavy tools: a stub `putchar` would hide that
`fputs(sep, stdout)` is one real `write()` per record, and a real maux
`write()` costs far more than the stub call, so the cycle delta is a floor.

| tool | workload (tool-owned code) | base cycles | final | Δ | guest writes | size |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: |
| seq | `seq 1 100`, `seq -w 1 100`, `seq -s , 1 100` ×16 | 15,538,053 | 8,816,768 | **−43.3%** | 9,552 → 96 | 7,359 → 8,242 B |
| hexdump | all 7 modes × 16-byte and 5-byte rows ×16 | 18,300,836 | 6,649,423 | **−63.7%** | 800 → 224 | 15,913 → 18,040 B |

Both keep a byte-identical 32 KiB output stream (dump-compared) and pass
`scripts/test-a21696-equivalence.sh` (191 host differential checks: base vs
new gcc builds over the full argument/mode/fixture battery, the host
coreutils `seq` oracle, and a hard-coded `hexdump -C` golden).
`check-tool-stack.py` PASS (109 tools); `test-65c02-code.sh` PASS and
`--built` ×2 PASS with 0 failures (the one warning is the pre-existing
`w5100.drv` page advisory).

**The digit microbenchmark.**  Isolated `uint16` digits of 1..100 in
`a2emu65` (600k values): the classic `u % 10; u /= 10;` loop costs **1,295
cycles/value**; two digits per `u / 100` + a 200-byte `"00".."99"` table
costs **312 (4.2x)**.  The place-value 8/4/2/1 subtraction tables (`go_u`,
A2-1083 pattern #29) were tried first and were *slower* than the division
loop here (~600 cycles/number extra) because each place re-indexes four
tables; the pair table does one division per two digits, so it wins without
any 32-bit path change (values above `$FFFF` keep the same shape over
`unsigned long`).

**The batching wins.**  `seq` previously emitted one `putchar` per digit and
`fputs(sep, stdout)` per number — and ministdio's `fputs` flushes the pending
buffer and issues a `write()` (A2-1083 pattern #30), so a `seq 1 100` cost
~100 syscalls plus a flush every 64 bytes.  A 256-byte tool-local buffer
(`och`/`oflush`/`oputs`) drops that to one `write` per buffer.  `hexdump`
called `printf` per 2-byte group and per byte with `putchar`/`fputs`
scattered through the row; a 128-byte row builder with direct hex/octal/
decimal emission (`rb_hexw`/`rb_oct`/`rb_dec`) and one `write` per row
delivers the same bytes for −63.7%.

**Rejected.**  The same buffering on `base64`'s encoder measured only −2.2%
(the per-character `putchar` is cheap inside ministdio's buffer and the
base64 math dominates); reverted, see the Rejected table.

### A2-1816 — native `cut`/`paste`/`tr` ported to the cycle-opt line + fd>=3 decode/ASan audit (HOST, agent-9)

The A2-1809 tip (`ccdf63b5`) has no `apps/maux/{cut,paste,tr}.c`: the only implementations in the
tree are the sbase sources, and the sbase port set does not build them (exactly the A2-1716
screening). The native replacements were built by A2-1757/A2-1771 on their own line (native-ports
tip `30ee8ed6`, independently MAME-screened by A2-1784 but never packaged into the card TOOLS).
This task ports the trio unchanged onto the A2-1809 line -- `MAUX_UNIX_APPS` and the playground
card `TOOLS` list (the A2-1784 packaging gap) -- and re-audits it against the current SDK and the
maux text contract, then attempts the Proof-First cycle bar.

**Audit:** `scripts/test-a21816-tools.py` runs 116 cases per variant (plain host `cc` + 
ASan/UBSan) against the `LC_ALL=C` coreutils oracle.  Inputs are either raw or maux-storage encoded
(every byte | 0x80, LF -> CR); the oracle is GNU on the decode, so an undecoded read path fails.
Coverage: flags (`-b/-c/-f/-d/-s/-n/-t/-cCds`), open/single/reverse ranges, tab/colon/csv/space/dash
delimiters, class and repeat sets, escapes, empty and blank lines, no trailing newline, 1,024/2,049
byte and 4 KiB lines, high-bit bytes, stdin + fd>=3 single/multi/mixed file operands, error paths
and `-h`.  The clean import failed 18 checks; after the fixes the suite is **232 checks, 0
failures** (plain + sanitizer), with no ASan/UBSan diagnostic in any case.

**Fix 1 -- maux decode on raw reads (all three tools).**  A raw `read()` returns ProDOS storage
bytes; each tool now masks 0x7F and maps CR -> LF per chunk, exactly as `rw.c` does for fds 0-2
(A2-1782).  A `paste - -` and a `cut -f` on a file operand otherwise emit the raw high-bit/CR
bytes.  Cost vs the import on the matched ASCII workload (decode is idempotent there): tr +8.1%,
cut +7.1%, paste +6.4%; syscall counts unchanged.  Retained as a correctness gate.

**Fix 2 -- `tr` string pairing.**  The port built the map by sweeping bytes 0..255 in *ascending*
order, so `tr 'a\tb' XYZ` mapped `a`/TAB/`b` as Y/X/Z instead of X/Y/Z by written order, and
`set_add` dropped duplicate characters so `tr aa xy` mapped `a`->`x` (GNU: last pairing wins,
`y`).  The expansion list now keeps order and duplicates; the map pairs `s1.v[k]` with
`s2.v[k]` (padded last, `-t` truncates); the complement path still scans ascending.  `[c*]` in
string1 now errors as GNU does (the unbounded form cannot appear there; `[c*n]` is unchanged).
`SETMAX` 256 -> 1,024 so long class/repeat expansions pair correctly (main frame 2,575 B, room
27,818 B).

**Fix 3 -- `cut` empty-line UB.**  A blank line returns `len == 0` with `line` still NULL; the
port called `memchr(NULL, delim, 0)` (nominal UB; UBSan flags it).  Guarded to `len ? ... : NULL`.

**Proof-First trials (all below the bar, reverted).**  Mode-specialized `tr` stream loops: +3.7%
(1,530,830 -> 1,473,927 cyc, streams identical).  Fused decode: bounded by the 6.4-8.1% separate
pass, so <11% combined -- rejected on inspection.  No >=15% cycle or >=2x syscall win exists in
these three already table-driven byte loops; both rows are in the Rejected table.

**Measurements (this line, `a2emu65` x2, `output=same`).**  Import `3b814817` vs audited head:

| tool | import cyc | audited cyc | delta | writes | reads | bin |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| tr | 1,416,172 | 1,530,830 | +8.1% (decode gate) | 2 | 3 | 15,462 B |
| cut | 1,647,435 | 1,763,607 | +7.1% (decode gate) | 1 | 4 | 21,754 B |
| paste | 1,992,359 | 2,119,488 | +6.4% (decode gate) | 2 | 6 | 17,373 B |

vs sbase (captured by A2-1757/A2-1771 on the native-ports line, Proven rows 75-77): tr -82.3%,
cut -40.2%, paste -59.2%, byte-identical.  `check-tool-stack.py` PASS (3 tools; tr main frame
2,575 B in room 27,818); `test-65c02-code.sh --built` PASS with the one pre-existing `w5100.drv`
warning; 0 `os/` bytes.  The tools are staged in `/bin` by the card `TOOLS` list now, so a guest
image rebuild picks them up.

### A2-1819 -- hexdump / jq / stat re-audit: fd>=3 decode + skip-past-EOF offset parity (HOST, agent-9)

A Proof-First re-audit of three already-optimized tools (hexdump A2-1696/A2-1763, jq A2-1770/A2-1785, stat A2-1775) with host oracles instead of base-vs-head only: /usr/bin/hexdump for the binary tool, jq 1.6 for the documented single-document filter subset, GNU `stat -c` for the shared specifiers. `scripts/test-a21819-tools.py` runs 134 cases (plain + ASan/UBSan) = **268 checks, 0 failures x2**; the import failed 9.

**Fix 1 -- jq fd>=3/raw-read decode.** `read_all` copied `read()` bytes into the parser untouched, so every guest file operand and encoded stdin (`b4..8d` storage) was rejected as a parse error. It now decodes each chunk like `rw.c` does for fds 0-2 (A2-1782). The existing bench drove `run_one()` directly and could not see it, so the workload gained one `read_all()`-driven round: measured cost **-0.8%** (11,425,033 -> 11,512,573 cyc, `output=same`), i.e. ~27 cyc/byte of input, retained as a correctness gate. The A2-1785 raw-I/O fix had kept the tool's `.bss`/link budget; the decode adds 32 B (28,820 -> 28,852).

**Fix 2 -- hexdump trailing-offset parity.** Host hexdump prints the final offset even when `-s` consumed the whole input (`-s 100` on 17 B -> `0000011`), and prints nothing when the dump is disabled by `-n 0`; the tool gated on `off > skip_off` and printed nothing in both cases. The tail now gates on "any byte consumed and `max_len != 0`" -- byte-identical to host on the `-s`/`-n` combination matrix.

**Findings closed with no action:** truncating reads (no short-read loop bug); 4096/4097 input boundary; deep-nesting/malformed JSON errors; `-c %b` (ProDOS 512-byte blocks, documented divergence); duplicate keys and exponent lexemes (documented jq-lite contracts, pinned golden); object `.[]` (documented subset); long-name `stat -c` flush path; unknown format specifiers pass through verbatim.

**Optimization trials: none retained (bar 15%).** The jq ASCII-scan trial regressed vs the plain decode (-2.4% vs base, +1.6% vs the fix); hexdump/stat cores were not retried (A2-1795/A2-1775 measured that space). No syscall headroom either: hexdump 31 writes / 15,408 B, jq 96 writes, stat 80 writes are already one write per record/buffer.

**Measurements (this line, a2emu65 x2, output=same).** Import `20a0a1db` vs audited head:

| tool | import cyc | audited cyc | delta | writes | ret | bin |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| hexdump | 4,096,364 | 4,096,364 | +0.0% (tail flag) | 31 | 16 | 17,162 B |
| jq | 11,425,033 | 11,512,573 | +0.8% (decode gate) | 96 | 10 | 28,852 B |
| stat | 2,143,070 | 2,143,070 | +0.0% (unchanged) | 80 | 7,153 | 16,279 B |

`check-tool-stack` PASS x2 (8 tools; jq frame 569 in room 7,282 -- the tightest, so watch it); `test-65c02-code.sh --built` PASS x2; 0 `os/` bytes.

### A2-1822 -- bc raw-I/O conversion + tree connector fix (HOST, agent-9)

Re-audit of three already-optimized tools with host oracles: /usr/bin/bc (compatible subset; documented divergences golden-pinned), /usr/bin/seq, and a transformed `tree --charset=ascii --sort=none -a` (body compared, summary recomposed for the maux convention: directories exclude the root, "files" plural).  `scripts/test-a21822-tools.py`: 90 cases x plain + ASan/UBSan = **180 checks, 0 failures x2**; the import fails 10 (2 bc decode + 1 NUL + 7 tree connectors).

**Fix 1 -- bc raw fd input + decode (the fd>=3 bug).**  `bc file` went through `fopen`/`fgets`; rw.c decodes text for fds 0-2 only, so a card text file reached the parser as ProDOS storage bytes (and `fopen` was the A2-1744 heap class).  `run_fd`/`rd_getc` now read by chunk and decode each (mask 0x7F, 0x8D/0x0D -> LF), with fgets' line-cap semantics preserved; diagnostics moved to `tinyfmt`, dropping stdio entirely: `bc.bin` **35,751 -> 26,686 B (-25.4%)**, stack room 8,684 -> 17,994 B.  The NUL-byte behavior changes with the fix (the old `strchr` on a NUL-carrying line reported a spurious "line too long"; the tool now evaluates the pre-NUL statement) -- golden-pinned.

**Fix 2 -- tree connectors.**  `tr_walk` peeked the raw next `readdir` entry to decide `last`, counting `.`/`..`; per-directory hash order meant a last real child printed `|--` whenever a dot entry followed it (nested levels always did).  The walk now skips dot entries before deciding, matching `tree --charset=ascii` at every level.  Side effect measured: **+10.1%** cycles (1,545,267 -> 1,389,042) with the intended stream change.

**seq:** no finding; all supported forms match GNU (including `-w -1 3` and empty separators) and the divergent diagnostics are golden-pinned (zero increment, non-integer args, usage).

**Optimization trials: none retained (bar 15%).**  The remaining core loops are already at the A2-1696/A2-1722/A2-1775 shapes; the Rejected row records the screen.  bc's measured core delta is +0.2% (the workload drives `run_line`, not the I/O path) and seq's is 0.0%.

**Measurements (this line, a2emu65 x2).**  Import `9d93d3db` vs audited head:

| tool | import cyc | audited cyc | delta | writes | bin |
| :--- | ---: | ---: | ---: | ---: | ---: |
| bc | 7,905,856 | 7,922,029 | +0.2% (core-only window) | 320 | 26,686 B (-25.4%) |
| seq | 9,647,576 | 9,647,576 | +0.0% (unchanged) | 112 | 10,555 B |
| tree | 1,545,267 | 1,389,042 | **-10.1%** (fix changes output) | 16 | 11,983 B |

`check-tool-stack` PASS x2 (11 tools; bc frame 651 in room 17,994); `test-65c02-code.sh --built` PASS x2 (0 failures, 1 pre-existing `w5100.drv` warning); 0 `os/` bytes.

## A2-1835 (2026-12-18) -- the SDK `readdir()` single-slot trap (HOST + EMU)

`A2-1826` rejected the then-tip solely because `apps/maux/tree.c` held a `struct dirent *`
across the lookahead `readdir()` added by the A2-1822 connector fix.  `sdk/maux/common/dir.c`
returns **one per-DIR slot** (`&d->ent.p`) from every call -- the previous pointer's bytes are
overwritten -- while glibc returns a distinct buffer per entry, so the host differential
(`scripts/test-a21822-tools.py`) stayed green.  On guest the listing shifted by one entry and
duplicated the last (`tree /bin`: `basename` missing, `reboot` twice with 212 unique of 212).

**Rule:** copy `d_name`/`d_type` out of the struct **before** the next `readdir()` on the same
DIR; never keep two live `struct dirent *` from one DIR.  A lookahead that advances the
iterator must carry only the *fact* of the next entry (or a copied name), not the pointer.
The four call sites that recurse (`tar`, `du`, `deluser`, `cpx`-style tests) are safe because
the recursion opens a **different** DIR, and every non-tree caller uses the entry before the
next call; the A2-1835 audit found no other instance.

**Test shape:** `apps/maux/tree_readdir_host_test.c` links the real `tree.c` against a mock
`opendir/readdir/closedir` whose `readdir` returns one shared per-DIR `struct dirent`, with a
`dots` mode for both POSIX-style and ProDOS-style listings;
`scripts/test-a21835-tree-readdir.sh` builds it plain and under ASan/UBSan and also builds the
pre-fix revision, requiring the mock run to **mismatch** (reproduction) and the fixed run to
match.  `A2-1835` MAME smoke: `/bin/tree` staged over a workstation card walked `/bin`
(212 entries) and matched `a2minix ls /bin` exactly, while the base binary staged as
`/root/tree-base` shifted/duplicated -- one `-nothrottle` boot, `scorecard.txt` 0 failed.

**Staging note:** direct-workstation binaries carry their load address in **gid** (2048 =
`$0800`, `a2minix populate --exec-aux '$0800'`); a plain `a2minix put --mode 0755` leaves
gid 0 and the loader refuses the file (msh rc 126).

### A2-1841 — lsx multi-column default + fast-stat listing (HOST + EMU, agent-9)

Owner P1 `P1-LS-MULTICOL-FAST-STAT`, off `cb37ef38` (A2-1835 tip; carry A2-1637/A2-1775).
The brief says `apps/maux/ls.c`; no such file has ever existed on any ref -- the shipped
POSIX lister is `apps/maux/lsx.c` (named `lsx` so it never shadows the native `ls`), and that
is the file this task changed (`git log --all -- apps/maux/ls.c` is empty).

**Multi-column default.**  A plain listing is column-major multi-column when stdout is a
terminal (unless `-l`/`-1`); `-C` forces it on a pipe and `-1`/`-C` are last-wins.
`$COLUMNS` (80 default, strict digits, zero/garbage/overflow fall back, above 255 clamps)
sets the width.  `lsx_cols` picks the largest column count whose `ceil(n/cols)` grid fits in
the width; the renderer must use that **same** grid.  The first draft searched rows upward
and returned only `cols`, so the caller re-derived a different row count -- a 5-column layout
chosen at 7 rows was rendered at 6 rows, which silently dropped cells and printed huge pads.
The fix iterates columns downward (the reference shape) and both sides derive
`rows = ceil(n/cols)`.  Widths never count ANSI SGR escapes, so `--color=always` keeps the
same columns as `--color=never`; a single overlong name still occupies its own line.

**Fast stat.**  `readdir` already returns `d_type` (and, on ProDOS, `d_ptype`) for every
entry, so a plain listing needs no `lstat` at all: the color class comes from the dirent
(`DT_DIR` -> dir, `$06`/`$FF` ptype -> executable, `DT_LNK` -> symlink) and `-R` decides
recursion from the same kind.  `-l`/`-i` keep their exact one-stat-per-entry metadata, and a
`DT_UNKNOWN` (host filesystems) costs one fallback stat only when color or `-R` needs it.
`-i` in multi-column mode reuses the same stat pass and stores the inode in the cell.
The 512 B output buffer no longer flushes per entry: a 168-entry directory leaves in about
four `write()` calls.

**Verification.**  `scripts/test-a21841-lsx.py` (wired into `scripts/test-host-scripts.sh`)
builds the head tool, the base tool from `cb37ef38`, an ASan/UBSan build and an
`lstat`-counting build (`-DLSX_LSTAT=...`), then runs **200 checks** (x2): base/head byte
parity for every one-per-line mode, column-assignment parity with the host coreutils `ls -C`
oracle (uutils coreutils 0.10.0 here; recorded in the report) across six fixtures and twelve
widths, tty-vs-pipe via a pty, `$COLUMNS` edge values, color-width invariants, and the exact
lstat counts (plain/`-1`/`-C`/`-R` = 0; `-l`/`-i` = one per entry).  `lsx_host_test.c` gained
the `lsx_cols`/`lsx_parse_width`/`lsx_sort_cells`/`-C` unit cases.

**Caveat (host test builds only).**  glibc's `struct dirent` has no ProDOS `d_ptype`, so a
host fast path cannot see the exec bit and colors executables as plain files; the guest uses
the exact mapping `stat.c` uses for `S_IXUSR`.  The differential suite's color assertions are
width/parity based for that reason.

**Gates.**  `check-tool-stack` PASS x2 (lsx frame 112 B, room 3,641 B); `test-65c02-code.sh
--built` PASS x2; `check-cli-help.py` PASS; bench x2 byte-identical; `git diff --stat
cb37ef38 -- os/` empty.  `lsx.bin` 26,309 B.

| vmstat further micro-trials (A2-1851) | HOST | **Not attempted after the retained win:** the post-change profile of the fixture workload is `vs_u` 29.4% (16-bit divmod already), `vs_ch` 15.0% (now always_inline), harness `__bss_size`/`__memset` 16.6% and stub `memcpy` 7.7%; the tool-side remainder is the 32-bit path for the two counter fields above 0xFFFF, which needs a 3-digit pair table to move -- below the bar once the harness overhead is subtracted. | A2-1851 profile |

### A2-1851 — cut/paste bulk readers ported + vmstat 16-bit audit (HOST + EMU, agent-9)

Proof-first audit off `5bba68de` (A2-1841 tip).  Two of the three tools had a **proven sibling-line
win not present on this line**: A2-1833's cut bulk `read_line` (-17.2%) and A2-1837's paste reader
(-17.5%) live on branches that do not descend from A2-1816's chain, and the A2-1844 16-bit
`cap * 2` wrap fix lived on a third branch.  `git merge-base --is-ancestor` plus
`git log --all -- apps/maux/<tool>.c` identified the state per file; the ports landed as the
sibling sources (the reader blocks were the only diff vs this base) and the ports' own
`line_room` 0x8000 guard covers the A2-1844 wrap class.

**vmstat** needed real work.  Its bench workload was doing the 32-bit arithmetic itself
(`v_tick * 30`, `v_tick / 3`), so the profile attributed ~58% to `__udivsi3`/`__mulsi3` that
mostly was not vmstat; the workload now serves fixed snapshots.  The remaining profile drove the
changes: 16-bit divmod digits for values below 0x10000, `% 100` instead of the `q * 100UL`
multiply, `<< 6` for the four `* 64UL` KiB fields, `always_inline` on `vs_ch`, a 192-byte
bounded row builder, an overflow-free percentage helper, strict `delay`/`count` parsing into
32-bit unsigned (atoi silently read garbage as 0 and `(unsigned)` wrapped >65535), a usage/help
path, and tinyfmt diagnostics replacing the last stdio pull-in (15,337 -> 14,042 B).  Bench
-41.5%; `output=same` x2.

**Tests.**  `scripts/test-a21851-tools.py` ports the A2-1844 cut/paste corpus (73 cases: ranges,
delimiters, `-s`/`-n`, chunk boundaries, >32 KiB lines, encoded stdin and fd>=3 operands, error
paths, `-h`) and adds 13 vmstat cases against a generated kstat/pstat/sleep harness (basic,
zero-dt, huge 10-digit counters and >4e9-tick percentages, kstat failure, no-count, invalid
delay/count, help).  **172 checks, 0 failures x2** (plain + ASan/UBSan), wired into
`scripts/test-host-scripts.sh`.

**Gates.**  `check-tool-stack` PASS x2 (rooms: cut 20,262 B, paste 17,619 B,
vmstat 32,124 B); `test-65c02-code.sh --built` PASS x2; `check-cli-help` PASS
(vmstat now participates); bench x2 byte-identical; `git diff --stat 5bba68de HEAD -- os/`
empty.  Bins: cut 22,076 / paste 18,172 / vmstat 14,042 B.

### A2-1857 — recursion-safe lsx -R slices (A2-1841 follow-up, HOST + EMU, agent-9)

Agent 6's A2-1856 qualification rejected `70e2ffb0` for a reproducible guest regression:
`lsx -R /root/ldir` returned rc 1 (`cannot open '/root/ldir/sfile2'`) and never recursed the
sibling `zdir`, while the `cb37ef38` base recursed both.  Cause: A2-1841 sorted a global
`cells[]` of **pointers into the shared global `names[]`** and drove recursion from it, so a
nested `list_dir` overwrote the outer level's pending names (and stale kinds).  A 2-entry
subdirectory could turn a later sibling into a stale name; a many-entry subdirectory silently
dropped later siblings in the base too (both shared the single global).

**Fix.**  `list_dir(path, depth, base)` takes the **absolute slot** of this level's names,
writes through `lsx_add_name(names, &next, ...)` (so the existing `LSX_MAX_ENTRIES` check bounds
the whole chain), and hands nested calls `next` -- the slot after its own names.  A child can
never touch a name an outer level reads after the call returns.  A flat listing still gets all
256 slots; only the active recursion chain (depth < 4) shares the budget.  The first variant
(`base + count` with a local count) cost **1.9%** of the A2-1841 head (18.51M vs 18.16M); the
absolute-slot form measures **27,847,251 -> 18,175,262 (+34.7%, output=same**, writes 2848->64,
lstat 2688->0), preserving the win.

**Regression coverage.**  `test-a21841-lsx.py` gained head-only exact expected output for three
nested fixtures -- `rdir` (the A2-1856 guest shape), `rdir2` (a 20-entry nested sub, more than
the whole outer directory) and `deep` (multi-level nesting with a trailing sibling) -- plus the
same runs under ASan/UBSan: 206 checks x2, 0 failures.  The last two are deterministic whatever
the host readdir order; on the unfixed source the suite reports 4 failures.  On the guest the
harness `test-a21857-lsx-mame.sh` showed head == base == exact ldir transcript and head exact on
ldir2 while the base still drops `zdir` (the shared bug).

**Lessons.**  A base/head parity test cannot see a bug the base also has; a head-only expected
output is the tool for a shared-global recursion bug.  A recursion-safe store does not need
per-depth copies -- an absolute slot plus one bounded global array is enough, and keeping the
existing bound check inside the collector avoids per-entry arithmetic.  The bench workload TU is
appended to both sides, so an ABI change needs a switch (`NEW_FLAGS`/`-DA2_LSX_SLICES` here),
not a product-source marker.
## A2-1839 (2026-12-18) -- native cmp/comm onto the cycle-opt line (HOST + EMU)

`sdk/maux` fixes are timing-visible; this task moved the A2-1759/A2-1782 native
file-comparison pair onto the A2-1816 cycle-opt line the same way the text-pipeline
trio was moved at A2-1816.  The pair already existed on the A2-1782/1789 line, but
`cb37ef38` has neither `apps/maux/cmp.c` nor `comm.c`; the vendored
`third_party/src/sbase/{cmp,comm}.c` are still only reachable through
`PORTS_SBASE`-style patches.

**Measured A/B (a2emu65, `scripts/bench-userland-cycles.py --tools cmp,comm
--base a2b1b161`, 16 rounds, runs identical):** `cmp` 88,230,074 -> 41,293,093
cyc (-53.2%), reads 131,072 -> 32; `comm` 87,661,725 -> 72,964,083 cyc (-16.8%),
reads 87,584 -> 64; both `output=same` on the decode-neutral workload.  The
baseline revision (`a2b1b161`) is the first per-byte native port; the ported
revision is what A2-1759 shipped after its block-I/O pass, so the numbers
reproduce that optimization on this line's harness.

**Two oracle traps found while writing the differential:**
1. GNU coreutils 9.x prints `differ: char N` in default cmp mode; sbase/our port
   print `differ: byte N`.  GNU also pads the `cmp -l` octal columns to width 3
   (`%3o`) while the tools do not.  The host differential normalizes the wording
   and parses the octal triples; without that it fails on every diff case.
2. GNU `comm` compares line bodies without the terminator and appends a newline
   when printing a partial last line; the sbase lineage includes the terminator
   in `linecmp` and emits the partial line verbatim.  The differential therefore
   compares only terminated fixtures (plus a `-3` case where the partial line is
   suppressed identically), and the divergence is documented in the test's
   docstring.

**16-bit audit fix:** `cmp`'s byte and line counters were `size_t`; maux's
`__SIZEOF_SIZE_T__` is 2, so `byte 66000` wrapped to `byte 464` (66000 mod
65536) in the differ message.  They are now `unsigned long` (4 bytes on maux),
matching `hexdump`'s and `bsort`'s offset convention.  The host differential
cannot see this (host `size_t` is 64-bit); the guest MAME smoke compares a
66,000-byte offset against the pre-fix binary.

## A2-1842 (2026-12-18) -- du/df/stat: the 16-bit decimal path (HOST)

The trio had already had its output paths batched (A2-1766 one write per `du` line,
A2-1770 one report per `df`, A2-1775 one record per `stat`, A2-1800 byte-popcount
`df_count_free`), so this audit measured what remained.  The 16-bit sweep found **no
live wrap**: `off_t`/`blkcnt_t`/`ino_t` are 32-bit on maux, `df.c`'s
`imap_blocks * 1024u` product is guarded to ≤ 4096 by the bitmap-size check, and
`df_rd32` casts before the 16-bit shift.  What the bench did show is that every
decimal renderer still paid `__udivsi3` per two digits.

**Measured (a2emu65 ×2, `--base a22a1de4`, 16 rounds, identical):** `stat`
2,143,070 → 1,759,466 cyc (**−17.9%**, `output=same`) with the fast path;
the same path in `du` measured only **+2.0%** (rejected, row in the dead-end table)
because the du workload is dominated by a 4×10⁹ KiB value that cannot leave the
long path.

**Ordering trap.** `st_u`/`du` store digits little-endian and reverse on flush.  The
first fast-path draft emitted the low four digits most-significant-first, so a
660000-byte file printed `000066` while the 12345-style cases stayed green (and the
bench workload's 999999 is a palindrome, so `output=same` lied).  Page-boundary host
checks (`65535`, `65536`, `65599`, `660000`, `6553599`, `6553600`) are what caught
it; the differential pins every boundary value against a Python renderer.

**Oracle conventions recorded in `scripts/test-a21842-tools.py`:** `df_human`'s
K/M/G labels are one step below GNU (`1536 KiB → "1.5K"`), pinned by
`minix_userland_host_test.c` and mirrored, not "fixed", here; `df -h` prints only
the block row and `df -i` only the inode row; `du` prints per-file lines only for
arguments and post-order directory lines, so tree comparisons are order-insensitive
(sorted); the >192-byte walk path truncates the child path (rc 1) while the
argument line still prints in full; `stat` follows symlinks and prints the host
`st_mode` for `%f`.
### A2-1831 -- `wc` re-port, `tr` decode+translate fusion, `iostat` row batching + host audit (HOST, agent-8) -- RETAINED ×3

The A2-1809 cycle-opt line has no `apps/maux/wc.c` (the A2-1771 native port stayed on the native-ports line) and no `sed` at all: A2-1792 documented that `ed` substitutes for the nonexistent `diff`/`sed`/`split` (Proven #63) and the sbase port set (`PORTS_SBASE`) never builds `sed`; the assignment's sed leg is therefore not actionable and the audit covers `wc`, `tr`, and the recovered `iostat` WIP.  Base `3cb965f5`; branch `feat/a2-1831-opt-sed-wc-tr`.

**Wins (a2emu65 ×2, each pass identical, `output=same`; `--base 3cb965f5`):**

| tool | base cyc | new cyc | delta | syscalls | bin |
| :--- | ---: | ---: | ---: | --- | ---: |
| `wc -l` (vs sbase port source) | 2,904,252 | **912,071** | **−68.6%** | reads 27→3, writes 2→1 | 18,701 B |
| `tr a-z A-Z` | 1,530,830 | **1,214,020** | **−20.7%** | reads 3, writes 2 (unchanged) | 15,462→15,655 B |
| `iostat` (stubbed kstat, 3 iters) | 11,802,306 | **5,414,623** | **−54.1%** | writes 336→96 | 13,653→18,254 B |

**Audit + incident.**  `scripts/test-a21831-tools.py` (88 checks, plain + ASan/UBSan, 0 failures); the A2-1816 232-check battery still 0 failures.  The host oracle follows the A2-1816 convention (GNU/uutils on the *decoded* stdin/files, since every guest tool decodes maux storage text on raw reads).  Three defects were fixed before the battery could pass:

1. **OOM incident (harness).**  The iostat `--fail` case never reached the driver's `argv[1]` check (the tool name was being passed as argv[1]), so the driver stayed in success mode and iostat parsed `--fail` as `count=0` -- an infinite stdout loop; untimed `subprocess.run(capture_output=True)` buffered ~40 GiB and OOM-killed the session twice.  `run()` now has a 5 s deadline plus a 64 MiB kill cap / 4 MiB kept window (Proven #83).
2. **wc width/total parity.**  A `-` operand among 2+ operands pads to field width 7 (and the total row is keyed on operand count, so failed opens still print it), matching the host oracle; the width/total branch restructuring keeps the totals computed on every path.
3. **iostat case argv.**  `bin 1 3` / `bin --fail` (no duplicated tool name) so iterations and the failure mode are actually exercised.

**Gates ×2 (all PASS).**  `check-tool-stack` (113 tools, `wc` frame in budget), `test-65c02-code.sh --built` (0 failures, 1 pre-existing warning), `check-banked-kernel-abi.py`, A2-1831 audit 88/0, A2-1816 battery 232/0, benches identical across passes, `git diff --stat 3cb965f5 HEAD -- os/` empty (0 kernel bytes).
## A2-1829 (2026-12-18) -- sbase `grep`/`sort` port: the fd>=3 line-split trap (HOST)

Two standard tools named by the queue as "Phase-1 workload utilities" existed only as
vendored upstream sbase sources (not in `apps/maux/`); `diff.c` exists nowhere (see
A2-1792 for the same substitution note).  Porting `grep` and `sort` into `PORTS_SBASE`
exposed three 65C02 blockers and one real correctness trap:

**The trap -- decode after the split is too late.**  The first fix applied the canonical
maux rule (`c = raw & 0x7F; CR -> LF`) to each buffer returned by `getline()`.  Host
differential caught it immediately: glibc (and the SDK) `getline` splits on `\n`, and a
maux file's lines end in CR, so the whole file came back as **one** line; `grep -x alpha`
failed and `sort` saw a single record.  `maux_getline()` (in the patched `util.h`) reads
byte-wise with `getc()` and applies the rule **before** the delimiter test, so CR is a
line ending.  It is idempotent for fds 0-2, which rw.c already translated.  Measured cost
on the LF fixture: **+0.99%** cycles (130,486,503 -> 131,776,405, a2emu65 x2, output
identical), which is the price of correct card-file reads.

**`sort` port blockers.**  (1) `-n` used `strtod()` -- the 65C02 has no `double`; a
digit-run `numcmp()` (sign, significant integer digits, then fraction digit-by-digit)
replaces it and matches GNU `sort -n` on the host matrix.  (2) The libutf Unicode case
tables (`lowerrune`/`upperrune`/`runetype`) overflowed the 0xB700 flat RAM region by
287 B; since maux text is 7-bit, ASCII `is*rune`/`toupperrune` macros drop the tables.
(3) `libutf`'s `tolowerrune`/`toupperrune` were declared `int` but return `Rune`
(int32_t after patch 0005).

**Evidence.**  `scripts/test-a21829-sbase-tools.py` -- 54 checks x2 (plain + ASan/UBSan)
against GNU `grep`/`sort` (`LC_ALL=C`), plus the maux-specific CR/high-bit cases;
`scripts/bench-a21829-sbase.py` -- the matched pristine-vs-patched `grep` bench above.
`check-tool-stack.py` and `test-65c02-code.sh --built` PASS x2; 0 `os/` bytes.

## Maintenance Rule
- Whenever a new task achieves a verified **≥15% cycle/latency win, ≥2× throughput win, or material stack/headroom win**, add a one-line row to the Proven table (with task ID and measured delta).
- Whenever an optimization hypothesis is **disproven or rejected**, add a one-line row to the Rejected table so future agents never waste turns retrying dead ends.
- Keep **correctness**, **binary-identity**, and **performance** checks separate, and compare performance against a freshly built reference revision.
- Tag every new row with its evidence tier (`HOST`, `EMU`, `PHYSICAL`) so host microbenchmarks, MAME qualification and hardware runs never blur.
