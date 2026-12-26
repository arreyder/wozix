# maux system-call allocation and interface ownership

Status: **integration contract**, branch `integration/maux-system`,
2026-12-01. It governs every local maux patch in
`third_party/patches/maux/`. Changing an allocation requires updating
this file in the same commit as the patch.

## 1. Numbering

maux dispatches process calls through one linear table
(`src/kernel/kdisp.s`, bound `K_DISP_COUNT` in `inc/kdisp.equ`).
Numbers must stay contiguous: an unused number needs a stub entry that
returns `ERR_NOSYS`. File calls use the ProDOS MLI numbers (`$C0–$D1`)
and are not allocated here.

| Number | Name | Owner | Patch | State |
|---:|---|---|---|---|
| 1–26 | maux v1.0 process calls | upstream maux | — | stock |
| 27 | `SYS_POOL` | apple2-lab memory (architecture) | 0004 | emulator qualified |
| 28 | `SYS_NET` | networking (Agent 1) | 0005–0006 | emulator qualified |
| 29 | `SYS_KSTAT` | observability (Agent 3) | 0008 | implemented; 4 upstream checks fail (fix pending) |
| 30 | `SYS_POLL` | apple2-lab core (integration) | 0010 | emulator qualified (candidate) |
| 31 | `SYS_CUTOVER` | apple2-lab core (VFS) | 0023 | emulator qualified |
| 32 | `SYS_VSETATTR` | apple2-lab core (VFS) | 0024 | emulator qualified |
| 33 | `SYS_VRENAME` | apple2-lab core (VFS) | 0024 | emulator qualified |
| 34 | `SYS_VSTATFS` | apple2-lab core (VFS) | 0025 | emulator qualified |
| 35 | `SYS_VLINK` | apple2-lab core (VFS) | 0025 | emulator qualified |
| 36 | reserved in play images (direct kernel patch 0006 assigns `SYS_CRED` there, A2-893) | apple2-lab core | direct 0006 | play images: `ERR_NOSYS` stub entry |
| 37 | `SYS_XUNLINK` | apple2-lab core (VFS) | 0047 | implemented (A2-3523/A2-3535); atomic type-constrained DESTROY, parm `[mode, pathname_lo, pathname_hi]`, mode FILE refuses directories (`ERR_ISDIR $ED`), mode DIR refuses non-directories (`ERR_NOTDIR $EC`); both codes are the existing VFS gap codes `osmaperrno` already maps, so no new errno allocation; play images run a CSEG body behind a flat NOSYS guard trampoline which, after cutover, sends FILE to `VFS_UNLINK` and DIR to `VFS_RMDIR` (A2-3705); direct images tag the DESTROY count with $80 and take the unlink path, and `pdos.c` / tmpfs check the type on the node they remove (direct kernel patch 0059, A2-3692); any other mode, including `$81`/`$82`, is `EINVAL` before tagging, SDK degrades to a fail-closed GET_FILE_INFO guard + DESTROY only where the syscall is absent |
| 38–39 | networking: sockets, readiness, link control | Agent 1 | — | **reserved** |
| 40–47 | devices and drivers: `SYS_DEVCTL`, buffered devices, timers | integration/architecture | — | **reserved** |
| 48–55 | userland support (environment, terminal, process info beyond KSTAT) | Agent 3 | — | **reserved** |
| 56–63 | experiments; must not ship in a merged image | anyone | — | — |

**Allocation rules:**
- Within your range, take the lowest free number.
- When a call lands, extend `K_DISP_COUNT` to it and fill any gap below
  with `ERR_NOSYS` stubs.
- Never renumber a merged call. Retire it with a stub.

Multiplexed calls (one number with an op byte, as `SYS_POOL`,
`SYS_NET` and `SYS_KSTAT` do) are preferred for families of related
operations: one dispatch entry costs 2 bytes of kernel table.

`SYS_NET` ops 11-15 (A2-3525, quota-aware listeners; see
`os/maux/direct/drv/sock-abi.md`): 11 `NETOP_LISTEN_Q`, 12
`NETOP_ACCEPT_NOARM`, 13 `NETOP_ARM`, 14 `NETOP_DISARM`, 15 `NETOP_QUOTA`.

`PD_GETDENTS` (`0xDC`, gh#33) is a command of the ProDOS-compatibility
layer (`os/maux/direct/pdos.h`, served by Bank 59, or by Bank 58 for
tmpfs), not a numbered process syscall: userland reaches it as MLI
`$DC` through `PRC_GETDENTS` (kernel patch 0048), which translates the
caller's fd to its ProDOS refnum without a mark acquire, and the SDK
reader (`sdk/maux/common/dir.c`) falls back to legacy directory blocks
where `$DC` is unwired. A read error returns `E_IO`, never end of
directory, and a failure in the pd layer leaves the descriptor's
cursor where it was; an invalid user destination pointer, however,
is detected only at copy-out after the batch was fetched, so that
failure may advance the cursor. The requested length is capped at
512 only when it exceeds 512; smaller requests (including 0) pass
through unchanged, so the kernel never copies more than requested.

## 2. One definition

Numbers are currently written in several places:
- `inc/sc.proc.equ` (kernel);
- `sdk/maux/common/internal.h`, `sdk/maux/llvm-mos/rw.c` (`SYS_EXIT`);
- `sdk/maux/common/posixproc.c` (a literal `2`).

Rule for new calls:
- the kernel's `inc/sc.proc.equ` is the single source;
- the SDK uses names from `sdk/maux/common/internal.h` only, and that
  header must be checked against `sc.proc.equ` by a test.

The integration gate adds that check (`scripts/check-syscall-registry.py`):
it fails if any `SYS_*` number in the SDK disagrees with the patched
kernel, or if the kernel defines a call this table doesn't list.

## 3. Patch series ownership and order

| Patch | Subject | Owner |
|---|---|---|
| 0001–0003 | probed bank free list, process limits | architecture (memory) |
| 0004 | `SYS_POOL` | architecture (memory) |
| 0005–0007 | SSC interrupt receive, `SYS_NET`, lock handoff, wake at syscall exit | Agent 1 |
| 0008 | `SYS_KSTAT` | Agent 3 |
| 0009+ | next accepted patch in merge order | per owner |

**Rules:**
- A patch is numbered when it **merges into the integration branch**,
  not when it is written. Draft patches use a branch-local name
  (`draft-<topic>.patch`), so two agents never both create a 0009.
- A patch merges only when `os/maux/build.sh check-patched` on the
  resulting stack reports the four documented stock failures and nothing
  else, and the integration gate passes.
- Kernel storage added by a patch is recorded in maux's ledger in the
  same patch (`check-kledger`).

## 4. Shared interfaces and owners

| Interface | Owner | Consumers | Contract |
|---|---|---|---|
| Packet core ABI (`net_reset`, `net_input`, `net_tick`, 576-byte workspace) | Agent 1 | `netd` | [native-packet-adapter.md](native-packet-adapter.md) |
| Native networking service interfaces (packet I/O, time, wakeup, cleanup) | integration | Agent 1, kernel | [native-net-interfaces.md](native-net-interfaces.md) |
| Buffered device abstraction | integration | SSC, Uthernet, A2Pico | [native-net-interfaces.md](native-net-interfaces.md) §2 |
| `net.h` application API | Agent 1 (protocol), Agent 3 (SDK packaging) | `anc`, `nget`, `netstat` | [networking.md](networking.md) |
| `SYS_KSTAT` record layouts | Agent 3 | `top`, `vmstat`, `free`, `ups`, `iostat`, `netstat` | `sdk/maux/include/kstat.h`; append fields only, never move them |
| Language Card overlay runtime (`crt0-lc.S`, `link-lc.ld`) | Agent 3 | `msh`, `awk` | `$D000–$FEFF` only; reload after `fork` |
| SSC ownership | Agent 1 | A2MON, `/dev/ttya0`, gateway, future `netd` | exclusive modes ([networking.md](networking.md)) |
| maux ZP slices, KBSS, annex layout | whoever adds storage, recorded in KLEDGER | kernel | maux `check-kledger` |
| Emulator cases and gate stages | integration | everyone | [integration/gate.md](../integration/gate.md) |
