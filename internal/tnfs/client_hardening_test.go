package tnfs

import (
	"bytes"
	"errors"
	"strings"
	"testing"
	"time"
)

// A2-2483: deterministic HOST hardening tests for the Go TNFS client.
// All servers are in-process scripted UDP responders on 127.0.0.1.

func TestMountRejectsInvalidAddressAndPathLocally(t *testing.T) {
	cases := []struct{ name, addr, path string }{
		{"empty addr", "", "/"},
		{"blank addr", "  ", "/"},
		{"empty path", "127.0.0.1:16384", ""},
		{"nul path", "127.0.0.1:16384", "/a\x00b"},
		{"oversize path", "127.0.0.1:16384", "/" + strings.Repeat("a", 300)},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := Mount(tc.addr, tc.path); err == nil {
				t.Fatalf("Mount(%q, %q) succeeded, want local validation error", tc.addr, tc.path)
			}
		})
	}
}

func TestMountShortVersionReplyFailsClosed(t *testing.T) {
	srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
		_, seq, cmd, _ := splitTNFSRequest(req)
		return [][]byte{tnfsResponse(0x42, seq, cmd, statusOK)} // no version payload
	})
	if _, err := Mount(srv.addr, "/"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("short response")) {
		t.Fatalf("Mount err = %v, want short-response error", err)
	}
	srv.nextRequest(t)
}

func TestOversizeDatagramIgnoredThenValidReplyAccepted(t *testing.T) {
	const sessionID = uint16(0x7777)
	srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
		id, seq, cmd, _ := splitTNFSRequest(req)
		switch cmd {
		case cmdMount:
			return [][]byte{mountOK(sessionID)}
		case cmdOpen:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 7)}
		case cmdRead:
			if seq == 3 {
				big := tnfsResponse(id, seq, cmd, statusOK, tnfsReadReply([]byte("bad"))...)
				big = append(big, make([]byte, 600)...) // beyond MAXMSGSZ 532
				return [][]byte{big, tnfsResponse(id, seq, cmd, statusOK, tnfsReadReply([]byte("good"))...)}
			}
			return [][]byte{tnfsResponse(id, seq, cmd, statusEOF)}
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
	defer c.Close()
	got, err := c.ReadFile("/f")
	if err != nil || string(got) != "good" {
		t.Fatalf("ReadFile = %q err %v, want good (oversize ignored)", got, err)
	}
}

func TestReadFileRejectsOverRequestedCountAndAggregateCap(t *testing.T) {
	t.Run("claimed count exceeds request then cap", func(t *testing.T) {
		const sessionID = uint16(0x6666)
		reads := 0
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(sessionID)}
			case cmdOpen:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 1)}
			case cmdRead:
				reads++
				if reads == 1 {
					// Claim 600 bytes (more than the 512 requested) with a full datagram.
					payload := append([]byte{0x58, 0x02}, make([]byte, 600)...)
					// Trim to a legal datagram carrying a 513 claim.
					payload = append([]byte{0x01, 0x02}, make([]byte, 513)...)
					return [][]byte{tnfsResponse(id, seq, cmd, statusOK, payload...)}
				}
				return [][]byte{tnfsResponse(id, seq, cmd, statusEOF)}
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
		defer c.Close()
		if _, err := c.ReadFile("/f"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("requested 512")) {
			t.Fatalf("ReadFile err = %v, want over-requested-count error", err)
		}
	})

	t.Run("aggregate cap", func(t *testing.T) {
		const sessionID = uint16(0x5555)
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(sessionID)}
			case cmdOpen:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 1)}
			case cmdRead:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, tnfsReadReply([]byte("abcd"))...)}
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
		defer c.Close()
		c.MaxFileBytes = 6 // two 4-byte chunks exceed the cap
		if _, err := c.ReadFile("/f"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("byte limit")) {
			t.Fatalf("ReadFile err = %v, want aggregate-cap error", err)
		}
	})
}

func TestReadDirRejectsEmbeddedNULAndEntryCap(t *testing.T) {
	t.Run("embedded nul", func(t *testing.T) {
		const sessionID = uint16(0x4444)
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(sessionID)}
			case cmdOpenDir:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 3)}
			case cmdReadDir:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, []byte("a\x00b\x00")...)}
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
		defer c.Close()
		if _, err := c.ReadDir("/d"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("malformed entry")) {
			t.Fatalf("ReadDir err = %v, want malformed-entry error", err)
		}
	})

	t.Run("entry cap", func(t *testing.T) {
		const sessionID = uint16(0x3333)
		srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
			id, seq, cmd, _ := splitTNFSRequest(req)
			switch cmd {
			case cmdMount:
				return [][]byte{mountOK(sessionID)}
			case cmdOpenDir:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 3)}
			case cmdReadDir:
				return [][]byte{tnfsResponse(id, seq, cmd, statusOK, []byte("n\x00")...)}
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
		defer c.Close()
		c.MaxDirEntries = 2
		if _, err := c.ReadDir("/d"); err == nil || !bytes.Contains([]byte(err.Error()), []byte("entries")) {
			t.Fatalf("ReadDir err = %v, want entry-cap error", err)
		}
	})
}

func TestNilAndClosedClientNeverPanics(t *testing.T) {
	var nilClient *Client
	if err := nilClient.Close(); err != nil {
		t.Fatalf("nil Close err = %v, want nil", err)
	}
	if _, err := nilClient.ReadFile("/x"); err == nil {
		t.Fatal("nil ReadFile succeeded")
	}
	zero := &Client{}
	if err := zero.Close(); err != nil {
		t.Fatalf("zero Close err = %v, want nil", err)
	}
	if _, err := zero.ReadDir("/x"); err == nil {
		t.Fatal("zero ReadDir succeeded")
	}

	const sessionID = uint16(0x2222)
	srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
		id, seq, cmd, _ := splitTNFSRequest(req)
		switch cmd {
		case cmdMount:
			return [][]byte{mountOK(sessionID)}
		case cmdUmount:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		}
		return nil
	})
	c, err := Mount(srv.addr, "/")
	if err != nil {
		t.Fatalf("Mount: %v", err)
	}
	c.Timeout = 200 * time.Millisecond
	if err := c.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	if err := c.Close(); err != nil {
		t.Fatalf("second Close err = %v, want nil (idempotent)", err)
	}
	if _, err := c.ReadFile("/x"); err == nil || !errors.Is(err, errClosedForTest()) && !bytes.Contains([]byte(err.Error()), []byte("closed")) {
		t.Fatalf("ReadFile after Close err = %v, want closed error", err)
	}
}

func errClosedForTest() error { return errors.New("tnfs: client closed") }

func TestNegativeRetriesNormalized(t *testing.T) {
	const sessionID = uint16(0x1111)
	srv := startScriptedUDP(t, func(req []byte, _ int) [][]byte {
		id, seq, cmd, _ := splitTNFSRequest(req)
		switch cmd {
		case cmdMount:
			return [][]byte{mountOK(sessionID)}
		case cmdOpen:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK, 1)}
		case cmdRead:
			return nil
		case cmdClose:
			return [][]byte{tnfsResponse(id, seq, cmd, statusOK)}
		}
		return nil
	})
	c, err := Mount(srv.addr, "/")
	if err != nil {
		t.Fatalf("Mount: %v", err)
	}
	defer c.Close()
	c.Timeout = 15 * time.Millisecond
	c.Retries = -5
	start := time.Now()
	_, err = c.ReadFile("/f")
	if err == nil || !bytes.Contains([]byte(err.Error()), []byte("no response after 1 attempts")) {
		t.Fatalf("ReadFile err = %v, want 1-attempt error", err)
	}
	if time.Since(start) > 2*time.Second {
		t.Fatalf("negative retries took %v", time.Since(start))
	}
}
