#!/bin/bash
# test-a2hid.sh -- deterministic host tests for tools/a2hid.py (A2-2035/A2-2105).
# Mock PTY/loopback only: no serial hardware, no /dev/ttyACM*, no MAME.
set -u
cd "$(dirname "$0")/.." || exit 1
export PATH="/usr/bin:/bin:$PATH"
TMPD=$(mktemp -d /tmp/a2hid-test-XXXXXX) || exit 1
cleanup() { rm -rf "$TMPD"; }
trap cleanup EXIT

python3 -B - <<'PY'
import importlib.util, os, pty, select, subprocess, sys, threading, time
sys.path.insert(0, "tools")
spec = importlib.util.spec_from_file_location("a2hid", "tools/a2hid.py")
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
fails = []
def check(name, cond, extra=""):
    print(("PASS " if cond else "FAIL ") + name + (f" {extra}" if extra and not cond else ""))
    if not cond: fails.append(name)

# Frame codec: exact bytes, checksum = sum & 0xFF over all preceding bytes.
f = m.encode_frame(0x02, m.hid_report(0, (0x04,)))
exp = bytes([0x57,0xAB,0x00,0x02,0x08, 0x00,0x00,0x04,0,0,0,0,0])
exp += bytes([sum(exp) & 0xFF])
check("frame exact bytes+checksum", f == exp, f.hex())
check("decode roundtrip", m.decode_frame(f) == (0x02, m.hid_report(0,(0x04,))))
for name, bad in [("bad header", b"\x00\xab"+f[2:]), ("bad checksum", f[:-1]+b"\x00"),
                  ("truncated", f[:-1]), ("bad length", f[:4]+b"\x09"+f[5:]), ("empty", b"")]:
    try: m.decode_frame(bad); ok = False
    except m.FrameError: ok = True
    check(f"decode rejects {name}", ok)
try: m.decode_frame(f, expected_addr=1); ok = False
except m.FrameError: ok = True
check("decode rejects wrong address", ok)
check("mouse rel report", m.mouse_rel_report(1, 10, -5, 1) == bytes([1,1,10,0xFB,1]))
check("mouse abs report", m.mouse_abs_report(2, 0x123, 0x0ABC, -1) == bytes([2,2,0x23,1,0xBC,10,0xFF]))
check("mouse click frames", len(m.mouse_click_frames("left")) == 2)
check("decode hid report", m.decode_hid_report(m.hid_report(2,(0x04,))) == (2,(0x04,)))
check("decode mouse rel", m.decode_mouse_rel_report(m.mouse_rel_report(1,10,-5,1)) == (1,10,-5,1))
check("decode mouse abs", m.decode_mouse_abs_report(m.mouse_abs_report(2,0x123,0xABC,-1)) == (2,0x123,0xABC,-1))
check("decode_frames concat", m.decode_frames(f + f) == [m.decode_packet(f)]*2)
try: m.decode_mouse_abs_report(bytes([2,0,0,0x10,0,0,0])); check("decode mouse abs rejects 4096", False)
except m.FrameError: check("decode mouse abs rejects 4096", True)

# HID report shape
check("report 8 bytes", len(m.hid_report(3,(1,2))) == 8 and m.hid_report(3,(1,2))[2:] == bytes([1,2,0,0,0,0]))

# ASCII mapping incl. modifiers
cases = {"a":(0,0x04), "z":(0,0x1D), "A":(2,0x04), "Z":(2,0x1D), "1":(0,0x1E), "0":(0,0x27),
         "!":(2,0x1E), " ": (0,0x2C), "-":(0,0x2D), "_":(2,0x2D), "/":(0,0x38), "?":(2,0x38),
         "\r":(0,0x28), "\n":(0,0x28), "\t":(0,0x2B), "\x1b":(0,0x29),
         "\x7f":(0,0x2A), "\x08":(0,0x2A),
         "\x01":(1,0x04), "\x03":(1,0x06), "\x15":(1,0x18), "\x1a":(1,0x1D)}
for ch, want in cases.items():
    check(f"map {ch!r}", m.char_to_events(ch) == [want], str(m.char_to_events(ch)))
try: m.char_to_events("é"); check("unmapped char rejected", False)
except ValueError: check("unmapped char rejected", True)

# Named keys
check("key ctrl-c", m.parse_key_name("ctrl-c") == [(1,0x06)])
check("key ctrl-u", m.parse_key_name("ctrl-u") == [(1,0x18)])
check("key up", m.parse_key_name("up") == [(0,0x52)])
check("key openapple-a", m.parse_key_name("openapple-a") == [(8,0x04)])

# Press+release pairing
frames = m.events_to_frames(m.text_to_events("Ab"))
check("press/release count", len(frames) == 4)
rels = frames[1::2]
check("all releases zero report", all(m.decode_frame(x)[1] == bytes(8) for x in rels))

# Reset combo refusal + override
combo = m.parse_key_name("ctrl-openapple-reset")
try: m.events_to_frames(combo); check("reset combo refused", False)
except m.Refused: check("reset combo refused", True)
check("reset combo override", len(m.events_to_frames(combo, allow_reset_combo=True)) == 2)

# Dry-run transport + CLI
t = m.DryRunTransport()
sent = m.send_events(t, m.text_to_events("Hi"), delay_ms=1)
check("dry-run transport frames", len(sent) == 4 and len(t.frames) == 4)
r = subprocess.run([sys.executable,"-B","tools/a2hid.py","--dry-run","Hi"],capture_output=True,text=True)
lines = r.stdout.strip().splitlines()
check("cli dry-run", r.returncode == 0 and len(lines) == 4 and all(len(x)==28 for x in lines), r.stderr)
r_mouse = subprocess.run([sys.executable,"-B","tools/a2hid.py","--dry-run","--mouse-move=10,-5","--mouse-click","left","--mouse-wheel","1","--mouse-abs","100,200"],capture_output=True,text=True)
mouse_lines = r_mouse.stdout.strip().splitlines()
check("cli mouse dry-run", r_mouse.returncode == 0 and len(mouse_lines) == 5, r_mouse.stderr)
r2 = subprocess.run([sys.executable,"tools/a2hid.py","--dry-run","--key","ctrl-openapple-reset"],
                    capture_output=True,text=True)
check("cli reset refused exit1", r2.returncode == 1, str(r2.returncode))
r3 = subprocess.run([sys.executable,"tools/a2hid.py","--dry-run","--key","bogus"],capture_output=True,text=True)
check("cli bad key exit2", r3.returncode == 2, str(r3.returncode))

# PTY loopback: responder validates checksums and replies; drive via --pty CLI path transport
master, slave = pty.openpty()
slave_name = os.ttyname(slave)
received, errors = [], []
stop = threading.Event()
def responder():
    buf = b""
    while not stop.is_set():
        rdy,_,_ = select.select([master],[],[],0.2)
        if not rdy: continue
        try: chunk = os.read(master, 64)
        except OSError: break
        if not chunk: break
        buf += chunk
        while len(buf) >= 6:
            ln = buf[4]
            if len(buf) < ln + 6: break
            frame, buf = buf[:ln+6], buf[ln+6:]
            received.append(frame)
            try:
                cmd, data = m.decode_frame(frame)
                os.write(master, m.encode_frame((cmd | 0x80) & 0xFF, b"\x00"))
            except m.FrameError as e:
                errors.append(str(e)); os.write(master, b"\xde\xad\xbe\xef")
th = threading.Thread(target=responder, daemon=True); th.start()
tr = m.SerialTransport(slave_name, timeout=2.0)
m.send_events(tr, m.text_to_events("OK"), delay_ms=1)
tr.close(); time.sleep(0.3); stop.set(); th.join(timeout=2)
os.close(master); os.close(slave)
check("pty loopback frames", len(received) == 4 and not errors, f"{len(received)} {errors}")
check("pty loopback releases", all(m.decode_frame(x)[1]==bytes(8) for x in received[1::2]))

# Malformed reply fails closed: second key must not be sent after bad reply.
class BadTransport(m.DryRunTransport):
    def __init__(self): super().__init__(); self.n = 0
    def read_frame(self, cmd): self.n += 1; raise m.DeviceError("malformed reply")
bt = BadTransport()
try: m.send_events(bt, m.text_to_events("ABC")); ok = False
except m.DeviceError: ok = True
check("malformed reply fail-closed", ok and len(bt.frames) == 1, str(len(bt.frames)))

print("FAILURES:", fails if fails else "none")
sys.exit(1 if fails else 0)
PY

rc=$?
# Pure-host unittest suite (mock serial + PTY loopback, tools/test-a2hid.py).
python3 -B tools/test-a2hid.py || rc=1
# Golden-vector protocol suite (hardcoded frames, fake serial only).
python3 -B tools/test-a2hid-protocol.py || rc=1
python3 -B tools/test-a2hid-hardening.py || rc=1
# A2-2418/A2-2450 probed regression edges (pure host).
python3 -B tools/test-a2hid-regressions.py || rc=1
# Byte-identical determinism: dry-run output twice must match exactly.
python3 -B tools/a2hid.py --dry-run "Deterministic-123!" --key ctrl-c --key up > "$TMPD/one.txt" || rc=1
python3 -B tools/a2hid.py --dry-run "Deterministic-123!" --key ctrl-c --key up > "$TMPD/two.txt" || rc=1
if cmp -s "$TMPD/one.txt" "$TMPD/two.txt"; then echo "PASS dry-run byte-identical x2"; else echo "FAIL dry-run differs"; rc=1; fi
[ $rc -eq 0 ] && echo "test-a2hid: PASS" || echo "test-a2hid: FAIL"
exit $rc
