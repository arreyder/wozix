package vjhc

// Differential test: the C core in os/maux/netd/vjhc.c must agree with this Go
// package byte-for-byte on a whole conversation, because the target runs the C
// and the gateway (or a TUN bridge) runs the Go. The C side is driven through
// os/maux/netd/vjhc_trace.c, a line-oriented harness.

import (
	"bufio"
	"encoding/hex"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

type cHarness struct {
	cmd *exec.Cmd
	in  io.WriteCloser
	out *bufio.Reader
}

func startCHarness(t *testing.T) *cHarness {
	t.Helper()
	if _, err := exec.LookPath("gcc"); err != nil {
		t.Skip("gcc is not available")
	}
	dir := t.TempDir()
	bin := filepath.Join(dir, "vjhc_trace")
	src := filepath.Join("..", "..", "os", "maux", "netd")
	build := exec.Command("gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-O2",
		"-I", src, "-o", bin,
		filepath.Join(src, "vjhc_trace.c"), filepath.Join(src, "vjhc.c"))
	if out, err := build.CombinedOutput(); err != nil {
		t.Fatalf("building the C harness: %v\n%s", err, out)
	}
	cmd := exec.Command(bin)
	stdin, err := cmd.StdinPipe()
	if err != nil {
		t.Fatal(err)
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	cmd.Stderr = os.Stderr
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	h := &cHarness{cmd: cmd, in: stdin, out: bufio.NewReader(stdout)}
	t.Cleanup(func() {
		fmt.Fprintln(h.in, "Q")
		h.in.Close()
		_ = cmd.Wait()
	})
	return h
}

func (h *cHarness) line(cmd string) string {
	if _, err := fmt.Fprintln(h.in, cmd); err != nil {
		panic(err)
	}
	s, err := h.out.ReadString('\n')
	if err != nil {
		panic(err)
	}
	return strings.TrimSpace(s)
}

// tcpPacket builds a minimal IPv4+TCP datagram (checksums need not be correct:
// the VJHC core never verifies the TCP checksum, only its own IP rebuild).
func tcpPacket(src, dst [4]byte, sport, dport uint16, seq, ack uint32, flags byte, win, cksum uint16, data []byte) []byte {
	total := 40 + len(data)
	p := make([]byte, total)
	p[0] = 0x45
	p[2], p[3] = byte(total>>8), byte(total)
	p[4], p[5] = 0, 1
	p[8] = 64
	p[9] = 6
	copy(p[12:16], src[:])
	copy(p[16:20], dst[:])
	p[20], p[21] = byte(sport>>8), byte(sport)
	p[22], p[23] = byte(dport>>8), byte(dport)
	p[24], p[25] = byte(seq>>24), byte(seq>>16)
	p[26], p[27] = byte(seq>>8), byte(seq)
	p[28], p[29] = byte(ack>>24), byte(ack>>16)
	p[30], p[31] = byte(ack>>8), byte(ack)
	p[32] = 0x50
	p[33] = flags
	p[34], p[35] = byte(win>>8), byte(win)
	p[36], p[37] = byte(cksum>>8), byte(cksum)
	copy(p[40:], data)
	return p
}

func conversation() [][]byte {
	var out [][]byte
	src := [4]byte{10, 77, 0, 2}
	dst := [4]byte{10, 77, 0, 1}
	payload := make([]byte, 200)
	for i := range payload {
		payload[i] = byte('a' + i%26)
	}
	// Handshake, then a bulk exchange on a second connection, then interactive
	// echoes, a retransmission, a FIN, an urgent packet and a pure ACK.
	out = append(out, tcpPacket(src, dst, 0x1234, 0x17, 1000, 0, 0x02, 4096, 0x1111, nil))
	out = append(out, tcpPacket(dst, src, 0x17, 0x1234, 2000, 1001, 0x12, 4096, 0x2222, nil))
	out = append(out, tcpPacket(src, dst, 0x1234, 0x17, 1001, 2001, 0x10, 4096, 0x3333, nil))
	seq, ack := uint32(1001), uint32(2001)
	for i := 0; i < 6; i++ { // bulk: 200-byte segments, ACK every second
		flags := byte(0x18)
		var data []byte
		if i%2 == 0 {
			data = payload
			seq += 200
		}
		ack += uint32(i * 10)
		out = append(out, tcpPacket(src, dst, 0x1234, 0x17, seq, ack, flags, 4096, uint16(0x4000+i), data))
	}
	out = append(out, tcpPacket(src, dst, 0x1234, 0x17, seq, ack, 0x10, 4096, 0x5555, nil))
	out = append(out, tcpPacket(src, dst, 0x9999, 0x17, 1, 0, 0x02, 1024, 0x6666, nil)) // a second slot
	out = append(out, tcpPacket(src, dst, 0x9999, 0x17, 2, 1, 0x18, 1024, 0x7777, payload[:64]))
	out = append(out, tcpPacket(src, dst, 0x1234, 0x17, seq-200, ack, 0x18, 4096, 0x8888, payload)) // retransmit
	out = append(out, tcpPacket(src, dst, 0x1234, 0x17, 1, 2, 0x02, 4096, 0x9999, nil))             // unknown conn
	out = append(out, tcpPacket(dst, src, 0x17, 0x1234, 9000, 9001, 0x11, 4096, 0xAAAA, nil))       // FIN
	return out
}

func TestDifferentialAgainstC(t *testing.T) {
	h := startCHarness(t)
	packets := conversation()

	// Phase 1: the C compressor must produce exactly what Go produces.
	gc := &Compressor{}
	h.line("R")
	types := make([]byte, 0, len(packets))
	links := make([][]byte, 0, len(packets))
	compressed := 0
	for i, p := range packets {
		gt, gb := gc.Compress(p)
		reply := h.line("C " + hex.EncodeToString(p))
		if !strings.HasPrefix(reply, "T ") {
			t.Fatalf("packet %d: C compress failed: %q", i, reply)
		}
		f := strings.Fields(reply)
		ct, err := hex.DecodeString(f[1])
		if err != nil || len(ct) != 1 {
			t.Fatalf("packet %d: bad C type %q", i, f[1])
		}
		cb, err := hex.DecodeString(f[2])
		if err != nil {
			t.Fatalf("packet %d: bad C body %q", i, f[2])
		}
		if ct[0] != gt {
			t.Fatalf("packet %d: type mismatch: C %#02x, Go %#02x", i, ct[0], gt)
		}
		if hex.EncodeToString(cb) != hex.EncodeToString(gb) {
			t.Fatalf("packet %d: compressed bytes differ\nC  %x\nGo %x", i, cb, gb)
		}
		if gt == TypeCompressedTCP {
			compressed++
		}
		types = append(types, ct[0])
		links = append(links, cb)
	}
	if compressed == 0 {
		t.Fatal("the conversation never compressed: the differential proves nothing")
	}
	t.Logf("%d packets, %d compressed, byte-identical to the C compressor", len(packets), compressed)

	// Phase 2: both decompressors must rebuild the same datagrams, in order.
	gd := &Decompressor{}
	h.line("R")
	okParts := 0
	for i := range links {
		goOut, goErr := gd.Decompress(types[i], links[i])
		reply := h.line(fmt.Sprintf("D %02x %s", types[i], hex.EncodeToString(links[i])))
		cOK := strings.HasPrefix(reply, "H ")
		if (goErr == nil) != cOK {
			t.Fatalf("packet %d: success mismatch: Go err=%v, C %q", i, goErr, reply)
		}
		if goErr != nil {
			continue
		}
		cb, err := hex.DecodeString(strings.TrimPrefix(reply, "H "))
		if err != nil {
			t.Fatalf("packet %d: bad C output %q", i, reply)
		}
		if hex.EncodeToString(cb) != hex.EncodeToString(goOut) {
			t.Fatalf("packet %d: decompressed bytes differ\nC  %x\nGo %x", i, cb, goOut)
		}
		okParts++
	}
	if okParts != len(links) {
		t.Fatalf("only %d of %d packets decompressed", okParts, len(links))
	}

	// Phase 3: LinkError must make both toss compressed packets, and the first
	// uncompressed packet must resynchronise both. Reset, replay the recorded
	// link packets so both decompressors hold the same contexts, then break the
	// link and feed a compressed packet.
	lastCompressed := -1
	for i, ty := range types {
		if ty == TypeCompressedTCP {
			lastCompressed = i
		}
	}
	if lastCompressed < 0 {
		t.Fatal("no compressed packet to test the loss path with")
	}
	gd = &Decompressor{}
	h.line("R")
	for i := range links {
		if _, err := gd.Decompress(types[i], links[i]); err != nil {
			t.Fatalf("replay %d: %v", i, err)
		}
		if !strings.HasPrefix(h.line(fmt.Sprintf("D %02x %s", types[i], hex.EncodeToString(links[i]))), "H ") {
			t.Fatalf("replay %d: C refused a packet it accepted before", i)
		}
	}
	h.line("L")
	gd.LinkError()
	reply := h.line(fmt.Sprintf("D %02x %s", types[lastCompressed], hex.EncodeToString(links[lastCompressed])))
	if !strings.HasPrefix(reply, "E") {
		t.Fatalf("C did not toss after a link error: %q", reply)
	}
	if _, err := gd.Decompress(types[lastCompressed], links[lastCompressed]); err == nil {
		t.Fatal("Go did not toss after a link error")
	}
	// A packet on a brand-new connection is sent uncompressed and must
	// resynchronise both sides.
	gc = &Compressor{}
	fresh := tcpPacket([4]byte{10, 77, 0, 2}, [4]byte{10, 77, 0, 1}, 0xBEEF, 0x17, 10, 20, 0x18, 1024, 0xCCCC, nil)
	gt, gb := gc.Compress(fresh)
	if gt != TypeUncompressedTCP {
		t.Fatalf("a new connection's first data packet should be TypeUncompressedTCP, got %#02x", gt)
	}
	reply = h.line("C " + hex.EncodeToString(fresh))
	if !strings.HasPrefix(reply, "T 70 ") {
		t.Fatalf("C did not send the new connection uncompressed: %q", reply)
	}
	if _, err := gd.Decompress(gt, gb); err != nil {
		t.Fatalf("Go did not resynchronise: %v", err)
	}
	reply = h.line(fmt.Sprintf("D %02x %s", gt, hex.EncodeToString(gb)))
	if !strings.HasPrefix(reply, "H ") {
		t.Fatalf("C did not resynchronise: %q", reply)
	}
	// And compression resumes on that connection.
	next := tcpPacket([4]byte{10, 77, 0, 2}, [4]byte{10, 77, 0, 1}, 0xBEEF, 0x17, 11, 21, 0x18, 1024, 0xDDDD, []byte("hi"))
	gt2, gb2 := gc.Compress(next)
	if gt2 != TypeCompressedTCP {
		t.Fatalf("compression did not resume: type %#02x", gt2)
	}
	reply = h.line("C " + hex.EncodeToString(next))
	if !strings.HasPrefix(reply, "T 80 ") {
		t.Fatalf("C did not resume compression: %q", reply)
	}
	if !strings.HasPrefix(reply, "T 80 "+hex.EncodeToString(gb2)) {
		t.Fatalf("C compress differs after resync: %q vs %x", reply, gb2)
	}
	goOut, err := gd.Decompress(gt2, gb2)
	if err != nil {
		t.Fatalf("Go after resync: %v", err)
	}
	reply = h.line(fmt.Sprintf("D %02x %s", gt2, hex.EncodeToString(gb2)))
	if !strings.HasPrefix(reply, "H "+hex.EncodeToString(goOut)) {
		t.Fatalf("C decompress differs after resync: %q vs %x", reply, goOut)
	}
}
