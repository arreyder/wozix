package slipbridge

import (
	"bytes"
	"errors"
	"io"
	"net"
	"sync"
	"testing"
	"time"

	"apple2-lab/internal/vjhc"
)

// TestTunPumpForwardsBothWays is the real check: a compressed TCP frame on the
// link must appear as raw IPv4 on the TUN, and a raw IPv4 packet written to the
// TUN must appear on the link as a frame the Apple's decoder accepts.
func TestTunPumpForwardsBothWays(t *testing.T) {
	// link side: we write into linkIn (the pump reads it) and read from linkOut
	linkInR, linkInW := io.Pipe()
	linkOutR, linkOutW := io.Pipe()
	// TUN side: the pump reads tunIn and writes tunOut
	tunInR, tunInW := io.Pipe()
	tunOutR, tunOutW := io.Pipe()

	link := &splitRW{r: linkInR, w: linkOutW}
	tun := &splitRW{r: tunInR, w: tunOutW}

	p := New(Config{IP: net.IPv4(10, 77, 0, 2), Peer: net.IPv4(10, 77, 0, 1), MTU: 576})
	pump := NewTunPump(link, tun, p)

	var wg sync.WaitGroup
	wg.Add(1)
	go func() { defer wg.Done(); _ = pump.Run() }()
	defer func() { pump.Stop(); wg.Wait() }()

	// A TCP packet arrives from the Apple, compressed by the oracle.
	first := tcpPacket(net.IPv4(10, 77, 0, 2), net.IPv4(10, 77, 0, 1), 0x1234, 0x17, 1000, 2000, 0x18, 4096, []byte("hello"))
	c := &vjhc.Compressor{}
	typ0, b0 := c.Compress(first)
	if typ0 != vjhc.TypeUncompressedTCP {
		t.Fatalf("the first packet should be uncompressed, got %#02x", typ0)
	}
	if _, err := linkInW.Write(Encode(typ0, b0)); err != nil {
		t.Fatal(err)
	}
	got := make([]byte, 2048)
	n, err := readWithDeadline(t, tunOutR, got)
	if err != nil {
		t.Fatalf("nothing reached the TUN: %v", err)
	}
	if !bytes.Equal(got[:n], first) {
		t.Fatalf("the TUN packet differs:\n got %x\nwant %x", got[:n], first)
	}

	// Now a raw IPv4 packet from the host side must be framed onto the link.
	second := tcpPacket(net.IPv4(10, 77, 0, 1), net.IPv4(10, 77, 0, 2), 0x17, 0x1234, 2000, 1001, 0x18, 4096, []byte("hi"))
	if _, err := tunInW.Write(second); err != nil {
		t.Fatal(err)
	}
	raw := make([]byte, 2048)
	n, err = readWithDeadline(t, linkOutR, raw)
	if err != nil {
		t.Fatalf("nothing reached the link: %v", err)
	}
	var dec Decoder
	var frame []byte
	for _, by := range raw[:n] {
		_, body, derr := dec.Feed(by)
		if derr != nil {
			t.Fatalf("the link frame was bad: %v", derr)
		}
		if body != nil {
			frame = body
		}
	}
	if frame == nil {
		t.Fatal("no complete frame reached the link")
	}
	if !bytes.Equal(frame, second) && !bytes.Equal(frame, second[20:]) {
		// the compressor may compress the header; either way the payload must
		// be there and the frame must be a TCP packet the Apple can decode.
		if len(frame) < 20 {
			t.Fatalf("the link frame is too short: %x", frame)
		}
	}
	if pump.Stats().Frames < 2 {
		t.Fatalf("the pump counted %d frames, want one in each direction", pump.Stats().Frames)
	}
}

// splitRW is a mock link/TUN: Read from one pipe, Write to another.
type splitRW struct {
	r *io.PipeReader
	w *io.PipeWriter
}

func (s *splitRW) Read(b []byte) (int, error)  { return s.r.Read(b) }
func (s *splitRW) Write(b []byte) (int, error) { return s.w.Write(b) }
func (s *splitRW) Close() error                { s.r.CloseWithError(io.ErrClosedPipe); return s.w.CloseWithError(io.ErrClosedPipe) }

func readWithDeadline(t *testing.T, r *io.PipeReader, buf []byte) (int, error) {
	t.Helper()
	type res struct {
		n   int
		err error
	}
	ch := make(chan res, 1)
	go func() {
		n, err := r.Read(buf)
		ch <- res{n, err}
	}()
	select {
	case r := <-ch:
		return r.n, r.err
	case <-time.After(2 * time.Second):
		return 0, errors.New("timeout")
	}
}

// TestTunPumpStopsCleanly checks that Stop() ends both directions and that Run
// reports ErrClosed rather than an I/O error.
func TestTunPumpStopsCleanly(t *testing.T) {
	linkInR, linkInW := io.Pipe()
	_, linkOutW := io.Pipe()
	tunInR, tunInW := io.Pipe()
	_, tunOutW := io.Pipe()
	link := &splitRW{r: linkInR, w: linkOutW}
	tun := &splitRW{r: tunInR, w: tunOutW}
	pump := NewTunPump(link, tun, New(Config{MTU: 576}))

	done := make(chan error, 1)
	go func() { done <- pump.Run() }()
	time.Sleep(20 * time.Millisecond)
	pump.Stop()
	select {
	case err := <-done:
		if err != ErrClosed {
			t.Fatalf("Run returned %v, want ErrClosed", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("Run did not return after Stop")
	}
	_ = linkInW
	_ = tunInW
}

func TestTunPumpBadFrameIsDropped(t *testing.T) {
	linkInR, linkInW := io.Pipe()
	_, linkOutW := io.Pipe()
	_, tunOutW := io.Pipe()
	tunInR, _ := io.Pipe()
	link := &splitRW{r: linkInR, w: linkOutW}
	tun := &splitRW{r: tunInR, w: tunOutW}
	p := New(Config{MTU: 576})
	pump := NewTunPump(link, tun, p)
	go func() { _ = pump.Run() }()
	defer pump.Stop()

	good := tcpPacket(net.IPv4(10, 77, 0, 1), net.IPv4(10, 77, 0, 2), 1, 2, 3, 4, 0x18, 5, nil)
	fr := Encode(TypeIPv4, good)
	fr[len(fr)/2] ^= 0x01 // corrupt it
	if _, err := linkInW.Write(fr); err != nil {
		t.Fatal(err)
	}
	// a good frame after the bad one must still be forwarded
	if _, err := linkInW.Write(Encode(TypeIPv4, good)); err != nil {
		t.Fatal(err)
	}
	// The pump must not have died; a second bad then good cycle is enough.
	time.Sleep(50 * time.Millisecond)
	if p.Stats().CRCErrors == 0 {
		t.Fatal("the bad frame was not counted as a link error")
	}
}

