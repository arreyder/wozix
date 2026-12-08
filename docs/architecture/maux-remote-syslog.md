# maux remote syslog (N13 follow-up design)

Host collector `cmd/a2syslogd` (this tree) receives RFC 3164 UDP syslog and
writes JSONL + human-readable lines. The gateway `CmdSendU` and SDK
`net_send_udp()` transport (this task, A2-518) are built and HOST-verified;
what remains for the guest side is a thin `logger -H <host>[:port]` wrapper
on maux (~50 lines of C, spec below).

## What exists today (integ-rc8, audited)

- The v3 serial gateway (`internal/netgw`) is **TCP streams only**:
  HELLO / OPEN / STATUS / READ / WRITE / CLOSE / SHUTDOWN / POLL / STATS
  (`internal/netgw/gateway.go`). There is no datagram command.
- The SDK has **no sockets API**: no `sys/socket.h`, no `sendto`/`recvfrom`,
  no `SOCK_DGRAM` (`sdk/maux/common/net.c`, `sdk/maux/include/`).
- The host `Gateway.dial` already dials any network (`net.Conn`), so the
  *host* side can open UDP today; only the guest→gateway command is missing.
- Uthernet II path: `apps/maux/netd/` is bench/measure tooling around the
  slot card, with no syslog integration. Driving UDP straight from the
  guest would need a W5100 socket driver plus a new socket API — hundreds
  of lines and a hardware dependency for every user.

## Recommended guest path: gateway UDP command (no new hardware)

1. IMPLEMENTED: gateway `CmdSendU = 'U'` (`internal/netgw/gateway.go`).
   Payload is `host:port` NUL datagram-bytes (ASCII, matches the SDK's
   `net_send_udp(hostport, ...)` contract; total bounded by MaxPayload 192).
   The gateway dials UDP *per datagram* through the standard policy Dialer
   (no session state, no caching — UDP has no setup cost worth caching at
   lab rates) with a 30 s write deadline, sends exactly one datagram per
   Write call, and returns a standard OK/error reply frame (fail-closed on
   malformed address, bad port, denied destination, or short write). No
   credits are consumed beyond the grant the frame already carries, so the
   existing 1-credit pacing is unchanged; existing TCP opcodes untouched.
2. Guest `logger` (~50 lines of C) calls `net_send_udp(hostport, data, len)`
   (`sdk/maux/common/net_udp.c`, separate `net_udp.o` so non-callers pay
   0 B — no new syscalls, same `xact` framing, validated against the
   192-byte frame cap): parse `-H host[:port]` (default port 514),
   format `<pri>hostname tag: message` (no timestamp — the IIe usually has
   no RTC; the collector stamps receipt UTC). Oversized datagrams are
   rejected client-side (EINVAL), never fragmented: syslog lines are short,
   and a silent multi-frame split would complicate the fire-and-forget
   contract.
3. Priority: `pri = facility*8 + severity` (default `user.notice` = 13);
   hostname defaults to the machine name; tag defaults to `argv[0]`.
4. Fallback: when UDP is filtered, the same `logger` can send over the
   existing TCP `OPEN`/`WRITE` path (reliable, ordered) to a TCP-mode
   collector instance — no guest change beyond a `-T` flag, at the cost
   of one connection per burst.

## Why not Uthernet-direct

Direct W5100 UDP skips the gateway round trip, but needs a slot driver,
a socket API, and an Uthernet card in every logging machine. The gateway
path works over the SSC serial line every lab machine already has, reuses
the audited credit/flow-control machinery, and keeps all new code in one
~50-line guest file plus one gateway command handler.

## Collector contract (already built)

`a2syslogd -listen 127.0.0.1:1514 -out syslog.jsonl [-human] [-stdout]`:
accepts ≤1024 B datagrams (larger dropped whole and counted), missing
timestamps, and tag-less messages; sanitizes C0 controls (except tab) and
DEL to U+FFFD; emits `{"ts":…,"facility":…,"severity":…,"host":…,"tag":…,
"msg":…}` per line. Default port 1514 needs no root; use `0.0.0.0:514`
for the standard port. Clean shutdown on SIGINT/SIGTERM (flushes first).

## Acceptance for the guest follow-up

`logger -H <collector> "hello"` from maux yields a JSONL line with the
right host/tag/msg and facility/severity; a 500-byte message arrives as
3 chunks in order; `logger` without `-H` keeps working (stderr/unchanged
behavior); MAME run on the standard profile.
