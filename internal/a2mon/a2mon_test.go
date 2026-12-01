package a2mon

import (
	"bytes"
	"errors"
	"net"
	"testing"
	"time"
)

func pair(t *testing.T, f *Fake) *Client {
	t.Helper()
	a, b := net.Pipe()
	go f.Serve(b)
	c := NewClient(a)
	c.Timeout = 200 * time.Millisecond
	t.Cleanup(func() { a.Close(); b.Close() })
	return c
}

func TestCRCKnownVector(t *testing.T) {
	// CRC-16/CCITT-FALSE check value for "123456789".
	if got := CRC16([]byte("123456789")); got != 0x29B1 {
		t.Fatalf("crc %04X want 29B1", got)
	}
}

func TestEncodeEscapesAndDecodeResyncs(t *testing.T) {
	payload := []byte{0x7E, 0x7D, 0x00, 0xFF}
	fr := Encode(0x7E, 0x06, payload) // seq itself needs escaping
	if bytes.Count(fr, []byte{0x7E}) != 1 {
		t.Fatalf("unescaped $7E inside frame: % X", fr)
	}
	var d Decoder
	// leading garbage + a truncated frame, then the real one
	stream := append([]byte{0x11, 0x7E, 0x01, 0x02}, fr...)
	var got *Frame
	for _, b := range stream {
		if f := d.Feed(b); f != nil {
			got = f
		}
	}
	if got == nil || got.Seq != 0x7E || !bytes.Equal(got.Payload, payload) {
		t.Fatalf("decode: %+v", got)
	}
	// corrupt one byte -> dropped and counted
	bad := append([]byte(nil), fr...)
	bad[len(bad)-3] ^= 0x01
	d = Decoder{}
	for _, b := range bad {
		if f := d.Feed(b); f != nil {
			t.Fatal("corrupt frame accepted")
		}
	}
	if d.Bad != 1 {
		t.Fatalf("bad count %d", d.Bad)
	}
}

func TestCommands(t *testing.T) {
	f := NewFake()
	c := pair(t, f)
	h, err := c.Hello()
	if err != nil || h.Machine() != "Apple IIe (enhanced)" || h.Load != 0x2000 {
		t.Fatalf("hello %+v %v", h, err)
	}
	data := make([]byte, 700) // forces chunking both ways
	for i := range data {
		data[i] = byte(i * 13)
	}
	if err := c.Poke(0x4000, data, false); err != nil {
		t.Fatal(err)
	}
	got, err := c.Peek(0x4000, len(data), false)
	if err != nil || !bytes.Equal(got, data) {
		t.Fatalf("peek mismatch %v", err)
	}
	var se *StatusError
	if _, err := c.Peek(0xBFF0, 32, false); !errors.As(err, &se) || se.Status != StIOProt {
		t.Fatalf("I/O read not refused: %v", err)
	}
	if _, err := c.Peek(0xC000, 1, true); err != nil {
		t.Fatalf("allow_io read refused: %v", err)
	}
	if err := c.Poke(0x23F0, []byte{1, 2, 3}, false); !errors.As(err, &se) || se.Status != StSelf {
		t.Fatalf("self-overwrite not refused: %v", err)
	}
	if err := c.Poke(0x0010, []byte{1}, false); !errors.As(err, &se) || se.Status != StSelf {
		t.Fatalf("monitor ZP overwrite not refused: %v", err)
	}
	r, err := c.Call(0x0900, Regs{A: 1, X: 2, Y: 3, P: 0x08})
	if err != nil || r.A != 1 || r.P&0x08 != 0 || r.P&0x04 == 0 {
		t.Fatalf("call %+v %v", r, err)
	}
	echo := bytes.Repeat([]byte{0x7E, 0x7D, 0x55}, 80)
	if e, err := c.Echo(echo); err != nil || !bytes.Equal(e, echo) {
		t.Fatalf("echo %v", err)
	}
}

func TestRetryReplaysWithoutReexecuting(t *testing.T) {
	f := NewFake()
	dropped := map[byte]bool{}
	f.DropReply = func(seq byte) bool { // lose the first reply of every request
		if !dropped[seq] {
			dropped[seq] = true
			return true
		}
		return false
	}
	c := pair(t, f)
	if err := c.Poke(0x0300, []byte{0xAA}, false); err != nil {
		t.Fatal(err)
	}
	if f.Executions != 1 {
		t.Fatalf("POKE executed %d times, want 1", f.Executions)
	}
}

func TestClosedLinkFailsEveryCallFast(t *testing.T) {
	a, b := net.Pipe()
	c := NewClient(a)
	c.Timeout = 100 * time.Millisecond
	b.Close() // peer goes away (e.g. MAME exits)
	for i := 0; i < 3; i++ {
		done := make(chan error, 1)
		go func() { _, err := c.Echo([]byte{1}); done <- err }()
		select {
		case err := <-done:
			if err == nil {
				t.Fatal("expected an error on a closed link")
			}
		case <-time.After(3 * time.Second):
			t.Fatalf("call %d hung on a closed link", i)
		}
	}
}

func TestFaultMLIBoot(t *testing.T) {
	fk := NewFake()
	fk.FaultOnBRK = true
	c := pair(t, fk)
	// $0900 holds 0 (BRK) in a fresh fake: CALL reports the fault
	_, err := c.Call(0x0900, Regs{A: 0x12, X: 0x34, Y: 0x56})
	var f *Fault
	if !errors.As(err, &f) || f.PC != 0x0902 || f.A != 0x12 || f.X != 0x34 || f.Y != 0x56 {
		t.Fatalf("fault: %v", err)
	}
	if err := c.Poke(0x0900, []byte{0x60}, false); err != nil { // RTS
		t.Fatal(err)
	}
	if _, err := c.Call(0x0900, Regs{}); err != nil {
		t.Fatalf("call after poking RTS: %v", err)
	}
	e, parm, err := c.MLI(0xC7, []byte{1, 0x00, 0x0A})
	if err != nil || e != 0 || len(parm) != 3 {
		t.Fatalf("mli: %d %v %v", e, parm, err)
	}
	b, err := c.Peek(0x0A00, 7, false)
	if err != nil || string(b[1:]) != "/FAKE/" {
		t.Fatalf("prefix %q %v", b, err)
	}
	if err := c.Boot(0); err == nil {
		t.Fatal("slot 0 accepted")
	}
	if err := c.Boot(7); err != nil {
		t.Fatal(err)
	}
}

func TestAux(t *testing.T) {
	c := pair(t, NewFake())
	data := make([]byte, 600) // chunked both ways
	for i := range data {
		data[i] = byte(i * 7)
	}
	if err := c.AuxWrite(5, 0x4000, data); err != nil {
		t.Fatal(err)
	}
	got, err := c.AuxRead(5, 0x4000, len(data))
	if err != nil || !bytes.Equal(got, data) {
		t.Fatalf("aux readback: %v", err)
	}
	other, err := c.AuxRead(6, 0x4000, 16)
	if err != nil || bytes.Equal(other, data[:16]) {
		t.Fatalf("bank 6 should not hold bank 5's data: %v", err)
	}
	main, _ := c.Peek(0x4000, 16, false)
	if bytes.Equal(main, data[:16]) {
		t.Fatal("aux write reached main memory")
	}
	if _, err := c.AuxRead(0, 0x01F0, 4); err == nil {
		t.Fatal("aux read below $0200 accepted")
	}
	if err := c.AuxWrite(0, 0xBFFE, []byte{1, 2, 3}); err == nil {
		t.Fatal("aux write past $BFFF accepted")
	}
	var se *StatusError // the firmware's own range check
	if _, err := c.Do(CmdAux, []byte{0, 0, 0xF0, 0xBF, 32}); !errors.As(err, &se) || se.Status != StBadLen {
		t.Fatalf("fake accepted an out-of-range AUX: %v", err)
	}
}

func TestFaultResume(t *testing.T) {
	f := NewFake()
	c := pair(t, f)
	var se *StatusError
	if err := c.Resume(ResumeWarm, 0); !errors.As(err, &se) || se.Status != StUnavail {
		t.Fatalf("resume with nothing parked: %v", err)
	}
	f.Park(0x0312, 1, 2, 3)
	r, err := c.Fault()
	if err != nil || !r.Parked || r.Count != 1 || r.PC != 0x0312 || r.A != 1 || r.Y != 3 || r.Switches != 0x48 || len(r.Stack) != 8 {
		t.Fatalf("fault record %+v %v", r, err)
	}
	if err := c.Resume(ResumeJump, 0xC700); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(f.Resumed, []byte{ResumeJump, 0x00, 0xC7}) || f.Parked {
		t.Fatalf("resume sent %x, parked %v", f.Resumed, f.Parked)
	}
	if err := c.Resume(3, 0); err == nil {
		t.Fatal("bad resume mode accepted")
	}
}

func TestExitToApplesoft(t *testing.T) {
	host, apple := net.Pipe()
	t.Cleanup(func() { host.Close(); apple.Close() })
	c := NewClient(host)
	c.Timeout = time.Second
	result := make(chan error, 1)
	go func() {
		var decoder Decoder
		var b [1]byte
		for {
			if _, err := apple.Read(b[:]); err != nil {
				result <- err
				return
			}
			if f := decoder.Feed(b[0]); f != nil {
				if f.Cmd != CmdExit || len(f.Payload) != 0 {
					result <- errors.New("expected EXIT")
					return
				}
				packet := append(Encode(f.Seq, f.Cmd|0x80, []byte{StOK}), 0x8d)
				if _, err := apple.Write(packet); err != nil {
					result <- err
					return
				}
				_, err := apple.Write([]byte{0x8a, 0xdd})
				result <- err
				return
			}
		}
	}()
	if err := c.ExitToApplesoft(); err != nil {
		t.Fatal(err)
	}
	if err := <-result; err != nil {
		t.Fatal(err)
	}
}
