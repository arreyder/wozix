# Networking for native maux programs: design notes (N9)

The Apple runs the shell and applications. The Linux host handles TCP,
HTTP and TLS. The local maux play kernel (patch 0005) detects the SSC and
adds `SYS_NET` (28) and interrupt-driven receive into `/dev/ttya0`.
The SDK takes the kernel's line lock for each serial exchange, sends in
user mode and sleeps while waiting for input. Remote work runs on the
host asynchronously, and each SDK process can hold one connection. The
kernel releases a dead process's line lock. The gateway closes its old
connections when the PID next sends HELLO, when they go idle, or when
the whole serial session disconnects. The SSC interrupt switch must be on.
Reserve the serial card for the gateway while using this transport.

## Serial protocol v2

A frame is `$7E`, escaped body, `$7E`. The body starts with bytes
`version<<4 | service, pid, sequence, command, connection, epoch`, then
up to 192 payload bytes and CRC-16/CCITT-FALSE (high byte first). Version
2 uses network service 1. Replies set bit 7 of the command and start the
payload with a FujiNet status code. An epoch change invalidates open
connections. A retransmission of the last request for a given PID
replays its saved reply. It does not repeat a remote read or write.

Escape `$7E`, `$7D`, `$11`, `$13`, and `$16` by sending `$7D` followed by
the original byte XOR `$20`. Unescaped `$11` and `$13` are XON and XOFF.
The Apple grants each reply byte by sending a raw `$16`, beginning after
the request and continuing as it drains the receive ring. This keeps at
most one byte in flight even while a maux kernel operation delays IRQ
service. New requests discard any unsent part of the preceding reply.
Each native exchange has a tick deadline and bounded retries.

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
checks the exact address that it dials and verifies TLS certificates
against system or explicitly provided roots (`-ca`). The serial listener
has no authentication. Keep the listener local and dedicate it to one
Apple session. Protocol-level tests use local HTTP/TLS and TCP fixtures.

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
| Linux host over the SSC (serial gateway) | TCP, HTTP and TLS | `net.h` sends v2 frames over the SSC | maux patch 0005 and a local `a2netgw` listener |
| Uthernet (CS8900A) / Uthernet II (W5100) with an on-6502 IP stack (IP65) | nothing beyond Ethernet framing (Uthernet II: TCP in silicon) | IP65 as a maux library | hardware we do not have; TLS impossible on the 6502 in practice |

## Current SDK API

```c
int net_open(const char *devicespec);
int net_status(struct net_status *status);
int net_read(void *buf, unsigned n);
int net_write(const void *buf, unsigned n);
int net_close(void);
```

The calls act on the process's current connection. `net_open` returns 0
on success and waits for the gateway to report a connection or HTTP
result. `net_status` reports buffered bytes, connection state and error
status. `net_read` can wait and returns 0 at EOF. TCP writes can accept
fewer bytes than requested. A failed call returns −1 and sets `errno`.
`net_error()` reports an available FujiNet status code. A future SDK
revision can introduce multiple connections per process and integrate them
with maux file descriptors. [Header](../../sdk/maux/include/net.h)

## Inbound SSH

A Linux gateway (OpenSSH with a forced command) authenticates the user and
then relays the session to a maux shell on the SSC: a `getty`-like maux
process reading the serial device as its console. The Apple IIe runs the
shell and every command; Linux only terminates SSH. maux already has a
serial driver (`/dev/ttya0`) and `tip`; a serial login process is the
missing piece.

## Verification and remaining work

- Go tests cover framing, flow control, replay, destination policy, HTTP,
  TLS verification, generic TCP and gateway restart. [Gateway tests](../../internal/netgw/gateway_test.go)
- MAME 0.285 verifies HTTP, HTTPS with a trusted test certificate, 404
  mapping and two simultaneous requests from native processes. The SSC
  test fixture supplies a discovery signature. [Current results](../HANDOFF.md#regression-results)
- Native generic TCP, cancellation and gateway outage recovery still
  need MAME coverage. The real 6551 (H2) and FujiNet over SoftSP (H7)
  still need hardware verification. [Backlog](../BACKLOG.md)

Open questions: which FujiNet firmware revision the owner's unit runs;
whether SoftSP's SmartPort timing coexists with A2retroNET; maux
upstream's appetite for a network device (D1).
