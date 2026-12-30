package wpuhil

import (
	"bufio"
	"encoding/binary"
	"hash/crc32"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
)

// ---- guest model: drives the register file only through the tap RPC -------

type guest struct {
	t    *testing.T
	c    net.Conn
	seq  byte
	rseq byte
}

func (g *guest) rpc(op, off, val byte) byte {
	g.t.Helper()
	g.rseq++
	if _, err := g.c.Write([]byte{op, off, val, g.rseq}); err != nil {
		g.t.Fatal(err)
	}
	var r [4]byte
	if _, err := ioReadFull(g.c, r[:]); err != nil {
		g.t.Fatal(err)
	}
	if r[0] != RpcOK || r[2] != g.rseq {
		g.t.Fatalf("rpc %c %x: st=%d seq=%d", op, off, r[0], r[2])
	}
	return r[1]
}

func (g *guest) rd(off byte) byte { return g.rpc(OpRead, off, 0) }
func (g *guest) wr(off, v byte)   { g.rpc(OpWrite, off, v) }
func (g *guest) sendRaw(b []byte) {
	for _, v := range b {
		for g.rd(RegTXFree) == 0 {
		}
		g.wr(RegTX, v)
	}
}

// recv pops exactly one frame the way a 65C02 driver would: RXCNT, then RX.
func (g *guest) recv() Frame {
	g.t.Helper()
	var b []byte
	for i := 0; i < 100000; i++ {
		for n := g.rd(RegRXCnt); n > 0; n-- {
			b = append(b, g.rd(RegRX))
		}
		if l := FrameLen(b); l > 0 && len(b) >= l {
			f, _, err := Parse(b)
			if err != nil {
				g.t.Fatalf("guest parse: %v (%x)", err, b)
			}
			return f
		}
	}
	g.t.Fatalf("guest: no frame (have %x)", b)
	return Frame{}
}

func (g *guest) req(typ byte, payload []byte) Frame {
	g.seq++
	g.sendRaw(Frame{Type: typ, Seq: g.seq, Payload: payload}.Encode())
	f := g.recv()
	if f.Seq != g.seq {
		g.t.Fatalf("type %02x: answered seq %d want %d", typ, f.Seq, g.seq)
	}
	return f
}

func ioReadFull(c net.Conn, b []byte) (int, error) {
	n := 0
	for n < len(b) {
		m, err := c.Read(b[n:])
		n += m
		if err != nil {
			return n, err
		}
	}
	return n, nil
}

func attach(t *testing.T, rf *RegFile) *guest {
	a, b := net.Pipe()
	go func() { _ = Serve(rf, b, b); b.Close() }()
	t.Cleanup(func() { a.Close() })
	g := &guest{t: t, c: a}
	if v := g.rpc(OpHello, 0, ProtoVersion); v != ProtoVersion {
		t.Fatalf("hello version %d", v)
	}
	return g
}

// ---- host twin -------------------------------------------------------------

func repoRoot(t *testing.T) string {
	_, f, _, _ := runtime.Caller(0)
	return filepath.Clean(filepath.Join(filepath.Dir(f), "..", ".."))
}

func buildDaemon(t *testing.T) string {
	t.Helper()
	if _, err := exec.LookPath("cc"); err != nil {
		t.Skip("no C compiler")
	}
	root := repoRoot(t)
	rp := filepath.Join(root, "firmware/wpu-rp2350")
	rt := filepath.Join(root, "firmware/wpu-runtime")
	out := filepath.Join(t.TempDir(), "host_cdc_daemon")
	args := []string{"-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
		"-I", rp + "/include", "-I", rt + "/include", "-o", out}
	for _, s := range []string{"tests/host_cdc_daemon.c", "src/wpu_crc.c", "src/wpu_ring.c",
		"src/wpu_proto.c", "src/wpu_board_a2pico2.c", "src/wpu_board_cogs.c",
		"src/wpu_board_cogs_open.c", "src/wpu_usb_cdc.c"} {
		args = append(args, filepath.Join(rp, s))
	}
	for _, s := range []string{"wpu_verify.c", "wpu_vm.c", "wpu_rp2350_bridge.c"} {
		args = append(args, filepath.Join(rt, "src", s))
	}
	if o, err := exec.Command("cc", args...).CombinedOutput(); err != nil {
		t.Fatalf("build host_cdc_daemon: %v\n%s", err, o)
	}
	return out
}

func startTwin(t *testing.T, daemon string) string {
	t.Helper()
	cmd := exec.Command(daemon, "pty", "--seconds", "60")
	stdout, _ := cmd.StdoutPipe()
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = cmd.Process.Signal(os.Interrupt); _ = cmd.Wait() })
	sc := bufio.NewScanner(stdout)
	var pty string
	for sc.Scan() {
		ln := sc.Text()
		if strings.HasPrefix(ln, "PTY ") {
			pty = strings.Fields(ln)[1]
		}
		if ln == "READY" {
			break
		}
	}
	go func() {
		for sc.Scan() {
		}
	}()
	if pty == "" {
		t.Fatal("twin printed no PTY")
	}
	return pty
}

func TestCRC16Check(t *testing.T) {
	if got := CRC16([]byte("123456789")); got != 0x29B1 {
		t.Fatalf("crc16 %04x", got)
	}
}

func TestDevicePathPolicy(t *testing.T) {
	for _, p := range []string{"/dev/ttyUSB0", "/dev/sda", "/media/x/RP2350/fw.uf2", "/dev/pts/3"} {
		if CheckDevicePath(p, false) == nil {
			t.Errorf("%s accepted", p)
		}
	}
	if CheckDevicePath("/dev/ttyUSB0", true) == nil {
		t.Error("ttyUSB0 accepted with AllowPTY")
	}
	if CheckDevicePath("/dev/ttyACM0", false) != nil || CheckDevicePath("/dev/pts/3", true) != nil {
		t.Error("valid path refused")
	}
}

// fakeBE fails the test if anything at all reaches it.
type fakeBE struct{ t *testing.T }

func (f fakeBE) Transact([]byte, time.Duration) (Frame, error) {
	f.t.Fatal("frame reached the backend")
	return Frame{}, nil
}
func (fakeBE) Close() error { return nil }

func TestRegFileLocalRegisters(t *testing.T) {
	rf := NewRegFile(fakeBE{t}, 0x0001, time.Second)
	g := attach(t, rf)
	if g.rd(RegID0) != 'W' || g.rd(RegID1) != 'P' || g.rd(RegABILo) != 1 || g.rd(RegABIHi) != 0 {
		t.Fatal("ID/ABI")
	}
	if g.rd(RegRXCnt) != 0 || g.rd(RegTXFree) != 255 || g.rd(RegScratch) != 0 {
		t.Fatal("reset values")
	}
	g.wr(RegScratch, 0x5A)
	if g.rd(RegScratch) != 0x5A {
		t.Fatal("scratch")
	}
	// Fail closed: garbage, wrong version, oversize length, refused type.
	g.sendRaw([]byte{0x00, 0x13})
	if g.rd(RegStatus) != StBadMagic || g.rd(RegRXCnt) != 0 {
		t.Fatal("bad magic not rejected locally")
	}
	g.sendRaw([]byte{Magic0, Magic1, 0x09, TPing, 7, 0, 0, 0})
	if f := g.recv(); f.Type != TFault || f.Status != StBadVersion || f.Seq != 7 {
		t.Fatalf("bad version: %+v", f)
	}
	g.sendRaw([]byte{Magic0, Magic1, WireVer, TEcho, 8, 0, 0x01, 0x01})
	if f := g.recv(); f.Type != TFault || f.Status != StBadLen {
		t.Fatalf("bad len: %+v", f)
	}
	for _, typ := range []byte{0x30, 0x7F, 0xF0, 0x81, 0x05} {
		if f := g.req(typ, nil); f.Type != TFault || f.Status != StBridgeRefused {
			t.Fatalf("type %02x not refused: %+v", typ, f)
		}
	}
	if rf.C.FramesForwarded != 0 || rf.C.FramesRefused != 5 || rf.C.FramesMalformedLocal != 3 {
		t.Fatalf("counters %+v", rf.C)
	}
	if g.rd(RegRX) != 0 || rf.C.RXUnderflow != 1 {
		t.Fatal("underflow")
	}
}

func TestEndToEndHostTwin(t *testing.T) {
	daemon := buildDaemon(t)
	pty := startTwin(t, daemon)

	lock := filepath.Join(t.TempDir(), "acm.lock")
	be, err := OpenDevice(pty, DeviceOpts{LockPath: lock, AllowPTY: true})
	if err != nil {
		t.Fatal(err)
	}
	defer be.Close()
	// Exclusivity: a second owner of the same tty or the same lock is refused.
	if b2, err := OpenDevice(pty, DeviceOpts{AllowPTY: true}); err == nil {
		b2.Close()
		t.Fatal("second open of the tty succeeded")
	}
	if b3, err := OpenDevice(pty, DeviceOpts{LockPath: lock, AllowPTY: true}); err == nil {
		b3.Close()
		t.Fatal("second holder of the lock file succeeded")
	}

	id, err := Identify(be, 2*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	if id.BoardID != BoardA2Pico2 {
		t.Fatalf("board %04x", id.BoardID)
	}
	rf := NewRegFile(be, id.ABI, 2*time.Second)
	g := attach(t, rf)

	if f := g.req(TPing, nil); f.Type != TPing|RspBit || f.Status != StOK {
		t.Fatalf("PING %+v", f)
	}
	caps := g.req(TCaps, nil)
	if caps.Type != TCaps|RspBit || len(caps.Payload) != 20 || binary.LittleEndian.Uint16(caps.Payload) != BoardA2Pico2 {
		t.Fatalf("CAPS %+v", caps)
	}
	echo := make([]byte, 256)
	for i := range echo {
		echo[i] = byte(i*7 + 3)
	}
	if f := g.req(TEcho, echo); string(f.Payload) != string(echo) {
		t.Fatal("ECHO 256 mismatch")
	}

	// Bad CRC is forwarded: the firmware's own FAULT/resync path answers.
	bad := Frame{Type: TPing, Seq: 0x42}.Encode()
	bad[len(bad)-1] ^= 0xFF
	g.sendRaw(bad)
	if f := g.recv(); f.Type != TFault || f.Status != StBadCRC {
		t.Fatalf("bad CRC: %+v", f)
	}
	if f := g.req(TPing, nil); f.Type != TPing|RspBit {
		t.Fatal("no resync after bad CRC")
	}
	// Refused type never reaches the twin.
	fw := rf.C.FramesForwarded
	if f := g.req(0x31, []byte{1, 2, 3}); f.Status != StBridgeRefused || rf.C.FramesForwarded != fw {
		t.Fatalf("refused type forwarded: %+v", f)
	}

	// crc32.wpu upload + exec (A2-1905 module image).
	mods := t.TempDir()
	if o, err := exec.Command(daemon, "emit-modules", mods).CombinedOutput(); err != nil {
		t.Fatalf("emit-modules: %v %s", err, o)
	}
	img, err := os.ReadFile(filepath.Join(mods, "crc32.wpu"))
	if err != nil {
		t.Fatal(err)
	}
	modID := binary.LittleEndian.Uint32(img[8:])
	p := binary.LittleEndian.AppendUint32(nil, modID)
	p = binary.LittleEndian.AppendUint16(p, uint16(len(img)))
	if f := g.req(0x20, p); f.Status != 0 {
		t.Fatalf("LOAD_BEGIN %02x", f.Status)
	}
	for off := 0; off < len(img); off += 64 {
		end := min(off+64, len(img))
		c := binary.LittleEndian.AppendUint16(nil, uint16(off))
		if f := g.req(0x21, append(c, img[off:end]...)); f.Status != 0 {
			t.Fatalf("LOAD_CHUNK %02x", f.Status)
		}
	}
	if f := g.req(0x22, nil); f.Status != 0 {
		t.Fatalf("LOAD_END %02x", f.Status)
	}
	in := []byte("123456789")
	e := binary.LittleEndian.AppendUint32(nil, modID)
	e = binary.LittleEndian.AppendUint16(e, uint16(len(in)))
	e = binary.LittleEndian.AppendUint16(e, 0)
	r := g.req(0x23, append(e, in...))
	if r.Status != 0 || len(r.Payload) < 4 {
		t.Fatalf("EXEC %+v", r)
	}
	got := binary.LittleEndian.Uint32(r.Payload)
	if got != 0xCBF43926 || got != crc32.ChecksumIEEE(in) {
		t.Fatalf("crc32.wpu = %08x", got)
	}
	t.Logf("crc32.wpu exec = 0x%08X; counters %+v", got, rf.C)

	// Soft reset over CTRL: flushes FIFOs and the twin ACKs RESET.
	g.wr(RegCtrl, CtrlSoftReset)
	if g.rd(RegStatus) != StReset || g.rd(RegRXCnt) != 0 || rf.C.SoftResets != 1 {
		t.Fatal("soft reset")
	}
	if rf.C.Timeouts != 0 || rf.C.IOErrors != 0 || rf.C.RXUnderflow != 0 {
		t.Fatalf("faults %+v", rf.C)
	}
}
