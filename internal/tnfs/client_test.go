package tnfs

import (
	"bytes"
	"crypto/rand"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"strconv"
	"testing"
	"time"
)

// TestAgainstTnfsd runs the pinned, patched tnfsd (bound to 127.0.0.1,
// read-only) and reads a file back. Skipped when tnfsd is not bootstrapped.
func TestAgainstTnfsd(t *testing.T) {
	bin, _ := filepath.Abs("../../toolchains/.install/bin/tnfsd")
	if _, err := os.Stat(bin); err != nil {
		t.Skip("tnfsd not installed (make bootstrap)")
	}
	root := t.TempDir()
	want := make([]byte, 143360) // a 140K disk image's worth, odd chunking
	rand.Read(want)
	os.MkdirAll(filepath.Join(root, "images"), 0o755)
	os.WriteFile(filepath.Join(root, "images", "TEST.PO"), want, 0o444)

	l, _ := net.ListenPacket("udp", "127.0.0.1:0") // pick a free port
	port := l.LocalAddr().(*net.UDPAddr).Port
	l.Close()
	cmd := exec.Command(bin, "-b", "127.0.0.1", "-p", itoa(port), "-r", root)
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	defer cmd.Process.Kill()
	time.Sleep(300 * time.Millisecond)

	c, err := Mount("127.0.0.1:"+itoa(port), "/")
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	names, err := c.ReadDir("/images")
	if err != nil || !slices.Contains(names, "TEST.PO") {
		t.Fatalf("readdir: %v %v", names, err)
	}
	got, err := c.ReadFile("/images/TEST.PO")
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(got, want) {
		t.Fatalf("content mismatch: %d bytes vs %d", len(got), len(want))
	}
	if _, err := c.ReadFile("/images/NOPE.PO"); err == nil {
		t.Fatal("expected error for missing file")
	}
}

// TestBindIsLoopbackOnly checks the local patch: with -b 127.0.0.1 the
// server must not answer on another interface address.
func TestBindIsLoopbackOnly(t *testing.T) {
	bin, _ := filepath.Abs("../../toolchains/.install/bin/tnfsd")
	if _, err := os.Stat(bin); err != nil {
		t.Skip("tnfsd not installed")
	}
	other := nonLoopbackIPv4()
	if other == "" {
		t.Skip("no non-loopback IPv4 address on this host")
	}
	l, _ := net.ListenPacket("udp", "127.0.0.1:0")
	port := l.LocalAddr().(*net.UDPAddr).Port
	l.Close()
	cmd := exec.Command(bin, "-b", "127.0.0.1", "-p", itoa(port), "-r", t.TempDir())
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	defer cmd.Process.Kill()
	time.Sleep(300 * time.Millisecond)
	c := &Client{Timeout: 300 * time.Millisecond, Retries: 0}
	conn, err := net.Dial("udp", net.JoinHostPort(other, itoa(port)))
	if err != nil {
		t.Fatal(err)
	}
	c.conn = conn
	if _, err := c.do(cmdMount, append([]byte{2, 1, '/'}, 0, 0, 0)); err == nil {
		t.Fatalf("tnfsd answered on %s despite -b 127.0.0.1", other)
	}
}

func nonLoopbackIPv4() string {
	addrs, _ := net.InterfaceAddrs()
	for _, a := range addrs {
		if ip, ok := a.(*net.IPNet); ok && ip.IP.To4() != nil && !ip.IP.IsLoopback() {
			return ip.IP.String()
		}
	}
	return ""
}

func itoa(n int) string { return strconv.Itoa(n) }
