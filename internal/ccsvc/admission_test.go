package ccsvc

import (
	"bytes"
	"context"
	"fmt"
	"io"
	"os"
	"strings"
	"sync"
	"testing"
	"time"
)

// countingReader reports how many stream bytes the server consumed.
type countingReader struct {
	r io.Reader
	n int64
}

func (c *countingReader) Read(p []byte) (int, error) {
	n, err := c.r.Read(p)
	c.n += int64(n)
	return n, err
}

// minimalStreamSvc builds a Service with only the fields the pre-decode
// admission path touches, so these tests run without a sandbox/SDK.
func minimalStreamSvc(t *testing.T, queueCap int) *Service {
	t.Helper()
	cache, err := newBuildCache(t.TempDir(), 1<<20, 16)
	if err != nil {
		t.Fatal(err)
	}
	return &Service{
		cfg:      Config{MaxJobs: 2},
		maxQueue: queueCap - 2,
		queueSem: make(chan struct{}, queueCap),
		cache:    cache,
		inflight: make(map[string]*inflightBuild),
	}
}

func validMetaRequest() *Request {
	return &Request{
		Compiler: "llvm-mos",
		Opt:      "-Os",
		Out:      "probe",
		Files:    []SourceFile{{Name: "a.c", Content: []byte("int x;")}},
	}
}

// wireEncode serializes req with WriteRequest for stream-path tests.
func wireEncode(t *testing.T, req *Request) []byte {
	t.Helper()
	var buf bytes.Buffer
	if err := WriteRequest(&buf, req); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

// TestPreDecodeBusyConsumesOnlyMeta saturates the compile queue, then sends a
// large valid request: the server must busy-reject after the ~100 B head,
// without buffering the ~200 KiB body. The old read-everything-first path
// consumed the entire body before admitting.
func TestPreDecodeBusyConsumesOnlyMeta(t *testing.T) {
	svc := minimalStreamSvc(t, 2)
	// Saturate all queue capacity.
	svc.queueSem <- struct{}{}
	svc.queueSem <- struct{}{}

	body := bytes.Repeat([]byte("x"), 50<<10)
	req := validMetaRequest()
	req.Files = nil
	for i := 0; i < 4; i++ {
		req.Files = append(req.Files, SourceFile{Name: fmt.Sprintf("f%02d.c", i), Content: body})
	}
	stream := wireEncode(t, req)
	if len(stream) < 200<<10 {
		t.Fatalf("test stream too small: %d", len(stream))
	}
	cr := &countingReader{r: bytes.NewReader(stream)}
	var out bytes.Buffer
	if err := svc.HandleStream(context.Background(), cr, &out); err != nil {
		t.Fatal(err)
	}
	resp, err := ReadResponse(&out)
	if err != nil {
		t.Fatal(err)
	}
	if resp.ExitCode != 75 || resp.Meta["error"] != "busy" {
		t.Fatalf("want busy 75, got exit=%d meta=%v", resp.ExitCode, resp.Meta)
	}
	if resp.BuildID != "" {
		t.Fatalf("pre-admission busy must not invent a BuildID, got %q", resp.BuildID)
	}
	if cr.n > 2048 {
		t.Fatalf("busy server consumed %d body bytes, want < 2 KiB (meta only)", cr.n)
	}
	if got := svc.Stats().Busy; got != 1 {
		t.Fatalf("busy counter = %d, want 1", got)
	}
}

// TestPreDecodeMetaRejectConsumesOnlyMeta sends an invalid-meta request with a
// large body: rejection must precede body buffering.
func TestPreDecodeMetaRejectConsumesOnlyMeta(t *testing.T) {
	svc := minimalStreamSvc(t, 4)

	body := bytes.Repeat([]byte("y"), 200<<10)
	req := validMetaRequest()
	req.Compiler = "gcc" // disallowed
	req.Files = []SourceFile{{Name: "big.c", Content: body}}
	stream := wireEncode(t, req)
	cr := &countingReader{r: bytes.NewReader(stream)}
	var out bytes.Buffer
	if err := svc.HandleStream(context.Background(), cr, &out); err != nil {
		t.Fatal(err)
	}
	resp, err := ReadResponse(&out)
	if err != nil {
		t.Fatal(err)
	}
	if resp.ExitCode != 2 || resp.Meta["error"] != "rejected" {
		t.Fatalf("want rejected 2, got exit=%d meta=%v", resp.ExitCode, resp.Meta)
	}
	if cr.n > 2048 {
		t.Fatalf("meta-reject consumed %d bytes, want < 2 KiB", cr.n)
	}
}

// TestPreDecodeOversizedPayloadAbort feeds 32 x 64 KiB files (2 MiB stream):
// decode must abort with a protocol error well before the full payload is
// buffered, with zero scratch directories created.
func TestPreDecodeOversizedPayloadAbort(t *testing.T) {
	svc := minimalStreamSvc(t, 8)

	tmp := t.TempDir()
	svc.cfg.TempDir = tmp

	var files []SourceFile
	for i := 0; i < 32; i++ {
		files = append(files, SourceFile{
			Name:    "f" + string(rune('a'+i%26)) + string(rune('a'+i/26)) + ".c",
			Content: bytes.Repeat([]byte{byte(i)}, 64<<10),
		})
	}
	req := validMetaRequest()
	req.Files = files
	stream := wireEncode(t, req)
	if len(stream) < 2<<20 {
		t.Fatalf("test stream too small: %d", len(stream))
	}
	cr := &countingReader{r: bytes.NewReader(stream)}
	var out bytes.Buffer
	if err := svc.HandleStream(context.Background(), cr, &out); err != nil {
		t.Fatal(err)
	}
	resp, err := ReadResponse(&out)
	if err != nil {
		t.Fatal(err)
	}
	if resp.ExitCode != 2 || resp.Meta["error"] != "protocol" {
		t.Fatalf("want protocol error 2, got exit=%d meta=%v diag=%q", resp.ExitCode, resp.Meta, resp.Diagnostics)
	}
	if cr.n > 512<<10 {
		t.Fatalf("oversized stream consumed %d bytes, want early abort < 512 KiB of 2 MiB", cr.n)
	}
	ents, err := os.ReadDir(tmp)
	if err != nil {
		t.Fatal(err)
	}
	if len(ents) != 0 {
		t.Fatalf("scratch written for rejected request: %v", ents)
	}
}

// TestReadRequestBodyEnforcesRunningTotal decodes a body directly with a small
// cap: the second file must trip the running total before full buffering.
// (On the wire the LimitReader backstop fires at the same boundary; this pins
// the incremental invariant independent of transport framing.)
func TestReadRequestBodyEnforcesRunningTotal(t *testing.T) {
	var buf bytes.Buffer
	if err := writeRecord(&buf, RecReqFile, append([]byte{3, 0, 'a', '.', 'c'}, bytes.Repeat([]byte("x"), 800)...)); err != nil {
		t.Fatal(err)
	}
	if err := writeRecord(&buf, RecReqFile, append([]byte{3, 0, 'b', '.', 'c'}, bytes.Repeat([]byte("y"), 800)...)); err != nil {
		t.Fatal(err)
	}
	if err := writeRecord(&buf, RecReqEnd, nil); err != nil {
		t.Fatal(err)
	}
	req := &Request{}
	if err := readRequestBody(&buf, req, 1000); err == nil || !strings.Contains(err.Error(), "exceeds") {
		t.Fatalf("want running-total rejection, got %v", err)
	}
	if len(req.Files) != 1 {
		t.Fatalf("only the first file may be buffered, got %d", len(req.Files))
	}
}

// TestQueueSlotReleasedOnValidationFailure drives build-with-slot past
// metadata validation failure and asserts the reservation is released.
func TestQueueSlotReleasedOnValidationFailure(t *testing.T) {
	svc := minimalStreamSvc(t, 2)

	bad := validMetaRequest()
	bad.Files = []SourceFile{{Name: "evil.txt", Content: []byte("nope")}}
	for i := 0; i < 50; i++ {
		slot := &queueSlot{sem: svc.queueSem}
		svc.queueSem <- struct{}{}
		r := svc.build(context.Background(), bad, slot)
		if r.ExitCode != 2 {
			t.Fatalf("iter %d: want rejected 2, got %d", i, r.ExitCode)
		}
	}
	if n := len(svc.queueSem); n != 0 {
		t.Fatalf("queue slot leaked: %d held after 50 rejected builds", n)
	}
	if got := svc.Stats().Rejected; got != 50 {
		t.Fatalf("rejected = %d, want 50", got)
	}
}

// TestQueueSlotReleasedOnValidationFailureConcurrent hammers the slot path
// from parallel goroutines; any double-release or leak changes capacity.
func TestQueueSlotReleasedOnValidationFailureConcurrent(t *testing.T) {
	svc := minimalStreamSvc(t, 4)
	bad := validMetaRequest()
	bad.Files = []SourceFile{{Name: "evil.txt", Content: []byte("nope")}}

	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < 25; i++ {
				slot := &queueSlot{sem: svc.queueSem}
				select {
				case svc.queueSem <- struct{}{}:
				case <-time.After(5 * time.Second):
					t.Error("queue slot never freed (leak or double-release)")
					return
				}
				_ = svc.build(context.Background(), bad, slot)
			}
		}()
	}
	wg.Wait()
	if n := len(svc.queueSem); n != 0 {
		t.Fatalf("queue slot leaked: %d held after concurrent rejected builds", n)
	}
}

// TestValidateRequestMetaDefaults proves meta validation applies the same
// defaults as full validation, and full validation agrees on meta failures.
func TestValidateRequestMetaDefaults(t *testing.T) {
	req := &Request{}
	if err := ValidateRequestMeta(req); err != nil {
		t.Fatalf("empty meta should validate with defaults: %v", err)
	}
	if req.Compiler != "llvm-mos" || req.Opt != "-Os" || req.CPU != "65c02" ||
		req.ABI != "maux-1.0" || req.SDK != "maux-sdk-1" || req.Out != "a.out" ||
		req.Compress != "zx02" {
		t.Fatalf("meta defaults wrong: %+v", req)
	}
	if err := ValidateRequest(req); err == nil || !strings.Contains(err.Error(), "no source files") {
		t.Fatalf("full validation should fail on files only, got %v", err)
	}
	bad := &Request{Compiler: "gcc"}
	if err := ValidateRequestMeta(bad); err == nil {
		t.Fatal("bad compiler should fail meta validation")
	}
	if err := ValidateRequest(bad); err == nil {
		t.Fatal("bad compiler should fail full validation")
	}
}
