# System timezone support (A2-1637)

The kernel RTC stays UTC (0 kernel bytes). One tiny userland layer maps it to
local time, and every tool that prints or matches wall-clock time goes through
it.

## The zone

Resolution order, per call:

1. `$TZ` (an interactive or per-process override);
2. `/etc/timezone` (the system default; `tzset` writes it);
3. UTC.

An unreadable or invalid file falls back to UTC, never to garbage. The image
ships `/etc/timezone` seeded from the `TZ=` value in `/etc/rc.conf`, and
`/etc/rc` exports `TZ` from `/etc/timezone` at boot so interactive shells
inherit it. `tzset` rewrites the file at runtime; tools that re-read it per
call (`crond` each minute, `lsx`/`date`/`w` each run) see the change without a
reboot.

## The grammar (`sdk/maux/include/tz.h`, `sdk/maux/common/tz.c`)

POSIX `std offset [dst [offset] [,start[/time],end[/time]]]`:

- `CST6CDT`, `EST5EDT`, `PST8PDT`, `MST7MDT`, `UTC`, `GMT`, `UT`;
- offsets `[+-]hh[:mm[:ss]]`, POSIX sign (the value is added to local time to
  get UTC, so `EST5` is UTC-5 and `UTC-6` is UTC+6);
- the bare `+02:00` / `-05:00` extension uses the intuitive sign (east);
- rules `Jn` (1..365, no leap day), `n` (0..365, leap counted) and
  `Mm.w.d[/time]` (week 5 = the last one); omitted rules default to the US
  `M3.2.0,M11.1.0`.

The parser and the transition math are libc-only and run under the host unit
test (`sdk/maux/common/test/tz_host_test.c`), which also compares every spec
against the host C library's `localtime_r` over 2023-2027. The loader uses
`open/read`, not stdio, so a tool that links it does not pull the mini-stdio's
buffers into its `$BE00` window; the heavy entry points are `noinline` under
LLVM-MOS so the LTO link keeps one copy.

## Consumers

| tool | change |
|---|---|
| `date` (new C tool) | local by default (`YYYY-MM-DD HH:MM ABBR`), `-u` for UTC, `+FORMAT` subset incl. `%Z %z %s`; replaces the native assembly date in the image |
| `lsx -l`, `/bin/ls` | `-l` stamps shift by the per-file offset (`lsx_format_date_off`); `ls` is the same C source under its usual name |
| `w`, `who` | the "now" and login columns shift into local time |
| `logger` | RFC 3164 timestamp `Mmm dd HH:MM:SS` (local) after the priority when a clock answers; the collector already strips an optional timestamp |
| `crond` | cron fields match the local wall clock; the sleep stays a duration, so a DST jump cannot park the daemon |
| `tzset` (new) | show `$TZ` + `/etc/timezone` + the effective zone; validate a spec and write `/etc/timezone` atomically (temp + rename); `-h` exits 0 |
| `a2syslogd` (host) | the human-readable line renders local time (`-tz`, default `$TZ`); the JSONL `ts` field stays UTC |

## Verification

- `python3 scripts/test-tz-host.py` — the tz/date/lsx/logger host tests, plain
  and under ASan+UBSan (8 checks).
- `scripts/check-tool-stack.py`, `scripts/test-65c02-code.sh --built`,
  `scripts/test-maux-service.sh`, `scripts/test-maux-logging.sh`.
- The Go side: `go test ./internal/syslogd/`.
