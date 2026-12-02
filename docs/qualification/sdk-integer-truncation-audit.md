# SDK Integer Truncation & Narrowing Static Audit

**Date:** 2026-12-01  
**Audited Baseline:** `integration/maux-system` @ `eb6d191`  
**Scope:** Static audit of all SDK entry points in `sdk/maux/{common,llvm-mos,cc65,include}/` for 16-bit/32-bit integer truncation, syscall parameter narrowing, bitmask aliasing, and signed/unsigned conversion bugs across file descriptors, process IDs, bank/slot identifiers, buffer lengths, and return values.  
**Regression Test:** `apps/maux/ctrunc.c` + `scripts/test-sdk-truncation.sh` (both LLVM-MOS and cc65, MAME 0.285 `A2_RW_BANKS=64`).

---

## 1. Confirmed Live Defects (T1–T8)

All 8 defects were statically identified and **independently reproduced live in MAME 0.285** against unmodified `eb6d191` (`scripts/test-sdk-truncation.sh --expect-repro`: LLVM-MOS `ctruncl` **2/27**, cc65 `ctruncc` **6/27**):

| ID | Category | Entry Point (`file:line`) | Root Cause | Live Impact on Unpatched `eb6d191` |
|---|---|---|---|---|
| **T1** | FD narrowing | `ftruncate(int fd, off_t length)` (`sdk/maux/common/fileio.c:240-252`) | Passes `fd` to `markcall(SYS_SETEOF, fd, &v)` where `parm[1] = fd` truncates 16-bit `int` to 8-bit `unsigned char` with **no `fd < 0 \|\| fd > 7` check** (unlike `close()`, `lseek()`, `fsync()` in the same file). | `ftruncate(256 + fd, 0)` and `ftruncate(-256 + fd, 0)` silently alias `fd` and **truncate the open file to 0 bytes** (`FAIL:T1-ftrunc-hi`, `FAIL:T1-ftrunc-neg`, `FAIL:T1-size-intact`). |
| **T2** | FD narrowing | `maux_dup2(int oldfd, int newfd)` / `dup2()` (`sdk/maux/common/proc.c:128-138`, `fs.c:196-199`) | Narrows `parm[0] = (unsigned char)oldfd; parm[1] = (unsigned char)newfd` with **no `0..7` bounds check**. | `dup2(256 + fd, fd4)`, `dup2(fd, 256 + fd4)`, and `dup2(-256 + fd, fd4)` succeed and **clobber/open `fd4`** (`FAIL:T2-dup2-*`, `FAIL:T2-fd4-leaked`). Also `maux_rw_reset(newfd)` misses fd 0 if `newfd == 256`. |
| **T3** | FD narrowing | `tcgetattr()` / `tcsetattr()` via `ttymode()` (`sdk/maux/common/tty.c:16-49`) | `p[0] = (unsigned char)fd` with **no `0..7` bounds check** (also maps all kernel errors to `ENOTTY` instead of `EBADF`). | `tcgetattr(256, &t)`, `tcgetattr(-256, &t)`, and `tcsetattr(256, TCSANOW, &t)` silently alias `fd = 0` (`stdin`) and **read/mutate stdin TTY mode** (`FAIL:T3-*`). |
| **T4** | FD narrowing | `maux_ttygeo()` / `ioctl(fd, TIOCGWINSZ, ...)` (`sdk/maux/common/kstat.c:126-135`, `tty.c:51-76`) | `p[2] = (unsigned char)fd` with **no `0..7` bounds check**. | `maux_ttygeo(256, &g)` and `ioctl(256, TIOCGWINSZ, &ws)` silently alias `fd = 0` and return `0` with stdin geometry (`FAIL:T4-*`). |
| **T5** | PID & signal narrowing | `kill(pid_t pid, int sig)` (`sdk/maux/common/posixproc.c:200-214`) | `p[0] = (unsigned char)pid; p[1] = (unsigned char)sig` with **no bounds check on 16-bit `pid` or `sig`**. | `kill(256 + me, 0)` and `kill(-256 + me, 0)` alias `me` (`0` instead of `ESRCH`); `kill(me, 256)` aliases `sig = 0`; `kill(me, 256 + SIGUSR1)` aliases `SIGUSR1`; `kill(me, -1)` passes `sig = 0xFF` to the kernel instead of `EINVAL` (`FAIL:T5-*`). |
| **T6** | Bank/slot masking | `maux_pstat(unsigned char slot, ...)` & `maux_kstat_proc(unsigned char slot, ...)` (`sdk/maux/common/kstat.c:8-17,165-175`) | Masks `slot & 0x3F` instead of rejecting `slot >= 64` (bits 6–7 of `SYS_PSTAT` encode sub-modes `0x00`/`0x40`/`0x80`). | `maux_pstat(65, &st)` and `maux_kstat_proc(65, &kp)` silently alias **slot 1 (`init`)** instead of returning `-1` / `EINVAL` (`FAIL:T6-*`). |
| **T7** | 32-bit unsigned wrap | `bm_alloc(unsigned long size)` (`sdk/maux/common/bankmem.c:58-68`) | `(size + BM_BANK_BYTES - 1) / BM_BANK_BYTES` overflows 32-bit `unsigned long` for `size >= 0xFFFF4201UL`, yielding `banks == 0`, which `if (!banks) banks = 1;` turns into a 1-bank allocation! | On 4+ MiB RAMWorks (`A2_RW_BANKS=64`), `bm_alloc(0xFFFFFFFFUL)` and `bm_alloc(0xFFFF4201UL)` **succeed and return a valid 48 KiB handle** instead of `-1` / `ENOMEM` (`FAIL:T7-*`). |
| **T8** | Zero-count fd guard asymmetry | `read()` / `write()` (`sdk/maux/llvm-mos/rw.c:81-163`) vs `sdk/maux/cc65/maux.s:169-409` | LLVM-MOS `write()` (`while (left)`) and `read()` (`if (!count) return 0;`) short-circuit before calling `call()` where `(unsigned)fd >= 8u` is checked; cc65 `maux.s` validates `fd` first. | On LLVM-MOS, `read(256, buf, 0)`, `write(256, buf, 0)`, `read(-1, buf, 0)`, and `write(-1, buf, 0)` return `0` instead of `-1` / `EBADF` (`FAIL:T8-*` on `ctruncl`, passes on `ctruncc`). |

---

## 2. Intentional Architectural Limits (Not Defects)

These bounds are intrinsic to the Apple IIe / ProDOS / maux 1.0 architecture and are **not** accidental truncations:

1. **8 file descriptors per process (`0..7`):** Fixed per-PCB kernel fd table (`PCB_FDS`).
2. **8-bit PID / RAMWorks bank ID (`1..255`, max 48 PCBs):** Kernel bank register `$C073` is 8-bit (`BANK_ID` at `$FF2E`); `pid_t` is 16-bit signed `int` in C to carry `-1` and negative waitpid values.
3. **24-bit ProDOS file sizes / offsets (`0..0xFFFFFF`, ~16 MiB):** Enforced cleanly by `lseek()` (`fileio.c:230`) and `ftruncate()` (`fileio.c:244`).
4. **`SYS_POOL` 255-bank cap (`12,403,200 B` max per `bm_handle`, `BM_CHUNK = 1024 B`):** Kernel pool handles are 8-bit; `BM_BANK_BYTES` is `48640UL` (so `tab[h].n * BM_BANK_BYTES` promotes to 32-bit `unsigned long` without overflow).
5. **8-bit process exit status (`_exit(status)` -> `(unsigned char)status`):** Standard POSIX `WEXITSTATUS` (`status & 0xFF`) semantics.
6. **16-bit `int` / `ssize_t` (`-32768..32767`) and `size_t` (`0..65535`):** Native 6502 C ABI; single `read()`/`write()` calls requesting `> 32767` bytes cannot return a positive signed 16-bit `int` (callers on 16-bit POSIX must chunk `<= 32767`, or `read`/`write` can clamp `count` to `0x7FFF`).
7. **64-byte ProDOS pathname limit (`maux_mkpath`) & 256-byte `ARG_MAX` (`$0300-$03FF`):** Enforced by `maux_mkpath()` returning MLI `$40` and kernel `SYS_SPAWN` returning `MAUX_ERR_2BIG`.

---

## 3. Audited Clean & Latent Defensive Notes

- **Verified clean (already guarded or safe):**
  - `close()`, `lseek()`, `fsync()` (`fileio.c`), `maux_fdstat()`, `isatty()`, `dup()` (`fs.c`), `fcntl()` (`posixextra.c`), `fdopen()`, `fileno()` (`posixextra.c`), `maux_set_binary()` / `maux_get_binary()` (`rw.c`, `maux.s`), `fstat()` (`stat.c`): all reject `fd < 0 || fd > 7`.
  - `waitpid()` (`posixproc.c`): compares full 16-bit `pid_t` against `stash[i].pid` and `(pid_t)(r & 0xFF)` — does **not** alias `256 + pid`.
  - `signal()` / `raise()` (`posixproc.c`): check `sig <= 0 || sig >= NSIG`.
  - `bm_free()`, `bm_size()`, `bm_read()`, `bm_write()`, `bm_copy()` (`bankmem.c`): `valid(h)` checks `0 <= h < BM_MAX_HANDLES`, overflow-checked `off + len < off || off + len > bm_size(h)`.
  - `net_set_reply_window()`, `net_open()`, `net_read()`, `net_write()` (`net.c`): explicitly clamp/validate lengths against `MAX_PAYLOAD`/`read_limit`.
- **Latent defensive items (unreachable or non-aliasing today, noted for hygiene):**
  - `bankmem.c:114` (`locate()`): `unsigned char b = (unsigned char)(page / PAGES)` would wrap at `page >= 48640` (`off >= 12,451,840`), but public callers check `off + len > bm_size(h) <= 12,403,200` first.
  - `proc.c:46` (`vecsize()`): `unsigned char c` wraps if an `argv`/`envp` vector has `> 255` entries (kernel `ARG_MAX = 256` makes valid `> 255`-entry vectors impossible).
  - `stat.c:48-51`, `dir.c:57,249,262,264`: `byte << 8` promotes `unsigned char` to signed 16-bit `int` before shifting; casting `(unsigned)byte << 8` avoids C99 signed-shift UB when bit 7 is set.
  - `llvm-mos/rw.c` & `cc65/maux.s` `read()`/`write()`: requesting `count > 32767` on a raw fd can return a negative 16-bit `int`; clamping single transfers or documenting `<= 32767` avoids negative success returns.
