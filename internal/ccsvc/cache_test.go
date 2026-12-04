package ccsvc

import (
	"bytes"
	"context"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func assertNoCacheStagingDirs(t *testing.T, cacheDir string) {
	t.Helper()
	ents, err := os.ReadDir(cacheDir)
	if err != nil {
		t.Fatalf("ReadDir(%s): %v", cacheDir, err)
	}
	for _, e := range ents {
		if strings.HasPrefix(e.Name(), ".tmp-") || strings.HasPrefix(e.Name(), ".evict-") {
			t.Errorf("leftover staging/evict dir in cache: %s", e.Name())
		}
	}
}

func TestCacheLRUEvictionByEntriesAndBytes(t *testing.T) {
	root := testRoot(t)

	// 1. Entry-count LRU eviction + promotion on hit + exact reconstruction.
	cacheDir := t.TempDir()
	svc, err := New(Config{
		Root:            root,
		CacheDir:        cacheDir,
		MaxCacheEntries: 3,
		MaxCacheBytes:   -1, // unbounded bytes to isolate entry-count cap
	})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()

	reqA := uniqueHello(101)
	reqB := uniqueHello(102)
	reqC := uniqueHello(103)
	reqD := uniqueHello(104)

	rA := svc.Build(context.Background(), reqA)
	rB := svc.Build(context.Background(), reqB)
	rC := svc.Build(context.Background(), reqC)
	if rA.ExitCode != 0 || rB.ExitCode != 0 || rC.ExitCode != 0 {
		t.Fatalf("seed builds failed: A=%d B=%d C=%d", rA.ExitCode, rB.ExitCode, rC.ExitCode)
	}
	// Promote A to MRU; LRU order is now D(none) > A > C > B(oldest).
	hitA := svc.Build(context.Background(), reqA)
	if !hitA.CacheHit {
		t.Fatalf("expected cache hit for A")
	}

	// Build D -> must evict B (LRU), keeping A, C, D.
	rD := svc.Build(context.Background(), reqD)
	if rD.ExitCode != 0 {
		t.Fatalf("build D failed: %s", rD.Diagnostics)
	}
	st := svc.Stats()
	if st.CacheEntries != 3 || st.CacheEvictions != 1 {
		t.Fatalf("unexpected cache stats after D: %+v", st)
	}
	if _, err := os.Stat(filepath.Join(cacheDir, rB.BuildID)); !os.IsNotExist(err) {
		t.Fatalf("expected LRU entry B (%s) to be evicted", rB.BuildID)
	}
	// A and C must still hit cache.
	if r := svc.Build(context.Background(), reqA); !r.CacheHit {
		t.Fatalf("expected A to remain cached after promotion")
	}
	if r := svc.Build(context.Background(), reqC); !r.CacheHit {
		t.Fatalf("expected C to remain cached")
	}
	// Rebuilding evicted B must succeed (miss) and reconstruct identical BuildID + binary.
	rB2 := svc.Build(context.Background(), reqB)
	if rB2.ExitCode != 0 || rB2.CacheHit {
		t.Fatalf("expected uncached rebuild of B, got exit=%d hit=%v", rB2.ExitCode, rB2.CacheHit)
	}
	if rB2.BuildID != rB.BuildID || !bytes.Equal(rB2.Binary, rB.Binary) {
		t.Fatalf("reconstructed B differs from original")
	}
	assertNoCacheStagingDirs(t, cacheDir)

	// 2. Byte-cap LRU eviction.
	byteDir := t.TempDir()
	probeSvc, err := New(Config{Root: root, CacheDir: byteDir, MaxCacheEntries: -1, MaxCacheBytes: -1})
	if err != nil {
		t.Fatal(err)
	}
	r0 := probeSvc.Build(context.Background(), uniqueHello(200))
	if r0.ExitCode != 0 {
		t.Fatalf("probe build failed: %s", r0.Diagnostics)
	}
	oneSize := probeSvc.Stats().CacheBytes
	probeSvc.Close()

	// Allow room for 2 entries (~2.2x oneSize), build 5 distinct programs.
	capBytes := oneSize*2 + oneSize/5
	byteSvc, err := New(Config{
		Root:            root,
		CacheDir:        byteDir,
		MaxCacheEntries: -1,
		MaxCacheBytes:   capBytes,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer byteSvc.Close()
	for i := 201; i <= 205; i++ {
		if r := byteSvc.Build(context.Background(), uniqueHello(i)); r.ExitCode != 0 {
			t.Fatalf("build %d failed: %s", i, r.Diagnostics)
		}
	}
	bst := byteSvc.Stats()
	t.Logf("byte-bounded cache: one=%dB cap=%dB final_bytes=%dB entries=%d evictions=%d",
		oneSize, capBytes, bst.CacheBytes, bst.CacheEntries, bst.CacheEvictions)
	if bst.CacheBytes > capBytes {
		t.Fatalf("cache bytes %d exceeded cap %d", bst.CacheBytes, capBytes)
	}
	if bst.CacheEntries > 2 || bst.CacheEvictions < 3 {
		t.Fatalf("expected <=2 entries and >=3 evictions, got %+v", bst)
	}
	assertNoCacheStagingDirs(t, byteDir)
}

func TestCachePersistenceAcrossRestartsAndCorruptionRecovery(t *testing.T) {
	root := testRoot(t)
	cacheDir := t.TempDir()

	// Service 1 populates A, B, C with distinct mtimes; promotes A to MRU.
	svc1, err := New(Config{Root: root, CacheDir: cacheDir, MaxCacheEntries: 10})
	if err != nil {
		t.Fatal(err)
	}
	reqA, reqB, reqC := uniqueHello(301), uniqueHello(302), uniqueHello(303)
	rA := svc1.Build(context.Background(), reqA)
	time.Sleep(20 * time.Millisecond)
	rB := svc1.Build(context.Background(), reqB)
	time.Sleep(20 * time.Millisecond)
	rC := svc1.Build(context.Background(), reqC)
	time.Sleep(20 * time.Millisecond)
	// Touch A so persisted mtime order is B (oldest) < C < A (newest).
	if r := svc1.Build(context.Background(), reqA); !r.CacheHit {
		t.Fatalf("expected hit for A")
	}
	svc1.Close()

	// Plant orphan staging dirs, an incomplete entry, and a corrupted entry.
	for _, dir := range []string{".tmp-stale-1", ".evict-stale-2", "1111111111111111"} {
		if err := os.MkdirAll(filepath.Join(cacheDir, dir), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	_ = os.WriteFile(filepath.Join(cacheDir, "1111111111111111", "meta.json"), []byte(`{"build_id":"1111111111111111","exit_code":0,"raw_size":10}`), 0o644)

	// Corrupt a copy of B under fake ID 2222222222222222 (bad SHA-256).
	badDir := filepath.Join(cacheDir, "2222222222222222")
	_ = os.MkdirAll(badDir, 0o755)
	_ = os.WriteFile(filepath.Join(badDir, "meta.json"),
		[]byte(`{"build_id":"2222222222222222","exit_code":0,"raw_size":4,"sha256":"0000000000000000000000000000000000000000000000000000000000000000"}`), 0o644)
	_ = os.WriteFile(filepath.Join(badDir, "output.bin"), []byte{1, 2, 3, 4}, 0o644)

	// Restart service with MaxCacheEntries=2:
	// - Must sweep .tmp-*, .evict-*, incomplete 1111..., corrupt 2222...
	// - Must evict oldest valid entry B, preserving C and A!
	svc2, err := New(Config{Root: root, CacheDir: cacheDir, MaxCacheEntries: 2})
	if err != nil {
		t.Fatal(err)
	}
	defer svc2.Close()

	st := svc2.Stats()
	t.Logf("post-restart stats: %+v", st)
	if st.CacheCorrupt != 2 {
		t.Fatalf("expected 2 corrupt entries swept on startup, got %d", st.CacheCorrupt)
	}
	if st.CacheEntries != 2 || st.CacheEvictions != 1 {
		t.Fatalf("expected 2 surviving entries and 1 startup eviction, got %+v", st)
	}
	assertNoCacheStagingDirs(t, cacheDir)

	if r := svc2.Build(context.Background(), reqA); !r.CacheHit || !bytes.Equal(r.Binary, rA.Binary) {
		t.Fatalf("expected persisted cache hit for A")
	}
	if r := svc2.Build(context.Background(), reqC); !r.CacheHit || !bytes.Equal(r.Binary, rC.Binary) {
		t.Fatalf("expected persisted cache hit for C")
	}
	if _, err := os.Stat(filepath.Join(cacheDir, rB.BuildID)); !os.IsNotExist(err) {
		t.Fatalf("expected oldest entry B to be evicted on startup")
	}

	// Corrupt A's output.bin on disk WHILE service is running -> live read must
	// detect SHA-256 mismatch, sweep the corrupt entry, and cleanly rebuild A!
	binPath := filepath.Join(cacheDir, rA.BuildID, "output.bin")
	corruptBin := append([]byte(nil), rA.Binary...)
	corruptBin[0] ^= 0xFF
	if err := os.WriteFile(binPath, corruptBin, 0o644); err != nil {
		t.Fatal(err)
	}
	rebuilt := svc2.Build(context.Background(), reqA)
	if rebuilt.ExitCode != 0 || rebuilt.CacheHit || !bytes.Equal(rebuilt.Binary, rA.Binary) {
		t.Fatalf("live corruption recovery failed: exit=%d hit=%v", rebuilt.ExitCode, rebuilt.CacheHit)
	}
	if svc2.Stats().CacheCorrupt < 3 {
		t.Fatalf("expected live corrupt sweep counter >= 3, got %+v", svc2.Stats())
	}
}

func TestCachePinnedReaderSurvivesConcurrentEviction(t *testing.T) {
	root := testRoot(t)
	cacheDir := t.TempDir()
	svc, err := New(Config{
		Root:            root,
		CacheDir:        cacheDir,
		MaxCacheEntries: 2,
		MaxCacheBytes:   -1,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()

	reqA, reqB, reqC, reqD := uniqueHello(401), uniqueHello(402), uniqueHello(403), uniqueHello(404)
	rA := svc.Build(context.Background(), reqA)
	rB := svc.Build(context.Background(), reqB)
	if rA.ExitCode != 0 || rB.ExitCode != 0 {
		t.Fatalf("seed failed")
	}

	// Pause a reader while holding pin on A (the LRU entry).
	pinned := make(chan struct{})
	release := make(chan struct{})
	var once sync.Once
	svc.cache.onGetPinned = func(buildID string) {
		if buildID == rA.BuildID {
			once.Do(func() {
				close(pinned)
				<-release
			})
		}
	}

	readDone := make(chan *Response, 1)
	go func() {
		readDone <- svc.Build(context.Background(), reqA)
	}()
	<-pinned

	// While A is pinned, insert C and D (exceeding MaxCacheEntries=2).
	// Eviction must skip pinned A (evicting B and C instead).
	if r := svc.Build(context.Background(), reqC); r.ExitCode != 0 {
		t.Fatalf("build C failed: %s", r.Diagnostics)
	}
	if r := svc.Build(context.Background(), reqD); r.ExitCode != 0 {
		t.Fatalf("build D failed: %s", r.Diagnostics)
	}
	if _, err := os.Stat(filepath.Join(cacheDir, rA.BuildID, "output.bin")); err != nil {
		t.Fatalf("pinned entry A was evicted while reader held pin: %v", err)
	}

	close(release)
	gotA := <-readDone
	if gotA.ExitCode != 0 || !gotA.CacheHit || !bytes.Equal(gotA.Binary, rA.Binary) {
		t.Fatalf("pinned reader failed: exit=%d hit=%v", gotA.ExitCode, gotA.CacheHit)
	}

	// Also verify failed compiles never populate the cache.
	bad := &Request{
		Compiler: "cc65",
		Out:      "broken",
		Files:    []SourceFile{{Name: "bad.c", Content: []byte("int main(void){ syntax error !!\n")}},
	}
	beforeEntries := svc.Stats().CacheEntries
	if r := svc.Build(context.Background(), bad); r.ExitCode == 0 {
		t.Fatalf("expected syntax error compile to fail")
	}
	if svc.Stats().CacheEntries != beforeEntries {
		t.Fatalf("failed build polluted cache entries: %d -> %d", beforeEntries, svc.Stats().CacheEntries)
	}
	assertNoCacheStagingDirs(t, cacheDir)
}

// TestCacheSelfHealsCorruptEntryUnderConcurrentReaders verifies that when two
// concurrent readers pin a live entry whose on-disk artifact was corrupted,
// the entry is immediately detached from the index, swept once pins hit 0,
// and a subsequent compile cleanly repopulates and serves a cache hit.
func TestCacheSelfHealsCorruptEntryUnderConcurrentReaders(t *testing.T) {
	root := testRoot(t)
	if _, err := os.Stat(filepath.Join(root, "build", "sdk", "maux", "maux.lib")); err != nil {
		t.Skip("maux SDK not built yet (run make maux-sdk)")
	}
	cacheDir := t.TempDir()
	svc, err := New(Config{
		Root:            root,
		CacheDir:        cacheDir,
		TempDir:         t.TempDir(),
		Timeout:         30 * time.Second,
		MaxJobs:         2,
		MaxCacheEntries: 4,
	})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	defer svc.Close()

	req := &Request{
		Compiler: "cc65",
		Opt:      "-O2",
		Out:      "heal",
		Files:    []SourceFile{{Name: "main.c", Content: []byte("#include <stdio.h>\nint main(void){puts(\"heal42\");return 0;}\n")}},
	}
	r0 := svc.Build(context.Background(), req)
	if r0.ExitCode != 0 {
		t.Fatalf("seed build failed: %s", r0.Diagnostics)
	}
	// Corrupt output.bin while entry remains indexed.
	if err := os.WriteFile(filepath.Join(cacheDir, r0.BuildID, "output.bin"), []byte("corrupt"), 0o644); err != nil {
		t.Fatal(err)
	}

	pinnedBoth := make(chan struct{})
	release := make(chan struct{})
	var pinCount atomic.Int32
	svc.cache.onGetPinned = func(id string) {
		if id == r0.BuildID {
			if pinCount.Add(1) == 2 {
				close(pinnedBoth)
			}
			<-release
		}
	}

	var wg sync.WaitGroup
	wg.Add(2)
	for i := 0; i < 2; i++ {
		go func() {
			defer wg.Done()
			if _, _, ok := svc.cache.Get(r0.BuildID, req); ok {
				t.Errorf("expected corrupt cache entry to miss")
			}
		}()
	}
	select {
	case <-pinnedBoth:
	case <-time.After(3 * time.Second):
		t.Fatal("timed out waiting for 2 concurrent readers to pin corrupt entry")
	}
	close(release)
	wg.Wait()
	svc.cache.onGetPinned = nil

	// Recompile must succeed and cleanly re-populate the cache.
	r1 := svc.Build(context.Background(), req)
	if r1.ExitCode != 0 || r1.CacheHit {
		t.Fatalf("expected clean recompile after corruption sweep, got exit=%d hit=%v", r1.ExitCode, r1.CacheHit)
	}
	r2 := svc.Build(context.Background(), req)
	if r2.ExitCode != 0 || !r2.CacheHit || !bytes.Equal(r2.Binary, r0.Binary) {
		t.Fatalf("expected self-healed cache hit, got exit=%d hit=%v", r2.ExitCode, r2.CacheHit)
	}
	assertNoCacheStagingDirs(t, cacheDir)
}
