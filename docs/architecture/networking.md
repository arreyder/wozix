# Networking for native maux programs: design notes (N9)

The Apple runs the shell and applications. The Linux host handles TCP,
HTTP and TLS. The local maux play kernel (patches 0005–0006) detects the SSC and
adds `SYS_NET` (28) and interrupt-driven receive into `/dev/ttya0`.
The SDK takes the kernel's line lock for each serial exchange, sends in
user mode and sleeps while waiting for input. Remote work runs on the
host asynchronously, and each SDK process can hold one connection. The
kernel hands the line to waiting PIDs round-robin and releases their
reservations on cancellation or reap. The gateway closes abandoned
connections when the PID next sends HELLO, on the idle deadline, or when
the whole serial session disconnects. The SSC interrupt switch must be on.
Reserve the serial card for the gateway while using this transport.

## Serial protocol v3

A frame is `$7E`, escaped body, `$7E`. The body starts with bytes
`version<<4 | service, pid, sequence (LE16), command, connection, epoch (LE32)`, then
up to 192 payload bytes and CRC-16/CCITT-FALSE (high byte first). Version
3 uses network service 1. Replies set bit 7 of the command and start the
payload with a FujiNet status code. Every gateway instance chooses a
random nonzero epoch. The SDK checks the reply generation, sequence,
PID, command and connection. A session-reset error invalidates the old
connection. The next open sends HELLO and obtains the new generation.
An exact retransmission of the last request for a PID receives the
original reply. Reusing that sequence with changed request data fails.
Rebuild the Apple client and the gateway together when moving from v2.

Escape `$7E`, `$7D`, `$11`, `$13`, and `$16` by sending `$7D` followed by
the original byte XOR `$20`. Unescaped `$11` and `$13` are XON and XOFF.
The Apple grants each reply byte by sending a raw `$16`, beginning after
the request and continuing as it drains the receive ring. This keeps at
most one byte in flight even while a maux kernel operation delays IRQ
service. New requests discard any unsent part of the preceding reply.
The client uses a three-second emulated reply gap and a longer total
frame deadline to allow for scheduler contention. Each exchange retries
at most once. Cancellation closes the connection when the gateway is
reachable and clears the SDK session so the next open reaps any orphan
from that PID. A crashed gateway closes its remote TCP sockets when the
host OS tears down the process. A serial bridge that survives worker
replacement can keep the Apple attached throughout the outage.

`HELLO` negotiates the version and gateway capabilities. `OPEN`,
`STATUS`, `READ`, `WRITE`, `CLOSE`, `POLL` and `SHUTDOWN` use per-process
connection IDs. The SDK currently exposes one connection per process
through `net.h`, with ordinary maux file descriptors reserved for local
files and devices. The host supports HTTP(S) GET and allowlisted TCP
streams. `nget -o FILE` writes byte-exact output, and `-v` reports frame
counts and the kernel's cumulative SSC interrupt, overrun and drop counts.

`a2netgw` listens on loopback by default and requires destination allow
rules (`-allow` or `-config`). Hostname rules require a public resolved
address, and private destinations need an explicit CIDR rule. The gateway
checks each resolved address against the policy and dials a numeric
address from that set. DNS resolution and dialing share a deadline. TLS
verification uses the requested hostname and system or configured trust
roots (`-ca`). Every redirect goes through the policy and HTTPS-to-HTTP
redirects fail. The gateway ignores environment proxies. The serial
listener has no authentication. Keep it local and dedicate it to one
Apple session. `-serial DEVICE` opens a 9600 8N1 serial link and `-stdio`
serves a byte stream owned by an external bridge or supervisor.

The command semantics follow FujiNet's network device (fujinet-firmware
6912b45, `lib/device/NDevice`, `iwmNetwork.cpp`, `status_error_codes.h`).
A SmartPort implementation can map the SDK operations onto that device.
It still needs a maux SmartPort driver and physical FujiNet validation.

## Principle

The 65C02 runs the shell and the programs; a coprocessor does what the
6502 cannot do in useful time: TLS, SSH key exchange and ciphers, DNS,
TCP retransmission. Native commands (`curl`, `ssh`, `wget`, `scp`) are
thin maux programs that talk to that coprocessor through one small SDK
API, so they are the same code whichever transport is present.

## Candidate transports

| transport | what offloads | how maux would reach it | needs |
|---|---|---|---|
| FujiNet "N:" network device (SmartPort, via A2Pico SoftSP) | TCP/UDP/HTTP(S)/TNFS/FTP/SSH in the ESP32 firmware, addressed by URL (`N:HTTPS://host/path`) | a maux kernel SmartPort driver exposing an N: unit as a device fd (`/dev/n1`), plus control calls for open/status/close | the FujiNet + SoftSP; reading the firmware's network protocol spec at a pinned commit before designing the wire format; a test double mirroring that spec |
| Linux host over the SSC (serial gateway) | TCP, HTTP and TLS | `net.h` sends v3 frames over the SSC | local maux play image with patches 0005–0006 and `a2netgw` |
| Uthernet (CS8900A) / Uthernet II (W5100) with an on-6502 IP stack (IP65) | nothing beyond Ethernet framing (Uthernet II: TCP in silicon) | IP65 as a maux library | hardware we do not have; TLS impossible on the 6502 in practice |

## Current SDK API

```c
int net_open(const char *devicespec);
int net_status(struct net_status *status);
int net_read(void *buf, unsigned n);
int net_write(const void *buf, unsigned n);
int net_poll(void);
int net_shutdown_write(void);
int net_cancel(void);
int net_close(void);
```

The calls act on the process's current connection. `net_open` returns 0
on success and waits for the gateway to report a connection or HTTP
result. `net_status` reports buffered bytes, connection state and error
status. `net_read` can wait and returns 0 at EOF. TCP writes can accept
fewer bytes than requested and return 0 when the transmit queue is full.
`net_poll` reports readiness, receive EOF, remote failure and completion
of the local FIN. `net_shutdown_write` requests a FIN after the queue
drains. TCP receive EOF leaves the transmit direction usable. A failed
call returns −1 and sets `errno`. `net_error()` reports the available
FujiNet status code. `net_set_timeout()` controls connect and read
progress deadlines in ticks. A caught signal interrupts the operation
and runs its handler after serial cleanup.
 [Header](../../sdk/maux/include/net.h)

`anc [-v] [-t seconds] tcp://host:port input output` transfers bytes in both
directions using files. It interleaves partial sends and receives until
the remote EOF and local FIN, preserves bytes already received on error,
and prints tick and IRQ counters with `-v`. Interactive input will need
a readiness primitive for the native terminal. The SDK's implicit handle
remains separate from `dup`, `fork`, and the kernel descriptor table. A
future kernel file kind would need per-open connection identity, reference
counts across descriptor duplication and fork, and final-close notification.
Use the current SDK calls while those semantics stay open.

## SSC ownership and multiplexing

The networking IRQ and serial credits assume one protocol owner on the SSC.
`tip` and a login shell on `/dev/ttya0` use an unframed byte stream, and
A2MON uses its own management framing and is deployed under ProDOS. Those
modes each need exclusive access today, including `apple2_*` calls backed by
the SSC. Gateway diagnostics can use host logs during network operation.
Independent video capture and emulator debugger endpoints use separate paths.

The v3 service nibble offers a small extension point for future packetized
diagnostics. Keep an indivisible serial exchange and schedule each service
between exchanges. Short, low-volume diagnostic replies are a better first
test than mixing raw shell text or a second frame decoder into the UART.
Management response time during bulk transfers remains unmeasured and
would depend on reply length and scheduler delay. Use a separate interface
or switch modes for work that requires predictable management response.

## Inbound SSH

A Linux gateway (OpenSSH with a forced command) authenticates the user and
then relays the session to a maux shell on the SSC: a `getty`-like maux
process reading the serial device as its console. The Apple IIe runs the
shell and every command; Linux only terminates SSH. maux already has a
serial driver (`/dev/ttya0`) and `tip`; a serial login process is the
missing piece.

## Outbound SSH preparation

An outbound native SSH client can reuse the SDK's stream and lifecycle
model. Keep SSH negotiation, encryption, known hosts and authentication
entirely inside a host-owned worker. Select a named host profile with a
fixed user, allowlisted endpoint and pinned host key. For an OpenSSH worker,
use strict host-key checking with a dedicated known-hosts file, disable
forwarding, and keep identities or the dedicated agent under the host
operator's control. Native programs would send terminal bytes and approved
session controls. They need no access to host keys, agent sockets or key
material. [OpenSSH client options](https://man.openbsd.org/ssh_config)

An interactive worker needs a PTY and a compact control for rows/columns
changes. Raw or cooked input, local echo, and CR/LF conversion belong in
the terminal adapter. Map user EOF to channel EOF and keep reading through
remote exit. For interrupt and suspend, define when the Apple sends a
terminal control byte, a channel signal, or cancels the connection. Test
flow control and PTY modes before extending the service. RFC 4254 specifies
the PTY, window-change, EOF, signal and exit-status messages.
[SSH connection protocol](https://www.rfc-editor.org/rfc/rfc4254.html)

## Verification and remaining work

- The SDK uses one reply credit by default, including under contention.
  It bounds later reads once an SSC lock wait reaches four seconds, so
  long paced replies leave more frequent scheduling opportunities for
  other owners. Wider reply bursts are experimental. The benchmark's
  four-credit run recorded overruns in MAME.
  [Performance investigation](../research/native-net-performance.md)
- Go tests cover framing, flow control, replay, destination policy, HTTP,
  TLS verification, generic TCP and gateway restart. [Gateway tests](../../internal/netgw/gateway_test.go)
- MAME 0.285 cases exercise HTTP, HTTPS, two-way binary TCP, cancellation
  and actual gateway-process replacement over an emulated SSC connection.
  The fixture supplies only the discovery signature. The real 6551 (H2)
  and FujiNet over SoftSP (H7) still need qualification.
  [Current results](../HANDOFF.md#regression-results)

Open questions: which FujiNet firmware revision the owner's unit runs;
whether SoftSP's SmartPort timing coexists with A2retroNET; maux
upstream's appetite for a network device (D1).
