package ccsvc

import (
	"bytes"
	"context"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"
)

// slowMacroSrc is a harmless preprocessor expansion that burns ~2-3s of CPU in
// clang before hitting timeout/cancellation (never creates files or forks).
const slowMacroSrc = `
#define A(x) x+x+x+x
#define B(x) A(x)+A(x)+A(x)+A(x)
#define C(x) B(x)+B(x)+B(x)+B(x)
#define D(x) C(x)+C(x)+C(x)+C(x)
#define E(x) D(x)+D(x)+D(x)+D(x)
#define F(x) E(x)+E(x)+E(x)+E(x)
#define G(x) F(x)+F(x)+F(x)+F(x)
int main(void) { return G(1) & 1; }
`

func uniqueHello(id int) *Request {
	return &Request{
		Compiler: "cc65",
		Opt:      "-O1",
		Out:      fmt.Sprintf("u%d", id),
		Compress: "zx02",
		Files: []SourceFile{{
			Name:    "main.c",
			Content: []byte(fmt.Sprintf("#include <stdio.h>\nint main(void){printf(\"id=%d\\n\");return 0;}\n", id)),
		}},
	}
}

func waitForCondition(t *testing.T, timeout time.Duration, desc string, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if cond() {
			return
		}
		time.Sleep(15 * time.Millisecond)
	}
	t.Fatalf("timed out waiting for %s", desc)
}

func assertNoJobDirs(t *testing.T, tempDir string) {
	t.Helper()
	ents, err := os.ReadDir(tempDir)
	if err != nil {
		t.Fatalf("ReadDir(%s): %v", tempDir, err)
	}
	for _, e := range ents {
		t.Errorf("leaked workspace entry in %s: %s", tempDir, e.Name())
	}
}

func TestSingleflightDuplicateBuildIDs(t *testing.T) {
	root := testRoot(t)
	tempDir := t.TempDir()
	svc, err := New(Config{
		Root:     root,
		CacheDir: t.TempDir(),
		TempDir:  tempDir,
		MaxJobs:  4,
		MaxQueue: 8,
		Timeout:  30 * time.Second,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()

	// Warm compiler version cache so all goroutines race directly into singleflight.
	if _, failResp := svc.compilerVersion(context.Background(), "llvm-mos"); failResp != nil {
		t.Fatalf("version probe: %+v", failResp)
	}

	const N = 8
	resps := make([]*Response, N)
	var wg sync.WaitGroup
	start := make(chan struct{})
	for i := 0; i < N; i++ {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			<-start
			comp := "zx02"
			if idx%2 == 1 {
				comp = "none"
			}
			req := &Request{
				Compiler: "llvm-mos",
				Opt:      "-Os",
				Out:      "dup",
				Compress: comp,
				Files:    []SourceFile{{Name: "hello.c", Content: []byte(helloSrc)}},
			}
			resps[idx] = svc.Build(context.Background(), req)
		}(i)
	}
	close(start)
	wg.Wait()

	for i, r := range resps {
		if r.ExitCode != 0 {
			t.Fatalf("client %d failed (exit=%d): %s", i, r.ExitCode, r.Diagnostics)
		}
		if r.BuildID != resps[0].BuildID {
			t.Fatalf("client %d BuildID=%s != %s", i, r.BuildID, resps[0].BuildID)
		}
		if !bytes.Equal(r.Binary, resps[0].Binary) {
			t.Fatalf("client %d binary mismatch", i)
		}
		wantComp := CompressZX024K
		if i%2 == 1 {
			wantComp = CompressNone
		}
		if r.CompressUsed != wantComp {
			t.Fatalf("client %d compress=%d want %d", i, r.CompressUsed, wantComp)
		}
	}

	st := svc.Stats()
	t.Logf("singleflight stats: %+v", st)
	if st.Compiles != 1 {
		t.Fatalf("expected exactly 1 compile for %d simultaneous identical requests, got %d", N, st.Compiles)
	}
	if st.Deduplicated+st.CacheHits != N-1 {
		t.Fatalf("expected %d deduplicated/cached waiters, got dedup=%d hits=%d", N-1, st.Deduplicated, st.CacheHits)
	}
	assertNoJobDirs(t, tempDir)
}

func TestQueueSaturationAndBusyUncached(t *testing.T) {
	root := testRoot(t)
	tempDir := t.TempDir()
	svc, err := New(Config{
		Root:     root,
		CacheDir: t.TempDir(),
		TempDir:  tempDir,
		MaxJobs:  1,
		MaxQueue: 1, // total unique compile capacity = 2 (1 active + 1 queued)
		Timeout:  10 * time.Second,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()

	// Pre-populate 1 cached build to verify cache hits bypass a full queue.
	cachedReq := uniqueHello(99)
	if r := svc.Build(context.Background(), cachedReq); r.ExitCode != 0 {
		t.Fatalf("seed cached build failed: %s", r.Diagnostics)
	}
	if _, failResp := svc.compilerVersion(context.Background(), "llvm-mos"); failResp != nil {
		t.Fatalf("version probe: %+v", failResp)
	}

	// Slot 1 (active): slow build cancelled once we finish checking saturation.
	activeCtx, cancelActive := context.WithCancel(context.Background())
	defer cancelActive()
	activeDone := make(chan *Response, 1)
	go func() {
		activeDone <- svc.Build(activeCtx, &Request{
			Compiler: "llvm-mos",
			Opt:      "-O2",
			Out:      "slow1",
			Files:    []SourceFile{{Name: "slow.c", Content: []byte(slowMacroSrc)}},
		})
	}()
	waitForCondition(t, 5*time.Second, "active job slot occupied", func() bool {
		return svc.Stats().ActiveJobs == 1
	})

	// Slot 2 (queued): unique cc65 build waiting behind the active job.
	queuedDone := make(chan *Response, 1)
	go func() {
		queuedDone <- svc.Build(context.Background(), uniqueHello(1))
	}()
	waitForCondition(t, 5*time.Second, "queue slot occupied", func() bool {
		return svc.Stats().QueuedJobs == 1
	})

	// Cache hit must still succeed immediately even while queue is full.
	hitResp := svc.Build(context.Background(), uniqueHello(99))
	if hitResp.ExitCode != 0 || !hitResp.CacheHit {
		t.Fatalf("cache hit blocked by full queue: exit=%d hit=%v", hitResp.ExitCode, hitResp.CacheHit)
	}

	// Excess unique request must immediately fail with ExitCode 75 / busy.
	excessReq := uniqueHello(2)
	t0 := time.Now()
	busyResp := svc.Build(context.Background(), excessReq)
	if elapsed := time.Since(t0); elapsed > 500*time.Millisecond {
		t.Fatalf("busy rejection took too long: %v", elapsed)
	}
	if busyResp.ExitCode != 75 || busyResp.Meta["error"] != "busy" {
		t.Fatalf("expected exit=75 error=busy, got exit=%d meta=%v diag=%s",
			busyResp.ExitCode, busyResp.Meta, busyResp.Diagnostics)
	}

	// Release active slow job; queued job should now run and succeed.
	cancelActive()
	actResp := <-activeDone
	if actResp.ExitCode != 124 {
		t.Fatalf("expected cancelled active job exit=124, got %d", actResp.ExitCode)
	}
	qResp := <-queuedDone
	if qResp.ExitCode != 0 {
		t.Fatalf("queued job failed after worker freed: exit=%d diag=%s", qResp.ExitCode, qResp.Diagnostics)
	}

	// Retrying the previously rejected excessReq must now compile and succeed
	// (proving busy response was NOT cached).
	retryResp := svc.Build(context.Background(), excessReq)
	if retryResp.ExitCode != 0 || retryResp.CacheHit {
		t.Fatalf("expected uncached success on retry, got exit=%d hit=%v", retryResp.ExitCode, retryResp.CacheHit)
	}
	if svc.Stats().Busy < 1 {
		t.Fatalf("expected Busy counter >= 1, got %+v", svc.Stats())
	}
	waitForCondition(t, 5*time.Second, "all workers drained", func() bool {
		st := svc.Stats()
		return st.ActiveJobs == 0 && st.QueuedJobs == 0
	})
	assertNoJobDirs(t, tempDir)
}

func TestCancelOneDuplicateKeepsOtherAliveAndPeerResetCancels(t *testing.T) {
	root := testRoot(t)
	tempDir := t.TempDir()

	// Seed a stale orphan job directory to verify startup sweep.
	orphan := filepath.Join(tempDir, "a2cc-job-stale-orphan")
	if err := os.MkdirAll(orphan, 0o700); err != nil {
		t.Fatal(err)
	}

	svc, err := New(Config{
		Root:     root,
		CacheDir: t.TempDir(),
		TempDir:  tempDir,
		MaxJobs:  2,
		MaxQueue: 4,
		Timeout:  15 * time.Second,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()

	if _, err := os.Stat(orphan); !os.IsNotExist(err) {
		t.Fatalf("expected orphan job dir %s to be swept on startup", orphan)
	}
	if _, failResp := svc.compilerVersion(context.Background(), "llvm-mos"); failResp != nil {
		t.Fatalf("version probe: %+v", failResp)
	}

	// 1. Two duplicate waiters: cancel waiter A -> waiter B still completes cleanly.
	ctxA, cancelA := context.WithCancel(context.Background())
	reqDup := &Request{
		Compiler: "llvm-mos",
		Opt:      "-Os",
		Out:      "shared",
		Files:    []SourceFile{{Name: "hello.c", Content: []byte(helloSrc)}},
	}
	doneA := make(chan *Response, 1)
	doneB := make(chan *Response, 1)
	go func() { doneA <- svc.Build(ctxA, reqDup) }()
	waitForCondition(t, 5*time.Second, "leader active", func() bool {
		return svc.Stats().ActiveJobs == 1
	})
	go func() { doneB <- svc.Build(context.Background(), reqDup) }()
	waitForCondition(t, 5*time.Second, "waiter joined", func() bool {
		return svc.Stats().Deduplicated >= 1
	})
	cancelA()
	rA := <-doneA
	rB := <-doneB
	if rA.ExitCode != 124 {
		t.Fatalf("cancelled waiter A got exit=%d, want 124", rA.ExitCode)
	}
	if rB.ExitCode != 0 {
		t.Fatalf("surviving waiter B failed (exit=%d): %s", rB.ExitCode, rB.Diagnostics)
	}

	// 2. TCP peer reset (RST) cancels running sandbox promptly while normal
	// CloseWrite() half-close succeeds cleanly.
	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	srvCtx, srvCancel := context.WithCancel(context.Background())
	srvDone := make(chan error, 1)
	go func() { srvDone <- svc.Serve(srvCtx, l) }()

	// 2a. Normal CloseWrite() client succeeds.
	c1, err := net.Dial("tcp4", l.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	if err := WriteRequest(c1, uniqueHello(10)); err != nil {
		t.Fatal(err)
	}
	_ = c1.(*net.TCPConn).CloseWrite()
	resp1, err := ReadResponse(c1)
	c1.Close()
	if err != nil || resp1.ExitCode != 0 {
		t.Fatalf("half-close client failed: err=%v resp=%+v", err, resp1)
	}

	// 2b. Client sends slow compile and aborts with TCP RST (SetLinger(0)).
	c2, err := net.Dial("tcp4", l.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	if err := WriteRequest(c2, &Request{
		Compiler: "llvm-mos",
		Opt:      "-O2",
		Out:      "rstjob",
		Files:    []SourceFile{{Name: "slow.c", Content: []byte(slowMacroSrc)}},
	}); err != nil {
		t.Fatal(err)
	}
	waitForCondition(t, 5*time.Second, "slow TCP job active", func() bool {
		return svc.Stats().ActiveJobs == 1
	})
	tReset := time.Now()
	_ = c2.(*net.TCPConn).SetLinger(0)
	_ = c2.Close()

	// Sandbox must be killed well before the 15s timeout!
	waitForCondition(t, 3*time.Second, "RST job cancelled and worker released", func() bool {
		return svc.Stats().ActiveJobs == 0
	})
	t.Logf("TCP RST cancelled active sandbox in %v", time.Since(tReset))

	srvCancel()
	if err := <-srvDone; err != nil {
		t.Fatalf("Serve returned error: %v", err)
	}
	assertNoJobDirs(t, tempDir)
}

func TestConnectionLimit(t *testing.T) {
	root := testRoot(t)
	svc, err := New(Config{
		Root:        root,
		CacheDir:    t.TempDir(),
		TempDir:     t.TempDir(),
		MaxJobs:     1,
		MaxQueue:    1,
		MaxConns:    2,
		ReadTimeout: 2 * time.Second,
		Timeout:     5 * time.Second,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()

	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	srvCtx, srvCancel := context.WithCancel(context.Background())
	srvDone := make(chan error, 1)
	go func() { srvDone <- svc.Serve(srvCtx, l) }()

	// Hold 2 connections open without completing a request.
	c1, err := net.Dial("tcp4", l.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	defer c1.Close()
	c2, err := net.Dial("tcp4", l.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	defer c2.Close()
	waitForCondition(t, 2*time.Second, "2 active connections", func() bool {
		return svc.Stats().ActiveConns == 2
	})

	// 3rd connection must immediately get ExitCode 75 busy response.
	c3, err := net.Dial("tcp4", l.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	defer c3.Close()
	resp, err := ReadResponse(c3)
	if err != nil {
		t.Fatalf("ReadResponse on busy conn: %v", err)
	}
	if resp.ExitCode != 75 || resp.Meta["error"] != "busy" {
		t.Fatalf("expected busy exit=75, got exit=%d meta=%v", resp.ExitCode, resp.Meta)
	}

	c1.Close()
	c2.Close()
	srvCancel()
	<-srvDone
}

// TestSingleflightFreshBuildAfterLastWaiterCancels verifies that cancelling
// the sole waiter of an in-flight build immediately detaches it from s.inflight
// so an immediately arriving identical request starts a fresh build instead of
// joining the doomed cancelled entry.
func TestSingleflightFreshBuildAfterLastWaiterCancels(t *testing.T) {
	root := testRoot(t)
	if _, err := os.Stat(filepath.Join(root, "build", "sdk", "maux", "libmaux.a")); err != nil {
		t.Skip("maux SDK not built yet (run make maux-sdk)")
	}
	svc, err := New(Config{
		Root:     root,
		CacheDir: t.TempDir(),
		TempDir:  t.TempDir(),
		Timeout:  30 * time.Second,
		MaxJobs:  2,
		MaxQueue: 4,
	})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	defer svc.Close()

	req := &Request{
		Compiler: "llvm-mos",
		Opt:      "-O2",
		Out:      "rejoin",
		Files:    []SourceFile{{Name: "main.c", Content: []byte("#include <stdio.h>\nint main(void){puts(\"rejoin\");return 0;}\n")}},
	}
	ctx1, cancel1 := context.WithCancel(context.Background())
	done1 := make(chan *Response, 1)
	go func() {
		done1 <- svc.Build(ctx1, req)
	}()
	waitForCondition(t, 5*time.Second, "initial build active", func() bool {
		return svc.Stats().ActiveJobs >= 1
	})
	cancel1()
	r1 := <-done1
	if r1.ExitCode != 124 {
		t.Fatalf("expected cancelled build exit=124, got %d", r1.ExitCode)
	}
	// Immediately submit identical request: must NOT join the cancelled entry.
	r2 := svc.Build(context.Background(), req)
	if r2.ExitCode != 0 {
		t.Fatalf("fresh build immediately after cancel failed: exit=%d diag=%s", r2.ExitCode, r2.Diagnostics)
	}
}

// TestQueuedLeaderTimesOutWaitingForWorker covers gap G1: an admitted build
// must not wait for a worker slot indefinitely. With the single worker busy,
// two identical queued requests expire through the timeout response path
// (ExitCode 124, error "timeout") without launching a compile, release their
// queue slot, are not cached, and a later admission of the same request
// compiles successfully.
func TestQueuedLeaderTimesOutWaitingForWorker(t *testing.T) {
	root := testRoot(t)
	tempDir := t.TempDir()
	svc, err := New(Config{
		Root:         root,
		CacheDir:     t.TempDir(),
		TempDir:      tempDir,
		MaxJobs:      1,
		MaxQueue:     1,
		Timeout:      30 * time.Second, // per-job compile timeout, separate from the queue wait
		QueueTimeout: 300 * time.Millisecond,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()

	if _, failResp := svc.compilerVersion(context.Background(), "cc65"); failResp != nil {
		t.Fatalf("version probe: %+v", failResp)
	}

	// Occupy the single worker slot with a cancellable slow expansion.
	activeCtx, cancelActive := context.WithCancel(context.Background())
	defer cancelActive()
	activeDone := make(chan *Response, 1)
	go func() {
		activeDone <- svc.Build(activeCtx, &Request{
			Compiler: "llvm-mos",
			Opt:      "-O2",
			Out:      "slowq",
			Files:    []SourceFile{{Name: "slow.c", Content: []byte(slowMacroSrc)}},
		})
	}()
	waitForCondition(t, 5*time.Second, "active worker occupied and compiling", func() bool {
		st := svc.Stats()
		return st.ActiveJobs == 1 && st.Compiles >= 1
	})
	compilesBefore := svc.Stats().Compiles

	// Two identical requests: the second joins the first. Both must time out
	// while the worker stays occupied, and neither may launch a compile.
	queued := uniqueHello(7)
	start := make(chan struct{})
	var wg sync.WaitGroup
	results := make([]*Response, 2)
	for i := 0; i < 2; i++ {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			<-start
			results[idx] = svc.Build(context.Background(), queued)
		}(i)
	}
	qStart := time.Now()
	close(start)
	wg.Wait()
	qElapsed := time.Since(qStart)

	for i, r := range results {
		if r.ExitCode != 124 || r.Meta["error"] != "timeout" {
			t.Fatalf("waiter %d: exit=%d meta=%v diag=%s", i, r.ExitCode, r.Meta, r.Diagnostics)
		}
	}
	if qElapsed > 5*time.Second {
		t.Fatalf("queue wait was not bounded: %v", qElapsed)
	}
	st := svc.Stats()
	if st.Compiles != compilesBefore {
		t.Fatalf("expired queued leader launched a compile: compiles %d -> %d", compilesBefore, st.Compiles)
	}
	if st.Deduplicated < 1 {
		t.Fatalf("expected the second request to join the first, stats=%+v", st)
	}
	if st.CacheEntries != 0 {
		t.Fatalf("timed-out request was cached: %+v", st)
	}
	waitForCondition(t, 5*time.Second, "queue slot reclaimed", func() bool {
		return svc.Stats().QueuedJobs == 0
	})

	// Releasing the worker must admit the same request, which now compiles.
	cancelActive()
	<-activeDone
	waitForCondition(t, 5*time.Second, "worker released", func() bool {
		return svc.Stats().ActiveJobs == 0
	})
	retry := svc.Build(context.Background(), queued)
	if retry.ExitCode != 0 || retry.CacheHit {
		t.Fatalf("later admission failed: exit=%d hit=%v diag=%s", retry.ExitCode, retry.CacheHit, retry.Diagnostics)
	}
	assertNoJobDirs(t, tempDir)
}

// TestQueueAllowanceExpired is the deterministic boundary check: a worker slot
// that becomes available at or after the queue deadline must not be used.
func TestQueueAllowanceExpired(t *testing.T) {
	t0 := time.Now()
	if queueAllowanceExpired(t0.Add(-time.Second), t0) {
		t.Fatalf("did not expire before the deadline")
	}
	if !queueAllowanceExpired(t0, t0) {
		t.Fatalf("exact deadline equality must be expired (no compile at the allowance)")
	}
	if !queueAllowanceExpired(t0.Add(time.Second), t0) {
		t.Fatalf("not expired at the deadline")
	}
	if !queueAllowanceExpired(t0.Add(2*time.Second), t0) {
		t.Fatalf("not expired past the deadline")
	}
}

// TestQueueDeadlineWorkerHandoff releases the only worker slot after the queue
// allowance has expired, so the slot and the deadline are both ready. The
// queued build must return the timeout response, must not launch a compile, and
// must not leak the slot it may momentarily take.
func TestQueueDeadlineWorkerHandoff(t *testing.T) {
	root := testRoot(t)
	tempDir := t.TempDir()
	svc, err := New(Config{
		Root:         root,
		CacheDir:     t.TempDir(),
		TempDir:      tempDir,
		MaxJobs:      1,
		MaxQueue:     1,
		Timeout:      30 * time.Second,
		QueueTimeout: 120 * time.Millisecond,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()

	if _, failResp := svc.compilerVersion(context.Background(), "cc65"); failResp != nil {
		t.Fatalf("version probe: %+v", failResp)
	}

	// Hold the only worker slot directly, then queue a build whose allowance
	// expires while the slot stays busy.
	svc.sem <- struct{}{}
	done := make(chan *Response, 1)
	go func() { done <- svc.Build(context.Background(), uniqueHello(31)) }()
	waitForCondition(t, 5*time.Second, "queued behind held worker", func() bool {
		return svc.Stats().QueuedJobs == 1
	})
	time.Sleep(3 * 120 * time.Millisecond) // allowance long expired

	// Release the slot at/after the deadline: both the slot and the timeout are
	// ready in the select. No compile may start and no slot may leak.
	<-svc.sem
	r := <-done
	if r.ExitCode != 124 || r.Meta["error"] != "timeout" {
		t.Fatalf("boundary handoff: exit=%d meta=%v diag=%s", r.ExitCode, r.Meta, r.Diagnostics)
	}
	if got := svc.Stats().Compiles; got != 0 {
		t.Fatalf("compile launched after the queue allowance expired: compiles=%d", got)
	}
	if n := len(svc.sem); n != 0 {
		t.Fatalf("worker slot leaked after boundary handoff: len(sem)=%d", n)
	}
	waitForCondition(t, 5*time.Second, "queue drained", func() bool {
		return svc.Stats().QueuedJobs == 0
	})
	assertNoJobDirs(t, tempDir)
}

// TestQueueTimeoutResponseWrittenOnStream verifies over a real TCP stream that
// a queued request which exceeds QueueTimeout receives the timeout response
// (ExitCode 124, error "timeout") within a bounded interval, and that no
// compile is launched for it. It exercises the stream write re-arm rather than
// only the direct Service.Build path.
func TestQueueTimeoutResponseWrittenOnStream(t *testing.T) {
	root := testRoot(t)
	tempDir := t.TempDir()
	svc, err := New(Config{
		Root:         root,
		CacheDir:     t.TempDir(),
		TempDir:      tempDir,
		MaxJobs:      1,
		MaxQueue:     1,
		Timeout:      1500 * time.Millisecond, // short configured compile allowance
		QueueTimeout: 250 * time.Millisecond,  // short configured queue allowance
	})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()

	if _, failResp := svc.compilerVersion(context.Background(), "cc65"); failResp != nil {
		t.Fatalf("version probe: %+v", failResp)
	}

	// Occupy the single worker with a cancellable slow build.
	activeCtx, cancelActive := context.WithCancel(context.Background())
	defer cancelActive()
	activeDone := make(chan *Response, 1)
	go func() {
		activeDone <- svc.Build(activeCtx, &Request{
			Compiler: "llvm-mos",
			Opt:      "-O2",
			Out:      "slowstream",
			Files:    []SourceFile{{Name: "slow.c", Content: []byte(slowMacroSrc)}},
		})
	}()
	waitForCondition(t, 5*time.Second, "worker occupied", func() bool {
		st := svc.Stats()
		return st.ActiveJobs == 1 && st.Compiles >= 1
	})

	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	srvCtx, srvCancel := context.WithCancel(context.Background())
	srvDone := make(chan error, 1)
	go func() { srvDone <- svc.Serve(srvCtx, l) }()

	c, err := net.Dial("tcp4", l.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	compilesBefore := svc.Stats().Compiles
	if err := WriteRequest(c, uniqueHello(41)); err != nil {
		t.Fatal(err)
	}
	_ = c.(*net.TCPConn).CloseWrite()
	t0 := time.Now()
	resp, err := ReadResponse(c)
	elapsed := time.Since(t0)
	c.Close()
	if err != nil {
		t.Fatalf("stream timeout response not written: %v", err)
	}
	if resp.ExitCode != 124 || resp.Meta["error"] != "timeout" {
		t.Fatalf("stream response: exit=%d meta=%v diag=%s", resp.ExitCode, resp.Meta, resp.Diagnostics)
	}
	if elapsed > 5*time.Second {
		t.Fatalf("stream timeout response was not bounded: %v", elapsed)
	}
	if got := svc.Stats().Compiles; got != compilesBefore {
		t.Fatalf("queued stream request launched a compile: %d -> %d", compilesBefore, got)
	}

	srvCancel()
	if err := <-srvDone; err != nil {
		t.Fatalf("Serve returned error: %v", err)
	}
	cancelActive()
	<-activeDone
	assertNoJobDirs(t, tempDir)
}

// TestDefaultQueueTimeoutPolicy pins the trusted-local default: a 15-second
// queue allowance so queue admission + the 30 s compile default (45 s) stays
// inside the stock guest client's 60-second receive-idle budget, with the
// explicit Config override and the fixed 15 s response write window preserved.
func TestDefaultQueueTimeoutPolicy(t *testing.T) {
	root := testRoot(t)
	svc, err := New(Config{Root: root, CacheDir: t.TempDir(), TempDir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()
	if got := svc.cfg.QueueTimeout; got != 15*time.Second {
		t.Fatalf("default QueueTimeout = %v, want 15s", got)
	}
	if got := svc.cfg.Timeout; got != 30*time.Second {
		t.Fatalf("default Timeout = %v, want 30s", got)
	}
	if responseWriteTimeout != 15*time.Second {
		t.Fatalf("responseWriteTimeout = %v, want 15s", responseWriteTimeout)
	}
	if defaultQueueTimeout+30*time.Second >= 60*time.Second {
		t.Fatalf("default queue+compile %v is not inside the guest 60s idle budget", defaultQueueTimeout+30*time.Second)
	}

	svc2, err := New(Config{Root: root, CacheDir: t.TempDir(), TempDir: t.TempDir(), QueueTimeout: 7 * time.Second})
	if err != nil {
		t.Fatal(err)
	}
	defer svc2.Close()
	if got := svc2.cfg.QueueTimeout; got != 7*time.Second {
		t.Fatalf("explicit QueueTimeout override = %v, want 7s", got)
	}
}
