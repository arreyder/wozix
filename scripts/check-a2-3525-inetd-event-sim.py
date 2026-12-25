#!/usr/bin/env python3
"""check-a2-3525-inetd-event-sim.py -- A2-3525 bounded-event inetd evidence
on the shipped 65C02 card (HOST/sim).

The host bridge test drives the event relay through mock descriptors; this
gate boots the real workstation card in the vrEmu6502 full-system simulator
with the W5100 model and exercises the card-extracted `/bin/inetd` binary:

  concurrent  two clients hold sessions at once; a third client queued on the
              same port is refused (no LISTEN socket remains: W5HTTP 2
              connect=0 and no W5NET socket in state 0x14), with both first
              sessions still alive and their commands answered.
  relisten    `inetd --max-sessions 1 --direct` closes the listener at its cap
              after client 1, then reopens it after client 1's `exit`: client
              2 connects within 2 s and its command runs.
  peer-fin    an active telnet prompt gets a burst command and an immediate
              FIN (queued bytes behind FIN).  The bytes reach the shell and
              run (`/root/finq` is written) even though the server drains and
              closes within its bounded deadline.
  reap        after a telnet `exit`, the console `ps` file shows no zombie
              (`Z`) and no leftover session shell; inetd is still alive.
  quotas      the shipped binary rejects invalid `--max-sessions` /
              `--reserve-sockets` quotas (including 65536/65559 values that
              would wrap a 16-bit accumulator) and rejects out-of-range
              `inetd.conf` ports 65536/65559/99999 before binding.
  line-ends   a guest helper writes CR/LF/CRLF, consecutive LFs (\n\n and
              \n\n\n blank lines), CRLF+LF, LF+CRLF, high-bit $8D CR, NUL,
              high-bit text and an unterminated tail through the real card
              PTY relay; the W5100 client response must match the exact NVT
              bytes (every LF becomes CRLF, NUL dropped, tail preserved).
  bulk        the same card binary relays 2000 lines (22,000 wire bytes) to a
              slow W5100 reader (100 ms ACKs); the response must be byte-exact
              and must stay open past the old 30-tick drain bound.
  fin-late    a client pastes and sends FIN to a child that reads nothing for
              2 s: every byte still reaches it.
  fin-drain   a telnet peer sends FIN with NO pending input and keeps
              reading while the child writes continuously (WIREPROBE_STUCK):
              the hard FIN deadline closes the session in bounded time
              despite the output progress, the child is reaped, and the
              single slot readmits the next client (A2-3749 INETD-01).
  full-duplex a client pastes far more than the PTY M2S ring and the session RX
              queue hold, to a child that never reads stdin but writes 1400 B:
              the output must keep arriving and the session must outlive the
              30 s no-progress bound.

usage: check-a2-3525-inetd-event-sim.py --sim SIM --sp SP.BIN --image CARD
        --root ROOT [--out DIR] [--cases a,b,c] [--json FILE]

Exit 0 = PASS, 1 = FAIL, 2 = setup error.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2_typist as T  # noqa: E402

LATE_LINES = 12                     # 31 B each: stays queued behind the PTY

CASES = ("concurrent", "relisten", "peer-fin", "reap", "quotas",
         "line-ends", "bulk", "full-duplex",
         "fin-stuck", "fin-late", "half-close", "login-gate", "fin-drain")
CYCLES_PER_S = T.CYCLES_PER_S
TD_INITIAL = b"\xff\xfb\x03\xff\xfb\x01"

PROBE_C = r'''#include <maux.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>

static int put(const unsigned char *p, unsigned n)
{
    while (n) {
        int w = write(1, p, n);
        if (w <= 0)
            return 1;
        p += w;
        n -= (unsigned)w;
    }
    return 0;
}

int main(void)
{
    if (maux_set_binary(1, 1) != 0)
        return 2;
#ifdef WIREPROBE_BULK
    {
        unsigned char line[10];
        unsigned i, j;
        line[5] = ' ';
        line[6] = 'A';
        line[7] = 'B';
        line[8] = 'C';
        for (i = 0; i < 2000u; ++i) {
            line[0] = 'L';
            line[1] = (unsigned char)('0' + (i / 1000u) % 10u);
            line[2] = (unsigned char)('0' + (i / 100u) % 10u);
            line[3] = (unsigned char)('0' + (i / 10u) % 10u);
            line[4] = (unsigned char)('0' + i % 10u);
            for (j = 0; j < 9u; ++j)
                line[j] |= 0x80u;       /* maux text high bit */
            line[9] = 0x8Du;            /* maux CR line ending */
            if (put(line, 10u))
                return 3;
        }
        return 0;
    }
#elif defined(WIREPROBE_STUCK)
    {
        /* RELAY-01: never read stdin, and keep writing from the start (10 a
         * second for 40 s), across the client's paste and FIN. */
        unsigned i;
        if (put((const unsigned char *)"$ ", 2u))
            return 3;
        for (i = 0; i < 400u; ++i) {
            if (put((const unsigned char *)".", 1u))
                return 3;
            usleep(100000ul);
        }
        return 0;
    }
#elif defined(WIREPROBE_LATE)
    {
        /* RELAY-02: say nothing and read nothing for 2 s (past the 30-tick
         * drain quiet window, inside the 4 s input deadline), then take
         * all of the client's input and record what arrived. */
        unsigned char in[64], txt[24];
        unsigned count = 0, sum = 0, i, k;
        int fd, n;
        signal(SIGTERM, SIG_IGN);
        if (put((const unsigned char *)"$ ", 2u))
            return 3;
        sleep(2);
        while (count < LATE_BYTES) {
            n = (int)read(0, in, sizeof in);
            if (n <= 0)
                break;
            for (i = 0; i < (unsigned)n; ++i)
                sum += in[i];
            count += (unsigned)n;
        }
        k = sizeof txt;
        txt[--k] = '\n';
        do { txt[--k] = (unsigned char)('0' + sum % 10u); sum /= 10u; } while (sum);
        txt[--k] = ' ';
        do { txt[--k] = (unsigned char)('0' + count % 10u); count /= 10u; } while (count);
        fd = open("/root/late.out", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0)
            return 4;
        n = (int)write(fd, txt + k, sizeof txt - k);
        return n == (int)(sizeof txt - k) ? 0 : 5;
    }
#elif defined(WIREPROBE_HALF)
    {
        /* INETD-03: a raw service that reads to EOF before it answers, and
         * answers 2 s after the EOF (past the 30-tick quiet drain). */
        unsigned char in[64], txt[24];
        unsigned count = 0, sum = 0, i, k;
        int n;
        if (put((const unsigned char *)"$ ", 2u))
            return 3;
        while ((n = (int)read(0, in, sizeof in)) > 0) {
            for (i = 0; i < (unsigned)n; ++i)
                sum += in[i];
            count += (unsigned)n;
        }
        if (n < 0)
            return 4;
        sleep(2);
        k = sizeof txt;
        txt[--k] = '\n';
        do { txt[--k] = (unsigned char)('0' + sum % 10u); sum /= 10u; } while (sum);
        txt[--k] = ' ';
        do { txt[--k] = (unsigned char)('0' + count % 10u); count /= 10u; } while (count);
        return put(txt + k, (unsigned)sizeof txt - k) ? 3 : 0;
    }
#elif defined(WIREPROBE_DUPLEX)
    {
        /* RELAY-01: never read stdin.  The pause lets the client's paste
         * fill the M2S ring and inetd's RX queue before the output starts. */
        unsigned char line[14];
        unsigned i, j;
        sleep(3);
        line[0] = '<';
        line[4] = '>';
        for (j = 0; j < 8u; ++j)
            line[5u + j] = (unsigned char)('A' + j);
        line[13] = '\n';
        for (i = 0; i < 100u; ++i) {
            line[1] = (unsigned char)('0' + (i / 100u) % 10u);
            line[2] = (unsigned char)('0' + (i / 10u) % 10u);
            line[3] = (unsigned char)('0' + i % 10u);
            if (put(line, 14u))
                return 3;
        }
        sleep(35);                      /* past INETD_NO_PROGRESS_TICKS */
        return put((const unsigned char *)"[END]", 5u) ? 3 : 0;
    }
#else
    {
        static const unsigned char wire[] = {
            'H','E','A','D','-','L','F','\n',
            'H','E','A','D','-','C','R','\r',
            'H','E','A','D','-','8','D',0x8D,
            'H','E','A','D','-','C','R','L','F','\r','\n',
            'M','I','X','\r','\n','M','I','X','\r','X','\n','Y',0x8D,'Z',0x8D,0x8A,
            'N','U','L','-',0,'D','R','O','P','\r',
            'H','I','G','H',0xC1,0xC2,0xFF,'\r','\n',
            'B','L','A','N','K','2','\n','\n',
            'B','L','A','N','K','3','\n','\n','\n',
            'B','L','A','N','K','-','C','R','L','F','L','F','\r','\n','\n',
            'B','L','A','N','K','-','L','F','C','R','L','F','\n','\r','\n',
            'B','L','A','N','K','-','N','U','L','\n',0,'\n',
            'U','N','T','E','R','M','I','N','A','T','E','D'
        };
        return put(wire, (unsigned)sizeof wire) ? 3 : 0;
    }
#endif
}
'''

WIRE_EXPECTED = (
    b"HEAD-LF\r\n"
    b"HEAD-CR\r\n"
    b"HEAD-8D\r\n"
    b"HEAD-CRLF\r\n"
    b"MIX\r\nMIX\r\nX\r\nY\r\nZ\r\n"
    b"NUL-DROP\r\n"
    b"HIGHAB\x7f\r\n"
    b"BLANK2\r\n\r\n"
    b"BLANK3\r\n\r\n\r\n"
    b"BLANK-CRLFLF\r\n\r\n"
    b"BLANK-LFCRLF\r\n\r\n"
    b"BLANK-NUL\r\n\r\n"
    b"UNTERMINATED"
)
BULK_EXPECTED = TD_INITIAL + b"".join(
    ("L%04d ABC\r\n" % i).encode() for i in range(2000))


def plain(data):
    """Apple text (high-bit chars, $8D CR) -> ASCII LF lines."""
    return bytes((0x0A if c == 0x8D else (c & 0x7F)) for c in data)


def parse_w5http(log):
    res = {}
    for m in re.finditer(r"(?m)^W5HTTP (\d+) port=(\d+) connect=(\d+) first=(\d+) "
                         r"close=(\d+) bytes=(\d+)$", log):
        res[int(m.group(1))] = {
            "port": int(m.group(2)), "connect": int(m.group(3)),
            "first": int(m.group(4)), "close": int(m.group(5)),
            "bytes": int(m.group(6)),
        }
    return res


def parse_w5net(log):
    res = []
    for m in re.finditer(
            r"(?m)^W5NET (\d+) opens=(\d+) sr=([0-9A-Fa-f]{2}) sends=(\d+) "
            r"recvs=(\d+) fins=(\d+) sunk=(\d+) sum=(\d+) left=(\d+)$", log):
        res.append({"index": int(m.group(1)), "opens": int(m.group(2)),
                    "sr": int(m.group(3), 16), "sends": int(m.group(4)),
                    "recvs": int(m.group(5)), "fins": int(m.group(6)),
                    "sunk": int(m.group(7)), "sum": int(m.group(8)),
                    "left": int(m.group(9))})
    return res


def ps_rows(text):
    rows = []
    idx = text.rfind(" PID S BANK PPID")
    if idx < 0:
        return None
    for line in text[idx:].splitlines()[1:]:
        m = re.match(r"^\s*(\d+)\s+([A-Z])\s+([0-9A-F]+)\s+(\d+)\s+(\d+)\s+(\S.*?)\s*$",
                     line)
        if not m:
            if rows:
                break
            continue
        rows.append(m.groups())
    return rows


class Card:
    def __init__(self, tmp, args):
        self.tmp = tmp
        self.sim = str(args.sim)
        self.sp = str(args.sp)
        self.root = Path(args.root)
        self.a2minix = str(self.root / "build/tools/a2minix")
        self.base = tmp / "base.hdv"
        shutil.copyfile(args.image, self.base)
        with self.base.open("rb") as f:
            (tmp / "boot").write_bytes(f.read(512))

    def copy(self, name):
        card = self.tmp / (name + ".hdv")
        shutil.copyfile(self.base, card)
        return card

    def put(self, host, path, mode="644", disk=None, gid=None):
        cmd = [self.a2minix, "put", str(disk or self.base), str(host),
               path, "--mode", mode]
        if gid is not None:
            cmd += ["--gid", str(gid)]
        subprocess.run(cmd, check=True)

    def compile_probe(self, name, define=None):
        src = self.tmp / (name + ".c")
        src.write_text(PROBE_C)
        out = self.tmp / name
        cmd = [str(self.root / "sdk/maux/bin/mos-maux-clang"), "-Os",
               "-DLATE_BYTES=%du" % (31 * LATE_LINES)]
        if define:
            cmd.append("-D" + define)
        cmd += ["-o", str(out), str(src)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError("%s: probe compile failed: %s" %
                               (name, (r.stderr or r.stdout)[-500:]))
        return out

    def read(self, image, path):
        r = subprocess.run([self.a2minix, "cat", str(image), path],
                           capture_output=True)
        return r.stdout if r.returncode == 0 else None

    def simrun(self, name, card, extra, max_cycles, timeout=300):
        saved = self.tmp / (name + "-after.hdv")
        logp = self.tmp / (name + ".log")
        cmd = [self.sim, str(self.tmp / "boot"), self.sp, str(card),
               "--mockingboard", "--max", str(max_cycles),
               "--w5100", "3", "--w5100-net"] + extra
        cmd += ["--save", str(saved)]
        with logp.open("w") as lg:
            p = subprocess.run(cmd, stdout=lg, stderr=subprocess.STDOUT,
                               timeout=timeout)
        if p.returncode != 0:
            raise RuntimeError("%s: sim rc=%d" % (name, p.returncode))
        return logp.read_text(errors="replace"), saved


def case_concurrent(card):
    c = card.copy("concurrent")
    d = card.tmp / "concurrent"
    d.mkdir(exist_ok=True)
    reqs = [
        (d / "req1", d / "res1", b"echo A2-3525-C1\r\n"),
        (d / "req2", d / "res2", b"echo A2-3525-C2\r\n"),
        (d / "req3", d / "res3", b"echo A2-3525-C3\r\nexit\r\n"),
    ]
    extra = []
    for req, res, data in reqs:
        req.write_bytes(data)
        extra += ["--w5100-http", "23", str(req), str(res)]
    log, _ = card.simrun("concurrent", c, extra, 100_000_000)
    http = parse_w5http(log)
    net = parse_w5net(log)
    r = [(d / "res1").read_bytes(), (d / "res2").read_bytes(),
         (d / "res3").read_bytes()]
    checks = [
        ("both client 1 and 2 connected and got replies",
         len(http) == 3 and http[0]["connect"] > 0 and http[1]["connect"] > 0 and
         http[0]["bytes"] > 0 and http[1]["bytes"] > 0),
        ("both concurrent shells ran their commands",
         b"A2-3525-C1\r\n" in r[0] and b"A2-3525-C2\r\n" in r[1] and
         b"a2e0$ " in r[0] and b"a2e0$ " in r[1]),
        ("both concurrent sessions remained open (overlap)",
         http[0]["close"] == 0 and http[1]["close"] == 0),
        ("third client was refused (no listener/socket accepted it)",
         len(http) == 3 and http[2]["connect"] == 0 and http[2]["bytes"] == 0 and
         not (d / "res3").read_bytes()),
        ("no W5100 socket is left in LISTEN state (no hidden queue)",
         len(net) == 4 and not any(s["sr"] == 0x14 for s in net) and
         sum(1 for s in net if s["sr"] == 0x17) == 2),
    ]
    return checks, {"http": http, "net": net}


def case_relisten(card):
    c = card.copy("relisten")
    cmdline = card.tmp / "noinetd"
    cmdline.write_text("noinetd\n")
    card.put(cmdline, "/boot/cmdline", disk=c)
    d = card.tmp / "relisten"
    d.mkdir(exist_ok=True)
    reqs = [(d / "req1", d / "res1", b"echo A2-3525-R1\r\nexit\r\n"),
            (d / "req2", d / "res2", b"echo A2-3525-R2\r\nexit\r\n")]
    extra = ["--on", "a2e0$",
             "inetd --max-sessions 1 --reserve-sockets 1 --direct "
             ">/root/inetd.log 2>&1 &\\r"]
    for req, res, data in reqs:
        req.write_bytes(data)
        extra += ["--w5100-http", "23", str(req), str(res)]
    log, _ = card.simrun("relisten", c, extra, 120_000_000)
    http = parse_w5http(log)
    net = parse_w5net(log)
    r = [(d / "res1").read_bytes(), (d / "res2").read_bytes()]
    c1 = http.get(0, {})
    c2 = http.get(1, {})
    checks = [
        ("client 1 and client 2 both ran their commands",
         len(http) == 2 and b"A2-3525-R1\r\n" in r[0] and
         b"A2-3525-R2\r\n" in r[1] and b"a2e0$ exit\r\n" in r[0] and
         b"a2e0$ exit\r\n" in r[1]),
        ("max-sessions 1 closed session 1 then reopened the listener",
         c1.get("close", 0) > 0 and c2.get("connect", 0) > c1.get("close", 0) and
         c2.get("connect", 0) <= c1.get("close", 0) + 2 * CYCLES_PER_S),
        ("second client closed after relisten", c2.get("close", 0) > 0 and
         c2.get("bytes", 0) > 0),
        ("listener is armed again after the sessions close",
         any(s["sr"] == 0x14 and s["opens"] >= 3 for s in net)),
    ]
    return checks, {"http": http, "close_to_connect_ms":
                    round(1000.0 * (c2.get("connect", 0) - c1.get("close", 0)) /
                          CYCLES_PER_S, 1) if c1 and c2 else None}


def case_peer_fin(card):
    c = card.copy("peer-fin")
    d = card.tmp / "peer-fin"
    d.mkdir(exist_ok=True)
    keys = T.BURST + b"echo A2-3525-FINQ >/root/finq\r" + T.END_BURST + T.NOPROMPT + T.HANGUP
    (d / "keys").write_bytes(keys)
    res = d / "res"
    log, saved = card.simrun(
        "peer-fin", c,
        ["--w5100-type", "23", str(d / "keys"), str(res), "0"],
        120_000_000)
    typ = T.parse_w5type(log).get(0)
    http = parse_w5http(log)
    net = parse_w5net(log)
    finq = card.read(saved, "/root/finq")
    checks = [
        ("client sent the burst command then FIN at an active prompt",
         typ is not None and typ["sent"] == len(keys) and typ["keys"] == len(keys) and
         typ["bursts"] == 1 and typ["hung"] and typ["timeouts"] == 0),
        ("the model observed the FIN (fins=1) with received data",
         bool(net) and net[0]["recvs"] >= 1 and net[0]["fins"] >= 1),
        ("the server drained and closed the session",
         bool(http) and http[0]["close"] > 0),
        ("queued bytes reached the shell: /root/finq was written",
         finq is not None and b"A2-3525-FINQ" in plain(finq)),
    ]
    return checks, {"w5type": typ and {k: typ[k] for k in
                                      ("keys", "sent", "timeouts", "bursts", "hung")},
                    "finq": finq and plain(finq).decode("latin1")}


def case_reap(card):
    c = card.copy("reap")
    d = card.tmp / "reap"
    d.mkdir(exist_ok=True)
    req, res = d / "req", d / "res"
    req.write_bytes(b"echo A2-3525-REAP\r\nexit\r\n")
    log, saved = card.simrun(
        "reap", c,
        ["--w5100-http", "23", str(req), str(res),
         "--on", "a2e0$", "echo READY\\r",
         "--on", "+25000000",
         'ps >/root/ps.txt; echo REA""PDONE\\r',
         "--until", "REAPDONE"],
        200_000_000)
    http = parse_w5http(log)
    ps = card.read(saved, "/root/ps.txt")
    rows = ps_rows(plain(ps).decode("latin1")) if ps is not None else None
    msh = [r for r in rows or [] if "msh" in r[5]]
    zombies = [r for r in rows or [] if r[1] == "Z"]
    checks = [
        ("the telnet session ran and exited",
         b"A2-3525-REAP\r\n" in res.read_bytes() and
         b"a2e0$ exit\r\n" in res.read_bytes() and
         bool(http) and http[0]["close"] > 0),
        ("ps ran after the session and parsed",
         rows is not None and len(rows) >= 4 and
         any("inetd" in r[5] for r in rows)),
        ("no zombie (Z) process remains", rows is not None and not zombies),
        ("no leftover session shell remains (2 console msh rows only)",
         len(msh) == 2),
    ]
    return checks, {"ps_rows": rows, "msh_rows": msh}


def case_quotas(card):
    c = card.copy("quotas")
    d = card.tmp / "quotas"
    d.mkdir(exist_ok=True)
    for port in (65536, 65559, 99999):
        conf = ("%d tcp /bin/msh -i" % port).encode()
        data = bytes(ch | 0x80 for ch in conf) + b"\x8d"
        p = d / ("bad%d.conf" % port)
        p.write_bytes(data)
        card.put(p, "/root/bad%d.conf" % port, disk=c)
    script = [
        "inetd --max-sessions 3 >/root/q1.out 2>&1", "echo $? >/root/q1.rc",
        "inetd --max-sessions 0 >/root/q2.out 2>&1", "echo $? >/root/q2.rc",
        "inetd --reserve-sockets 4 >/root/q3.out 2>&1", "echo $? >/root/q3.rc",
        "inetd --max-sessions 2 --reserve-sockets 3 >/root/q4.out 2>&1",
        "echo $? >/root/q4.rc",
        "inetd --reserve-sockets 65559 >/root/q5.out 2>&1", "echo $? >/root/q5.rc",
        "inetd --max-sessions 65536 >/root/q6.out 2>&1", "echo $? >/root/q6.rc",
        "inetd --max-sessions 65537 >/root/q7.out 2>&1", "echo $? >/root/q7.rc",
        "inetd --reserve-sockets 65536 >/root/q8.out 2>&1", "echo $? >/root/q8.rc",
        "inetd --max-sessions 2 --reserve-sockets 65537 >/root/q9.out 2>&1",
        "echo $? >/root/q9.rc",
        "inetd -f /root/bad65536.conf >/root/p1.out 2>&1", "echo $? >/root/p1.rc",
        "inetd -f /root/bad65559.conf >/root/p2.out 2>&1", "echo $? >/root/p2.rc",
        "inetd -f /root/bad99999.conf >/root/p3.out 2>&1", "echo $? >/root/p3.rc",
        'echo QT""DONE',
    ]
    sp = d / "qt.msh"
    sp.write_text("\n".join(script) + "\n")
    card.put(sp, "/etc/qt.msh", disk=c)
    log, saved = card.simrun(
        "quotas", c,
        ["--on", "a2e0$", "msh /etc/qt.msh\\r", "--until", "QTDONE"],
        220_000_000)
    checks = []
    data = {}
    for name, want in (
            ("q1", b"invalid --max-sessions 3"),
            ("q2", b"invalid --max-sessions/--reserve-sockets"),
            ("q3", b"invalid --max-sessions/--reserve-sockets"),
            ("q4", b"invalid --max-sessions/--reserve-sockets"),
            ("q5", b"invalid --reserve-sockets 65559"),
            ("q6", b"invalid --max-sessions 65536"),
            ("q7", b"invalid --max-sessions 65537"),
            ("q8", b"invalid --reserve-sockets 65536"),
            ("q9", b"invalid --reserve-sockets 65537"),
            ("p1", b"bad port"), ("p2", b"bad port"), ("p3", b"bad port")):
        out = card.read(saved, "/root/%s.out" % name)
        rc = card.read(saved, "/root/%s.rc" % name)
        outp = plain(out or b"").decode("latin1")
        rct = plain(rc or b"").decode("latin1").strip()
        data[name] = {"rc": rct, "out": outp.strip()}
        checks.append(("%s rejects with rc 1 and %r" % (name, want.decode()),
                       rct == "1" and want.decode() in outp))
    return checks, data


def case_line_ends(card):
    c = card.copy("line-ends")
    d = card.tmp / "line-ends"
    d.mkdir(exist_ok=True)
    cmdline = d / "noinetd"
    cmdline.write_text("noinetd\n")
    card.put(cmdline, "/boot/cmdline", disk=c)
    conf = d / "le.conf"
    conf.write_text("23 tcp /bin/a2wireprobe\n")
    card.put(conf, "/root/le.conf", disk=c)
    helper = card.compile_probe("a2wireprobe")
    card.put(helper, "/bin/a2wireprobe", mode="755", disk=c, gid=2048)
    req = d / "req"
    req.write_bytes(b"")
    res = d / "res"
    log, _ = card.simrun(
        "line-ends", c,
        ["--on", "a2e0$",
         "inetd --direct -f /root/le.conf >/root/inetd-le.log 2>&1 &\\r",
         "--w5100-http", "23", str(req), str(res)],
        100_000_000)
    got = res.read_bytes() if res.exists() else b""
    expected = TD_INITIAL + WIRE_EXPECTED
    http = parse_w5http(log)
    c0 = http.get(0, {})
    checks = [
        ("telnet client connected and server closed after helper exit",
         bool(c0) and c0.get("connect", 0) > 0 and c0.get("close", 0) > 0),
        ("card binary line-ending matrix is byte-exact",
         got == expected),
        ("consecutive-LF blank lines expand every LF to CRLF",
         b"BLANK2\r\n\r\n" in got and
         b"BLANK3\r\n\r\n\r\n" in got and
         b"BLANK-CRLFLF\r\n\r\n" in got and
         b"BLANK-LFCRLF\r\n\r\n" in got and
         b"BLANK-NUL\r\n\r\n" in got),
        ("unterminated tail is preserved at the end of the response",
         len(expected) >= 12 and got.endswith(b"UNTERMINATED")),
    ]
    data = {"http": http, "bytes": len(got), "expected_bytes": len(expected),
            "match": got == expected, "sha256": hashlib.sha256(got).hexdigest()}
    return checks, data


def case_bulk(card):
    c = card.copy("bulk")
    d = card.tmp / "bulk"
    d.mkdir(exist_ok=True)
    cmdline = d / "noinetd"
    cmdline.write_text("noinetd\n")
    card.put(cmdline, "/boot/cmdline", disk=c)
    conf = d / "bulk.conf"
    conf.write_text("23 tcp /bin/a2wirebulk\n")
    card.put(conf, "/root/bulk.conf", disk=c)
    helper = card.compile_probe("a2wirebulk", "WIREPROBE_BULK")
    card.put(helper, "/bin/a2wirebulk", mode="755", disk=c, gid=2048)
    req = d / "req"
    req.write_bytes(b"")
    res = d / "res"
    log, _ = card.simrun(
        "bulk", c,
        ["--on", "a2e0$",
         "inetd --direct -f /root/bulk.conf >/root/inetd-bulk.log 2>&1 &\\r",
         "--w5100-slow", "23", str(req), str(res)],
        200_000_000, timeout=600)
    got = res.read_bytes() if res.exists() else b""
    expected = BULK_EXPECTED
    http = parse_w5http(log)
    net = parse_w5net(log)
    c0 = http.get(0, {})
    span = c0.get("close", 0) - c0.get("connect", 0)
    sends = sum(s["sends"] for s in net)
    checks = [
        ("slow-reader client received all 2000 lines (22,000 payload bytes)",
         got == expected),
        ("server closed after the full bulk flush",
         bool(c0) and c0.get("close", 0) > 0 and
         c0.get("bytes", 0) == len(expected)),
        ("transfer stayed open beyond the old 30-tick (500 ms) drain bound",
         span > CYCLES_PER_S // 2),
        ("W5100 recorded bulk transmits", sends > 0),
    ]
    data = {"http": http, "net": net, "sends": sends,
            "connect": c0.get("connect", 0), "first": c0.get("first", 0),
            "close": c0.get("close", 0), "span_cycles": span,
            "span_seconds": round(span / float(CYCLES_PER_S), 3),
            "bytes": len(got), "expected_bytes": len(expected),
            "payload_bytes": len(expected) - len(TD_INITIAL),
            "match": got == expected,
            "sha256": hashlib.sha256(got).hexdigest()}
    return checks, data


def case_full_duplex(card):
    c = card.copy("full-duplex")
    d = card.tmp / "full-duplex"
    d.mkdir(exist_ok=True)
    cmdline = d / "noinetd"
    cmdline.write_text("noinetd\n")
    card.put(cmdline, "/boot/cmdline", disk=c)
    conf = d / "dx.conf"
    conf.write_text("23 tcp /bin/a2wiredx\n")
    card.put(conf, "/root/dx.conf", disk=c)
    helper = card.compile_probe("a2wiredx", "WIREPROBE_DUPLEX")
    card.put(helper, "/bin/a2wiredx", mode="755", disk=c, gid=2048)
    req = d / "req"
    paste = (b"p" * 30 + b"\r\n") * 48         # 1536 B: ring 255 + RX 256
    req.write_bytes(paste)
    res = d / "res"
    log, _ = card.simrun(
        "full-duplex", c,
        ["--on", "a2e0$",
         "inetd --direct -f /root/dx.conf >/root/inetd-dx.log 2>&1 &\\r",
         "--w5100-http", "23", str(req), str(res)],
        200_000_000, timeout=600)
    got = res.read_bytes() if res.exists() else b""
    # The PTY may echo pasted 'p' lines between child bytes; the child's
    # bytes contain no 'p', CR or LF, so strip those and compare the rest.
    body = got[len(TD_INITIAL):].translate(None, b"p\r\n")
    lines = b"".join(b"<%03d>ABCDEFGH" % i for i in range(100))
    http = parse_w5http(log)
    c0 = http.get(0, {})
    span = c0.get("close", 0) - c0.get("connect", 0)
    checks = [
        ("child output arrives while the client's input is backpressured",
         got.startswith(TD_INITIAL) and body.startswith(lines)),
        ("session survived past 30 s and delivered the late tail",
         body == lines + b"[END]" and span > 30 * CYCLES_PER_S),
        ("server closed after the child exited", c0.get("close", 0) > 0),
    ]
    data = {"http": http, "bytes": len(got), "body_bytes": len(body),
            "paste_bytes": len(paste),
            "span_seconds": round(span / float(CYCLES_PER_S), 3)}
    return checks, data


def case_fin_stuck(card):
    c = card.copy("fin-stuck")
    d = card.tmp / "fin-stuck"
    d.mkdir(exist_ok=True)
    cmdline = d / "noinetd"
    cmdline.write_text("noinetd\n")
    card.put(cmdline, "/boot/cmdline", disk=c)
    conf = d / "st.conf"
    conf.write_text("23 tcp /bin/a2wirestk\n")
    card.put(conf, "/root/st.conf", disk=c)
    helper = card.compile_probe("a2wirestk", "WIREPROBE_STUCK")
    card.put(helper, "/bin/a2wirestk", mode="755", disk=c, gid=2048)
    extra = ["--on", "a2e0$",
             "inetd --max-sessions 1 --direct -f /root/st.conf "
             ">/root/inetd-st.log 2>&1 &\\r"]
    # 48 lines overfill the PTY ring and the RX queue, so input is left in
    # the socket (session still active at the FIN); 12 lines all leave the
    # socket but stay queued behind the PTY (draining at the FIN).
    for name, lines in (("full", 48), ("queued", 12)):
        keys = (T.BURST + (b"p" * 30 + b"\r") * lines + T.END_BURST +
                T.NOPROMPT + T.HANGUP)
        (d / (name + ".keys")).write_bytes(keys)
        extra += ["--w5100-type", "23", str(d / (name + ".keys")),
                  str(d / (name + ".res")), "0"]
    (d / "req").write_bytes(b"")
    extra += ["--w5100-http", "23", str(d / "req"), str(d / "res")]
    log, _ = card.simrun("fin-stuck", c, extra, 260_000_000, timeout=600)
    http = parse_w5http(log)
    typ = T.parse_w5type(log)
    h = [http.get(i, {}) for i in range(3)]
    held = [round((x["close"] - x["connect"]) / float(CYCLES_PER_S), 2)
            if x.get("close", 0) else None for x in h[:2]]
    checks = [
        ("both clients pasted, then sent FIN",
         all(typ.get(i, {}).get("hung") and typ[i]["bursts"] == 1
             for i in (0, 1))),
        ("full RX queue: the FIN session is closed within 10 s although "
         "the child keeps writing", held[0] is not None and held[0] < 10),
        ("input queued at the FIN: closed within 10 s as well",
         held[1] is not None and held[1] < 10),
        ("each child was reaped and the single slot readmitted a client",
         h[0].get("close", 0) > 0 and h[1].get("close", 0) > 0 and
         h[1].get("connect", 0) > h[0]["close"] and
         h[2].get("connect", 0) > h[1]["close"] and h[2].get("bytes", 0) > 0),
    ]
    return checks, {"http": http, "held_seconds": held}


def case_fin_drain(card):
    # A2-3749 INETD-01: telnet FIN with an EMPTY RX queue, the peer keeps
    # reading, and the child (WIREPROBE_STUCK) never reads stdin and writes
    # continuously.  Before the fix the drain quiet window restarted on
    # every child read/socket write and the FIN input deadline did not
    # apply in EV_DRAIN with an empty RX queue, pinning the only slot.
    c = card.copy("fin-drain")
    d = card.tmp / "fin-drain"
    d.mkdir(exist_ok=True)
    cmdline = d / "noinetd"
    cmdline.write_text("noinetd\n")
    card.put(cmdline, "/boot/cmdline", disk=c)
    conf = d / "fd.conf"
    conf.write_text("23 tcp /bin/a2wiredr\n")
    card.put(conf, "/root/fd.conf", disk=c)
    helper = card.compile_probe("a2wiredr", "WIREPROBE_STUCK")
    card.put(helper, "/bin/a2wiredr", mode="755", disk=c, gid=2048)
    extra = ["--on", "a2e0$",
             "inetd --max-sessions 1 --direct -f /root/fd.conf "
             ">/root/inetd-fd.log 2>&1 &\\r"]
    for name in ("drain0", "drain1"):
        keys = T.BURST + T.END_BURST + T.NOPROMPT + T.HANGUP
        (d / (name + ".keys")).write_bytes(keys)
        extra += ["--w5100-type", "23", str(d / (name + ".keys")),
                  str(d / (name + ".res")), "0"]
    (d / "req").write_bytes(b"")
    extra += ["--w5100-http", "23", str(d / "req"), str(d / "res")]
    log, _ = card.simrun("fin-drain", c, extra, 260_000_000, timeout=600)
    http = parse_w5http(log)
    typ = T.parse_w5type(log)
    h = [http.get(i, {}) for i in range(3)]
    held = [round((x["close"] - x["connect"]) / float(CYCLES_PER_S), 2)
            if x.get("close", 0) else None for x in h[:2]]
    got0 = (d / "drain0.res").read_bytes() if (d / "drain0.res").exists() else b""
    checks = [
        ("both telnet clients sent FIN with no pending input",
         all(typ.get(i, {}).get("hung") and typ[i]["bursts"] == 1
             for i in (0, 1))),
        ("the first peer kept reading continuous child output during "
         "the drain", got0.count(b".") >= 20),
        ("empty-RX telnet FIN: session 0 closed within 10 s despite "
         "continuous child output", held[0] is not None and held[0] < 10),
        ("empty-RX telnet FIN: session 1 closed within 10 s as well",
         held[1] is not None and held[1] < 10),
        ("each child was reaped and the single slot readmitted the "
         "next client",
         h[0].get("close", 0) > 0 and h[1].get("close", 0) > 0 and
         h[1].get("connect", 0) > h[0]["close"] and
         h[2].get("connect", 0) > h[1]["close"] and h[2].get("bytes", 0) > 0),
    ]
    return checks, {"http": http, "held_seconds": held,
                    "drain0_dots": got0.count(b".")}


def case_fin_late(card):
    c = card.copy("fin-late")
    d = card.tmp / "fin-late"
    d.mkdir(exist_ok=True)
    cmdline = d / "noinetd"
    cmdline.write_text("noinetd\n")
    card.put(cmdline, "/boot/cmdline", disk=c)
    conf = d / "late.conf"
    conf.write_text("23 tcp /bin/a2wirelate\n")
    card.put(conf, "/root/late.conf", disk=c)
    body = (b"p" * 30 + b"\r") * LATE_LINES
    helper = card.compile_probe("a2wirelate", "WIREPROBE_LATE")
    card.put(helper, "/bin/a2wirelate", mode="755", disk=c, gid=2048)
    keys = d / "late.keys"
    keys.write_bytes(T.BURST + body + T.END_BURST + T.NOPROMPT + T.HANGUP)
    log, saved = card.simrun(
        "fin-late", c,
        ["--on", "a2e0$",
         "inetd --direct -f /root/late.conf >/root/inetd-late.log 2>&1 &\\r",
         "--w5100-type", "23", str(keys), str(d / "late.res"), "0"],
        150_000_000)
    typ = T.parse_w5type(log)
    got = plain(card.read(saved, "/root/late.out") or b"").decode("latin1").split()
    # the telnet decoder hands the child LF for the client's CR
    want = [str(len(body)), str(sum(body.replace(b"\r", b"\n")) & 0xFFFF)]
    checks = [
        ("the client pasted, then sent FIN",
         bool(typ.get(0, {}).get("hung")) and typ[0]["bursts"] == 1),
        ("a child silent for 2 s after the FIN still gets all of the input",
         got == want),
    ]
    return checks, {"got": got, "want": want}


def case_half_close(card):
    c = card.copy("half-close")
    d = card.tmp / "half-close"
    d.mkdir(exist_ok=True)
    cmdline = d / "noinetd"
    cmdline.write_text("noinetd\n")
    card.put(cmdline, "/boot/cmdline", disk=c)
    conf = d / "half.conf"
    conf.write_text("7000 tcp /bin/a2wirehalf\n")
    card.put(conf, "/root/half.conf", disk=c)
    helper = card.compile_probe("a2wirehalf", "WIREPROBE_HALF")
    card.put(helper, "/bin/a2wirehalf", mode="755", disk=c, gid=2048)
    keys = d / "half.keys"
    keys.write_bytes(T.BURST + b"ping\r" + T.END_BURST + T.NOPROMPT + T.HANGUP)
    res = d / "res"
    log, _ = card.simrun(
        "half-close", c,
        ["--on", "a2e0$",
         "inetd --direct -f /root/half.conf >/root/inetd-half.log 2>&1 &\\r",
         "--w5100-type", "7000", str(keys), str(res), "0"],
        150_000_000)
    typ = T.parse_w5type(log)
    got = res.read_bytes() if res.exists() else b""
    # The model sends CR NUL; the service's text-mode read gets CR as LF.
    sent = b"ping\n\0"
    want = b"$ %d %d\n" % (len(sent), sum(sent))
    http = parse_w5http(log)
    checks = [
        ("the raw client sent its request, then FIN",
         bool(typ.get(0, {}).get("hung")) and typ[0]["bursts"] == 1),
        ("the read-to-EOF service's late reply arrives complete",
         got == want),
        ("the server then closed the session",
         bool(http) and http[0]["close"] > 0),
    ]
    return checks, {"got": got.decode("latin1"), "want": want.decode("latin1")}


def case_login_gate(card):
    c = card.copy("login-gate")
    d = card.tmp / "login-gate"
    d.mkdir(exist_ok=True)
    old = card.read(c, "/etc/rc.conf") or b""
    text = "".join(l + "\n" for l in old.decode("ascii").splitlines()
                   if not l.startswith("LOGIN_REQUIRED"))
    text += "LOGIN_REQUIRED=YES\n"
    rc = d / "rc.conf"
    rc.write_text(text)
    subprocess.run([card.a2minix, "rm", str(c), "/etc/rc.conf"], check=True)
    card.put(rc, "/etc/rc.conf", disk=c)
    req = d / "req"
    req.write_bytes(b"root\r\nwrongpw\r\necho NOAUTH >/root/noauth\r\n")
    res = d / "res"
    log, saved = card.simrun(
        "login-gate", c, ["--w5100-http", "23", str(req), str(res)],
        150_000_000)
    got = res.read_bytes() if res.exists() else b""
    checks = [
        ("the session starts /bin/login, not a shell",
         b"ogin" in got and b"a2e0$" not in got and b"# " not in got),
        ("shell commands do not run without authentication",
         card.read(saved, "/root/noauth") is None),
    ]
    return checks, {"response": got.decode("latin1")}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", required=True)
    ap.add_argument("--sp", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("--out", default=None)
    ap.add_argument("--cases", default=",".join(CASES))
    ap.add_argument("--json", default=None)
    ap.add_argument("--timeout", type=int, default=900)
    args = ap.parse_args()
    cases = [c for c in args.cases.split(",") if c]
    if any(c not in CASES for c in cases):
        print("check-a2-3525-inetd-event-sim: unknown case (have %s)" %
              ",".join(CASES), file=sys.stderr)
        return 2
    for p in (args.sim, args.sp, args.image,
              str(Path(args.root) / "build/tools/a2minix")):
        if not os.path.exists(p):
            print("check-a2-3525-inetd-event-sim: missing %s" % p, file=sys.stderr)
            return 2
    if args.out:
        os.makedirs(args.out, exist_ok=True)
    tmp = Path(args.out) if args.out else Path(
        tempfile.mkdtemp(prefix="a2-3525-event-"))
    card = Card(tmp, args)
    fn = {"concurrent": case_concurrent, "relisten": case_relisten,
          "peer-fin": case_peer_fin, "reap": case_reap, "quotas": case_quotas,
          "half-close": case_half_close, "login-gate": case_login_gate,
          "line-ends": case_line_ends, "bulk": case_bulk,
          "full-duplex": case_full_duplex, "fin-stuck": case_fin_stuck,
          "fin-late": case_fin_late, "fin-drain": case_fin_drain}
    report, bad, err, total = {}, [], [], 0
    for name in cases:
        try:
            checks, data = fn[name](card)
        except (RuntimeError, subprocess.TimeoutExpired, OSError) as e:
            print("check-a2-3525-inetd-event-sim: %s: setup error: %s" %
                  (name, e), file=sys.stderr)
            err.append(name)
            report[name] = {"verdict": "ERROR", "error": str(e)}
            continue
        ok = all(v for _, v in checks)
        total += len(checks)
        if not ok:
            bad.append(name)
        print("== %s: %s" % (name, "PASS" if ok else "FAIL"))
        for what, v in checks:
            print("  %s %s" % ("ok  " if v else "FAIL", what))
        print("  data: %s" % json.dumps(data, sort_keys=True, default=str))
        report[name] = {"verdict": "PASS" if ok else "FAIL",
                        "checks": [[w, bool(v)] for w, v in checks],
                        "data": data}
    verdict = "ERROR" if err else "FAIL" if bad else "PASS"
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"cases": report, "verdict": verdict,
                       "image": os.path.abspath(args.image)},
                      f, indent=2, sort_keys=True, default=str)
    print("check-a2-3525-inetd-event-sim: %s (%d checks)" % (verdict, total))
    if not args.out:
        shutil.rmtree(tmp, ignore_errors=True)
    return 2 if err else 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
