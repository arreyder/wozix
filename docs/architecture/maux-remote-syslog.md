# maux remote syslog (N13 follow-up design)

Host collector `cmd/a2syslogd` (this tree) receives RFC 3164 UDP syslog and
writes JSONL + human-readable lines. This note specifies the *guest* side —
`logger -H <host>[:port]` on maux — so a follow-up task can wire it in
~50 lines of C.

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

1. Add a gateway datagram command, e.g. `CmdSendU = 'U'`: payload is
   `host\0port(LE16) + syslog bytes`. The gateway `net.Dial("udp", addr)`
   once per HELLO session (or per datagram; UDP has no setup cost worth
   caching at lab rates) and fire-and-forgets the bytes. No reply, no
   credits consumed beyond the request itself — it fits the existing
   1-credit pacing unchanged.
2. Guest `logger` (~50 lines of C on `net.c`'s existing `xact()` framing,
   `MAX_PAYLOAD` 192): parse `-H host[:port]` (default port 514),
   format `<pri>hostname tag: message` (no timestamp — the IIe usually has
   no RTC; the collector stamps receipt UTC), chunk messages at
   192 − header bytes, send one `U` frame per chunk.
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
