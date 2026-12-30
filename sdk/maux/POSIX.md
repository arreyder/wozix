# maux SDK: POSIX interfaces and how they differ

The SDK gives C programs familiar POSIX names on maux 1.0. **This is not
POSIX conformance.** Each call below states what it actually does on maux.
Where maux lacks the mechanism, the SDK either builds the nearest
equivalent from maux calls (and says so) or fails loudly.

Verified in MAME (`a2test emu -only maux-sdk-posix`; CPOSIX/LCPOSIX, the
same `apps/maux/cposix.c` built with cc65 and LLVM-MOS, 56 checks each),
plus `maux-sdk`, `maux-sdk-llvm` and `maux-sdk-proc` for the earlier layer.
Nothing here has run on real hardware.

## Build

```sh
make maux-sdk                                   # build/sdk/maux/{maux.lib,libmaux.a,crt0.o}
sdk/maux/bin/mos-maux-clang -Os -o grep.bin grep.c     # LLVM-MOS
sdk/maux/bin/maux-cl65 -Oirs -o grep.bin grep.c        # cc65
```

Both drivers add `sdk/maux/include` (and, for clang, `include/llvm`) ahead
of the libc headers, so `<unistd.h>`, `<errno.h>`, `<signal.h>`,
`<dirent.h>`, `<sys/stat.h>` and friends are the SDK's. `-c`/`-S`/`-E`
compile only. The LLVM driver links with `--gc-sections`.

## Headers the SDK supplies

| header | contents |
|---|---|
| `unistd.h` | read/write/lseek/close, ftruncate/truncate/fsync, dup/dup2/pipe/isatty/fcntl, unlink/rmdir/chdir/getcwd/access, link/symlink/readlink/sync (A2-701 ENOSYS stubs), getpid/getppid/getuid/geteuid/getgid/getegid/maux_getcred (A2-3519 fail-closed SYS_CRED), fork/exec*/\_exit, nice (A2-1619), setenv/unsetenv/mkstemp/realpath, sleep/usleep, getopt, `environ` |
| `sys/resource.h` | getpriority/setpriority, `PRIO_PROCESS` only (A2-1619: SYS_CRED ops 7/8 of the direct-boot kernel; a nice is -20..+19, inherited by spawn and fork, and sets the process's timeslice; root may set anything, others only their own processes and only up; `<maux.h>` has maux_getpriority/maux_setpriority/maux_nice; other kernels: EINVAL) |
| `errno.h` | each libc's own numbers, plus ENOTDIR EISDIR EPIPE ECHILD E2BIG ESRCH EPERM ENOTEMPTY ENAMETOOLONG EXDEV EROFS ENOTTY (cc65: 19-32; LLVM-MOS: Linux values). `strerror` knows all of them |
| `sys/types.h` | `pid_t` `ssize_t` (int), `off_t` (long), `mode_t` (unsigned) ... |
| `sys/stat.h` | `struct stat` + ProDOS extras (`st_ptype`, `st_auxtype`, `st_access`, `st_storage`); stat/lstat/fstat/mkdir/chmod/umask/chown/lchown (Phase 4b VFS, A2-732; ENOSYS on stock kernels) |
| `utime.h` | `struct utimbuf`, utime/utimes (Phase 4b VFS, A2-732; ENOSYS on stock kernels) |
| `pwd.h`/`grp.h` | `struct passwd`/`struct group`, getpwnam/getpwuid/getgrnam/getgrgid + set/get/end iteration over /etc/passwd + /etc/group (A2-705; static results; LF records with the CR of CRLF and trailing spaces/tabs stripped per record, A2-3555/gh#44) |
| `sys/wait.h` | wait/waitpid, `WIFEXITED` & co. (Linux status layout) |
| `sys/ioctl.h` | `struct winsize`, `TIOCGWINSZ`, `ioctl()` over `SYS_TTYGEO` |
| `pty.h` | kernel PTYs (A2-1381): `PTY_PAIRS`, `pty_open_pair()` over `/dev/pty0..3` + `/dev/ptym0..3` |
| `dirent.h` | opendir/readdir/closedir/rewinddir (incl. synthetic `/`, `/dev`, `/mnt`); `d_type` DT_DIR/DT_REG/DT_CHR/DT_BLK |
| `fnmatch.h` | `fnmatch()` (iterative, no recursion) |
| `libgen.h` | `basename()`, `dirname()` |
| `signal.h` | signal/raise/kill, `maux_sigpending`, `maux_sigdispatch` |
| `termios.h` | tcgetattr/tcsetattr for ICANON, ECHO, OPOST |
| `strings.h` | strcasecmp/strncasecmp/strlcpy/strlcat/strsep/memmem |
| `kstat.h` | `maux_pstat`, `maux_pstat_cmd`, `maux_tick`, `maux_ttygeo`, `maux_devlist`, `maux_kstat_sys`, `maux_kstat_proc` |
| `llvm/*.h` | LLVM-MOS overlays: `time.h` (`CLOCK_MONOTONIC`, `clock_gettime`), `string.h` (`strdup`/`strndup`/`strnlen`/`strlcpy`/`strlcat`/`strsep`/`memmem`), `stdio.h` (`getline`/`getdelim`/`fdopen`/`fileno`/`fmemopen`/`popen`/`pclose`), `limits.h` (`PATH_MAX`/`NAME_MAX`/`PIPE_BUF`/`OPEN_MAX`), `fcntl.h` (`F_DUPFD`/`fcntl`), `stdlib.h` (`putenv`/`setenv`/`unsetenv`/`mkstemp`/`realpath`) |

## Semantics, call by call

**Paths.** maux paths (`/tmp/x`, `/mnt/VOL/...`, relative to the cwd).
ProDOS has no `.`/`..` entries; the SDK resolves `.` and `..` components
itself, against the prefix, before every path call. Names are
case-insensitive and at most 15 characters per component, 64 per path
(ENAMETOOLONG is not reported: maux answers MLI `$40`, mapped to ENOENT).

**getcwd** returns the prefix as ProDOS stores it, upper case
(`/tmp/PD` after `mkdir("/tmp/pd")`), exactly what maux's `pwd` prints.
`getcwd(NULL, n)` allocates (the glibc extension).

**stat/lstat** = one GET_FILE_INFO. stat asks with 12 parameters, not
ProDOS's 10 (A2-2465/A2-2800): the direct kernel then puts a *file*'s EOF
where the create date and time go (+14..+16, with $FF at +17, an hour no
ProDOS time has; its create date is always the mod date, so `st_ctime` =
`st_mtime` loses nothing), and the real Minix mode in +18..+19 (16-bit
little-endian); the ProDOS fields are unchanged, and stat issues no OPEN +
GET_EOF + CLOSE. `ls -l /bin` (216 files) does 216 fewer GET_EOFs and 216
fewer OPEN/CLOSE pairs, 100.85 M -> 84.38 M cycles. Where the answer has
no EOF (tmpfs `/tmp`, a `/dev` device, an older kernel, ProDOS) stat falls
back to OPEN + GET_EOF + CLOSE for the byte size, briefly using one of the
process's 8 fds, and keeps the synthesized mode below. The 18-byte ProDOS
list and every legacy 10- or 11-parameter caller are unchanged. A
*subdirectory* needs no open: its `st_size` is GET_FILE_INFO's block count
(the Minix inode size rounded up to 512-byte blocks) and `st_blocks` is
that count (A2-2119; a volume directory's `st_size` stays 0). That is not
the number the legacy ProDOS OPEN+GET_EOF path returns for a directory --
that one counts the synthesized ProDOS listing blocks (`(entries + 9) /
9`) -- so `ls -ld` shows fewer bytes for a directory than before A2-2119
while `du` (block-based) is unchanged. `st_mode`: on a direct Minix answer
(12 parameters, $FF at +17) the real 16-bit Minix mode including type bits
and set-user-ID/set-group-ID/sticky; otherwise S_IFDIR for directories
(and 0111), S_IFREG otherwise, read/write bits from the ProDOS access byte
(0444 / 0222, no owner/group distinction), and 0111 for BIN and SYS files
(maux's `test -x` rule). `st_mtime` from the ProDOS date (minute
resolution, local time, no zone, years 40-99 = 19xx); `st_atime` =
`st_mtime`; `st_ctime` = creation time (= `st_mtime` on the direct kernel).
`st_uid`/`st_gid` 0, `st_nlink` 1, `st_ino` 0. lstat = stat (no links).

**fstat** uses maux's FDSTAT: tty/device S_IFCHR, pipe S_IFIFO, block
device S_IFBLK, file S_IFREG with the size from GET_EOF. No times or type.

**mkdir** creates a ProDOS subdirectory (the mode is ignored). It is a
**ProDOS MLI `CREATE`** call, so it only creates subdirectories on a
ProDOS volume: on a Minix-root card (`mount` shows `/dev/s7d1 on / type
minix2`) it does **not** create a Minix directory, and on the read-only
ProDOS play volume it can report success while the later file write
fails (A2-684). Do not use it to make a runtime directory. Stage the
directory in the image, or write a plain file into an already-staged
directory such as `/var/run` (where `netd` keeps its state); `a2mux`'s
session rendezvous moved from `/var/run/a2mux/<name>` to a
`/var/run/a2mux-<name>` file for exactly this reason (A2-1585).
**rmdir** and **unlink** go through `SYS_XUNLINK` (kernel patch 0047): the
kernel checks the operand's type in the same syscall body as the DESTROY,
so rmdir refuses a regular file with ENOTDIR and unlink refuses a directory
with EISDIR, atomically (no userland stat race). rmdir maps ProDOS's refusal
to destroy a non-empty directory to ENOTEMPTY. Direct images run the typed
body flat (direct kernel patch 0059, A2-3678), so direct-boot deletion is
atomic too. On a stock kernel without
`SYS_XUNLINK` (or play before cutover) both
degrade to a GET_FILE_INFO type guard + bare DESTROY (the check `stat()`
makes first, written inline because `stat.o` busts `msh`'s $BE00 payload):
the guard still refuses the wrong type (ENOTDIR/EISDIR) and a path whose
type cannot be established is never destroyed, but the type-swap race
window returns. **remove** is
the cc65 library's, over the legacy DESTROY: it keeps its old meaning on
both kernels. **umask** does nothing
(returns 022). **access** derives from the stat mode.

**Phase 4b VFS wiring (A2-732, lab patch 0024).** `rename`, `chmod`,
`chown`, `lchown`, `utime` and `utimes` try the Bank-59 syscalls first
(`SYS_VRENAME` 33 cross-directory; `SYS_VSETATTR` 32 with `VSA_M_*` mask
bits for mode/uid/gid/mtime; wrappers `maux_vrename`/`maux_vsetattr`/
`maux_cutover` and the `rename`/`chmod` entry points in
`common/vfs_sys.c`, 0 B for non-callers -- deliberately not in `fs.c`,
whose every consumer would otherwise pull the wrappers). `rename` and
`chmod` fall back transparently to the ProDOS MLI paths when the kernel
answers `ENOSYS` (stock/pre-0024) or `MLIE_NOVOL` (path not on a VFS
mount); the ProDOS `chmod` mapping is 0400→read, 0200→write/rename/
destroy in the access byte. `chown`/`lchown` honour `(uid_t)-1`/
`(gid_t)-1` as leave-unchanged (mask bit clear) and have no MLI fallback;
`utime`/`utimes` resolve NULL times via `time(NULL)`. On stock kernels
all of them fail cleanly with `ENOSYS`, preserving the old stub behavior.

**Phase 5 VFS wiring (A2-738, lab patch 0025).** `link` and the
`df` Minix lane try the Bank-59 syscalls first (`SYS_VLINK` 35,
OLD in `PTR1` / NEW in `PTR2` -- the mended 0025 order;
`SYS_VSTATFS` 34, which always reads the mount root into the
28-byte `mx_statfs_t`; wrappers `maux_vlink`/`maux_vstatfs`
in `common/vfs_sys.c`, 0 B for non-callers). `link` has no MLI
fallback -- ProDOS has no hard links -- and fails cleanly with
`ENOSYS` on stock/pre-0025 kernels (the old stub value, which
`ln` already reports). `df` tries `maux_vstatfs` per operand
and falls back to the image-file reader transparently on the
raw `$E2` (stock kernel) or `$45` (path not on a VFS mount),
never on `errno`: a miss ON the mount is also `ENOENT` and
must report, not fall through. Block counts scale through
the struct's own `block_size`; inode counts need no scaling.

**ENOSYS stubs (A2-701, remaining).** `symlink` and `readlink`
are declared with POSIX prototypes but still fail with `ENOSYS`
(per-call objects `common/stub_*.c`, 0 B for non-callers). `sync` is a
void no-op stub; `/bin/sync` pairs it with best-effort `fsync`. ProDOS
has no links; userland handles the `ENOSYS` diagnostic paths
(`ln`/`readlink`/`chown`/`touch` print “operation not supported”).


**open** (from the earlier layer): `O_CREAT` makes a TXT file; ProDOS
files have no permissions to set. Up to 8 fds per process (maux).

***at()** (`openat`/`fstatat`/`unlinkat`/`renameat`/`mkdirat`, N13,
`sdk/maux/common/at.c`, zero new syscalls): `AT_FDCWD` and absolute paths
dispatch to the plain calls; anything else fails without touching the
filesystem — `EBADF` for a bad dirfd, `ENOTDIR` for a non-directory dirfd,
`ENOTSUP` for a valid directory dirfd with a relative path (the kernel
resolves every path against the prefix, never against an fd).
`AT_REMOVEDIR` makes `unlinkat()` dispatch to `rmdir()`; `AT_SYMLINK_NOFOLLOW`
selects `lstat()` (identical to `stat`: ProDOS has no links).
`renameat()` inherits plain `rename()`'s ProDOS restriction: MLI_RENAME edits
a directory entry in place, so both paths must live in the same directory — a
cross-directory `renameat()` fails and leaves the source file untouched. No
`AT_EMPTY_PATH`. Guest coverage: `apps/maux/cattest.c` (MAME); host
dispatch/error coverage: `apps/maux/cattest_host_test.c`.

**dup** finds the lowest closed fd with FDSTAT and DUP2s into it.
**isatty** is FDSTAT's device bit (ENOTTY otherwise).

**fork** is maux's: the whole 64 KiB bank is copied into a new bank. It
fails with EAGAIN when no bank is free (14 processes on stock maux).

**exec family.** maux has no exec. `execve` **spawns** the program as a
child (fds 3-7 passed by DUP, 0-2 inherited, the given environment),
closes its own copies, waits, and `_exit`s with the child's status
(`0x80|signo` if it was killed, which is maux's own signalled status). So:
the program runs under a **new pid**; the caller's bank stays allocated
until the program ends; a signal sent to the old pid kills only the
waiting stub (the program is adopted by init and keeps running); stdio
buffers of the caller are discarded, as with a real exec. `execvp`
searches `$PATH` (colon-separated, default `/bin`). Errors return -1 with
errno (ENOENT, ENOEXEC, E2BIG, EAGAIN) as POSIX does.

**wait/waitpid** use maux's WAITJOB: `WNOHANG` and `WUNTRACED` work.
waitpid for a specific pid keeps the statuses of other children it reaps
on the way (up to 8) for later calls. Status layout is Linux's.

**kill** is maux's: every signal except 0 **terminates** the target,
unless the target set SIG_IGN or caught it; the victim's status is
`0x80|signo`. Signal 0 probes. Unknown pid -> ESRCH.

**signal/raise.** maux 1.0 never runs a handler asynchronously. Setting a
handler registers maux's CATCH disposition: a signal from another process
is then *held* and makes the target's current or next blocking call fail
with `ERR_INTR`. The SDK turns that into POSIX behaviour at the syscall
boundary: when any SDK call fails with EINTR, it first runs the handlers
for all held signals (`maux_sigdispatch`), then returns -1/EINTR. A program
that never blocks in a system call never sees its handler run unless it
calls `maux_sigdispatch()` itself. `raise()` runs the handler
synchronously (ISO C). SIGKILL cannot be caught. Signal numbers are
Linux's except **SIGTSTP = 14** (maux's ^Z), and there is no SIGCHLD,
SIGALRM or SIGCONT (maux continues stopped jobs with its own call).
cc65's own read/write (asm) do not run the hook; tty reads interrupted
by ^C still kill the program, as on maux.

**time.** `time`/`clock_gettime` read ProDOS's clock (SYS_CLOCK); with no
clock driver they fail with ENOSYS (`time()` returns -1). ProDOS refreshes
the clock only on file calls, so two reads may repeat a minute.
`clock()` counts maux's 60 Hz tick (`CLOCKS_PER_SEC` 60; cc65 reads it
through `__clocks_per_sec()`); it is -1/ENOSYS when the kernel found no
tick source (cooperative mode). `sleep`/`usleep` use SLPUNTIL on that tick
(usleep rounds up to 1/60 s); measured: `sleep(1)` = 60-61 ticks in MAME.

**termios.** Only ICANON, ECHO and OPOST exist (maux's TTYMODE); ISIG is
always on (^C is always a signal). tcgetattr sets and restores the mode
(maux's call returns the old flags), as maux's own `stty` does. Other
flags and `c_cc` are accepted and ignored.

**getopt** is the SDK's on both toolchains (POSIX, no GNU permutation:
options stop at the first operand).

**Pipes, `write()` and `PIPE_BUF`.** maux's kernel pipe ring holds at most
255 bytes (`PIPE_BYTES` in `0..255`), and `PRC_WRITE` transfers
`min(req, 255 - PIPE_BYTES)` per syscall (blocking only when `PIPE_BYTES == 255`).
Both SDK toolchains (`sdk/maux/llvm-mos/rw.c` and `sdk/maux/cc65/maux.s`)
loop in `write()` on blocking descriptors (both raw fds 3+/binary fds and
translated text fds 0–2) until all `count` bytes are written or an error
occurs; on error after partial progress, `write()` returns the byte count
already transferred and reports `-1`/`errno` (e.g. `EPIPE`) on the next call.
**`O_NONBLOCK` (A2-961, direct-boot kernel).** `fcntl(fd, F_SETFL,
O_NONBLOCK)` makes `read` and `write` on a pipe, a console or `/dev/ttya0`
fail `EAGAIN` where they would wait; a write of up to `PIPE_BUF` is all or
`EAGAIN`, a longer one takes the room there is. The SDK keeps the flag (the
kernel is told with each call, and does the check and the transfer in one
masked body), so it follows `dup`/`dup2` but **not** a `spawn`ed program, and
it is not shared between processes holding the same pipe. On other kernels
`F_SETFL` with `O_NONBLOCK` fails `ENOSYS`; a direct-boot kernel older than
patch `0013` accepts it and still waits. A count above 32,767 is cut to that.
The N19 kernel patch
(`third_party/patches/maux/0015-kernel-pipe-atomic-128.patch`) makes a write
of `1..PIPE_BUF` bytes atomic: `PRC_WRITE` blocks on `PIPE_WR_CHAN` until
`room >= req` (or returns `ERR_PIPE` if the last reader closes) and then
writes all `req` bytes contiguously in one masked (`SEI`) kernel body.
Requests larger than `PIPE_BUF` keep the streaming `min(req, room)` behavior,
so `PIPE_BUF` is now defined as **`128`** (the largest atomic size the 255 B
ring can guarantee without a head-of-line reservation); qualified in MAME 0.285
(A2-467). The prior `PIPE_BUF = 1` claim was empirically verified for 64-byte
and 200-byte records, which could interleave. In cc65,
`maux.s` `dosys` invokes `$FF00` via `JSR` (not `JMP`) so kernel `PRC_BLCK_RTRY`
rewinds to `JSR $FF00` rather than re-entering `dosys` with corrupted `req`,
and maps kernel errors through `___mappederrno` so `errno` reflects POSIX
codes (`EPIPE`, `EBADF`, etc.).

**Readiness polling (`maux_poll`, `<maux.h>`, syscall 30 / patch 0010).**
`int maux_poll(unsigned char mask, unsigned long deadline)` wraps kernel
`SYS_POLL` (call 30) on both cc65 and LLVM-MOS without altering syscall 30
semantics. `mask` selects descriptors 0–7 (`MAUX_POLL_FD(fd)`); `deadline`
is an absolute 32-bit 60 Hz `K_VBL_TICKS` timestamp (`0` blocks with no
timeout; passing the current tick count from `maux_tick()` performs a
non-blocking check). Ready conditions: pipe read end with buffered bytes or
no remaining writer (EOF), `/dev/ttya0` with buffered RX bytes, and always
ready for `/dev/null`, regular files, block devices, and pipe write ends.
Closed descriptors and console ttys fail atomically with `-1` / `EINVAL`
(`MAUX_ERR_INVAL`, no partial result); kernels without patch 0010 (or
cooperative timer mode with a nonzero deadline) fail with `-1` / `ENOSYS`
(`MAUX_ERR_NOSYS`); held signals dispatch registered handlers via
`maux_fail()` and return `-1` / `EINTR` (`MAUX_ERR_INTR`).

**`poll()` (`<poll.h>`, A2-961).** `POLLIN`, `POLLOUT`, `POLLHUP`,
`POLLERR`, `POLLNVAL`; timeout in milliseconds, rounded up to 60 Hz ticks
(0 looks, negative waits). On the direct-boot kernel with patch `0013`: a
pipe read end reports `POLLIN` for bytes or end of file and `POLLHUP` with no
writer (both at end of file, as BSD); a write end reports `POLLOUT` with
`PIPE_BUF` bytes of room and `POLLERR` with no reader. Gateway connections and
listeners (`<net.h>`) are `NET_FD(id)` (LLVM-MOS; `POLLNVAL` under cc65):
with one in the set, `poll` asks the gateway over the serial line and sleeps
2 to 16 ticks between asks. With `O_NONBLOCK` on `NET_FD(id)`, `net_read`,
`net_write` and `net_accept` fail `EAGAIN` instead of waiting (or returning
0); `net_open` still waits for the connection. There are no receiving UDP
sockets (`net_send_udp` only sends), so there is nothing to poll for UDP.
A pipe read end asked about without `POLLIN` while it holds data is looked at
every other tick.

**Text and binary modes on fds 0-2.** By default, fds 0-2 carry maux text
(bit 7 set and `$8D` line ends: `write` maps `\n` to `$8D` and sets bit 7;
`read` clears bit 7 and maps `$8D` to `\n`) for seamless interoperability
with maux's native assembly utilities. Programs that read or write raw binary
streams on stdin/stdout (`tar`, `hexdump`, `base64`, `sha256sum`) call
`maux_set_binary(fd, 1)` (declared in `<maux.h>`) to switch any of fds 0-2
into untranslated byte-exact pass-through mode (`maux_get_binary(fd)` queries
the mode). Files and pipes opened as fds 3+ are always raw. `close()` now
forwards all fds 0-7 to `SYS_CLOSE` (allowing pipe EOF signaling on redirected
fds 0-2), and `lseek()` succeeds on fds 0-2 when redirected to a regular file
(`FDST_FILE`). Consecutive slashes (`//`) are collapsed before MLI calls.

**Warm respawn.** A program may be restarted in its old bank without being
reloaded; the SDK restores `.data` itself (README, "Warm respawn"). Code
that writes into its own text or read-only data would still see the
previous run's changes; neither compiler emits that.

**regex** (`<regex.h>`, common/regex.c): a Thompson NFA run as a Pike
VM, chosen over backtracking engines (Spencer's, most small ones) because
it uses no recursion (the 6502 stack is one page) and matches in time
linear in the subject -- no exponential blow-ups on hostile patterns.
BRE and ERE, bracket expressions with ranges and `[:class:]`, anchors,
`*` `+` `?` `{m,n}` (intervals are expanded at compile time, capped at
255 instructions: REG_ESPACE beyond), alternation (`\|` in BRE as GNU),
groups with submatch offsets, REG_ICASE / REG_NOSUB / REG_NEWLINE.
**Not supported:** back-references (REG_ESUBREG), `[= =]`/`[. .]`
(REG_ECOLLATE), locales. **Semantics:** the overall match is POSIX
leftmost-longest; submatch offsets follow the VM's thread priority and can
differ from POSIX in ambiguous patterns (e.g. `(a*)*` on an empty match:
glibc reports group 1 as 0-0, this engine as unset). A lone ERE `{` is a
literal (glibc rejects it; POSIX leaves it undefined). Verified against
glibc on the host: 21,178 comparisons (handwritten BRE/ERE cases and
20,000 seeded random ERE patterns), 0 differences in match/no-match or
match span; 25 of 2,872 submatch offsets differ, all of the kind above.
On maux, `rgrep` (apps/maux/rgrep.c) matches GNU grep 3.12 in 36/36
difftest cases (tests/diff/rgrep.json). Cost: ~12.5 KB of code (LLVM-MOS
-Oz), a compiled program up to ~2 KB, ~3.3 KB of temporary memory while
compiling, and per regexec about 4 bytes x program size x (2 x submatches
+ 2). sbase's full `grep` does not fit with it in one 64 KiB process
under LLVM-MOS's stdio (1.2 KB of heap left).

## Not provided

`mmap`, BSD sockets (the gateway API of `<net.h>` instead), `select`, `pthread`, real/effective uid and gid pairs (the direct-boot kernel carries one uid and gid per process, A2-893: `getuid`/`geteuid` and `getgid`/`getegid` return it, `setuid`/`setgid` work for root or to the same id; other kernels refuse the calls — A2-3519: `getuid`/`geteuid`/`getgid`/`getegid` return `(uid_t)-1`/`(gid_t)-1`, `maux_getcred` fails -1 with ENOSYS, and never falls back to uid/gid 0/root),
links, `setjmp` across processes, locale, wide characters, `long long` on
cc65 (cc65 has no 64-bit integer type; LLVM-MOS does), floating point on
cc65 (LLVM-MOS has soft float).
