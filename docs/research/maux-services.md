# Networking, storage and development services under maux (2026-12-01)

This document places three areas in the maux architecture: networking,
which Agent 1 owns; storage; and remote development. It proposes
interfaces and names risks; it implements none of them. Evidence labels
follow [maux-architecture.md](maux-architecture.md).

## 1. Networking

### Today

There are two independent stacks:
- **Offloaded sockets.** maux patch 0005 plus the SDK's `net.h`
  speaks framed requests to the Linux gateway (`a2netgw`), which owns
  TCP, HTTP and TLS. It gives one connection per process, not an fd.
  In MAME it measured 10–58 B/s, with a one-byte echo p95 of
  851–882 ms [D].
- **Native IPv4/TCP (Agent 1).** It runs inside the diskless A2MON on
  the NMOS machine. It is physically qualified for ICMP, UDP, both TCP
  open directions, two connections and HTTP/1.0 [P]. It is written in
  ca65 with its own zero page and a single 576-byte staged datagram.

### Proposed shape under maux

```
  application ── socket fd (kernel file kind: read/write/poll/close)
                    │
          ┌─────────┴──────────┐
   native backend          offload backend
   netd process            gateway / FujiNet N: / W5100 sockets
   (Agent 1's TCP/IP)      (same socket semantics)
          │
   link driver: SSC point-to-point | Ethernet raw (CS8900A, W5100 MACRAW, VirtIO-65)
          │
   optional RFC 1144 header compression (point-to-point links only)
```

**1. Socket as a kernel file kind.**
- Per-open connection identity, reference counts across `dup` and
  `fork`, and final-close notification. networking.md already names
  these as preconditions.
- `poll`/readiness on these fds is required for interactive programs
  (telnet, a login server).

**2. Native TCP/IP as a process, not kernel code.** The kernel's flat
main-memory image is already at its ceiling: 0008 had to drop an I/O
buffer to fit 1 KiB [S]. A `netd` process in its own bank has 46 KiB
for the stack, connection tables and buffers. It reaches packet
buffers in pool banks through `SYS_POOL`. It can be built with the
maux cc65/ca65 SDK, **which is the dialect Agent 1's code is written
in**: porting it into the merlin32 kernel would mean a rewrite.
Applications reach `netd` through the socket file kind.

**3. Copy costs.**
- **Kernel ↔ netd ↔ application:** each crossing is a bank-to-bank
  copy at about 39 cycles per byte [D]. A received byte crosses
  twice: device to `netd` (12–15 cycles per byte over a FIFO device
  [M], or polled serial) and `netd` to the application (39). Budget
  about 60–80 cycles per payload byte, before TCP checksums.
- **The alternative,** the stack linked into each application, saves
  one copy but can't share connections or a link between processes.
  It's acceptable for a single-user demo, not for "multiple
  simultaneous remote logins".

**4. Timers and retransmission:** `netd` sleeps with `SYS_SLPUNTIL` and
wakes on its link channel. Retransmission granularity is one tick
(16.7 ms), adequate for serial and LAN round trips.

**5. Link interface:** a small character-driver shape:
- `send(frame)`, `recv(frame)` and `mtu`;
- `type` is Ethernet or point-to-point;
- counters: frames, errors, overruns.

The same TCP/IP code then runs over the SSC, an A2Pico channel or
Uthernet raw frames.

**6. RFC 1144** belongs in the point-to-point link driver, below IP and
above framing. The prototype (`internal/vjhc`) and its integration
proposal are in [vj-header-compression.md](vj-header-compression.md).
It stays separate from TCP and from payload compression.

**7. Resource accounting:**
- per-socket buffer bytes;
- retransmissions;
- connection states.

Export them through the same statistics call (`SYS_KSTAT` or a `netd`
query) so `netstat` reads measured values.

**8. Cleanup:** process exit closes its sockets. The kernel notifies
`netd`, which aborts or lingers per TCP rules. A device reset completes
all link requests with an error (VirtIO-65 rule 1), and `netd` turns
that into connection resets.

### Risks for Agent 1 (no change to its code proposed)

| Risk | Detail |
|---|---|
| Receive buffering | Under maux, interrupt service is late by more than a 9600 character for 9.2% of arrivals [M]. Native TCP over the bare 6551 under maux will lose bytes unless paced per byte (slow) or the link device buffers |
| Zero page and assembler dialect | The A2MON stack's ZP layout (`$06–$1F`, shared pointers by contract) doesn't carry into maux, where process ZP is private and liba owns `$E0–$FF`. Rebuild as an SDK program with its own ZP declarations |
| Memory model | A single 576-byte staged datagram and one segment per connection suit A2MON; multiple logins need per-connection buffers. Size them from pool banks |
| Syscall numbers | Both agents extend maux's one linear dispatch table (0008 took call 29). Reserve number ranges per workstream before more calls land |
| Two socket APIs | `net.h` (offload) and a future native API should converge on the socket file kind, so `telnet`/`curl` are written once |

## 2. Storage

**Today.**
- **Filesystem:** ProDOS 8 is the filesystem: 32 MB volumes, 64-char
  paths, no permissions. One MLI call runs at a time, machine-wide
  [S][D].
- **Mounts:** loop images mount as ProDOS drivers.
- **Volumes:** a second SmartPort unit had no driver under the vendored
  ProDOS 2.5 [D].
- **Cost:** a 512-byte read into a process costs 64–76 cycles per byte
  end to end [D].

**Recommendations:**

1. **Keep ProDOS as the on-disk format and the MLI as the filesystem
   for now.** Add new storage as **ProDOS-shaped block units**:
   - VirtIO-65 block over a card or serial;
   - FujiNet SmartPort;
   - a host-backed volume over TNFS or the gateway.

   Every maux tool then works unchanged.
2. **Block cache:** maux left "above or below the MLI" open [D]. Below
   the MLI (a block cache in pool banks) helps every program and fits
   the ProDOS-driver seam. Above the MLI (file cache) needs no driver
   work. Measure first: the sticky executable cache already removes
   most repeated program loads.
3. **Compressed executables:** ZX02 decode costs 59 cycles per output
   byte (100 with CRC) [P]. Loading from A2retroNET already costs about
   64–76 cycles per byte, so compressed executables only pay on slower
   storage (floppy, serial) or for distribution size.
4. **Peripheral-side storage work**, for example a card downloading
   to its SD card. Allowed only on a volume maux has not mounted, or by
   publishing an immutable new file and announcing it through the
   device's completion queue. Never write behind ProDOS's cached
   bitmaps.
5. **Future storage ideas** (checksums, copy-on-write, snapshots,
   rollback, ZFS-backed storage) start **host side**. A Linux ZFS
   dataset behind TNFS or a VirtIO-65 block service gives checksums and
   snapshots without touching the 6502. A native ZFS-inspired format
   is a long-term research item; block checksums and atomic
   publication can be prototyped in the host service first.

BurgerDisk was not reviewed in this pass; it remains a reference for a
SmartPort device with caching.

## 3. Remote compilation and development services

The kernel needs nothing specific. A compile service is an ordinary
network service used by an ordinary maux program:

```
maux# cc hello.c -o hello
  cc (maux program) ── socket or VirtIO-65 V1 channel ── compile service (Linux)
     1. submit: job id, toolchain id (cc65 2fa92f9 / LLVM-MOS v23.4.0 + SDK hash),
        source bundle (content hashes; only unknown blobs uploaded), flags
     2. stream: diagnostics as they appear (cancellable: CANCEL by job id)
     3. fetch: artifact by content hash + build id + symbol map
     4. install: write to a temp name, verify hash, rename (atomic publish)
```

- **Isolation:** one container per job, no network, a fixed
  allowlist of compilers and flags, no shell. The service never
  executes user-supplied commands.
- **Caching:** content-addressed on (toolchain id, SDK hash, flags,
  source hashes), so repeated builds return the cached artifact.
- **Deltas:** a dictionary-ZX02 delta against the installed build is
  2–5x smaller than full ZX02 [P]. Only with the exact base identified
  by hash and confirmed on the Apple (compression study, delta
  requirements).
- **Symbols and profiling:** the build id links the binary to its map
  file on the host, so the existing profiler and future remote
  profiling resolve symbols without storing them on the Apple.
- **Native alternatives** (`nas` exists; a native C compiler doesn't)
  stay long-term.
