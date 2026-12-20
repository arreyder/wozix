# 9P2000 ↔ Wozix VFS mapping (host design note, A2-2147)

Status: **HOST design note only**. No guest code, syscall, mailbox opcode or
card behavior changes here. The executable wire reference is
`tools/a2-9p2000.py` + `tools/test-a2-9p2000.py`; the wire contract and
`msize` rules are in [9p2000-host-codec.md](9p2000-host-codec.md).

## 1. Reference points

- **9P2000 host codec/server:** `tools/a2-9p2000.py` implements the core
  message families (`Tversion/Tattach/Twalk/Topen/Tread/Twrite/Tclunk/Tstat`
  plus their R-messages and `Rerror`), canonical little-endian framing
  (`size[4] type[1] tag[2]`), qid order `type[1] vers[4] path[8]`, and a small
  in-memory loopback server used as the protocol oracle.
- **Wozix VFS:** `os/maux/vfs/vfs_disp.h` defines the Bank-59 16-byte mailbox
  and 14 opcodes (`VFS_MOUNT`, `OPEN`, `READ`, `WRITE`, `CLOSE`, `CREATE`,
  `MKDIR`, `UNLINK`, `RMDIR`, `RENAME`, `STAT`, `TRUNC`, `SYNC`, `SEEK`), a
  32-entry open-file table with guest refnums `3..34` (`ino`, `pos`, `flags`),
  `MX_PATH_MAX=256`, and `MX_STAGE_SIZE=512`. `VFS_OPEN/STAT` identify
  directories via `MX_VFS_DIR`/`mx_is_dir`; `VFS_STAT` returns inode number,
  `size`, `mode`, `nlink`, `is_dir` and `gid` (ProDOS aux/load address)
  (`os/maux/vfs/vfs_disp.c`, `minix_ro.h`).
- **Underlying filesystem:** Minix v2 (`MX_IFDIR=0040000`, `MX_IFREG=0100000`,
  names up to 30 bytes, 16-bit inode numbers, 32-bit sizes/offsets), with the
  POSIX wrapper layer in `sdk/maux/common/vfs_sys.c`; see
  [minix-v2-vfs.md](minix-v2-vfs.md) and
  [minix-v2-phase3-rw-plan.md](minix-v2-phase3-rw-plan.md).

## 2. Adapter model

A future guest 9P client (or a guest 9P server exposing Wozix to a host) uses
a small adapter between **9P fids** and **Wozix VFS references**:

```text
9P session: fid -> { path (<= 256 B), open refnum (or none), open mode,
                     ORCLOSE pending, cached qid }
Wozix VFS:  refnum 3..34 -> { ino, pos, RD/WR/DIR flags }   (32 slots)
```

Wozix VFS is path-based and has no inode-handle `walk`; the adapter therefore
keeps the resolved path per 9P fid and resolves each `Twalk` component through
`VFS_STAT` (or `VFS_OPEN` for permission checks). At most 32 fids may hold an
open Wozix refnum at once; walked-but-unopened fids consume only path state.
The host `InMemoryServer` is the behavioral oracle for these translations.

## 3. Operation mapping

| 9P2000 message | Wozix VFS mapping | Notes |
|---|---|---|
| `Tversion` | local negotiation | Offer only `9P2000`; `msize` >= 256; server caps to its own limit (host codec `MAX_MSG=1 MiB`; guest transport should choose a smaller cap). `Tversion` resets all fids. |
| `Tattach` | existing mount + `VFS_STAT("/")` (or mount root) | `aname` selects the Wozix mount (Minix root or read-only ProDOS); `uname` identity is single-user (`none`). `Tauth` is refused. Root fid gets root qid. |
| `Twalk` | compose child path; `VFS_STAT` per component | `.` keeps the current node, `..` pops a component (root clamps); a missing/ENOTDIR component yields a partial `Rwalk` and leaves `fid`/`newfid` rules as in 9P (successful `newfid == fid` updates it). Reject paths beyond the VFS limit. |
| `Topen` | `VFS_OPEN` with `MX_VFS_RD`/`MX_VFS_WR` | Directory write modes and OTRUNC without write access are refused (`open(5)` rules). OTRUNC maps to `VFS_TRUNC` after open (requires write and rw mount). `VFS_OPEN` starts `pos=0`; mode is cached in the adapter. |
| `Tread` | `VFS_SEEK` + `VFS_READ` | 9P carries an explicit offset, Wozix VFS uses the fd's u32 `pos`; seek then read. Clamp returned data so the `Rread` frame is <= negotiated `msize` (`data <= msize - 11`). Reject offsets > `0xFFFFFFFF` (Wozix is 32-bit). VFS internally stages 512 B chunks. Directory reads require the readdir gap below. |
| `Twrite` | `VFS_SEEK` + `VFS_WRITE` | Require write flag and rw mount; frame must fit `msize` (`data <= msize - 23`); VFS_WRITE loops 512 B staging. The host reference zero-fills gaps; the guest adapter must match or fail the write before extending. |
| `Tclunk` | `VFS_CLOSE` | Drop fid. If `ORCLOSE` was set, unlink only a regular file (`VFS_UNLINK`), **never** a directory (A2-2102/open(5) rule); directories survive clunk. |
| `Tstat` | `VFS_STAT` | Map fields in §4. |
| `Tcreate` (optional) | `VFS_CREATE` (or `VFS_MKDIR` for `DMDIR`) then open | Reject duplicate names, names >30 Minix bytes, `.`/`..`, and missing/non-dir parents; attach open refnum and reset pos. |
| `Tremove` (optional) | `VFS_UNLINK` / `VFS_RMDIR` | Root cannot be removed; directory removal requires `VFS_RMDIR` (non-empty -> error); successful remove clunks the fid. |
| `Twstat` (optional) | `VFS_TRUNC` (+ `VSETATTR` via `sdk/.../vfs_sys.c` for mode/mtime) | Only length/mode changes are meaningful in the host reference; timestamps are a gap (§5). |
| `Tflush` | no VFS cancellation; reply `Rflush` | Wozix VFS calls are synchronous under `K_NOSWITCH`; there is no in-flight request to cancel. |
| `Terror`/`Rerror` | error text mapping | See §4; malformed/truncated frames are dropped locally without a tagged reply, as in the host codec. |

## 4. Qid, stat and error translation

**Qid (`type[1] vers[4] path[8]`):**

- `path` = Wozix inode number (`ino` u16) zero-extended to 64 bits; stable for
  the lifetime of the mount. `qtype` = `QTDIR` (`0x80`) for a directory,
  `QTFILE` (`0x00`) otherwise. `vers` = 0 (or a per-mount change counter once
  `VFS_STAT` exposes ctime/mtime; the current mailbox does not).
- The wire order is fixed by `stat(5)`/`fcall.h`: type, then little-endian
  version u32, then little-endian path u64 (the A2-2097 correction).

**`Tstat` -> 9P `Stat`:**

| 9P `Stat` field | Wozix source |
|---|---|
| `type`, `dev` | 0, 0 (no Unix device numbers on Wozix) |
| `qid` | `ino`/`mode` as above |
| `mode` | `DMDIR` (`0x80000000`) if `MX_IFDIR`, plus `mode & 0o7777`; files map `MX_IFREG` bits to permission bits |
| `atime`, `mtime` | 0 until `VFS_STAT` exposes timestamps (gap §5); do not invent wall-clock values |
| `length` | `size` (`u32`), 0 for directories |
| `name` | basename (<=30 Minix bytes), root name `""` |
| `uid`, `gid`, `muid` | `none` (single-user); Wozix `gid` carries the ProDOS aux/load address and **must not** be exposed as a 9P gid |

**Errors (`MX_E*` / Wozix error byte -> `Rerror` string):**

| Wozix | `Rerror` ename |
|---|---|
| `MX_ENOENT` | `file not found` |
| `MX_EEXIST` | `file exists` |
| `MX_ENOSPC` | `no space` |
| `MX_EIO` | `i/o error` |
| `MX_ENOTDIR` | `not a directory` |
| `MX_EISDIR` | `is a directory` |
| `MX_ENOTEMPTY` | `directory not empty` |
| `MX_EROFS` | `read-only file system` |
| `MX_EPERM` | `permission denied` |
| `MX_EINVAL` (or unknown) | `invalid argument` / generic refusal |

## 5. Limits and open gaps

- **Paths:** 9P strings allow 64 KiB, but the Wozix mailbox accepts at most
  `MX_PATH_MAX` (256) characters; each Minix v2 component is <=30 bytes. The
  adapter rejects overlong walks/creates with `EINVAL` or `ENAMETOOLONG`.
- **Offsets/sizes:** 9P offsets are u64, sizes u32, Wozix `pos`/`size` are
  u32; the adapter rejects offsets > `0xFFFFFFFF` rather than wrapping.
- **No `VFS_READDIR` opcode yet:** `vfs_disp.h` has no directory-iterator
  mailbox call. The host reference serves directory `Rread` as packed `Stat`
  entries sorted by name; a guest bridge needs an additive readdir opcode (or
  a userland directory reader) before directory `Tread` can be implemented.
- **No timestamps/version in `VFS_STAT`:** the current 16-byte return mailbox
  exposes size/mode/ino/nlink/is_dir/gid only; 9P `atime`/`mtime`/`vers` are
  therefore 0 until that ABI is extended.
- **No `ORCLOSE` flag in `VFS_OPEN`:** the adapter emulates it on `Tclunk`
  and deliberately preserves directories (host test A2-2102).
- **Rename:** `VFS_RENAME` is same-directory only; cross-directory 9P rename
  must be refused or implemented as link+unlink later.
- **Host bounds (A2-2335, A2-2402, A2-2474):** the host `InMemoryServer`
  rejects reads at offsets above 32 bits, non-`NOFID` attach auth fids,
  reserved open-mode bits, non-empty directory removal, and root removal;
  `Tremove` always clunks its fid, `ORCLOSE`/`Tremove` never unlink a
  replacement node by name, and `LoopbackClient.read_all` is capped by
  `MAX_READ_BYTES` (1 MiB). `Twstat` length extension is capped by
  `MAX_FILE_SIZE`; zero-length `Twrite` is a no-op; non-directory `Twalk`
  rejects `.`/`..`; `Tcreate` rejects NUL names and illegal file/directory
  open modes; `LoopbackClient.walk` bounds iterables at `MAXWELEM`.
- **Out of scope:** guest syscalls/code, transport bundle, authentication,
  9P2000.u extensions, concurrent multi-client fid isolation, and physical
  card/volume changes. The host codec remains the test oracle and no guest
  bytes are modified by this design.
