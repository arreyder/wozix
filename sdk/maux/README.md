# maux cross SDK (cc65)

Build C programs for maux 1.0 on the host with cc65.

```
make maux-apps        # build/sdk/maux/maux.lib, build/bin/maux/chello.bin, build/disks/maux-sdk.po
cl65 -t none --cpu 65SC02 -C sdk/maux/cc65/maux.cfg -Oirs -o prog.bin prog.c build/sdk/maux/maux.lib
acx import -d IMG --raw -t BIN -a 0x0800 --dir=BIN -n PROG prog.bin
```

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

**Not yet**: the environment, directories (readdir), spawn/wait wrappers
and an LLVM-MOS target.

**maux 1.0 bug found (worked around, not reported upstream):** a
cooked-tty READ ignores `request_count`. It copies the whole committed
line into the caller's buffer and reports its length, so a 1-byte read
overruns the buffer. The SDK reads tty fds through a 256-byte line buffer;
the console's input buffer is 128 bytes (`VC_INBUF`).

Test: `a2test emu -only maux-sdk` covers argv case, stdout, a stdin line,
`$?`, and CFILE (create, read, seek, append, remove, ENOENT).
