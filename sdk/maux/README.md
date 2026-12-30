# maux cross SDK (cc65 and LLVM-MOS)

Build C programs for maux 1.0 on the host with cc65 or LLVM-MOS.

```
make maux-sdk         # build/sdk/maux: maux.lib (cc65), libmaux.a + crt0.o (LLVM-MOS)
make maux-apps        # build/bin/maux{,-llvm}/*.bin, build/disks/maux-sdk.po

sdk/maux/bin/mos-maux-clang -Os -o prog.bin prog.c     # LLVM-MOS
sdk/maux/bin/maux-cl65 -Oirs -o prog.bin prog.c        # cc65

acx import -d IMG --raw -t BIN -a 0x0800 --dir=BIN -n PROG prog.bin
```

The drivers put the SDK's POSIX headers (`sdk/maux/include`) ahead of the
libc's and link the runtime. **POSIX interfaces and exactly how each
differs on maux: [POSIX.md](POSIX.md).**

Layout:

- `sdk/maux/cc65/` holds the cc65 linker config, crt0, argv handling and
  the asm read/write/exit.
- `sdk/maux/llvm-mos/` holds the link script (RAM `$0800`-`$BEFF`, zero
  page `$60`-`$FE`), the crt0 (entry, argv, `main(argc, argv)` then
  `exit`, `maux_syscall`) and the C read/write/`_Exit`.
- `sdk/maux/common/` is shared by both: fileio (open/close/lseek/remove,
  errno, path resolution), env, proc (maux_spawn & co.), dir, stat, fs,
  posixproc (fork/exec/wait/kill/signal), ptime, tty, getopt, str. Each
  libc's own stdio sits on top. cc65's `maux.lib` is `none.lib` with the
  modules the SDK replaces deleted, plus the SDK's.
- `sdk/maux/include/` holds `maux.h` and the POSIX overlay headers;
  `include/llvm/` wraps two LLVM-MOS libc headers with `#include_next`.

Sizes: CHELLO is 3,532 B (cc65) vs 10,176 B (LLVM-MOS); CFILE is 6,469 vs
13,617 B. The LLVM-MOS common libc brings a full buffered stdio and
printf; the gap is library, not code generation.

The ABI comes from the maux tree (docs/SYSCALL.md items 1-4, 11 and 13;
docs/MEMMAP.md section 3):

- A program is a ProDOS BIN file with aux `$0800`, loaded at `$0800` in
  its own RamWorks bank and entered there.
- argc is at `$0200`, argv pointers start at `$0201`, and the strings are
  high-bit ASCII. crt0 clears bit 7 so C sees plain ASCII.
- Syscalls take Y = call number and A/X = parameter block, then
  `JSR $FF00`. Carry set means error, with the code in A.
- File I/O uses real MLI parameter lists with `ref_num` = fd.
- Zero page: cc65 uses `$80-$BF`; `$FF` belongs to the kernel. The C
  stack is 2 KiB, with its top at `$BF00`.
- fds 0-2 are treated as text: `\n` maps to and from `$8D`, and bit 7 is
  set on output and cleared on input. Other fds pass raw bytes.

**Provided**:
- stdio on fds 0-2 (printf, fgets, ...), argv and the exit status;
- files: `open`/`fopen` with `O_CREAT`, `O_EXCL`, `O_TRUNC` and
  `O_APPEND`; `close`; `lseek`/`fseek`; `remove`; and errno mapping from
  MLI and maux codes (`sdk/maux/cc65/fileio.c`);
- a raw `maux_syscall(call, parm)`, which returns 0 or the error code.

How opens map to maux: a read-only open uses read intent (`$83`) and an
append uses `$23`. Created files are TXT with access `$C3`. Paths are
maux paths: `/tmp/x`, relative to the cwd, or `/mnt/VOL/...`. ProDOS
volume names such as `/MAUX/TMP` fail with `$46`.

**Extras** (`#include "sdk/maux/include/maux.h"`):
- **Environment:** startup copies the kernel-staged envp into a
  NULL-terminated `maux_environ` (up to 63 entries, cc65's putenv cap) and
  clears bit 7. `getenv` works with both toolchains, and `putenv` with
  cc65. Startup also NUL-terminates argv: maux's layout puts envc where
  `argv[argc]` would be.
- **Processes:** `maux_spawn(path, argv, fdactions, envp)` returns the pid.
  `maux_wait(&status)` waits for any child (`MAUX_ERR_CHILD` when there are
  none). Also `maux_pipe(fds)` and `maux_dup2(old, new)`. The child gets
  its strings as maux text (bit 7 set), so native maux programs such as
  `/bin/echo` read them correctly. fdactions are maux's 3-byte records:
  `MAUX_FDACT_DUP` target, source; `MAUX_FDACT_CLOSE` target, 0;
  `MAUX_FDACT_END`. Pass `maux_environ` to inherit the environment, or
  NULL for none.
- **Directories:** `maux_opendir`, `maux_readdir` and `maux_closedir` walk
  a ProDOS directory over OPEN/READ, like maux's liba `readdir.s`. Names
  come back case-decoded, with type, aux type, size and blocks. Each open
  directory holds one fd and a malloc'd block (the POSIX `opendir` is the
  same code). The synthetic `/`, `/dev` and `/mnt` are not supported.
- `maux_syscall_a(call, parm)` returns A, with bit 8 set when the call
  fails. `maux_oserror()` gives the last raw maux/MLI code.

Caveats:
- A pipe end at fd 3 or above passes raw bytes, so what another maux
  program writes arrives as high-bit text with `$8D` line ends.
- `close()` on fds 0-2 does nothing.

Sizes after the extras: CHELLO is 3,909 B (cc65), up from 3,532 because
of environment setup, and 10,390 B (LLVM-MOS). CPROC, which uses
everything, is 10,979 B (cc65) and 15,036 B (LLVM-MOS).
After the POSIX layer (2026-11-30): CHELLO 3,911 / 10,471 B; CPROC 12,061 /
15,244 B (multi-directory `dir.c` mallocs its block); CPOSIX 26,070 /
32,984 B.

**Network** (`#include "sdk/maux/include/net.h"`): `net_open("N:HTTPS://...")`,
`net_status`, `net_read`, `net_write`, `net_close`: FujiNet network-device
commands over `a2netgw` v3. The locally patched maux play kernel detects
the SSC at boot and receives with the card's interrupt switch enabled.
`net_poll`, `net_shutdown_write`, `net_set_timeout` and `net_cancel` support
the native `anc` file-to-TCP utility. Each process owns one connection.
See `docs/architecture/networking.md` for setup and transport limits.

**LLVM-MOS specifics** fixed 2026-11-30: the heap may grow to 2 KiB below
the stack (the libc default limit was 4 KiB), and the driver links the
full stdio so `stderr` is fd 2 (the minimal stdio sent every stream to
fd 1).

**Bank-aware memory** (`#include "sdk/maux/include/bankmem.h"`, needs the
locally patched kernel: `build/disks/maux-pool.po`): `bm_alloc(size)` lends
whole pool banks (48,640 bytes each), `bm_read/bm_write/bm_copy` move bytes
by 32-bit offset, `bm_free`, `bm_stat`. The pool is the banks past the
kernel's process free list: none below 49 banks, 16 (760 KiB) on a 4 MiB
RamWorks, 80 on MAME's 128-bank model. Measured in MAME: 32 KiB each way
in 37-44 ticks of 60 Hz (~45-53 KB/s, ~20 cycles/byte with SDK and syscall
overhead), 1 KiB per system call. Emu cases `maux-pool-{8,16,32,64,128}`.

**Warm respawn (maux ABI, handled by the SDK since 2026-11-30).** maux keeps
a dead process's bank tagged with its program and starts the next run of
the same program in it *without reloading the image*
(src/kernel/lazyfree.s). maux's own programs have no initialized writable
data by convention; C programs do (`.data`: stdio state, `optind`, library
statics), so before this fix a second run inherited the first run's
values (found by difftest: every second run died of a BRK). Both crt0s now
copy `.data` to a save area on a cold start and back on a warm one, before
any C code. Also: maux zeroes the **256 bytes after the image** on every
spawn (BC_ZPAGE, kernel bankcopy.s), so the save area sits past that (end
of BSS, or image end + 256). Cost: RAM equal to the `.data` size, ~80 B of
startup code, and a copy of `.data` per start (sha256sum: 92 bytes).

**tty reads go through a 256-byte line buffer** (one READ per committed
line instead of one per byte; the console's own buffer is 128 bytes,
`VC_INBUF`). This was first written as a workaround for a supposed maux
bug -- "a cooked-tty READ ignores `request_count`" -- inferred from a
hang in cc65's `fgets`. **That diagnosis was wrong** (re-tested
2026-11-30, docs/upstream/E13-maux-tty-read-request-count): maux 1.0
returns at most `request_count` bytes and keeps the rest of the line for
the next READ. The line buffer stays because it is cheaper.

Tests: `a2test emu -only maux-sdk,maux-sdk-llvm` (one per toolchain) cover argv case, stdout, a stdin line,
`$?`, and CFILE (create, read, seek, append, remove, ENOENT). `maux-sdk-proc`
runs CPROC and LCPROC (apps/maux/cproc.c). It checks an exported `FOO`, `argv[argc]`, spawn/wait
with a status of 7, ECHILD, spawning a missing program, pipes from a C child and from `/bin/echo`,
dup2 and readdir of `/bin`.

### Fixed-block pools

Include `<slab.h>` with either SDK. For four 512-byte byte buffers declare
`static unsigned char arena[4 * (512 + 1)];` and a separate
`static maux_slab pool;`. Call
`maux_slab_init(&pool, arena, sizeof arena, 512, 1)` once before use.
For stricter alignment supply suitably aligned storage and pass the
required power of two as the final argument. Init takes linear time.
Allocation and free do constant work independent of occupancy.

Check `maux_slab_alloc(&pool)` for NULL and release the exact returned
pointer with `maux_slab_free(&pool, ptr)`. Keep the pool and storage in
the same mapping throughout use and serialize access. The 10-byte target
descriptor and one private byte per block cover up to 254 blocks.
Use `maux_slab_stats(&pool, &info)` with a `maux_slab_info` to inspect
capacity, block size, current use and peak use. See the header for lifetime
rules. Run `bash scripts/test-maux-slab.sh --target` for both compiler
probes with `A2EMU65` pointing to the host emulator.

### Raw IPv4 TCP opt-in

Call `net_prefer_ksock(1)` before opening a raw TCP client or fixed-port
listener. Dotted IPv4 `tcp://` targets can use the chip when its driver
supports sockets. Hostnames, IPv4 loopback, HTTP(S), ephemeral listeners
and absent or unsupported drivers use the serial gateway.
`MAUX_NET_BACKEND=netd` forces the gateway for opted-in callers. The
existing explicit transport options on httpd, httpget and nc retain
their behavior.

Use `NET_FD(id)` to obtain a descriptor for fcntl or poll. Chip IDs
identify process-local kernel descriptors. Chip status reports read
readiness in `avail`, with values zero and one. Use full close to end
chip streams. Callers that need write-side shutdown and FIN notification
should keep the gateway path.
