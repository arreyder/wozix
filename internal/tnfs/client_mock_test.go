package tnfs

import (
	"bytes"
	"encoding/binary"
	"errors"
	"net"
	"sync"
	"testing"
	"time"
)

// mockTnfsd is a scriptable in-process TNFS UDP server for client
// unit tests: it speaks the same wire format as the real tnfsd
// (4-byte header: session id LE16, sequence, command; then a status
// byte, then payload) but needs no external binary.
type mockTnfsd struct {
	conn net.PacketConn
	addr string

	mu       sync.Mutex
	session  uint16
	requests [][]byte

	files    map[string][]byte
	dirs     map[string][]string
	chunk    int
	errFor   map[byte]byte // cmd -> forced non-OK status
	dropOnce map[byte]bool
	dropped  map[byte]bool
	staleCmd byte // send a wrong-sequence datagram before answering this cmd
	zeroRead bool // answer reads with a 0 count instead of EOF at end
	truncate bool // claim more bytes than the datagram carries
	shortDir bool // answer open-dir OK with an empty payload

	offsets map[byte]int
	dirIdx  map[byte]int
	done    chan struct{}
}

func startMock(t *testing.T, m *mockTnfsd) *mockTnfsd {
	t.Helper()
	conn, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	m.conn = conn
	m.addr = conn.LocalAddr().String()
	m.session = 0x1234
	m.chunk = 5
	if m.files == nil {
		m.files = map[string][]byte{}
	}
	if m.dirs == nil {
		m.dirs = map[string][]string{}
	}
	m.errFor = map[byte]byte{}
	m.dropOnce = map[byte]bool{}
	m.dropped = map[byte]bool{}
	m.offsets = map[byte]int{}
	m.dirIdx = map[byte]int{}
	m.done = make(chan struct{})
	go m.serve()
	t.Cleanup(func() { close(m.done); conn.Close() })
	return m
}

func (m *mockTnfsd) serve() {
	buf := make([]byte, 2048)
	for {
		n, from, err := m.conn.ReadFrom(buf)
		if err != nil {
			return
		}
		pkt := append([]byte(nil), buf[:n]...)
		m.mu.Lock()
		m.requests = append(m.requests, pkt)
		m.mu.Unlock()
		if len(pkt) < 4 {
			continue
		}
		cmd := pkt[3]
		if m.dropOnce[cmd] && !m.dropped[cmd] {
			m.dropped[cmd] = true
			continue // client must retransmit with the same sequence
		}
		if m.staleCmd == cmd {
			bad := m.reply(pkt, statusOK, nil)
			bad[2]++ // wrong sequence: client must ignore it
			m.conn.WriteTo(bad, from)
		}
		status, payload := m.handle(pkt)
		m.conn.WriteTo(m.reply(pkt, status, payload), from)
	}
}

func (m *mockTnfsd) reply(pkt []byte, status byte, payload []byte) []byte {
	out := make([]byte, 5, 5+len(payload))
	binary.LittleEndian.PutUint16(out, m.session)
	out[2], out[3], out[4] = pkt[2], pkt[3], status
	return append(out, payload...)
}

func cstr(b []byte) string {
	if i := bytes.IndexByte(b, 0); i >= 0 {
		return string(b[:i])
	}
	return string(b)
}

func (m *mockTnfsd) handle(pkt []byte) (byte, []byte) {
	cmd, body := pkt[3], pkt[4:]
	if st, ok := m.errFor[cmd]; ok {
		return st, nil
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	switch cmd {
	case cmdMount:
		// protocol version 1.2 (LSB minor, MSB major) + path + user + password,
		// each NUL-terminated; payload is the server version.
		return statusOK, []byte{0x02, 0x01}
	case cmdUmount, cmdClose, cmdCloseDir:
		return statusOK, nil
	case cmdOpen:
		path := cstr(body[4:])
		data, ok := m.files[path]
		if !ok {
			return 0x02, nil
		}
		_ = data
		m.offsets['f'] = 0
		return statusOK, []byte{7}
	case cmdRead:
		data := m.files["/images/TEST.PO"]
		off := m.offsets['f']
		if off >= len(data) {
			if m.zeroRead {
				return statusOK, []byte{0, 0}
			}
			return statusEOF, nil
		}
		n := m.chunk
		if off+n > len(data) {
			n = len(data) - off
		}
		m.offsets['f'] += n
		claim := n
		if m.truncate {
			claim = n + 10
		}
		out := []byte{byte(claim), byte(claim >> 8)}
		return statusOK, append(out, data[off:off+n]...)
	case cmdOpenDir:
		if m.shortDir {
			return statusOK, nil // regression: must not panic the client
		}
		if _, ok := m.dirs[cstr(body)]; !ok {
			return 0x02, nil
		}
		m.dirIdx['d'] = 0
		return statusOK, []byte{9}
	case cmdReadDir:
		names := m.dirs["/images"]
		i := m.dirIdx['d']
		if i >= len(names) {
			return statusEOF, nil
		}
		m.dirIdx['d']++
		return statusOK, append([]byte(names[i]), 0)
	}
	return 0x02, nil
}

func (m *mockTnfsd) requestFor(cmd byte) []byte {
	m.mu.Lock()
	defer m.mu.Unlock()
	for _, r := range m.requests {
		if len(r) >= 4 && r[3] == cmd {
			return r
		}
	}
	return nil
}

func mockClient(t *testing.T, m *mockTnfsd) *Client {
	t.Helper()
	c, err := Mount(m.addr, "/")
	if err != nil {
		t.Fatal(err)
	}
	c.Timeout = 200 * time.Millisecond
	c.Retries = 2
	return c
}

func TestMockMountWireFormat(t *testing.T) {
	m := startMock(t, &mockTnfsd{})
	c := mockClient(t, m)
	defer c.Close()
	if c.Version != 0x0102 {
		t.Fatalf("version %#04x, want 0x0102 (1.2)", c.Version)
	}
	if c.id != m.session {
		t.Fatalf("session id %#04x, want %#04x from mount response", c.id, m.session)
	}
	req := m.requestFor(cmdMount)
	want := append([]byte{0x00, 0x00, 0x01, cmdMount, 0x02, 0x01, '/'}, 0, 0, 0)
	if !bytes.Equal(req, want) {
		t.Fatalf("mount request % x, want % x", req, want)
	}
}

func TestMockReadFileMultiChunkAndEOF(t *testing.T) {
	want := []byte("hello tnfs world, chunked!") // 27 bytes, chunk=5
	m := startMock(t, &mockTnfsd{files: map[string][]byte{"/images/TEST.PO": want}})
	c := mockClient(t, m)
	defer c.Close()
	got, err := c.ReadFile("/images/TEST.PO")
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(got, want) {
		t.Fatalf("got %q, want %q", got, want)
	}
	open := m.requestFor(cmdOpen)
	if binary.LittleEndian.Uint16(open[:2]) != m.session {
		t.Fatalf("open carried session %#04x, want %#04x", binary.LittleEndian.Uint16(open[:2]), m.session)
	}
	if binary.LittleEndian.Uint16(open[4:]) != oRDONLY || cstr(open[8:]) != "/images/TEST.PO" {
		t.Fatalf("open request % x", open)
	}
}

func TestMockReadFileZeroCountEnds(t *testing.T) {
	m := startMock(t, &mockTnfsd{zeroRead: true, files: map[string][]byte{"/images/TEST.PO": []byte("abc")}})
	c := mockClient(t, m)
	defer c.Close()
	got, err := c.ReadFile("/images/TEST.PO")
	if err != nil || string(got) != "abc" {
		t.Fatalf("got %q err %v", got, err)
	}
}

func TestMockReadDir(t *testing.T) {
	m := startMock(t, &mockTnfsd{dirs: map[string][]string{"/images": {".", "..", "TEST.PO"}}})
	c := mockClient(t, m)
	defer c.Close()
	names, err := c.ReadDir("/images")
	if err != nil {
		t.Fatal(err)
	}
	want := []string{".", "..", "TEST.PO"}
	if len(names) != len(want) {
		t.Fatalf("names %q, want %q", names, want)
	}
	for i := range want {
		if names[i] != want[i] {
			t.Fatalf("names %q, want %q", names, want)
		}
	}
}

func TestMockErrorStatusPropagates(t *testing.T) {
	m := startMock(t, &mockTnfsd{})
	c := mockClient(t, m)
	defer c.Close()
	_, err := c.ReadFile("/images/NOPE.PO")
	var te *Error
	if !errors.As(err, &te) || te.Cmd != cmdOpen || te.Status != 0x02 {
		t.Fatalf("err %v, want tnfs Error cmdOpen status 0x02", err)
	}
}

func TestMockRetransmitAndStaleDatagram(t *testing.T) {
	m := startMock(t, &mockTnfsd{
		dropOnce: map[byte]bool{cmdMount: true},
		staleCmd: cmdOpen,
		files:    map[string][]byte{"/images/TEST.PO": []byte("retry-me")},
	})
	// Mount must survive dropping the first datagram (same sequence resent).
	c, err := Mount(m.addr, "/")
	if err != nil {
		t.Fatal(err)
	}
	c.Timeout = 200 * time.Millisecond
	c.Retries = 2
	defer c.Close()
	got, err := c.ReadFile("/images/TEST.PO")
	if err != nil || string(got) != "retry-me" {
		t.Fatalf("got %q err %v (stale datagram must be ignored)", got, err)
	}
}

func TestMockTruncatedReadErrors(t *testing.T) {
	m := startMock(t, &mockTnfsd{truncate: true, files: map[string][]byte{"/images/TEST.PO": []byte("short")}})
	c := mockClient(t, m)
	defer c.Close()
	if _, err := c.ReadFile("/images/TEST.PO"); err == nil {
		t.Fatal("expected truncated-datagram error, got nil")
	}
}

func TestMockReadDirShortResponseNoPanic(t *testing.T) {
	m := startMock(t, &mockTnfsd{shortDir: true, dirs: map[string][]string{"/images": {"TEST.PO"}}})
	c := mockClient(t, m)
	defer c.Close()
	if _, err := c.ReadDir("/images"); err == nil {
		t.Fatal("expected short-response error, got nil")
	}
}
