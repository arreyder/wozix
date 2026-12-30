package tnfs

import (
	"bytes"
	"crypto/rand"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"strconv"
	"testing"
	"time"
)

// tnfsdProc is a started tnfsd child whose readiness has been proven.
type tnfsdProc struct {
	addr    string
	cmd     *exec.Cmd
	out     bytes.Buffer
	done    chan error
	waitErr error
	exited  bool
}

func (p *tnfsdProc) stop() {
	if p.exited {
		return
	}
	p.exited = true
	if p.cmd.Process != nil {
		_ = p.cmd.Process.Kill()
	}
	select {
	case p.waitErr = <-p.done:
	case <-time.After(5 * time.Second):
	}
}

func (p *tnfsdProc) log() string { return p.out.String() }

// probeTnfsd checks whether the server answers a bounded mount probe.
func probeTnfsd(addr string) error {
	conn, err := net.Dial("udp", addr)
	if err != nil {
		return err
	}
	defer conn.Close()
	c := &Client{conn: conn, Timeout: 200 * time.Millisecond, Retries: 0}
	resp, err := c.do(cmdMount, append([]byte{0x02, 0x01, '/'}, 0, 0, 0))
	if err != nil {
		return err
	}
	if len(resp) < 2 {
		return fmt.Errorf("tnfs mount: short response (%d bytes)", len(resp))
	}
	_, _ = c.do(cmdUmount, nil)
	return nil
}

// startTnfsd launches the pinned tnfsd on an ephemeral loopback port and
// waits until it answers a mount probe. The free-port probe socket is closed
// before tnfsd binds, so under parallel CI load another process can claim the
// port and tnfsd exits at once ("Can't bind port"); retry on a fresh port
// instead of hard-failing that lost race. Readiness is bounded by a probe
// deadline rather than a fixed 300ms sleep, and a genuinely broken binary
// still hard-fails with its captured output.
func startTnfsd(t *testing.T, root string) *tnfsdProc {
	t.Helper()
	bin, _ := filepath.Abs("../../toolchains/.install/bin/tnfsd")
	if _, err := os.Stat(bin); err != nil {
		t.Skip("tnfsd not installed (make bootstrap)")
	}
	var lastErr error
	lastLog := "<no output>"
	for attempt := 0; attempt < 5; attempt++ {
		l, err := net.ListenPacket("udp", "127.0.0.1:0")
		if err != nil {
			t.Fatal(err)
		}
		port := l.LocalAddr().(*net.UDPAddr).Port
		l.Close()
		p := &tnfsdProc{
			addr: net.JoinHostPort("127.0.0.1", itoa(port)),
			cmd:  exec.Command(bin, "-b", "127.0.0.1", "-p", itoa(port), "-r", root),
			done: make(chan error, 1),
		}
		p.cmd.Stdout = &p.out
		p.cmd.Stderr = &p.out
		if err := p.cmd.Start(); err != nil {
			t.Fatal(err)
		}
		go func() { p.done <- p.cmd.Wait() }()

		deadline := time.Now().Add(5 * time.Second)
		ready := false
		for time.Now().Before(deadline) {
			select {
			case err := <-p.done:
				p.exited = true
				p.waitErr = err
				lastErr = fmt.Errorf("tnfsd exited during startup: %v", err)
			default:
				if err := probeTnfsd(p.addr); err == nil {
					ready = true
				} else {
					lastErr = err
					time.Sleep(20 * time.Millisecond)
				}
			}
			if p.exited || ready {
				break
			}
		}
		if ready {
			t.Cleanup(p.stop)
			return p
		}
		if !p.exited {
			lastErr = fmt.Errorf("not ready before deadline: %w", lastErr)
		}
		p.stop()
		lastLog = p.log()
	}
	t.Fatalf("tnfsd did not become ready on loopback after 5 attempts: %v\n%s", lastErr, lastLog)
	return nil
}

// TestAgainstTnfsd runs the pinned, patched tnfsd (bound to 127.0.0.1,
// read-only) and reads a file back. Skipped when tnfsd is not bootstrapped.
func TestAgainstTnfsd(t *testing.T) {
	root := t.TempDir()
	want := make([]byte, 143360) // a 140K disk image's worth, odd chunking
	rand.Read(want)
	os.MkdirAll(filepath.Join(root, "images"), 0o755)
	os.WriteFile(filepath.Join(root, "images", "TEST.PO"), want, 0o444)

	srv := startTnfsd(t, root)
	c, err := Mount(srv.addr, "/")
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
	other := nonLoopbackIPv4()
	if other == "" {
		t.Skip("no non-loopback IPv4 address on this host")
	}
	srv := startTnfsd(t, t.TempDir())
	_, port, err := net.SplitHostPort(srv.addr)
	if err != nil {
		t.Fatal(err)
	}
	c := &Client{Timeout: 300 * time.Millisecond, Retries: 0}
	conn, err := net.Dial("udp", net.JoinHostPort(other, port))
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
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
