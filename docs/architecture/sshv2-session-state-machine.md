# SSHv2 session state machine — host side (A2-2198)

Stage-1 bench-a gateway, host side. This note documents the explicit
session/connection state machine added in `tools/sshv2_session.py` and
how it composes with the components that already existed. It does not
replace `docs/architecture/sshv2-bench-a-stage1-gateway.md` (path and
mock qualification) or `docs/architecture/a2sshgw-stage1.md`
(ForceCommand behaviour); it fills the gap between them: neither
documented a state machine, and no code modelled the session
lifecycle (service request → auth → channel → data → EOF/close).

## Path (unchanged)

```
ssh -t wozix@apple2e
  -> OpenSSH on bench-a            (SSHv2 termination, key-only)
  -> ForceCommand tools/a2sshgw.py   (byte pump; single-session flock)
  -> private link 10.42.0.1 -> 10.42.0.2:23 (W5100, one port-23 socket)
  -> Wozix inetd / login
```

`tools/sshv2_session.py` is a HOST test oracle / Stage-2 scaffold for
the cleartext session layer. In production OpenSSH terminates SSHv2;
this module never sees encrypted traffic, keys, or credentials.

## Components (reused, not reimplemented)

| File | Role |
|---|---|
| `tools/bench-a-ssh-gateway.py` (A2-2171) | Wire oracle: banners, packet framing, name-lists, KEXINIT |
| `tools/a2sshgw.py` (A2-2034) | `Telnet` IAC decoder, `encode_client` / `encode_guest` NVT CRLF codecs, `graceful_close` exit semantics |
| `tools/sshv2_session.py` (A2-2198; hardened A2-2432) | Session state machine, channel-ID `ChannelMux` + windows, message parsers/encoders, `FramedSession`, `SessionBridge`, `FakeSerialTransport`, `LoopbackTransport` |
| `tools/sshv2_session_vectors.json` (new) | Known-good / known-bad vectors, independently encoded |
| `tools/test-sshv2-session.py` (new) | 11 unittest cases: vectors, replies, bridge over fake-serial and `socketpair` |

## State machine

States: `INIT → BANNERED → KEX → SERVICE → AUTH → CHANNEL → SESSION
→ DRAINING → CLOSED`, plus terminal `FAILED` on any illegal
transition or malformed payload.

| State | Message | Reply / effect |
|---|---|---|
| INIT | banner `SSH-2.0-*` | → BANNERED |
| BANNERED | KEXINIT (20) | → KEX (cookie validated; algorithm fields opaque) |
| KEX | SERVICE_REQUEST (5) `ssh-userauth` | SERVICE_ACCEPT (6) → SERVICE |
| SERVICE | USERAUTH_REQUEST (50) | method in allow-list → USERAUTH_SUCCESS (60) → AUTH; else USERAUTH_FAILURE (51), stay in SERVICE |
| AUTH | CHANNEL_OPEN (90) `session` | CHANNEL_OPEN_CONFIRMATION (91) → CHANNEL; other type → CHANNEL_OPEN_FAILURE (92), stay in AUTH |
| CHANNEL | CHANNEL_REQUEST (98) pty-req/shell/exec | boolean reply (want_reply) → SESSION; other request → failure reply, stay |
| SESSION | CHANNEL_DATA (94) | recorded on `last_data`, no reply; bounded by local max packet + receive window |
| SESSION / DRAINING / CHANNEL | CHANNEL_WINDOW_ADJUST (93) `MSG_CHANNEL_WINDOW_ADJUST` | update peer send window; rejection on overflow/unknown channel |
| SESSION | CHANNEL_EOF (96) | → DRAINING |
| SESSION / DRAINING / CHANNEL | CHANNEL_CLOSE (97) | → CLOSED |
| any non-terminal | DISCONNECT (1) | → CLOSED |
| SERVICE..SESSION | GLOBAL_REQUEST (80) | GLOBAL_REQUEST_FAILURE (82) if want_reply; no state change |

Anything else — data before a channel, auth before service, unknown
message numbers, truncated strings, trailing bytes — raises
`SessionError` and moves the session to `FAILED`. Parsers are strict:
string lengths are bounded, booleans must be 0/1, and payloads must
not have trailing bytes except where the protocol leaves opaque
method-specific / channel-open extra data. Encoders enforce the same
uint32/boolean/US-ASCII/65535-byte bounds and raise `SessionError` on
invalid types or lengths instead of leaking `struct`/`Unicode` errors.
`feed_banner()` requires printable US-ASCII `SSH-2.0-<softwareversion>`
with a non-empty softwareversion (no hyphen), optional printable comment,
and at most 255 bytes including CRLF.

## Bridge

`SessionBridge` pumps channel data through the reused `a2sshgw`
codecs: client bytes → `encode_client` (CR/LF → NVT `CR LF`, `0xFF`
escaped as `IAC IAC`) → guest; guest bytes → `Telnet.decode` (IAC
negotiation answered once, subnegotiations swallowed) →
`encode_guest` (lone LF → `CR LF`) → channel data. `close_session()`
sends `exit\r\n` and half-closes, mirroring `a2sshgw.graceful_close`.

Guest transports are HOST-only by construction:

- `FakeSerialTransport` — in-memory byte queues (`peer_write` /
  `peer_rx` / `peer_close`); no device is opened.
- `LoopbackTransport` — a `socketpair`; no listener, no network.

## Hardening (A2-2432)

Bounded HOST-only protocol/framing/session-mux hardening in
`tools/sshv2_session.py` and `tools/bench-a-ssh-gateway.py`:

- **Channel-ID mux (`ChannelMux`, `ChannelState`):** incoming messages must
  address our `local_channel_id`; confirmations/data use the peer's
  `remote_id`. `MAX_CHANNELS = 1` for the Stage-1 single console; duplicate
  remote IDs, unknown/closed channel IDs, and channel-limit overflow fail
  closed before state mutation. Channel opens validate RFC 4254 section 5.1
  `MIN_CHANNEL_PACKET_SIZE = 32768` through the oracle cap
  `MAX_CHANNEL_PACKET_SIZE = 65535`.
- **Flow control:** each channel tracks independent send/receive windows and
  packet limits. Inbound `CHANNEL_DATA` must fit the local max packet and
  remaining receive window; outbound `Session.send_channel_data()` and
  `SessionBridge.pump_guest()` enforce the peer max packet and send window.
  `MSG_CHANNEL_WINDOW_ADJUST` (93) adds `bytes_to_add` without uint32
  overflow; malformed/truncated/trailing payloads are rejected. Bridge
  client/guest pumping is state-checked (SESSION/DRAINING only) and bounded.
- **Framed-wire adapter (`FramedSession`):** composes the wire oracle's
  `BannerReader`/`PacketReader` with `Session`, accepting arbitrary raw chunks
  (fragmented or coalesced banner + cleartext packets) and returning
  deterministic framed reply packets. `MAX_CHUNK_BYTES` caps one feed chunk
  and `MAX_PACKETS_PER_FEED = 64` caps one packet batch; `PacketReader`
  pre-scans complete frames before consuming any bytes, so malformed length,
  over-limit batch or chunk errors fail closed without partial dispatch or
  reply and leave the session `FAILED` (sticky).
- **Tests:** `tools/test-bench-a-session-mux.py` (13 deterministic in-memory
  cases, wired into `scripts/test-trunk-ci.sh --host-only` and
  `tools/Makefile`) covers mux IDs/limits, routing, windows, window-adjust
  overflow, bridge bounds and framed-session fragmentation/atomicity.

## Hardening (A2-2462)

- **Allow-list validation:** `Session(allowed_methods=...,
  allowed_channel_types=..., allowed_requests=...)` requires explicit
  sequences of non-empty visible-ASCII names; strings/bytes are rejected
  instead of being split into characters, and commas, controls and non-ASCII
  characters fail closed. Empty tuples remain valid deny-all policy.
  `encode_userauth_failure()` applies the same name validation.
- **Userauth service:** a `USERAUTH_REQUEST` must name service
  `ssh-connection`; any other service moves the session to terminal `FAILED`
  before username/auth state is recorded. Method-specific key data remains
  opaque bytes and is never parsed as a key.
- **PTY framing tests:** `pty-req` request payloads (terminal string, four
  uint32 fields, opaque modes string) round-trip through the cleartext wire
  oracle and `Session`/`FramedSession`; want_reply true/false, denied and
  unknown requests, malformed/wrong-channel frames and post-close feed all
  fail closed. Pure-HOST regressions live in
  `tools/test-bench-a-gateway-regressions.py`.

## Vectors

`tools/sshv2_session_vectors.json` holds one known-good sequence
(banner → KEXINIT → service → auth → channel open → pty-req → data →
EOF → close, with the expected state after each step) and eight
known-bad cases (data before channel, auth before service, unknown
message, truncated string, channel open before auth, bad banner,
empty payload, trailing bytes). Payloads were encoded independently
with `struct` in a throwaway generator, not with the module under
test, so the vectors are not circular.

## Guardrails / limits

- No cryptography, key exchange, encryption, MAC, listening socket,
  or credential handling. Accepting a KEXINIT or a userauth method
  name does not implement or negotiate it.
- Single `session` channel, single session — matching the W5100's
  one port-23 socket and `a2sshgw`'s flock.
- HOST-only qualification: fake-serial and `socketpair` transports,
  plus the existing loopback mock gates. Live //e / bench-a sshd
  exercise remains Stage-2 (see `sshv2-bench-a-stage1-gateway.md`).

## Evidence

HOST: `python3 -I -B tools/test-sshv2-session.py` (12 tests),
`tools/test-bench-a-session-mux.py` (13 tests, A2-2432),
`tools/test-bench-a-gateway-regressions.py` (17 tests, A2-2462),
`tools/test-bench-a-ssh-gateway.py` (15), `tools/test-a2-bench-a-gateway.py`
(24), `tools/test-bench-a-stage1-gateway.py` (18), and
`scripts/test-a2sshgw.sh` (24 loopback checks). Run twice for A2-2198;
A2-2432 evidence is in `reports/agent-9/evidence/A2-2432/host/`.
