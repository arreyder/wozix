package ccsvc

import (
	"bytes"
	"crypto/sha256"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"
)

// TestDefaultScratchDirIsCacheSibling pins the service-owned default scratch
// location: never the shared os.TempDir.
func TestDefaultScratchDirIsCacheSibling(t *testing.T) {
	if got := defaultScratchDir("/x/y/a2cc-cache"); got != "/x/y/a2cc-jobs" {
		t.Fatalf("defaultScratchDir = %q", got)
	}
	if got := defaultScratchDir("rel-cache"); got != "a2cc-jobs" {
		t.Fatalf("relative defaultScratchDir = %q", got)
	}
}

// TestSweepStaleJobDirsKeepsFresh removes only abandoned job dirs.
func TestSweepStaleJobDirsKeepsFresh(t *testing.T) {
	dir := t.TempDir()
	mk := func(name string, age time.Duration) {
		p := filepath.Join(dir, name)
		if err := os.MkdirAll(p, 0o700); err != nil {
			t.Fatal(err)
		}
		if age > 0 {
			ts := time.Now().Add(-age)
			if err := os.Chtimes(p, ts, ts); err != nil {
				t.Fatal(err)
			}
		}
	}
	mk("a2cc-job-old", 2*time.Hour)
	mk("a2cc-job-fresh", 0)
	mk("a2cc-job-exact", time.Hour+time.Minute)
	mk("other-dir", 3*time.Hour)
	if err := os.WriteFile(filepath.Join(dir, "a2cc-job-file"), []byte("x"), 0o600); err != nil {
		t.Fatal(err)
	}

	sweepStaleJobDirs(dir, time.Hour)

	for _, gone := range []string{"a2cc-job-old", "a2cc-job-exact"} {
		if _, err := os.Stat(filepath.Join(dir, gone)); !os.IsNotExist(err) {
			t.Errorf("%s should have been swept", gone)
		}
	}
	for _, kept := range []string{"a2cc-job-fresh", "other-dir", "a2cc-job-file"} {
		if _, err := os.Stat(filepath.Join(dir, kept)); err != nil {
			t.Errorf("%s should be kept: %v", kept, err)
		}
	}
}

// TestSweepOrphanJobDirsRemovesAll documents explicit-TempDir semantics:
// a dedicated directory is swept completely at startup.
func TestSweepOrphanJobDirsRemovesAll(t *testing.T) {
	dir := t.TempDir()
	fresh := filepath.Join(dir, "a2cc-job-fresh-orphan")
	if err := os.MkdirAll(fresh, 0o700); err != nil {
		t.Fatal(err)
	}
	sweepOrphanJobDirs(dir)
	if _, err := os.Stat(fresh); !os.IsNotExist(err) {
		t.Fatalf("explicit-dir orphan not swept")
	}
}

// seedCacheEntry publishes a deterministic successful build directly.
func seedCacheEntry(t *testing.T, c *buildCache, buildID string, size int) {
	t.Helper()
	bin := bytes.Repeat([]byte{byte(len(buildID))}, size)
	sum := sha256.Sum256(bin)
	resp := &Response{
		ExitCode: 0,
		Binary:   bin,
		RawSize:  uint32(len(bin)),
		SHA256:   sum,
	}
	req := &Request{Compiler: "llvm-mos", Opt: "-Os", Out: "seed"}
	jobDir := t.TempDir()
	if mb := c.Put(buildID, jobDir, req, "sdkhash", "bindigest-test", nil, resp, 0, 1); mb == nil {
		t.Fatalf("Put(%s) failed", buildID)
	}
}

// TestCacheEnforcesAggregateByteBudget forces eviction by count and bytes.
func TestCacheEnforcesAggregateByteBudget(t *testing.T) {
	dir := t.TempDir()
	c, err := newBuildCache(dir, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	seedCacheEntry(t, c, "aaaa0001", 1024)
	seedCacheEntry(t, c, "bbbb0002", 1024)
	seedCacheEntry(t, c, "cccc0003", 1024)
	st := c.Stats()
	if st.Entries != 3 {
		t.Fatalf("entries = %d, want 3", st.Entries)
	}
	before := st.Bytes

	// Shrink the budget below two entries and evict: oldest (aaaa0001) goes.
	c.mu.Lock()
	c.maxBytes = before / 3
	c.maxEntries = 0
	var toDelete []string
	toDelete = c.evictLocked()
	c.mu.Unlock()
	for _, p := range toDelete {
		_ = os.RemoveAll(p)
	}
	st = c.Stats()
	if st.Bytes > before/3 {
		t.Fatalf("bytes %d exceed shrunk budget %d", st.Bytes, before/3)
	}
	if st.Evictions == 0 {
		t.Fatal("no eviction recorded")
	}
	if _, err := os.Stat(filepath.Join(dir, "aaaa0001")); !os.IsNotExist(err) {
		t.Fatal("LRU-oldest entry should have been evicted first")
	}
	if _, err := os.Stat(filepath.Join(dir, "cccc0003")); err != nil {
		t.Fatalf("MRU entry must survive: %v", err)
	}
	assertNoCacheStagingDirs(t, dir)
}

// TestCacheNeverEvictsPinnedEntry pins the LRU-oldest entry during eviction:
// the unpinned MRU must go instead.
func TestCacheNeverEvictsPinnedEntry(t *testing.T) {
	dir := t.TempDir()
	c, err := newBuildCache(dir, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	seedCacheEntry(t, c, "aaaa0001", 1024)
	seedCacheEntry(t, c, "bbbb0002", 1024)
	st := c.Stats()

	release := make(chan struct{})
	arrived := make(chan struct{})
	var arrOnce sync.Once
	c.onGetPinned = func(buildID string) {
		if buildID == "aaaa0001" {
			arrOnce.Do(func() { close(arrived) })
			<-release
		}
	}
	got := make(chan bool, 1)
	go func() {
		_, _, ok := c.Get("aaaa0001", &Request{})
		got <- ok
	}()
	select {
	case <-arrived: // Get holds the pin; eviction must skip it
	case <-time.After(5 * time.Second):
		t.Fatal("Get never pinned the entry")
	}

	c.mu.Lock()
	c.maxBytes = st.Bytes / 2
	c.maxEntries = 0
	toDelete := c.evictLocked()
	c.mu.Unlock()
	for _, p := range toDelete {
		_ = os.RemoveAll(p)
	}
	close(release)
	if ok := <-got; !ok {
		t.Fatal("pinned entry Get failed")
	}
	if _, err := os.Stat(filepath.Join(dir, "aaaa0001")); err != nil {
		t.Fatalf("pinned entry must survive eviction: %v", err)
	}
	if _, err := os.Stat(filepath.Join(dir, "bbbb0002")); !os.IsNotExist(err) {
		t.Fatal("unpinned entry should have been evicted instead of the pinned one")
	}
}

// TestCacheStartupEnforcesBudget reopens a populated cache with a tiny
// budget: scanAndRecover must evict down to budget, newest first by mtime.
func TestCacheStartupEnforcesBudget(t *testing.T) {
	dir := t.TempDir()
	c, err := newBuildCache(dir, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	seedCacheEntry(t, c, "aaaa0001", 1024)
	time.Sleep(1100 * time.Millisecond) // distinct mtimes for deterministic LRU
	seedCacheEntry(t, c, "bbbb0002", 1024)
	st := c.Stats()

	budget := st.Bytes * 2 / 3
	c2, err := newBuildCache(dir, budget, 0)
	if err != nil {
		t.Fatal(err)
	}
	st2 := c2.Stats()
	if st2.Bytes > budget {
		t.Fatalf("reopened bytes %d exceed budget %d", st2.Bytes, budget)
	}
	if _, err := os.Stat(filepath.Join(dir, "bbbb0002")); err != nil {
		t.Fatalf("newest entry must survive startup eviction: %v", err)
	}
	assertNoCacheStagingDirs(t, dir)
}
