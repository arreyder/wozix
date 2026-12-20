"""a2_typist.py -- the sim's --w5100-type telnet typist (A2-2444), host side.

The sim's typist (os/maux/a2boot/test/sim.c, --w5100-type PORT KEYS RESPONSE
[GAP_MS]) sends KEYS one byte at a time at the server's prompt and reports,
per timed key, the guest cycles from the byte entering the W5100 socket ring
to the server's next SEND (the echo).  This module builds KEYS files, parses
the W5TYPE lines and computes the latency percentiles the gates enforce.

Control bytes in KEYS (never typed): QUIET stays quiet 10 s first, BURST ..
END_BURST is sent at once (typeahead, not timed), NOPROMPT sends the next key
without waiting for a prompt, HANGUP closes (FIN).  A CR goes as CR NUL.
"""
import math
import re

CYCLES_PER_S = 1020484          # the sim's 1.0205 MHz //e clock
QUIET, BURST, END_BURST, NOPROMPT, HANGUP = b"\x00", b"\x01", b"\x02", b"\xfe", b"\xff"
CONTROL = {0x00, 0x01, 0x02, 0xFE, 0xFF}

# ~60 timed keystrokes of ordinary typing: enough samples for a p99 that is
# not just the maximum of a handful.
SAMPLE_LINES = (b"echo the quick brown fox\r",
                b"echo jumps over the lazy dog\r")


def timed_keys(keys):
    """The bytes of a KEYS file that the sim times, in order."""
    out, burst, i = [], False, 0
    while i < len(keys):
        b = keys[i]
        if b == 0x01:
            burst = True
        elif b == 0x02:
            burst = False
        elif b not in CONTROL and not burst:
            out.append(b)
        i += 1
    return out


def parse_w5type(log_text):
    """{index: {...}} for every W5TYPE line; lat values are cycles, None = T."""
    res = {}
    for m in re.finditer(r"(?m)^W5TYPE (\d+) (.*)$", log_text):
        d = {}
        for kv in m.group(2).split():
            k, _, v = kv.partition("=")
            d[k] = v
        lat = []
        for v in d.get("lat", "").split(","):
            if v == "":
                continue
            lat.append(None if v == "T" else int(v))
        res[int(m.group(1))] = {
            "port": int(d.get("port", 0)),
            "keys": int(d.get("keys", 0)),
            "sent": int(d.get("sent", 0)),
            "timeouts": int(d.get("timeouts", 0)),
            "bursts": int(d.get("bursts", 0)),
            "hung": d.get("hung") == "1",
            "lat": lat,
        }
    return res


def parse_w5http(log_text):
    res = {}
    for m in re.finditer(r"(?m)^W5HTTP (\d+) port=(\d+) connect=(\d+) first=(\d+) "
                         r"close=(\d+) bytes=(\d+)$", log_text):
        res[int(m.group(1))] = {"port": int(m.group(2)), "connect": int(m.group(3)),
                                "first": int(m.group(4)), "close": int(m.group(5)),
                                "bytes": int(m.group(6))}
    return res


def percentile(values, p):
    """Nearest-rank percentile (no interpolation: a reported p99 is a real sample)."""
    if not values:
        raise ValueError("no samples")
    v = sorted(values)
    k = max(1, int(math.ceil(p / 100.0 * len(v))))
    return v[k - 1]


def ms(cycles):
    return 1000.0 * cycles / CYCLES_PER_S


def latency_stats(lat_cycles):
    """p50/p95/p99/max in ms over the timed keys that echoed."""
    got = [c for c in lat_cycles if c is not None]
    if not got:
        return None
    return {"n": len(got),
            "timeouts": sum(1 for c in lat_cycles if c is None),
            "p50_ms": round(ms(percentile(got, 50)), 1),
            "p95_ms": round(ms(percentile(got, 95)), 1),
            "p99_ms": round(ms(percentile(got, 99)), 1),
            "max_ms": round(ms(max(got)), 1)}
