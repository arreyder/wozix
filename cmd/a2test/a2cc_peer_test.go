package main

// A2-398 HOST tests for the a2cc-peer runner. Zero MAME, zero /dev/ttyUSB0:
// a serialized netgw guest drives the real ccsvc + gateway over loopback.

import (
	"bytes"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"testing"
	"time"

	"apple2-lab/internal/ccsvc"
	"apple2-lab/internal/netgw"
)

// a2ccTestRoot resolves a checkout with the built maux SDK + toolchains:
// A2CC_TEST_ROOT or A2_REPO_ROOT, else a checkout found by walking up from
// this file (runtime.Caller) or the working directory to a tree carrying
// toolchains/.install + build/sdk/maux/libmaux.a. No personal paths.
func a2ccTestRoot(t *testing.T) string {
	t.Helper()
	cand := func(p string) bool {
		if _, err := os.Stat(filepath.Join(p, "toolchains", ".install")); err != nil {
			return false
		}
		_, err := os.Stat(filepath.Join(p, "build", "sdk", "maux", "libmaux.a"))
		return err == nil
	}
	for _, env := range []string{"A2CC_TEST_ROOT", "A2_REPO_ROOT"} {
		if r := os.Getenv(env); r != "" && cand(r) {
			return r
		}
	}
	// Walk up from this source file, then from the working directory,
	// looking for a checkout that carries the built SDK + toolchains.
	var seeds []string
	if _, file, _, ok := runtime.Caller(0); ok {
		seeds = append(seeds, filepath.Dir(file))
	}
	if wd, err := os.Getwd(); err == nil {
		seeds = append(seeds, wd)
	}
	for _, seed := range seeds {
		for dir := seed; ; dir = filepath.Dir(dir) {
			if cand(dir) {
				return dir
			}
			if parent := filepath.Dir(dir); parent == dir {
				break
			}
		}
	}
	if r, err := filepath.Abs(filepath.Join("..", "..")); err == nil {
		return r
	}
	return "."
}

type a2ccTestWire struct {
	t     *testing.T
	rw    net.Conn
	dec   netgw.Decoder
	pid   byte
	seq   uint16
	epoch uint32
}

func (w *a2ccTestWire) do(cmd, conn byte, payload ...byte) *netgw.Frame {
	w.t.Helper()
	w.seq++
	f := netgw.Frame{Svc: netgw.SvcNet, Pid: w.pid, Seq: w.seq, Cmd: cmd, Conn: conn, Epoch: w.epoch, Payload: payload}
	if _, err := w.rw.Write(netgw.Encode(f)); err != nil {
		w.t.Fatal(err)
	}
	var b [1]byte
	for i := 0; i < 4000; i++ {
		if _, err := w.rw.Write([]byte{netgw.Credit}); err != nil {
			w.t.Fatal(err)
		}
		w.rw.SetReadDeadline(time.Now().Add(10 * time.Second))
		if _, err := w.rw.Read(b[:]); err != nil {
			w.t.Fatal(err)
		}
		if r, _ := w.dec.Feed(b[0]); r != nil {
			if r.Cmd != cmd|0x80 || r.Seq != w.seq || r.Conn != conn {
				w.t.Fatalf("reply hdr %+v for %c", r, cmd)
			}
			return r
		}
	}
	w.t.Fatalf("no reply to %c", cmd)
	return nil
}

func (w *a2ccTestWire) hello() {
	r := w.do(netgw.CmdHello, 0)
	if r.Payload[0] != netgw.StSuccess {
		w.t.Fatalf("hello %v", r.Payload)
	}
	w.epoch = r.Epoch
}

func (g *a2ccTestWire) open(url string) byte {
	r := g.do(netgw.CmdOpen, 0, append([]byte{'r'}, url...)...)
	if r.Payload[0] != netgw.StSuccess {
		g.t.Fatalf("open %s status %d", url, r.Payload[0])
	}
	id := r.Payload[1]
	for i := 0; i < 4000; i++ {
		st := g.do(netgw.CmdStatus, id)
		if st.Payload[0] == netgw.StSuccess && len(st.Payload) > 3 && st.Payload[3] == netgw.StateOpen {
			return id
		}
		time.Sleep(time.Millisecond)
	}
	g.t.Fatal("conn never opened")
	return id
}

func (g *a2ccTestWire) compile(ccPort int, req *ccsvc.Request) *ccsvc.Response {
	g.t.Helper()
	var buf bytes.Buffer
	if err := ccsvc.WriteRequest(&buf, req); err != nil {
		g.t.Fatal(err)
	}
	id := g.open(fmt.Sprintf("tcp://127.0.0.1:%d", ccPort))
	data := buf.Bytes()
	for off := 0; off < len(data); off += 180 {
		end := off + 180
		if end > len(data) {
			end = len(data)
		}
		if wr := g.do(netgw.CmdWrite, id, data[off:end]...); wr.Payload[0] != netgw.StSuccess {
			g.t.Fatalf("write status %d", wr.Payload[0])
		}
	}
	var out []byte
	for i := 0; i < 4000; i++ {
		rd := g.do(netgw.CmdRead, id, netgw.MaxRead)
		if len(rd.Payload) > 2 {
			out = append(out, rd.Payload[2:]...)
		}
		if rd.Payload[0] == netgw.StEOF || (len(rd.Payload) > 1 && rd.Payload[1]&netgw.RdEOF != 0) {
			break
		}
		time.Sleep(2 * time.Millisecond)
	}
	g.do(netgw.CmdClose, id)
	resp, err := ccsvc.ReadResponse(bytes.NewReader(out))
	if err != nil {
		g.t.Fatalf("read response: %v (%d bytes)", err, len(out))
	}
	return resp
}

func a2ccReq(src string) *ccsvc.Request {
	return &ccsvc.Request{Compiler: "llvm-mos", Opt: "-Os", Out: "t",
		Files: []ccsvc.SourceFile{{Name: "main.c", Content: []byte(src)}}}
}

const a2ccSrcA = "#include <stdio.h>\nint main(void){printf(\"a\\n\");return 0;}\n"
const a2ccSrcB = "#include <stdio.h>\nint main(void){printf(\"b\\n\");return 1;}\n"

func TestA2CCPeerFlags(t *testing.T) {
	if rc := runA2CCPeer("/dev/null", "127.0.0.1:0", "", time.Second, 0, t.TempDir(), t.TempDir()); rc != 2 {
		t.Fatalf("both -serial/-listen rc=%d, want 2", rc)
	}
	if rc := runA2CCPeer("", "", "", time.Second, 0, t.TempDir(), t.TempDir()); rc != 2 {
		t.Fatalf("neither rc=%d, want 2", rc)
	}
	if rc := runA2CCPeer("", "0.0.0.0:0", "", time.Second, 0, t.TempDir(), t.TempDir()); rc != 2 {
		t.Fatalf("non-loopback -listen rc=%d, want 2", rc)
	}
}

func TestA2CCPeerZeroTrafficFails(t *testing.T) {
	probe, _ := net.Listen("tcp", "127.0.0.1:0")
	addr := probe.Addr().String()
	probe.Close()
	ccp, _ := net.Listen("tcp4", "127.0.0.1:0")
	ccPort := ccp.Addr().(*net.TCPAddr).Port
	ccp.Close()
	dir := t.TempDir()
	report := filepath.Join(dir, "a2cc-peer.json")
	rc := runA2CCPeer("", addr, report, 1*time.Second, ccPort, filepath.Join(dir, "cache"), a2ccTestRoot(t))
	if rc != 1 {
		t.Fatalf("zero-traffic rc=%d, want 1", rc)
	}
	b, err := os.ReadFile(report)
	if err != nil {
		t.Fatalf("zero-traffic wrote no report: %v", err)
	}
	var rep a2ccPeerReport
	if json.Unmarshal(b, &rep) != nil || rep.Pass {
		t.Fatalf("zero-traffic report must not pass: %+v", rep)
	}
}

func TestA2CCPeerPolicyRefusal(t *testing.T) {
	cc, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer cc.Close()
	g := netgw.New(netgw.Config{Policy: netgw.Policy{Allow: []netgw.Rule{
		{CIDR: "127.0.0.1/32", Ports: []int{cc.Addr().(*net.TCPAddr).Port}}}}})
	h, ok := g.Handle(&netgw.Frame{Svc: netgw.SvcNet, Pid: 1, Seq: 1, Cmd: netgw.CmdHello})
	if !ok || h.Payload[0] != netgw.StSuccess {
		t.Fatalf("hello %+v", h.Payload)
	}
	other := cc.Addr().(*net.TCPAddr).Port + 1
	r, _ := g.Handle(&netgw.Frame{Svc: netgw.SvcNet, Pid: 1, Seq: 2, Cmd: netgw.CmdOpen, Epoch: h.Epoch,
		Payload: append([]byte{'r'}, []byte(fmt.Sprintf("tcp://127.0.0.1:%d", other))...)})
	if r.Payload[0] != netgw.StAccessDenied {
		t.Fatalf("other-port status %d, want StAccessDenied(167)", r.Payload[0])
	}
	if g.Stats().Denied != 1 {
		t.Fatalf("Denied=%d want 1", g.Stats().Denied)
	}
}

func TestA2CCPeerLoopbackE2E(t *testing.T) {
	if _, err := os.Stat(filepath.Join(a2ccTestRoot(t), "toolchains/.install/cc65/bin/cl65")); err != nil {
		t.Skipf("toolchain unavailable: %v", err)
	}
	ccProbe, _ := net.Listen("tcp4", "127.0.0.1:0")
	ccPort := ccProbe.Addr().(*net.TCPAddr).Port
	ccProbe.Close()
	lsProbe, _ := net.Listen("tcp", "127.0.0.1:0")
	listenAddr := lsProbe.Addr().String()
	lsProbe.Close()
	dir := t.TempDir()
	report := filepath.Join(dir, "a2cc-peer.json")
	cache := filepath.Join(dir, "cache")
	done := make(chan int, 1)
	go func() { done <- runA2CCPeer("", listenAddr, report, 60*time.Second, ccPort, cache, a2ccTestRoot(t)) }()
	var c net.Conn
	var err error
	for i := 0; i < 600; i++ {
		c, err = net.Dial("tcp", listenAddr)
		if err == nil {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	if err != nil {
		t.Fatalf("dial -listen: %v", err)
	}
	w := &a2ccTestWire{t: t, rw: c, pid: 1}
	w.hello()

	// 1. cold compile
	r1 := w.compile(ccPort, a2ccReq(a2ccSrcA))
	if r1.ExitCode != 0 || r1.CacheHit || len(r1.Binary) < 512 {
		t.Fatalf("cold: exit=%d hit=%v bin=%d diag=%q", r1.ExitCode, r1.CacheHit, len(r1.Binary), r1.Diagnostics)
	}
	sha1 := fmt.Sprintf("%x", r1.SHA256)
	// 2. repeat -> cache hit, byte-identical
	r2 := w.compile(ccPort, a2ccReq(a2ccSrcA))
	if !r2.CacheHit || fmt.Sprintf("%x", r2.SHA256) != sha1 || r2.BuildID != r1.BuildID {
		t.Fatalf("repeat: hit=%v sha=%x/%s build=%s/%s", r2.CacheHit, r2.SHA256, sha1, r2.BuildID, r1.BuildID)
	}
	// 3. modified -> miss, new build id/sha
	r3 := w.compile(ccPort, a2ccReq(a2ccSrcB))
	if r3.CacheHit || r3.BuildID == r1.BuildID || fmt.Sprintf("%x", r3.SHA256) == sha1 {
		t.Fatalf("modified: hit=%v build=%s sha=%x", r3.CacheHit, r3.BuildID, r3.SHA256)
	}
	// 4. compile error -> non-zero exit, no partial binary
	r4 := w.compile(ccPort, a2ccReq("#include <stdio.h>\nint main(void){ return ; ; }\n"))
	if r4.ExitCode == 0 || len(r4.Binary) != 0 || r4.Diagnostics == "" {
		t.Fatalf("error: exit=%d bin=%d diag=%q", r4.ExitCode, len(r4.Binary), r4.Diagnostics)
	}
	c.Close()
	rc := <-done
	if rc != 0 {
		t.Fatalf("runA2CCPeer rc=%d", rc)
	}
	b, _ := os.ReadFile(report)
	var rep a2ccPeerReport
	if err := json.Unmarshal(b, &rep); err != nil {
		t.Fatal(err)
	}
	if !rep.Pass || rep.InvalidFrames != 0 {
		t.Fatalf("report %+v", rep)
	}
	if rep.Service.Requests < 4 || rep.Service.Compiles < 3 {
		t.Fatalf("service stats %+v", rep.Service)
	}
	if len(rep.Compiles) != 4 {
		t.Fatalf("want 4 compile records, got %d: %+v", len(rep.Compiles), rep.Compiles)
	}
	cold, hit, mod, fail := rep.Compiles[0], rep.Compiles[1], rep.Compiles[2], rep.Compiles[3]
	if cold.Status != "ok" || cold.CacheHit || cold.OutputBytes < 512 || cold.OutputSHA256 != sha1 {
		t.Fatalf("cold record %+v (sha %s)", cold, sha1)
	}
	if hit.Status != "cache_hit" || !hit.CacheHit || hit.OutputSHA256 != sha1 || hit.BuildID != r1.BuildID {
		t.Fatalf("hit record %+v", hit)
	}
	if mod.BuildID == r1.BuildID || mod.OutputSHA256 == sha1 || mod.OutputBytes < 512 {
		t.Fatalf("modified record %+v", mod)
	}
	if fail.Status != "fail" || fail.OutputBytes != 0 || fail.DiagnosticsBytes == 0 {
		t.Fatalf("failure record %+v", fail)
	}
	if dst := os.Getenv("A2CC_PEER_JSON"); dst != "" {
		os.WriteFile(dst, b, 0o644)
	}
}
