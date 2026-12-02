# A2CC v1 — Remote Compilation Protocol, Caching & Security Model

This document specifies the transport-independent `A2CC` v1 protocol spoken between the native `maux` compiler client (`apps/maux/cc.c`) and the Linux-hosted cross-compilation service (`cmd/a2cc`, `internal/ccsvc`).

---

## 1. Design Goals & Transport Independence

1. **6502-friendly binary framing:** No JSON parser, no Base64 inflation, and bounded <= 8 KiB streaming RAM on the Apple IIe (`cc.bin` fits cleanly inside a flat 46 KiB process bank with no Language Card overlay).
2. **Transport-independent:** The wire payload is a pure byte stream (request -> half-close/EOF -> response -> EOF) that runs unmodified over:
   - **Today (MAME & SSC):** `sdk/maux/include/net.h` (`net_open("tcp://host:port")`, `net_write`, `net_shutdown_write`, `net_read`, `net_close`) through `a2netgw` — zero kernel or Agent 1 networking changes.
   - **Offline / test fixture / shared-FS:** `--transport=file --req=PATH --resp=PATH` (native `read()`/`write()` on files).
   - **Future:** POSIX socket fds (`netd`), direct SSC framing, or VirtIO-65 V1 channels — only the 4-function `cc_io` transport adapter changes.
3. **Reuse Agent 2's compression research:** Executable delivery uses **ZX02** (`dmsc/zx02`, MIT), chunked into independent `<= 4,096 B` blocks with automatic per-block raw fallback when incompressible (`docs/research/compression-6502.md`).
4. **Content-addressed caching & profiling provenance:** Every successful build is indexed by a deterministic `BuildID` (16 hex chars of SHA-256) tying the native binary on the Apple IIe to its exact sources, compiler version, SDK hash, ELF/DBG debug symbols, and linker map on the Linux host.

---

## 2. Wire Format (`A2CC` v1)

Both the request stream and response stream begin with an 8-byte header followed by a sequence of TLV records:

```
Header (8 bytes):
  [0..3]  magic     = "A2CC" (0x41 0x32 0x43 0x43)
  [4]     version   = 1
  [5]     flags     = 0
  [6..7]  reserved  = 0x0000 (little-endian)

Record (5 + len bytes):
  [0]     type      (u8)
  [1..4]  len       (u32le)
  [5..]   payload   (len bytes)
```

### Request Records (Client -> Server)

| Type | Name | Payload Layout |
|---:|---|---|
| `0x01` | `REQ_META` | Newline-separated `key=value\n` pairs (see below). Must appear first. |
| `0x02` | `REQ_FILE` | `name_len (u16le)` + `name` (relative path) + raw file bytes. Repeatable for multi-file and `#include "..."` header projects. |
| `0x03` | `REQ_END` | Empty (`len = 0`). Terminates request. |

**Supported `REQ_META` keys:**
- `compiler`: `llvm-mos` (default) or `cc65`
- `opt`: `-O0`, `-O1`, `-O2`, `-O3`, `-Os`, `-Oz` (default `-Os` for `llvm-mos`, `-Oirs` mapped from `-O2`/`-Os` for `cc65`)
- `cpu`: `65c02` (default) or `65sc02`
- `abi`: `maux-1.0`
- `sdk`: `maux-sdk-1`
- `out`: destination basename (1–15 ProDOS-safe chars, e.g. `hello`)
- `compress`: `zx02` (default) or `none`
- `nostdio`: `0` (default) or `1` (`MAUX_NOSTDIO=1` for `llvm-mos`)
- `std`: `c89`, `c99`, or `c11` (optional)
- `warn`: `Wall` or `Wextra` (optional, repeatable)
- `define`: `NAME` or `NAME=VALUE` (optional, repeatable, max 16)
- `want_asm`: `0` or `1` (request generated assembly in `RESP_ASM`)
- `want_map`: `0` or `1` (request linker map summary in `RESP_MAP`)
- `shared_dir`: optional relative subdir under server's `-shared-root` for direct host-side publication (ignored unless server explicitly enabled `-shared-root`)

### Response Records (Server -> Client)

| Type | Name | Payload Layout |
|---:|---|---|
| `0x10` | `RESP_STATUS` | `exit_code (u8)`, `cache_hit (u8: 0/1)`, `compress_used (u8: 0=none, 1=zx02-4k)`, `reserved (u8)`, `raw_size (u32le)`, `crc32 (u32le IEEE)`, `sha256 (32 bytes)`, `build_id_len (u8)`, `build_id (ASCII hex)`, `meta_kv` (newline-separated `key=val`, e.g. `compiler_ver=...`, `sdk_hash=...`, `wire_bytes=...`, `compile_ms=...`, `shared_path=...`) |
| `0x11` | `RESP_DIAG` | UTF-8 compiler/validator diagnostics (capped at 16 KiB). Sent before binary chunks so errors appear immediately. |
| `0x12` | `RESP_BIN_CHUNK` | When `compress_used == 0`: raw bytes (`<= 4096 B`). When `compress_used == 1` (`zx02-4k`): `block_flags (u8: 0=raw, 1=zx02)` + `uncomp_len (u16le, 1..4096)` + block payload. Concatenating all decoded chunks yields the exact `raw_size`-byte ProDOS `BIN` (`$0800`) executable. |
| `0x13` | `RESP_MAP` | Optional linker map / symbol summary (when `want_map=1`, capped at 16 KiB). |
| `0x14` | `RESP_ASM` | Optional generated assembly (when `want_asm=1`, capped at 32 KiB). |
| `0x1F` | `RESP_END` | Empty (`len = 0`). Terminates response. |

---

## 3. Content-Addressed Caching & Build Provenance

Once the selected compiler version has been resolved, a valid request has a deterministic `BuildID`, the first 16 lowercase hex characters of SHA-256 of the canonical build key.

```
Key inputs:
  - protocol_version ("a2cc-v1")
  - cache policy ("successful-artifacts-v1")
  - compiler ("llvm-mos" | "cc65")
  - compiler_version (captured from pinned toolchain binary --version)
  - sdk_fingerprint (SHA-256 of sdk/maux/include/** + maux.lib + libmaux.a + crt0*.o)
  - cpu, abi, opt, std, nostdio, sorted warnings, sorted defines
  - sorted list of (relative_path, sha256(file_bytes)) for every source/header
```

After resolving the compiler version, a cache hit serves the existing binary,
diagnostics, and requested artifacts with `cache_hit = 1`. Only successful
builds with their requested artifacts enter the cache. Failure metadata labels
source diagnostics and recognized setup, resource, and termination failures.
Both compilers and their launchers can use the same exit code for different
failures, so the server retries even ordinary source errors on resubmission.
A failed compiler version probe is also retried on the next request.

The cache-policy field creates new BuildIDs for new requests. Earlier records
remain readable by the inspection tools. Legacy negative records cannot
intercept a retry after an upgrade, and the first successful build populates
the new key without clearing the old cache.

**Host cache directory layout (`-cache DIR`, default `build/a2cc-cache`):**

```
<cache>/<build_id>/
  meta.json       # BuildID, compiler, version, sdk_hash, flags, source SHA-256s,
                  # raw_size, zx02_size, crc32, sha256, compile_ms, timestamp
  output.bin      # Native maux BIN ($0800) executable
  output.bin.elf  # LLVM-MOS ELF symbols (for a2prof / llvm-readelf)
  output.dbg      # cc65 debug symbols (for a2prof)
  output.map      # Linker map
  output.s        # Optional generated assembly
  diag.txt        # Compiler stdout/stderr
```

---

## 4. Security & Isolation Model

`a2cc` NEVER exposes a shell or arbitrary command execution:

1. **No shell invocation:** Compilers are executed directly via `exec.CommandContext` with an explicit argv slice; user input is never interpolated into a shell command.
2. **Strict flag allowlist:** Only known safe optimization, C standard, warning, and `-DNAME[=VAL]` macro flags are accepted. Dangerous flags (`-I`, `-L`, `-include`, `-imacros`, `-specs`, `-Wl,*`, `-Xlinker`, `-B`, `-fplugin`, `@file`, etc.) are rejected before execution.
3. **Path & include confinement:**
   - Uploaded filenames must be clean relative paths matching `^[A-Za-z0-9_][A-Za-z0-9_./-]*$` with extensions `.c`, `.h`, `.s`, `.S`, or `.inc` (no `..`, no leading `/`, no symlinks).
   - Source files are scanned prior to compilation to reject absolute `#include "/..."` or parent traversal `#include "../..."` directives that could probe host headers or files outside the job workspace.
4. **Ephemeral isolated job directory & scrubbed environment:**
   - Each build runs in an isolated temporary directory (`os.MkdirTemp`) removed immediately after artifacts are cached.
   - `cmd.Env` passes ONLY a minimal `PATH` (pinned toolchain bins + `/usr/bin:/bin`), `HOME=<jobdir>`, `TMPDIR=<jobdir>`, and `MAUX_NOSTDIO` if requested — zero host credentials, SSH/API tokens, or unrelated repo paths are exposed.
5. **Resource bounds:**
   - Max total request: `256 KiB`; max files: `32`; max single source file: `64 KiB`.
   - Max executable size: `46,592 B` (`$B600`, maux flat BIN limit below `$BE00`).
   - Max compile time: `30 s` per job (hard context timeout + process kill).
   - Concurrency semaphore: bounded worker slots (default `4`).
   - Network binding: defaults to loopback `127.0.0.1` only.

---

## 5. Atomic Client Publication & Shared Filesystem Operation

### Client-Side Publication (`apps/maux/cc.c`)
1. Streams `RESP_BIN_CHUNK` blocks, decompresses any `zx02` block into a static `4 KiB` decode buffer (with full input/output/back-reference bounds checks matching Agent 2's `zx02b.s`), updates running IEEE `CRC-32` (and optional `SHA-256`), and writes to `<dest>.tmp`.
2. Verifies total decoded byte count == `raw_size` and computed `CRC-32` == `status.crc32` (and `SHA-256` when `--verify=sha256`). On any mismatch, unlinks `<dest>.tmp` and exits nonzero without touching `<dest>`.
3. Stamps `<dest>.tmp` via existing ProDOS `MLI_GETINFO` (`0xC4`) + `MLI_SETINFO` (`0xC3`) as `file_type = $06` (`BIN`), `aux_type = $0800`, `access = $C3`.
4. Atomically publishes via `unlink(<dest>)` + `rename(<dest>.tmp, <dest>)`.

### Shared-Filesystem Direct-Publish Mode (Future TNFS / VirtIO-65 / ZFS)
When the Linux host shares a development workspace with `maux` (e.g., over future VirtIO-65 block/fs, writable TNFS, or ZFS-backed export):
- `a2cc` accepts `-shared-root DIR`.
- A request specifying `shared_dir=<rel>` (validated strictly within `-shared-root`) instructs `a2cc` to atomically write the verified `BIN` (and `.a2meta.json` sidecar) directly into `<shared-root>/<shared_dir>/<out>` via temp-file + `os.Rename`, returning `shared_path` in `RESP_STATUS` and omitting wire binary chunks (`compress_used=0`, 0 `RESP_BIN_CHUNK` records) — eliminating wire transfer entirely while keeping the exact same protocol, cache, and security checks.
- Per Agent 2's storage rule (`docs/research/maux-services.md` §2.4), host-side writes MUST only target an unmounted/host-managed volume or atomic publish directory, never behind a live ProDOS volume's cached allocation bitmap.
