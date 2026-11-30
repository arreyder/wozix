# Networking for native maux programs: design notes (N9)

Status (2026-11-30): **a serial-gateway prototype works in MAME**;
nothing is verified on hardware, and no FujiNet has been used.

Implemented: `internal/netgw` + `cmd/a2netgw` (host gateway speaking the
FujiNet network-device command set and status codes, HTTP/HTTPS GET via
Go's net/http; unit-tested), `sdk/maux` `net.h` (net_open/status/read/
write/close over A2MON framing on a polled 6551), `nget` (native HTTP
client). Emu case `maux-net`: maux in MAME fetches a text page, saves a
3,000-byte binary byte-exact (16 frames) and reports a 404 as FujiNet
status 170, through MAME's SSC socket to the gateway. Protocol source:
fujinet-firmware 6912b45 (`lib/device/NDevice`, `iwmNetwork.cpp`,
`status_error_codes.h`) and fujinet-lib 7c2d960 (`bus/apple2`: SmartPort
CONTROL carries the aux bytes then the devicespec; STATUS 'S' returns
{avail lo, avail hi, connected, error}; READ/WRITE carry byte counts).

Prototype limits: the 6551 is polled with interrupts masked per
request/reply (scheduler stalls up to ~0.3 s), maux's own serial driver is
bypassed (on real hardware it would claim the SSC), one channel, GET only.
A SmartPort transport to a real FujiNet needs a maux SmartPort driver and
the hardware.

Earlier evaluation follows. What exists today: maux has no network stack
(its KNOWN-LIMITATIONS); A2osX networking runs in MAME over an emulated
Uthernet (E6/E16/E17); `internal/fujinet` drives a FujiNet's *web* API
(host slots, mounts) against a firmware-faithful fake, never a real unit.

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
| Linux host over the SSC (serial gateway) | everything (the host is the coprocessor) | a framed protocol like A2MON's on the SSC: `CONNECT url`, `SEND`, `RECV`, `CLOSE` | maux's SSC driver (emulator-qualified only), the A2MON framing already exists |
| Uthernet (CS8900A) / Uthernet II (W5100) with an on-6502 IP stack (IP65) | nothing beyond Ethernet framing (Uthernet II: TCP in silicon) | IP65 as a maux library | hardware we do not have; TLS impossible on the 6502 in practice |

## The SDK API (proposal)

```c
int net_open(const char *url, int mode);   /* fd; mode: NET_READ | NET_WRITE */
int net_status(int fd, struct net_status *); /* bytes waiting, connected, error */
/* read/write/close are the ordinary SDK calls on the fd */
```

Blocking by default; `net_status` gives the bytes waiting so a program can
poll instead of blocking. Errors map onto the SDK's errno (ECONNREFUSED,
ETIMEDOUT would be new codes). This matches what both the FujiNet N:
device and a serial gateway can provide, and it is a socket-*like* API,
not BSD sockets: no `select`, no listening sockets in the first version.

## Inbound SSH

A Linux gateway (OpenSSH with a forced command) authenticates the user and
then relays the session to a maux shell on the SSC: a `getty`-like maux
process reading the serial device as its console. The Apple IIe runs the
shell and every command; Linux only terminates SSH. maux already has a
serial driver (`/dev/ttya0`) and `tip`; a serial login process is the
missing piece.

## Verification plan

1. Protocol-level tests first: Go test doubles for the FujiNet N: device
   and the serial gateway, written from the firmware source / our own
   spec, driven by the same SDK code under MAME (the serial gateway works
   in MAME today over the emulated SSC's TCP socket).
2. Hardware: FujiNet + SoftSP (H7), SSC (H2).

Open questions: which FujiNet firmware revision the owner's unit runs;
whether SoftSP's SmartPort timing coexists with A2retroNET; maux
upstream's appetite for a network device (D1).
