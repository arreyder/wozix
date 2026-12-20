package wpuhil

import (
	"errors"
	"fmt"
	"io"
	"os"
	"strings"
	"syscall"
	"testing"
	"time"
)

func TestLoadCorpusRejectsMalformedAndUnsafe(t *testing.T) {
	cases := []struct {
		name string
		body string
		want string
	}{
		{"truncated json", `{"name":"x","steps":[`, "replay corpus"},
		{"trailing json", `{"name":"x","steps":[{"name":"a","type":1}]} {"extra":1}`, "trailing"},
		{"trailing garbage", `{"name":"x","steps":[{"name":"a","type":1}]} junk`, "trailing data"},
		{"missing name", `{"steps":[{"name":"a","type":1}]}`, "no name"},
		{"blank name", `{"name":"  ","steps":[{"name":"a","type":1}]}`, "no name"},
		{"empty steps", `{"name":"x","steps":[]}`, "no steps"},
		{"empty step name", `{"name":"x","steps":[{"name":" ","type":1}]}`, "has no name"},
		{"duplicate step", `{"name":"x","steps":[{"name":"a","type":1},{"name":"a","type":2}]}`, "duplicate"},
		{"unknown op", `{"name":"x","steps":[{"name":"a","op":"teleport","type":1}]}`, "unknown op"},
		{"type overflow", `{"name":"x","steps":[{"name":"a","type":256}]}`, "type 256"},
		{"negative type", `{"name":"x","steps":[{"name":"a","type":-1}]}`, "type -1"},
		{"expect_type overflow", `{"name":"x","steps":[{"name":"a","type":1,"expect_type":256}]}`, "expect_type"},
		{"expect_status overflow", `{"name":"x","steps":[{"name":"a","type":1,"expect_status":-1}]}`, "expect_status"},
		{"both payloads", `{"name":"x","steps":[{"name":"a","type":3,"payload_hex":"00","payload_ascii":"x"}]}`, "both payload"},
		{"both data", `{"name":"x","steps":[{"name":"a","type":35,"module_id":1,"data_hex":"00","data_ascii":"x"}]}`, "both data"},
		{"bad payload_hex", `{"name":"x","steps":[{"name":"a","type":3,"payload_hex":"0"}]}`, "invalid payload_hex"},
		{"bad expect_payload_hex", `{"name":"x","steps":[{"name":"a","type":1,"expect_payload_hex":"zz"}]}`, "invalid expect_payload_hex"},
		{"bad data_hex", `{"name":"x","steps":[{"name":"a","type":35,"module_id":1,"data_hex":"xyz"}]}`, "invalid data_hex"},
		{"bad expect_crc32", `{"name":"x","steps":[{"name":"a","type":35,"expect_crc32":"0xNOPE"}]}`, "invalid expect_crc32"},
		{"bad offset", `{"name":"x","steps":[{"name":"a","type":33,"module_id":1,"offset":-1,"data_ascii":"x"}]}`, "offset -1"},
		{"bad total_len", `{"name":"x","steps":[{"name":"a","type":32,"module_id":1,"total_len":65536}]}`, "total_len 65536"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := LoadCorpus([]byte(tc.body)); err == nil {
				t.Fatalf("LoadCorpus accepted %s", tc.name)
			} else if !strings.Contains(err.Error(), tc.want) {
				t.Fatalf("error %q missing %q", err, tc.want)
			}
		})
	}
	// Explicit op "frame" stays compatible with the documented corpus format.
	c, err := LoadCorpus([]byte(`{"name":"frame-op","steps":[{"name":"ping","op":"frame","type":1,"expect_type":129,"expect_status":0}]}`))
	if err != nil {
		t.Fatalf("valid frame op rejected: %v", err)
	}
	rf, _ := mockRegFile()
	rep := Replay(rf, c)
	if !rep.OK() || rep.Passed != 1 {
		t.Fatalf("frame op replay failed: %+v", rep)
	}
}

func TestReplayMalformedExpectationsFailClosed(t *testing.T) {
	cases := []struct {
		name string
		step ReplayStep
		want string
	}{
		{"malformed expect hex", ReplayStep{Name: "ping", Type: TPing, ExpectPayloadHex: "zz"}, "bad expect_payload_hex"},
		{"odd expect hex", ReplayStep{Name: "ping", Type: TPing, ExpectPayloadHex: "0"}, "bad expect_payload_hex"},
		{"malformed expect crc", ReplayStep{Name: "ping", Type: TPing, ExpectCRC32: "0xNOPE"}, "bad expect_crc32"},
		{"unknown op direct", ReplayStep{Name: "x", Op: "teleport", Type: TPing}, "unknown op"},
		{"malformed payload hex", ReplayStep{Name: "x", Type: TEcho, PayloadHex: "0"}, "payload"},
		{"conflicting payloads", ReplayStep{Name: "x", Type: TEcho, PayloadHex: "00", PayloadASCII: "x"}, "both payload"},
		{"negative module offset", ReplayStep{Name: "x", Type: TLoadChunk, ModuleID: uint32p(1), Offset: -1, DataASCII: "x"}, "offset"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			rf, _ := mockRegFile()
			rep := Replay(rf, ReplayCorpus{Name: "bad", Steps: []ReplayStep{tc.step}})
			if rep.OK() || rep.Failed != 1 || len(rep.Steps) != 1 {
				t.Fatalf("malformed step did not fail closed: %+v", rep)
			}
			if !strings.Contains(rep.Steps[0].Detail, tc.want) {
				t.Fatalf("detail %q missing %q", rep.Steps[0].Detail, tc.want)
			}
		})
	}
}

func TestReplayBadCRCMismatchDetected(t *testing.T) {
	rf, _ := mockRegFile()
	rep := Replay(rf, ReplayCorpus{
		Name: "bad-crc-mismatch",
		Steps: []ReplayStep{{
			Name:         "bad_crc_ping",
			Op:           "bad_crc_ping",
			ExpectType:   intPtr(int(TPing | RspBit)),
			ExpectStatus: intPtr(StOK),
		}},
	})
	if rep.OK() || rep.Failed != 1 {
		t.Fatalf("wrong CRC expectation accepted: %+v", rep)
	}
	if !strings.Contains(rep.Steps[0].Detail, "type=f0") ||
		!strings.Contains(rep.Steps[0].Detail, "want 81") {
		t.Fatalf("unexpected detail: %s", rep.Steps[0].Detail)
	}
	if rep.Counters.FramesForwarded != 1 {
		t.Fatalf("bad CRC was not forwarded to mock: %+v", rep.Counters)
	}
}

func TestParseMalformedAndTruncatedFrames(t *testing.T) {
	valid := Frame{Type: TEcho, Seq: 7, Payload: []byte{1, 2, 3}}.Encode()
	if len(valid) != HdrLen+3+CRCLen {
		t.Fatalf("valid frame length %d", len(valid))
	}
	for _, tc := range []struct {
		name string
		buf  []byte
		want string
	}{
		{"empty", nil, "short frame"},
		{"header only", valid[:HdrLen], "short frame"},
		{"truncated payload", valid[:HdrLen+1], "short frame"},
		{"truncated crc", valid[:len(valid)-1], "short frame"},
		{"bad magic", func() []byte {
			b := append([]byte(nil), valid...)
			b[0] = 0
			return b
		}(), "bad magic"},
		{"bad version", func() []byte {
			b := append([]byte(nil), valid...)
			b[2] = 0x09
			return b
		}(), "bad version"},
		{"oversize length", func() []byte {
			b := make([]byte, HdrLen+CRCLen)
			copy(b, valid[:HdrLen])
			b[6], b[7] = 0x01, 0x01
			return b
		}(), "bad length 257"},
		{"bad crc", func() []byte {
			b := append([]byte(nil), valid...)
			b[len(b)-1] ^= 0xff
			return b
		}(), "bad crc"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if _, _, err := Parse(tc.buf); err == nil || !strings.Contains(err.Error(), tc.want) {
				t.Fatalf("Parse(%x) err=%v want %q", tc.buf, err, tc.want)
			}
		})
	}
	// Parse decodes a valid prefix and reports its consumed length; stream
	// callers own any trailing bytes.
	f, used, err := Parse(append(append([]byte(nil), valid...), 0xaa, 0xbb))
	if err != nil || used != len(valid) || f.Type != TEcho || f.Seq != 7 ||
		string(f.Payload) != string([]byte{1, 2, 3}) {
		t.Fatalf("valid prefix parse: f=%+v used=%d err=%v", f, used, err)
	}
}

func TestMockMalformedTruncatedRequests(t *testing.T) {
	validPing := Frame{Type: TPing, Seq: 0x44}.Encode()
	badCRC := append([]byte(nil), validPing...)
	badCRC[len(badCRC)-1] ^= 0xff
	badMagic := append([]byte(nil), validPing...)
	badMagic[0] = 0x00
	badVersion := append([]byte(nil), validPing...)
	badVersion[2] = 0x09
	truncPayloadFrame := Frame{Type: TEcho, Seq: 0x45, Payload: []byte{1, 2, 3, 4}}.Encode()
	truncPayload := append([]byte(nil), truncPayloadFrame[:HdrLen+2]...)
	trailing := append(append([]byte(nil), validPing...), 0x99)
	oversize := make([]byte, HdrLen+CRCLen)
	copy(oversize, validPing[:HdrLen])
	oversize[6], oversize[7] = 0x01, 0x01
	cases := []struct {
		name       string
		req        []byte
		wantStatus byte
		wantSeq    byte
	}{
		{"empty", nil, StBadLen, 0},
		{"short header", validPing[:5], StBadLen, 0x44},
		{"truncated crc", validPing[:len(validPing)-1], StBadLen, 0x44},
		{"truncated payload", truncPayload, StBadLen, 0x45},
		{"trailing bytes", trailing, StBadLen, 0x44},
		{"bad magic", badMagic, StBadMagic, 0x44},
		{"bad version", badVersion, StBadVersion, 0x44},
		{"oversize length", oversize, StBadLen, 0x44},
		{"bad crc", badCRC, StBadCRC, 0x44},
	}
	m := NewMockBackend()
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			f, err := m.Transact(tc.req, time.Second)
			if err != nil {
				t.Fatalf("Transact error: %v", err)
			}
			if f.Type != TFault || f.Status != tc.wantStatus || f.Seq != tc.wantSeq {
				t.Fatalf("fault=%+v want type=f0 status=%02x seq=%02x",
					f, tc.wantStatus, tc.wantSeq)
			}
		})
	}
	if m.Transacts != len(cases) {
		t.Fatalf("transacts=%d want %d", m.Transacts, len(cases))
	}
	// A malformed request must not wedge the mock for the next valid frame.
	f, err := m.Transact(validPing, time.Second)
	if err != nil || f.Type != TPing|RspBit || f.Status != StOK || f.Seq != 0x44 {
		t.Fatalf("valid ping after malformed requests: %+v err=%v", f, err)
	}
}

type injectBE struct {
	replies []error
	calls   int
}

func (b *injectBE) Transact(req []byte, timeout time.Duration) (Frame, error) {
	if b.calls >= len(b.replies) {
		return Frame{}, fmt.Errorf("unexpected backend call %d", b.calls+1)
	}
	err := b.replies[b.calls]
	b.calls++
	return Frame{}, err
}

func (b *injectBE) Close() error { return nil }

func writeFrameBytes(rf *RegFile, b []byte) {
	for _, v := range b {
		rf.Write(RegTX, v)
	}
}

func TestRegFileBackendErrorMapping(t *testing.T) {
	framed := Frame{Type: TPing, Seq: 0x12}.Encode()
	be := &injectBE{replies: []error{
		fmt.Errorf("wrapped timeout: %w", ErrTimeout),
		io.EOF,
	}}
	rf := NewRegFile(be, 1, time.Second)
	writeFrameBytes(rf, framed)
	if rf.C.FramesForwarded != 1 || rf.C.Timeouts != 1 || rf.C.IOErrors != 0 {
		t.Fatalf("wrapped timeout counters: %+v", rf.C)
	}
	if rf.Read(RegStatus) != StBridgeTimeout || rf.Read(RegRXCnt) != 0 {
		t.Fatalf("wrapped timeout status/rx: %02x/%d", rf.Read(RegStatus), rf.Read(RegRXCnt))
	}
	writeFrameBytes(rf, framed)
	if rf.C.FramesForwarded != 2 || rf.C.Timeouts != 1 || rf.C.IOErrors != 1 {
		t.Fatalf("EOF counters: %+v", rf.C)
	}
	if rf.Read(RegStatus) != StBridgeIO || rf.Read(RegRXCnt) != 0 {
		t.Fatalf("EOF status/rx: %02x/%d", rf.Read(RegStatus), rf.Read(RegRXCnt))
	}
	rfReset := NewRegFile(&injectBE{replies: []error{
		fmt.Errorf("reset timeout: %w", ErrTimeout),
	}}, 1, time.Second)
	rfReset.Write(RegCtrl, CtrlSoftReset)
	if rfReset.C.SoftResets != 1 || rfReset.C.Timeouts != 1 ||
		rfReset.Read(RegStatus) != StBridgeTimeout {
		t.Fatalf("soft reset timeout: status=%02x counters=%+v",
			rfReset.Read(RegStatus), rfReset.C)
	}
}

func socketPairFiles(t *testing.T) (*os.File, *os.File) {
	t.Helper()
	fds, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
	if err != nil {
		t.Skipf("socketpair unavailable: %v", err)
	}
	for _, fd := range fds {
		if err := syscall.SetNonblock(fd, true); err != nil {
			syscall.Close(fds[0])
			syscall.Close(fds[1])
			t.Fatal(err)
		}
	}
	a := os.NewFile(uintptr(fds[0]), "wpuhil-test-local")
	b := os.NewFile(uintptr(fds[1]), "wpuhil-test-peer")
	if a == nil || b == nil {
		syscall.Close(fds[0])
		syscall.Close(fds[1])
		t.Fatal("os.NewFile failed")
	}
	t.Cleanup(func() {
		a.Close()
		b.Close()
	})
	return a, b
}

func TestStreamBackendResyncAndErrorPaths(t *testing.T) {
	local, peer := socketPairFiles(t)
	be := NewStreamBackend(local)
	req := Frame{Type: TPing, Seq: 0x21}.Encode()
	badCRC := Frame{Type: TPing | RspBit, Seq: 0x21, Status: StOK}.Encode()
	badCRC[len(badCRC)-1] ^= 0x40
	truncated := Frame{Type: TCaps | RspBit, Seq: 0x21, Status: StOK,
		Payload: make([]byte, 20)}.Encode()
	truncated = truncated[:12] // complete header, declared payload incomplete
	stray := Frame{Type: TPing | RspBit, Seq: 0x22, Status: StOK}.Encode()
	want := Frame{Type: TPing | RspBit, Seq: 0x21, Status: StOK}.Encode()
	wire := append(append(append(append([]byte(nil), badCRC...), truncated...), stray...), want...)
	done := make(chan struct{})
	go func() {
		got := make([]byte, len(req))
		_, _ = io.ReadFull(peer, got)
		_, _ = peer.Write(wire)
		close(done)
	}()
	f, err := be.Transact(req, 2*time.Second)
	if err != nil {
		t.Fatalf("Transact resync: %v", err)
	}
	<-done
	if f.Type != TPing|RspBit || f.Seq != 0x21 || f.Status != StOK {
		t.Fatalf("resynced response %+v", f)
	}
	if be.Dropped == 0 || be.Stray != 1 {
		t.Fatalf("resync counters Dropped=%d Stray=%d", be.Dropped, be.Stray)
	}

	// No response is bounded by the per-frame timeout.
	local2, peer2 := socketPairFiles(t)
	be2 := NewStreamBackend(local2)
	start := time.Now()
	if _, err := be2.Transact(req, 40*time.Millisecond); !errors.Is(err, ErrTimeout) {
		t.Fatalf("silent peer err=%v want ErrTimeout", err)
	}
	if elapsed := time.Since(start); elapsed > 2*time.Second {
		t.Fatalf("silent peer timeout took %v", elapsed)
	}

	// A peer EOF (PTY closed/no longer open) is also bounded, never a spin
	// past the deadline.
	if err := syscall.Shutdown(int(peer2.Fd()), syscall.SHUT_WR); err != nil {
		t.Fatalf("shutdown peer: %v", err)
	}
	start = time.Now()
	if _, err := be2.Transact(req, 40*time.Millisecond); !errors.Is(err, ErrTimeout) {
		t.Fatalf("EOF peer err=%v want ErrTimeout", err)
	}
	if elapsed := time.Since(start); elapsed > 2*time.Second {
		t.Fatalf("EOF timeout took %v", elapsed)
	}
}
