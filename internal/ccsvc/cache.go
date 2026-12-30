package ccsvc

import (
	"container/list"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"hash/crc32"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

const (
	DefaultMaxCacheBytes   int64 = 128 << 20 // 128 MiB
	DefaultMaxCacheEntries int   = 512
)

var reBuildIDDir = regexp.MustCompile(`^[0-9a-f]{8,64}$`)

type cacheEntry struct {
	buildID  string
	bytes    int64
	pins     int
	corrupt  bool
	sweepDir string
	elem     *list.Element
}

// buildCache manages the bounded, content-addressed build cache on disk with
// an in-memory LRU index persisted via directory mtimes. Eviction skips pinned
// entries (active readers) and uses atomic rename-then-remove so concurrent
// Put/Get operations never observe partial directories.
type buildCache struct {
	dir        string
	maxBytes   int64 // <= 0 means unbounded
	maxEntries int   // <= 0 means unbounded

	mu           sync.Mutex
	entries      map[string]*cacheEntry
	lru          *list.List // front = MRU, back = LRU
	totalBytes   int64
	evictions    int64
	corruptSwept int64
	evictSeq     atomic.Uint64

	// Package-internal test hook called while an entry pin is held in Get.
	onGetPinned func(buildID string)
}

type cacheStats struct {
	Entries      int
	Bytes        int64
	Evictions    int64
	CorruptSwept int64
}

func newBuildCache(dir string, maxBytes int64, maxEntries int) (*buildCache, error) {
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, err
	}
	c := &buildCache{
		dir:        dir,
		maxBytes:   maxBytes,
		maxEntries: maxEntries,
		entries:    make(map[string]*cacheEntry),
		lru:        list.New(),
	}
	if err := c.scanAndRecover(); err != nil {
		return nil, err
	}
	return c, nil
}

func (c *buildCache) Stats() cacheStats {
	c.mu.Lock()
	defer c.mu.Unlock()
	return cacheStats{
		Entries:      len(c.entries),
		Bytes:        c.totalBytes,
		Evictions:    c.evictions,
		CorruptSwept: c.corruptSwept,
	}
}

func (c *buildCache) MaxBytes() int64 { return c.maxBytes }
func (c *buildCache) MaxEntries() int { return c.maxEntries }

// scanAndRecover sweeps orphan .tmp-* / .evict-* directories, validates
// existing build entries (removing incomplete or corrupted ones), populates
// the LRU index ordered by directory mtime, and enforces configured caps.
func (c *buildCache) scanAndRecover() error {
	ents, err := os.ReadDir(c.dir)
	if err != nil {
		return err
	}
	type diskEntry struct {
		buildID string
		bytes   int64
		mtime   time.Time
	}
	var valid []diskEntry
	for _, e := range ents {
		name := e.Name()
		full := filepath.Join(c.dir, name)
		if strings.HasPrefix(name, ".tmp-") || strings.HasPrefix(name, ".evict-") {
			_ = os.RemoveAll(full)
			continue
		}
		if !e.IsDir() || !reBuildIDDir.MatchString(name) {
			continue
		}
		sz, mt, ok := validateCacheEntryDir(full, name)
		if !ok {
			_ = os.RemoveAll(full)
			c.corruptSwept++
			continue
		}
		valid = append(valid, diskEntry{buildID: name, bytes: sz, mtime: mt})
	}
	// Oldest mtime first -> PushFront puts newest at MRU front and oldest at LRU back.
	sort.Slice(valid, func(i, j int) bool {
		if valid[i].mtime.Equal(valid[j].mtime) {
			return valid[i].buildID < valid[j].buildID
		}
		return valid[i].mtime.Before(valid[j].mtime)
	})
	var toDelete []string
	c.mu.Lock()
	for _, d := range valid {
		ent := &cacheEntry{buildID: d.buildID, bytes: d.bytes}
		ent.elem = c.lru.PushFront(ent)
		c.entries[d.buildID] = ent
		c.totalBytes += d.bytes
	}
	toDelete = c.evictLocked()
	c.mu.Unlock()
	for _, p := range toDelete {
		_ = os.RemoveAll(p)
	}
	return nil
}

// validateCacheEntryDir verifies that dir contains a complete, uncorrupted
// successful build entry matching buildID and returns its total byte size.
func validateCacheEntryDir(dir, buildID string) (int64, time.Time, bool) {
	di, err := os.Stat(dir)
	if err != nil || !di.IsDir() {
		return 0, time.Time{}, false
	}
	metaBytes, err := readRegularFile(filepath.Join(dir, "meta.json"), 1<<20)
	if err != nil {
		return 0, time.Time{}, false
	}
	var meta BuildMeta
	if err := json.Unmarshal(metaBytes, &meta); err != nil {
		return 0, time.Time{}, false
	}
	if meta.ExitCode != 0 || meta.BuildID != buildID || meta.RawSize <= 0 || meta.RawSize > MaxBinBytes {
		return 0, time.Time{}, false
	}
	binBytes, err := readRegularFile(filepath.Join(dir, "output.bin"), MaxBinBytes)
	if err != nil || len(binBytes) != meta.RawSize {
		return 0, time.Time{}, false
	}
	gotSHA := sha256.Sum256(binBytes)
	if meta.SHA256 == "" || hex.EncodeToString(gotSHA[:]) != meta.SHA256 {
		return 0, time.Time{}, false
	}
	if meta.MapFile != "" {
		if meta.MapFile != "output.map" {
			return 0, time.Time{}, false
		}
		if fi, err := os.Lstat(filepath.Join(dir, meta.MapFile)); err != nil || !fi.Mode().IsRegular() {
			return 0, time.Time{}, false
		}
	}
	if meta.AsmFile != "" {
		if meta.AsmFile != "output.s" {
			return 0, time.Time{}, false
		}
		if fi, err := os.Lstat(filepath.Join(dir, meta.AsmFile)); err != nil || !fi.Mode().IsRegular() {
			return 0, time.Time{}, false
		}
	}
	sz, err := dirRegularSize(dir)
	if err != nil {
		return 0, time.Time{}, false
	}
	return sz, di.ModTime(), true
}

func dirRegularSize(dir string) (int64, error) {
	ents, err := os.ReadDir(dir)
	if err != nil {
		return 0, err
	}
	var total int64
	for _, e := range ents {
		fi, err := e.Info()
		if err != nil {
			return 0, err
		}
		if fi.Mode().IsRegular() {
			total += fi.Size()
		}
	}
	return total, nil
}

// Get loads a validated cached Response for buildID while pinning the entry
// against concurrent eviction. Returns (resp, rawMetaJSON, true) on hit.
// Corrupt on-disk entries are swept and treated as a cache miss.
func (c *buildCache) Get(buildID string, req *Request) (*Response, []byte, bool) {
	entryDir := filepath.Join(c.dir, buildID)

	c.mu.Lock()
	ent, ok := c.entries[buildID]
	if ok {
		c.lru.MoveToFront(ent.elem)
		ent.pins++
	}
	c.mu.Unlock()

	if !ok {
		// Check if another process (e.g. a2cc exec) populated the entry on disk.
		sz, _, valid := validateCacheEntryDir(entryDir, buildID)
		if !valid {
			// Self-heal unindexed corrupt directories on disk so a subsequent Put succeeds.
			if _, statErr := os.Lstat(entryDir); statErr == nil {
				c.mu.Lock()
				var sweepPath string
				if _, exists := c.entries[buildID]; !exists {
					c.corruptSwept++
					sweepPath = c.stageRemoveLocked(buildID)
				}
				c.mu.Unlock()
				if sweepPath != "" {
					_ = os.RemoveAll(sweepPath)
				}
			}
			return nil, nil, false
		}
		c.mu.Lock()
		if existing, exists := c.entries[buildID]; exists {
			ent = existing
			c.lru.MoveToFront(ent.elem)
			ent.pins++
		} else {
			ent = &cacheEntry{buildID: buildID, bytes: sz, pins: 1}
			ent.elem = c.lru.PushFront(ent)
			c.entries[buildID] = ent
			c.totalBytes += sz
		}
		toDelete := c.evictLocked()
		c.mu.Unlock()
		for _, p := range toDelete {
			_ = os.RemoveAll(p)
		}
	}

	if c.onGetPinned != nil {
		c.onGetPinned(buildID)
	}

	resp, metaBytes, valid := readCacheEntry(entryDir, buildID, req)
	if valid {
		now := time.Now()
		_ = os.Chtimes(entryDir, now, now)
	}

	var sweepPath string
	c.mu.Lock()
	if !valid && !ent.corrupt {
		ent.corrupt = true
		if cur, exists := c.entries[buildID]; exists && cur == ent {
			c.lru.Remove(ent.elem)
			delete(c.entries, buildID)
			c.totalBytes -= ent.bytes
			c.corruptSwept++
			ent.sweepDir = c.stageRemoveLocked(buildID)
		}
	}
	ent.pins--
	if ent.corrupt && ent.pins == 0 && ent.sweepDir != "" {
		sweepPath = ent.sweepDir
		ent.sweepDir = ""
	}
	c.mu.Unlock()
	if sweepPath != "" {
		_ = os.RemoveAll(sweepPath)
	}

	if !valid {
		return nil, nil, false
	}
	return resp, metaBytes, true
}

func readCacheEntry(entryDir, buildID string, req *Request) (*Response, []byte, bool) {
	metaBytes, err := readRegularFile(filepath.Join(entryDir, "meta.json"), 1<<20)
	if err != nil {
		return nil, nil, false
	}
	var meta BuildMeta
	if err := json.Unmarshal(metaBytes, &meta); err != nil || meta.ExitCode != 0 || meta.BuildID != buildID {
		return nil, nil, false
	}
	if (meta.MapFile != "" && meta.MapFile != "output.map") || (meta.AsmFile != "" && meta.AsmFile != "output.s") {
		return nil, nil, false
	}
	binBytes, err := readRegularFile(filepath.Join(entryDir, "output.bin"), MaxBinBytes)
	if err != nil || len(binBytes) != meta.RawSize {
		return nil, nil, false
	}
	gotSHA := sha256.Sum256(binBytes)
	if meta.SHA256 == "" || hex.EncodeToString(gotSHA[:]) != meta.SHA256 {
		return nil, nil, false
	}
	diagBytes, _ := readRegularFile(filepath.Join(entryDir, "diag.txt"), 256<<10)
	resp := &Response{
		ExitCode:    byte(meta.ExitCode),
		CacheHit:    true,
		BuildID:     meta.BuildID,
		Diagnostics: string(diagBytes),
		Binary:      binBytes,
		RawSize:     uint32(len(binBytes)),
		CRC32:       crc32.ChecksumIEEE(binBytes),
		SHA256:      gotSHA,
		Meta: map[string]string{
			"compiler":     meta.Compiler,
			"compiler_ver": meta.CompilerVersion,
			"sdk_hash":     meta.SDKHash,
			"compile_ms":   strconv.FormatInt(meta.CompileMS, 10),
			"cache":        "hit",
		},
	}
	if req.Compress == "zx02" {
		resp.CompressUsed = CompressZX024K
	}
	if req.WantMap {
		if meta.MapFile != "" {
			b, err := readRegularFile(filepath.Join(entryDir, meta.MapFile), 4<<20)
			if err != nil {
				return nil, nil, false
			}
			resp.MapText = string(b)
		} else {
			resp.MapText = readOptionalText(entryDir, "output.map")
		}
	}
	if req.WantAsm {
		if meta.AsmFile != "" {
			b, err := readRegularFile(filepath.Join(entryDir, meta.AsmFile), 4<<20)
			if err != nil {
				return nil, nil, false
			}
			resp.AsmText = string(b)
		} else {
			resp.AsmText = readOptionalText(entryDir, "output.s")
		}
	}
	return resp, metaBytes, true
}

// Put atomically publishes a completed successful build into the cache and
// enforces MaxCacheBytes / MaxCacheEntries via LRU eviction. Returns the
// serialized meta.json bytes (even if the entry exceeds MaxCacheBytes and is
// not retained) so callers can publish shared sidecars without re-reading disk.
func (c *buildCache) Put(buildID, jobDir string, req *Request, sdkHash, compilerDigest string, srcSummary []SourceFile, resp *Response, zxSize int, compileMS int64) []byte {
	tmpDir, err := os.MkdirTemp(c.dir, ".tmp-"+buildID+"-*")
	if err != nil {
		return nil
	}
	defer os.RemoveAll(tmpDir)

	meta := BuildMeta{
		BuildID:         buildID,
		ProtocolVersion: ProtoVersion,
		Compiler:        req.Compiler,
		CompilerVersion: resp.Meta["compiler_ver"],
		CompilerBin:     compilerDigest,
		SDKHash:         sdkHash,
		CPU:             req.CPU,
		ABI:             req.ABI,
		Opt:             req.Opt,
		Std:             req.Std,
		NoStdio:         req.NoStdio,
		Warnings:        req.Warnings,
		Defines:         req.Defines,
		OutName:         req.Out,
		Sources:         srcSummary,
		ExitCode:        int(resp.ExitCode),
		RawSize:         len(resp.Binary),
		ZX02Size:        zxSize,
		CRC32:           fmt.Sprintf("%08x", resp.CRC32),
		SHA256:          hex.EncodeToString(resp.SHA256[:]),
		CompileMS:       compileMS,
		CreatedAt:       time.Now().UTC().Format(time.RFC3339),
	}

	type cacheFile struct {
		name string
		data []byte
	}
	files := []cacheFile{
		{"diag.txt", []byte(resp.Diagnostics)},
		{"output.bin", resp.Binary},
	}
	if resp.MapText != "" {
		meta.MapFile = "output.map"
		files = append(files, cacheFile{meta.MapFile, []byte(resp.MapText)})
	}
	if resp.AsmText != "" {
		meta.AsmFile = "output.s"
		files = append(files, cacheFile{meta.AsmFile, []byte(resp.AsmText)})
	}
	var entryBytes int64
	for _, name := range []string{"output.bin.elf", "output.dbg"} {
		if data, err := readRegularFile(filepath.Join(jobDir, name), 4<<20); err == nil {
			if err := os.WriteFile(filepath.Join(tmpDir, name), data, 0o644); err != nil {
				return nil
			}
			entryBytes += int64(len(data))
			meta.SymbolFile = name
		}
	}
	for _, f := range files {
		if err := os.WriteFile(filepath.Join(tmpDir, f.name), f.data, 0o644); err != nil {
			return nil
		}
		entryBytes += int64(len(f.data))
	}
	mb, _ := json.MarshalIndent(meta, "", "  ")
	mb = append(mb, '\n')
	if err := os.WriteFile(filepath.Join(tmpDir, "meta.json"), mb, 0o644); err != nil {
		return mb
	}
	entryBytes += int64(len(mb))

	// If a single entry exceeds the configured byte cap, skip storing it cleanly.
	if c.maxBytes > 0 && entryBytes > c.maxBytes {
		return mb
	}

	entryDir := filepath.Join(c.dir, buildID)
	var toDelete []string

	c.mu.Lock()
	if existing, ok := c.entries[buildID]; ok {
		c.lru.MoveToFront(existing.elem)
		c.mu.Unlock()
		return mb
	}
	if err := os.Rename(tmpDir, entryDir); err != nil {
		// Another process populated entryDir concurrently; index if valid,
		// otherwise sweep the invalid on-disk directory and retry publication once.
		if sz, _, ok := validateCacheEntryDir(entryDir, buildID); ok {
			ent := &cacheEntry{buildID: buildID, bytes: sz}
			ent.elem = c.lru.PushFront(ent)
			c.entries[buildID] = ent
			c.totalBytes += sz
			toDelete = c.evictLocked()
			c.mu.Unlock()
			for _, p := range toDelete {
				_ = os.RemoveAll(p)
			}
			return mb
		}
		c.corruptSwept++
		if swept := c.stageRemoveLocked(buildID); swept != "" {
			toDelete = append(toDelete, swept)
		}
		if retryErr := os.Rename(tmpDir, entryDir); retryErr != nil {
			c.mu.Unlock()
			for _, p := range toDelete {
				_ = os.RemoveAll(p)
			}
			return mb
		}
	}
	ent := &cacheEntry{buildID: buildID, bytes: entryBytes}
	ent.elem = c.lru.PushFront(ent)
	c.entries[buildID] = ent
	c.totalBytes += entryBytes
	toDelete = c.evictLocked()
	c.mu.Unlock()

	for _, p := range toDelete {
		_ = os.RemoveAll(p)
	}
	return mb
}

func (c *buildCache) overBudgetLocked() bool {
	if c.maxBytes > 0 && c.totalBytes > c.maxBytes {
		return true
	}
	if c.maxEntries > 0 && len(c.entries) > c.maxEntries {
		return true
	}
	return false
}

// evictLocked evicts unpinned LRU entries until totalBytes <= maxBytes and
// len(entries) <= maxEntries. Evicted directories are atomically renamed to
// .evict-* under lock so callers can safely os.RemoveAll outside lock.
func (c *buildCache) evictLocked() []string {
	var toDelete []string
	for e := c.lru.Back(); e != nil && c.overBudgetLocked(); {
		prev := e.Prev()
		ent := e.Value.(*cacheEntry)
		if ent.pins > 0 {
			e = prev
			continue
		}
		c.lru.Remove(e)
		delete(c.entries, ent.buildID)
		c.totalBytes -= ent.bytes
		c.evictions++
		if p := c.stageRemoveLocked(ent.buildID); p != "" {
			toDelete = append(toDelete, p)
		}
		e = prev
	}
	return toDelete
}

func (c *buildCache) stageRemoveLocked(buildID string) string {
	src := filepath.Join(c.dir, buildID)
	dst := filepath.Join(c.dir, fmt.Sprintf(".evict-%s-%d", buildID, c.evictSeq.Add(1)))
	if err := os.Rename(src, dst); err == nil {
		return dst
	}
	return src
}
