package tnfs

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"net"
	"testing"
	"time"
)

// scriptedUDP is a tiny in-process TNFS responder. Tests read each received
// datagram through nextRequest and assert exact wire bytes without depending
// on the pinned tnfsd binary or any external network.
type scriptedUDP struct {
	conn net.PacketConn
	addr string
	reqs chan []byte
	done chan struct{}
}

func startScriptedUDP(t *testing.T, handler func(req []byte, n int) [][]byte) *scriptedUDP {
	t.Helper()
	conn, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen loopback udp: %v", err)
	}
	s := &scriptedUDP{
		conn: conn,
		addr: conn.LocalAddr().String(),
		reqs: make(chan []byte, 256),
		done: make(chan struct{}),
	}
	go func() {
		defer close(s.done)
		buf := make([]byte, 2048)
		n := 0
		for {
			size, peer, err := conn.ReadFrom(buf)
			if err != nil {
				return
			}
			req := append([]byte(nil), buf[:size]...)
			select {
			case s.reqs <- req:
			default:
			}
			n++
			for _, resp := range handler(req, n) {
				if len(resp) == 0 {
					continue
				}
				if _, err := conn.WriteTo(resp, peer); err != nil {
					return
				}
			}
		}
	}()
	t.Cleanup(func() {
		_ = conn.Close()
		<-s.done
	})
	return s
}

func (s *scriptedUDP) nextRequest(t *testing.T) []byte {
	t.Helper()
	select {
	case req := <-s.reqs:
		return req
	case <-time.After(2 * time.Second):
		t.Fatal("timed out waiting for TNFS request")
		return nil
	}
}

func splitTNFSRequest(req []byte) (id uint16, seq, cmd byte, payload []byte) {
	if len(req) < 4 {
		return 0, 0, 0, nil
	}
	return binary.LittleEndian.Uint16(req[:2]), req[2], req[3], req[4:]
}

func tnfsResponse(id uint16, seq, cmd, status byte, payload ...byte) []byte {
	out := make([]byte, 5+len(payload))
	binary.LittleEndian.PutUint16(out, id)
	out[2], out[3], out[4] = seq, cmd, status
	copy(out[5:], payload)
	return out
}

func tnfsReadReply(data []byte) []byte {
	out := make([]byte, 2+len(data))
	binary.LittleEndian.PutUint16(out, uint16(len(data)))
	copy(out[2:], data)
	return out
}

func wantRequest(t *testing.T, req []byte, id uint16, seq, cmd byte, payload []byte) {
	t.Helper()
	gotID, gotSeq, gotCmd, gotPayload := splitTNFSRequest(req)
	if gotID != id || gotSeq != seq || gotCmd != cmd || !bytes.Equal(gotPayload, payload) {
		t.Fatalf("request mismatch\n got: id=0x%04x seq=%d cmd=0x%02x payload=%x\nwant: id=0x%04x seq=%d cmd=0x%02x payload=%x",
			gotID, gotSeq, gotCmd, gotPayload, id, seq, cmd, payload)
	}
}

func mountOK(id uint16, version ...byte) []byte {
	if len(version) == 0 {
		version = []byte{0x03, 0x01} // protocol 1.3, little-endian
	}
	return tnfsResponse(id, 1, cmdMount, statusOK, version...)
}

func TestMountWireVersionAndUmount(t *testing.T) {
	const sessionID = uint16(0x1234)
	srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
		id, seq, cmd, _ := splitTNFSRequest(req)
		switch cmd {
		case cmdMount:
			return [][]byte{mountOK(sessionID)}
		case cmdUmount:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		default:
			return nil
		}
	})

	c, err := Mount(srv.addr, "/img")
	if err != nil {
		t.Fatalf("Mount: %v", err)
	}
	if c.Version != 0x0103 {
		t.Fatalf("Version = 0x%04x, want 0x0103", c.Version)
	}
	wantRequest(t, srv.nextRequest(t), 0, 1, cmdMount,
		[]byte{0x02, 0x01, '/', 'i', 'm', 'g', 0, 0, 0})

	if err := c.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	wantRequest(t, srv.nextRequest(t), sessionID, 2, cmdUmount, nil)
}

func TestReadFileProtocolAndMalformedRepliesIgnored(t *testing.T) {
	const sessionID = uint16(0x0abc)
	srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
		id, seq, cmd, payload := splitTNFSRequest(req)
		switch cmd {
		case cmdMount:
			return [][]byte{mountOK(sessionID)}
		case cmdOpen:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 7)}
		case cmdRead:
			if payload[0] != 7 {
				return [][]byte{tnfsResponse(id, seq, cmd, 0x1c)} // EBADFD
			}
			if seq == 3 {
				// Stale/foreign/short replies must be ignored before the
				// valid reply for this connection/sequence/command arrives.
				return [][]byte{
					{1, 2, 3},
					tnfsResponse(id, seq+1, cmd, statusOK, tnfsReadReply([]byte("bad"))...),
					tnfsResponse(id, seq, cmd+1, statusOK, tnfsReadReply([]byte("bad"))...),
					tnfsResponse(id^0x5555, seq, cmd, statusOK, tnfsReadReply([]byte("bad"))...),
					tnfsResponse(id, seq, cmd, statusOK, tnfsReadReply([]byte("abcd"))...),
				}
			}
			return [][]byte{tnfsResponse(id, seq, cmd, statusEOF)}
		case cmdClose:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		case cmdUmount:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		default:
			return nil
		}
	})

	c, err := Mount(srv.addr, "/")
	if err != nil {
		t.Fatalf("Mount: %v", err)
	}
	got, err := c.ReadFile("/images/TEST.PO")
	if err != nil {
		t.Fatalf("ReadFile: %v", err)
	}
	if string(got) != "abcd" {
		t.Fatalf("ReadFile = %q, want %q", got, "abcd")
	}
	wantRequest(t, srv.nextRequest(t), 0, 1, cmdMount,
		[]byte{0x02, 0x01, '/', 0, 0, 0})
	wantRequest(t, srv.nextRequest(t), sessionID, 2, cmdOpen,
		append([]byte{0x01, 0x00, 0x00, 0x00}, append([]byte("/images/TEST.PO"), 0)...))
	wantRequest(t, srv.nextRequest(t), sessionID, 3, cmdRead, []byte{7, 0x00, 0x02})
	wantRequest(t, srv.nextRequest(t), sessionID, 4, cmdRead, []byte{7, 0x00, 0x02})
	wantRequest(t, srv.nextRequest(t), sessionID, 5, cmdClose, []byte{7})

	if err := c.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	wantRequest(t, srv.nextRequest(t), sessionID, 6, cmdUmount, nil)
}

func TestReadFileZeroCountCompletes(t *testing.T) {
	const sessionID = uint16(0x0101)
	srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
		id, seq, cmd, _ := splitTNFSRequest(req)
		switch cmd {
		case cmdMount:
			return [][]byte{mountOK(sessionID)}
		case cmdOpen:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 3)}
		case cmdRead:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 0, 0)}
		case cmdClose:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		}
		return nil
	})
	c, err := Mount(srv.addr, "/")
	if err != nil {
		t.Fatalf("Mount: %v", err)
	}
	got, err := c.ReadFile("/empty")
	if err != nil {
		t.Fatalf("ReadFile: %v", err)
	}
	if len(got) != 0 {
		t.Fatalf("ReadFile = %x, want empty", got)
	}
	for i := 0; i < 3; i++ {
		srv.nextRequest(t)
	}
	wantRequest(t, srv.nextRequest(t), sessionID, 4, cmdClose, []byte{3})
}

func TestReadDirWireAndEOF(t *testing.T) {
	const sessionID = uint16(0x2222)
	srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
		id, seq, cmd, _ := splitTNFSRequest(req)
		switch cmd {
		case cmdMount:
			return [][]byte{mountOK(sessionID)}
		case cmdOpenDir:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 3)}
		case cmdReadDir:
			if seq == 3 {
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, append([]byte("TEST.PO"), 0)...)}
			}
			return [][]byte{tnfsResponse(id, seq, cmd, statusEOF)}
		case cmdCloseDir:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		case cmdUmount:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		}
		return nil
	})
	c, err := Mount(srv.addr, "/")
	if err != nil {
		t.Fatalf("Mount: %v", err)
	}
	names, err := c.ReadDir("/images")
	if err != nil {
		t.Fatalf("ReadDir: %v", err)
	}
	if fmt.Sprint(names) != "[TEST.PO]" {
		t.Fatalf("ReadDir = %v, want [TEST.PO]", names)
	}
	wantRequest(t, srv.nextRequest(t), 0, 1, cmdMount, []byte{0x02, 0x01, '/', 0, 0, 0})
	wantRequest(t, srv.nextRequest(t), sessionID, 2, cmdOpenDir, []byte("/images\x00"))
	wantRequest(t, srv.nextRequest(t), sessionID, 3, cmdReadDir, []byte{3})
	wantRequest(t, srv.nextRequest(t), sessionID, 4, cmdReadDir, []byte{3})
	wantRequest(t, srv.nextRequest(t), sessionID, 5, cmdCloseDir, []byte{3})
	if err := c.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	wantRequest(t, srv.nextRequest(t), sessionID, 6, cmdUmount, nil)
}

func TestRetryResendsIdenticalPacketAndExhaustsBoundedly(t *testing.T) {
	t.Run("retry succeeds", func(t *testing.T) {
		const sessionID = uint16(0x3333)
		reads := 0
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(sessionID)}
			case cmdOpen:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 9)}
			case cmdRead:
				reads++
				switch reads {
				case 1:
					return nil // drop first attempt; client must resend same seq
				case 2:
					return [][]byte{tnfsResponse(id, seq, cmd, statusOK, tnfsReadReply([]byte("ok"))...)}
				default:
					return [][]byte{tnfsResponse(id, seq, cmd, statusEOF)}
				}
			case cmdClose:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
			case cmdUmount:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
			}
			return nil
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		c.Timeout = 25 * time.Millisecond
		c.Retries = 2
		got, err := c.ReadFile("/f")
		if err != nil {
			t.Fatalf("ReadFile: %v", err)
		}
		if string(got) != "ok" {
			t.Fatalf("ReadFile = %q, want ok", got)
		}
		srv.nextRequest(t) // mount
		srv.nextRequest(t) // open
		read1 := srv.nextRequest(t)
		read2 := srv.nextRequest(t)
		if !bytes.Equal(read1, read2) {
			t.Fatalf("retried read packet changed:\nfirst:  %x\nsecond: %x", read1, read2)
		}
		wantRequest(t, read1, sessionID, 3, cmdRead, []byte{9, 0x00, 0x02})
		wantRequest(t, srv.nextRequest(t), sessionID, 4, cmdRead, []byte{9, 0x00, 0x02})
		wantRequest(t, srv.nextRequest(t), sessionID, 5, cmdClose, []byte{9})
		if err := c.Close(); err != nil {
			t.Fatalf("Close: %v", err)
		}
		wantRequest(t, srv.nextRequest(t), sessionID, 6, cmdUmount, nil)
	})

	t.Run("exhausted", func(t *testing.T) {
		const sessionID = uint16(0x3434)
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(sessionID)}
			case cmdOpen:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 1)}
			case cmdRead:
				return nil // never answer; retries must remain bounded
			case cmdClose:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
			}
			return nil
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		c.Timeout = 15 * time.Millisecond
		c.Retries = 1
		_, err = c.ReadFile("/missing-reply")
		if err == nil || !bytes.Contains([]byte(err.Error()), []byte("no response after 2 attempts")) {
			t.Fatalf("ReadFile error = %v, want bounded no-response error", err)
		}
		srv.nextRequest(t) // mount
		srv.nextRequest(t) // open
		read1 := srv.nextRequest(t)
		read2 := srv.nextRequest(t)
		if !bytes.Equal(read1, read2) {
			t.Fatalf("exhausted retry packet changed:\nfirst:  %x\nsecond: %x", read1, read2)
		}
		wantRequest(t, read1, sessionID, 3, cmdRead, []byte{1, 0x00, 0x02})
		wantRequest(t, srv.nextRequest(t), sessionID, 4, cmdClose, []byte{1})
	})
}

func TestFailClosedOnStatusErrorsAndShortReplies(t *testing.T) {
	assertStatusError := func(t *testing.T, err error, cmd, status byte) {
		t.Helper()
		var te *Error
		if !errors.As(err, &te) {
			t.Fatalf("error = %v, want *Error", err)
		}
		if te.Cmd != cmd || te.Status != status {
			t.Fatalf("Error = cmd 0x%02x status 0x%02x, want cmd 0x%02x status 0x%02x",
				te.Cmd, te.Status, cmd, status)
		}
	}

	t.Run("mount status closes", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			_, seq, cmd, _ := splitTNFSRequest(req)
			return [][]byte{tnfsResponse(0, seq, cmd, 0x1b, 3, 1)}
		})
		_, err := Mount(srv.addr, "/")
		assertStatusError(t, err, cmdMount, 0x1b)
		if got := err.Error(); got != "tnfs cmd 0x00: status 0x1b" {
			t.Fatalf("error string = %q", got)
		}
		srv.nextRequest(t)
	})

	t.Run("open status", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(0x5555)}
			case cmdOpen:
				return [][]byte{tnfsResponse(id, seq, cmd, 0x02)}
			}
			return nil
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		_, err = c.ReadFile("/missing")
		assertStatusError(t, err, cmdOpen, 0x02)
		srv.nextRequest(t)
		srv.nextRequest(t)
	})

	t.Run("read status still closes fd", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(0x5556)}
			case cmdOpen:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 2)}
			case cmdRead:
				return [][]byte{tnfsResponse(id, seq, cmd, 0x09)}
			case cmdClose:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
			}
			return nil
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		_, err = c.ReadFile("/denied")
		assertStatusError(t, err, cmdRead, 0x09)
		srv.nextRequest(t)
		srv.nextRequest(t)
		wantRequest(t, srv.nextRequest(t), 0x5556, 3, cmdRead, []byte{2, 0x00, 0x02})
		wantRequest(t, srv.nextRequest(t), 0x5556, 4, cmdClose, []byte{2})
	})

	t.Run("short open reply", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			if cmd == cmdMount {
				return [][]byte{mountOK(0x5557)}
			}
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		if _, err := c.ReadFile("/short"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("tnfs open: short response")) {
			t.Fatalf("ReadFile error = %v, want short-open error", err)
		}
		srv.nextRequest(t)
		srv.nextRequest(t)
	})

	t.Run("short opendir reply", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			if cmd == cmdMount {
				return [][]byte{mountOK(0x5558)}
			}
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		if _, err := c.ReadDir("/short"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("tnfs opendir: short response")) {
			t.Fatalf("ReadDir error = %v, want short-opendir error", err)
		}
		srv.nextRequest(t)
		srv.nextRequest(t)
	})

	t.Run("short read reply", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(0x5559)}
			case cmdOpen:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 1)}
			case cmdRead:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 0)}
			case cmdClose:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
			}
			return nil
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		if _, err := c.ReadFile("/x"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("tnfs read: short response")) {
			t.Fatalf("ReadFile error = %v, want short-read error", err)
		}
		for i := 0; i < 4; i++ {
			srv.nextRequest(t)
		}
	})

	t.Run("truncated read payload", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(0x555a)}
			case cmdOpen:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 1)}
			case cmdRead:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 4, 0, 'a')}
			case cmdClose:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
			}
			return nil
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		if _, err := c.ReadFile("/x"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("tnfs read: truncated datagram")) {
			t.Fatalf("ReadFile error = %v, want truncated-read error", err)
		}
		for i := 0; i < 4; i++ {
			srv.nextRequest(t)
		}
	})

	t.Run("empty readdir reply closes handle", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(0x555b)}
			case cmdOpenDir:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 5)}
			case cmdReadDir:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
			case cmdCloseDir:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
			}
			return nil
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		if _, err := c.ReadDir("/x"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("tnfs readdir: short response")) {
			t.Fatalf("ReadDir error = %v, want empty-readdir error", err)
		}
		srv.nextRequest(t)
		srv.nextRequest(t)
		wantRequest(t, srv.nextRequest(t), 0x555b, 3, cmdReadDir, []byte{5})
		wantRequest(t, srv.nextRequest(t), 0x555b, 4, cmdCloseDir, []byte{5})
	})

	t.Run("readdir status error closes handle", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(0x555c)}
			case cmdOpenDir:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 6)}
			case cmdReadDir:
				return [][]byte{tnfsResponse(id, seq, cmd, 0x02)}
			case cmdCloseDir:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
			}
			return nil
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		_, err = c.ReadDir("/x")
		assertStatusError(t, err, cmdReadDir, 0x02)
		srv.nextRequest(t)
		srv.nextRequest(t)
		wantRequest(t, srv.nextRequest(t), 0x555c, 3, cmdReadDir, []byte{6})
		wantRequest(t, srv.nextRequest(t), 0x555c, 4, cmdCloseDir, []byte{6})
	})

	t.Run("close surfaces umount status error", func(t *testing.T) {
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			if cmd == cmdMount {
				return [][]byte{mountOK(0x555d)}
			}
			return [][]byte{tnfsResponse(id, seq, cmd, 0x1c)}
		})
		c, err := Mount(srv.addr, "/")
		if err != nil {
			t.Fatalf("Mount: %v", err)
		}
		err = c.Close()
		assertStatusError(t, err, cmdUmount, 0x1c)
		srv.nextRequest(t)
		srv.nextRequest(t)
	})
}
