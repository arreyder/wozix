package slipbridge

import (
	"bytes"
	"encoding/hex"
	"net"
	"strings"
	"testing"
	"time"
)

// A2-688: the exact wire bytes a2slipd received in A2-687 -- an ICMP echo
// request to 10.77.0.1, the first frame netd ever sent.
const a2688Frame = "7e404500001c00010000400166440a4d00020a4d00010800cc512bad0001ac997e"

func TestA2688ICMPEchoFrameDoesNotPanic(t *testing.T) {
	raw, err := hex.DecodeString(a2688Frame)
	if err != nil {
		t.Fatal(err)
	}
	p := New(Config{IP: apple, Peer: host, MTU: 576})
	dec := &Decoder{}
	handled := 0
	for _, b := range raw {
		typ, body, ferr := dec.Feed(b)
		if ferr != nil {
			t.Fatalf("Feed: %v", ferr)
		}
		if body != nil {
			handled++
			// The regression is the panic, not the verdict: the peer may
			// answer or drop, it must not take the process down.
			_, _, _ = p.Handle(typ, body)
		}
	}
	if handled < 1 {
		t.Fatalf("decoded %d frames, want at least 1", handled)
	}
}

// The A2-687 panic was a port-53 datagram: the default resolver called
// net.DefaultResolver.LookupIP(nil, ...) and the net package dereferenced the
// nil context. A real lookup must be attempted with a bounded context and must
// fail as a DNS error rather than as a nil-pointer panic.
func TestA2688DNSQueryWithDefaultResolverDoesNotPanic(t *testing.T) {
	p := New(Config{IP: apple, Peer: host, MTU: 576}) // no Resolver: the default
	q := buildQuery(t, "a2688.invalid", 0x6880)
	req := buildUDP(host, apple, 40000, UDPDNS, q)

	done := make(chan struct{})
	var ok bool
	go func() {
		defer close(done)
		_, _, ok = p.Handle(TypeIPv4, req) // must not panic
	}()
	select {
	case <-done:
	case <-time.After(30 * time.Second):
		t.Fatal("the DNS lookup did not return")
	}
	if !ok {
		t.Fatal("a resolver failure must still produce a DNS error reply")
	}
	if s := p.Stats(); s.DNSIn != 1 {
		t.Fatalf("counters: %+v", s)
	}
}

// A frame handler that panics for any reason must fail closed: dropped,
// counted, link intact.
func TestA2688HandlerPanicFailsClosed(t *testing.T) {
	p := New(Config{IP: apple, Peer: host, MTU: 576, Resolver: func(string) ([]net.IP, error) {
		panic("resolver exploded")
	}})
	q := buildQuery(t, "panic.test", 0x6881)
	req := buildUDP(host, apple, 40000, UDPDNS, q)

	if _, _, ok := p.handleSafe(TypeIPv4, req); ok {
		t.Fatal("a panicking handler must not report a reply")
	}
	if s := p.Stats(); s.Panics != 1 {
		t.Fatalf("panic was not counted: %+v", s)
	}
	// the peer is still alive afterwards: another frame is still handled
	// (its verdict does not matter, that it returns at all does)
	_, _, _ = p.handleSafe(TypeIPv4, req)
}

func buildICMP(src, dst net.IP, icmp []byte) []byte {
	ip := make([]byte, 20+len(icmp))
	ip[0] = 0x45
	ip[2] = byte((20 + len(icmp)) >> 8)
	ip[3] = byte(20 + len(icmp))
	ip[8] = 64
	ip[9] = 1
	copy(ip[12:16], src.To4())
	copy(ip[16:20], dst.To4())
	copy(ip[20:], icmp)
	return ip
}

var _ = strings.TrimSpace

// A2-695: the gap between bytes must be longer than one character time at
// 9600 8N1 (1.04 ms), or the guest's 6551 never sees the line return to mark
// and locks onto a data bit instead -- one FLAG run came back as 0xE7 bytes.
// A2-698 tried 19200 (0.52 ms/char) and both boots lost the wire, so 9600
// and the 2.5 ms gap stand.
func TestA2695ByteSpacingExceedsCharacterTime(t *testing.T) {
	const charTime = 1042 * time.Microsecond // 9600 8N1
	if PaceGap < charTime+500*time.Microsecond {
		t.Fatalf("PaceGap %v leaves no idle over a %v character", PaceGap, charTime)
	}
	if PreambleFlags != 1 {
		t.Fatalf("preamble is %d flags: a run is what a mis-locked receiver keeps", PreambleFlags)
	}
}

// A2-692: replies must leave a gap between bytes. The guest's 6551 has a
// one-byte receive register and the kernel can lose a byte mid-burst, which
// showed up as a frame that never completed and never even counted as a CRC
// error. The paced writer is what a2slipd puts on its wire.
func TestA2692PacedWriterLeavesAGap(t *testing.T) {
	var buf bytes.Buffer
	w := NewPacedWriter(&buf)
	frame := Encode(TypeIPv4, []byte{1, 2, 3, 4})
	start := time.Now()
	if n, err := w.Write(frame); err != nil || n != len(frame) {
		t.Fatalf("Write = %d, %v", n, err)
	}
	got := buf.Bytes()
	if len(got) < len(frame)+1 || !bytes.HasSuffix(got, frame) {
		t.Fatal("the paced writer must keep the frame intact after a preamble")
	}
	for _, b := range got[:len(got)-len(frame)+1] {
		if b != Flag {
			t.Fatal("the preamble must be FLAGs only")
		}
	}
	want := time.Duration(len(frame)-1) * PaceGap
	if elapsed := time.Since(start); elapsed < want {
		t.Fatalf("wrote %d bytes in %v, want at least %v of gaps", len(frame), elapsed, want)
	}
}
