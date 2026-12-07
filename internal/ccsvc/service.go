package ccsvc

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"hash/crc32"
	"io"
	"net"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"apple2-lab/internal/zx02"
)

// Config configures the Linux-hosted cross-compilation service.
type Config struct {
	Root            string        // apple2-lab worktree root (contains sdk/maux, toolchains/.install, build/sdk/maux)
	CacheDir        string        // persistent content-addressed build cache directory
	MaxCacheBytes   int64         // max total on-disk build cache bytes (0 = default 128 MiB; <0 = unbounded)
	MaxCacheEntries int           // max cached builds (0 = default 512; <0 = unbounded)
	SharedRoot      string        // optional root directory for shared-filesystem direct publish
	TempDir         string        // parent dir for ephemeral per-job workspaces (default: service-owned "a2cc-jobs" sibling of CacheDir; an explicit dir is used as-is and fully swept at startup, so point it only at a dedicated directory)
	Timeout         time.Duration // per-job compile timeout (default 30s)
	ScratchMaxAge   time.Duration // max age of abandoned a2cc-job-* scratch reaped by stale sweeps (0 = 1h default; <0 = disable; explicit-TempDir startup sweep is always full)
	QueueTimeout    time.Duration // max worker-queue wait before a queued build returns a timeout (default: defaultQueueTimeout)
	ReadTimeout     time.Duration // max time to read a request stream on TCP (default 15s)
	MaxJobs         int           // max concurrent compilations (default 4)
	MaxQueue        int           // max queued unique compile requests waiting behind MaxJobs (0 = default 4*MaxJobs; <0 = 0 queue slots)
	MaxConns        int           // max concurrent TCP connections in Serve (default max(2*(MaxJobs+MaxQueue), 32))
	Sandbox         SandboxLimits // Linux namespace + rlimit sandbox settings (fail-closed)
}

// BuildMeta is the persistent provenance record stored at <cache>/<build_id>/meta.json.
type BuildMeta struct {
	BuildID         string       `json:"build_id"`
	ProtocolVersion int          `json:"protocol_version"`
	Compiler        string       `json:"compiler"`
	CompilerVersion string       `json:"compiler_version"`
	CompilerBin     string       `json:"compiler_bindigest,omitempty"`
	SDKHash         string       `json:"sdk_hash"`
	CPU             string       `json:"cpu"`
	ABI             string       `json:"abi"`
	Opt             string       `json:"opt"`
	Std             string       `json:"std,omitempty"`
	NoStdio         bool         `json:"nostdio,omitempty"`
	Warnings        []string     `json:"warnings,omitempty"`
	Defines         []string     `json:"defines,omitempty"`
	OutName         string       `json:"out_name"`
	Sources         []SourceFile `json:"sources"`
	ExitCode        int          `json:"exit_code"`
	RawSize         int          `json:"raw_size"`
	ZX02Size        int          `json:"zx02_size"`
	CRC32           string       `json:"crc32"`
	SHA256          string       `json:"sha256"`
	CompileMS       int64        `json:"compile_ms"`
	SymbolFile      string       `json:"symbol_file,omitempty"`
	MapFile         string       `json:"map_file,omitempty"`
	AsmFile         string       `json:"asm_file,omitempty"`
	CreatedAt       string       `json:"created_at"`
}

// Stats tracks service-level request, concurrency, and cache counters.
type Stats struct {
	Requests       int64 `json:"requests"`
	CacheHits      int64 `json:"cache_hits"`
	Compiles       int64 `json:"compiles"`
	Failures       int64 `json:"failures"`
	Rejected       int64 `json:"rejected"`
	Busy           int64 `json:"busy"`
	Deduplicated   int64 `json:"deduplicated"`
	Cancelled      int64 `json:"cancelled"`
	ActiveJobs     int   `json:"active_jobs"`
	QueuedJobs     int   `json:"queued_jobs"`
	ActiveConns    int   `json:"active_conns"`
	CacheEntries   int   `json:"cache_entries"`
	CacheBytes     int64 `json:"cache_bytes"`
	CacheEvictions int64 `json:"cache_evictions"`
	CacheCorrupt   int64 `json:"cache_corrupt_swept"`
}

// inflightBuild coordinates singleflight deduplication of simultaneous
// uncached requests sharing an identical BuildID.
type inflightBuild struct {
	done      chan struct{}
	resp      *Response
	metaBytes []byte
	waiters   int
	cancel    context.CancelFunc
}

// queueSlot is a held compile-queue reservation. Exactly one of transfer (to
// the in-flight leader, released by runInflight) or release must happen;
// release is idempotent so validation-failure and singleflight-join paths
// cannot leak or double-free queue capacity under -race.
type queueSlot struct {
	sem     chan struct{}
	release atomic.Bool
}

func (q *queueSlot) done() {
	if q == nil {
		return
	}
	if q.release.CompareAndSwap(false, true) {
		<-q.sem
	}
}

// Service executes validated cross-compilations using pinned cc65 and LLVM-MOS
// toolchains inside an OS sandbox (bubblewrap + prlimit) and caches artifacts
// by content hash.
type Service struct {
	cfg       Config
	maxQueue  int
	maxConns  int
	sandbox   *sandboxRunner
	cache     *buildCache
	sem       chan struct{}
	queueSem  chan struct{}
	connSem   chan struct{}
	rejectSem chan struct{}
	sdkHash   string
	versions  sync.Map // compiler name -> first successfully probed version
	digests   sync.Map // compiler name -> compilerDigestMemo (binary identity)

	baseCtx    context.Context
	baseCancel context.CancelFunc
	wg         sync.WaitGroup

	inflightMu sync.Mutex
	inflight   map[string]*inflightBuild

	reqs        atomic.Int64
	hits        atomic.Int64
	compiles    atomic.Int64
	fails       atomic.Int64
	rejected    atomic.Int64
	busy        atomic.Int64
	dedups      atomic.Int64
	cancelled   atomic.Int64
	activeJobs  atomic.Int32
	queuedJobs  atomic.Int32
	activeConns atomic.Int32
}

var (
	reFileName   = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_./-]{0,63}$`)
	reOutName    = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_.-]{0,14}$`)
	reDefine     = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]{0,47}(=[A-Za-z0-9_./+-]{0,64})?$`)
	reSharedDir  = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_./-]{0,63}$`)
	reInclude    = regexp.MustCompile(`(?m)^\s*#\s*include\s*["<]([^">]+)[">]`)
	reLLVMSource = regexp.MustCompile(`\(/[^\n]* ([0-9a-f]{7,64})\)$`)
	allowedExts  = map[string]bool{".c": true, ".h": true, ".s": true, ".S": true, ".inc": true}
	allowedOpts  = map[string]bool{"": true, "-O0": true, "-O1": true, "-O2": true, "-O3": true, "-Os": true, "-Oz": true}
	allowedStds  = map[string]bool{"": true, "c89": true, "c99": true, "c11": true}
	allowedWarns = map[string]bool{"Wall": true, "Wextra": true, "Wno-unused-parameter": true}
)

// defaultQueueTimeout bounds the worker-queue wait when Config.QueueTimeout is
// unset. 15 s keeps queue admission plus the 30 s compile default (45 s) inside
// the stock guest client's 60-second receive-idle budget: apps/maux/cc.c sets
// tr.timeout_ticks=3600 and maux clock() runs at 60 guest ticks/s, so a client
// that receives no response byte for 60 guest seconds returns
// "cc: transport error" before consuming a late 124. This is a server-side
// queue policy, not a whole-request or guest-delivery guarantee.
const defaultQueueTimeout = 15 * time.Second

// responseWriteTimeout is re-armed after Build completes, so serializing the
// response always has its own bounded window even when the queue wait and the
// compile consumed the entire initial write deadline.
const responseWriteTimeout = 15 * time.Second

// New creates a new compilation Service anchored at cfg.Root.
func New(cfg Config) (*Service, error) {
	if cfg.Root == "" {
		return nil, errors.New("ccsvc: Root is required")
	}
	absRoot, err := filepath.Abs(cfg.Root)
	if err != nil {
		return nil, err
	}
	cfg.Root = absRoot
	if cfg.CacheDir == "" {
		cfg.CacheDir = filepath.Join(absRoot, "build", "a2cc-cache")
	}
	maxCacheBytes := cfg.MaxCacheBytes
	if maxCacheBytes == 0 {
		maxCacheBytes = DefaultMaxCacheBytes
	} else if maxCacheBytes < 0 {
		maxCacheBytes = 0
	}
	maxCacheEntries := cfg.MaxCacheEntries
	if maxCacheEntries == 0 {
		maxCacheEntries = DefaultMaxCacheEntries
	} else if maxCacheEntries < 0 {
		maxCacheEntries = 0
	}
	cache, err := newBuildCache(cfg.CacheDir, maxCacheBytes, maxCacheEntries)
	if err != nil {
		return nil, err
	}
	if cfg.SharedRoot != "" {
		absShared, err := filepath.Abs(cfg.SharedRoot)
		if err != nil {
			return nil, err
		}
		cfg.SharedRoot = absShared
	}
	if cfg.Timeout <= 0 {
		cfg.Timeout = 30 * time.Second
	}
	if cfg.QueueTimeout <= 0 {
		cfg.QueueTimeout = defaultQueueTimeout
	}
	if cfg.ReadTimeout <= 0 {
		cfg.ReadTimeout = 15 * time.Second
	}
	if cfg.MaxJobs <= 0 {
		cfg.MaxJobs = 4
	}
	maxQueue := cfg.MaxQueue
	if maxQueue < 0 {
		maxQueue = 0
	} else if maxQueue == 0 {
		maxQueue = max(cfg.MaxJobs*4, 8)
	}
	maxConns := cfg.MaxConns
	if maxConns <= 0 {
		maxConns = max((cfg.MaxJobs+maxQueue)*2, 32)
	}
	scratchMaxAge := cfg.ScratchMaxAge
	if scratchMaxAge == 0 {
		scratchMaxAge = defaultScratchMaxAge
	}
	if cfg.ScratchMaxAge >= 0 {
		cfg.ScratchMaxAge = scratchMaxAge
	}
	if cfg.TempDir != "" {
		absTmp, err := filepath.Abs(cfg.TempDir)
		if err != nil {
			return nil, err
		}
		if err := os.MkdirAll(absTmp, 0o700); err != nil {
			return nil, err
		}
		cfg.TempDir = absTmp
		// Explicit TempDir is caller-owned and dedicated: sweep all orphans.
		sweepOrphanJobDirs(absTmp)
	} else {
		// Default scratch lives in a service-owned sibling of the cache so
		// abandoned job dirs never accumulate in the shared os.TempDir.
		// Sweep by age only: the directory may be shared with concurrent
		// instances whose fresh job dirs must not be touched.
		cfg.TempDir = defaultScratchDir(cfg.CacheDir)
		if err := os.MkdirAll(cfg.TempDir, 0o700); err != nil {
			return nil, err
		}
		if cfg.ScratchMaxAge >= 0 {
			sweepStaleJobDirs(cfg.TempDir, cfg.ScratchMaxAge)
		}
	}
	cfg.Sandbox = normalizeSandboxLimits(cfg.Sandbox, cfg.Timeout)
	sandbox, err := newSandboxRunner(cfg.Sandbox)
	if err != nil {
		return nil, err
	}
	sdkHash, err := computeSDKHash(cfg.Root)
	if err != nil {
		return nil, err
	}
	baseCtx, baseCancel := context.WithCancel(context.Background())
	return &Service{
		cfg:        cfg,
		maxQueue:   maxQueue,
		maxConns:   maxConns,
		sandbox:    sandbox,
		cache:      cache,
		sem:        make(chan struct{}, cfg.MaxJobs),
		queueSem:   make(chan struct{}, cfg.MaxJobs+maxQueue),
		connSem:    make(chan struct{}, maxConns),
		rejectSem:  make(chan struct{}, max(4, maxConns)),
		sdkHash:    sdkHash,
		baseCtx:    baseCtx,
		baseCancel: baseCancel,
		inflight:   make(map[string]*inflightBuild),
	}, nil
}

// Close cancels any in-flight builds and waits for all worker goroutines and
// temporary job directories to clean up.
func (s *Service) Close() {
	s.baseCancel()
	s.wg.Wait()
}

// sweepOrphanJobDirs removes stale a2cc-job-* directories from a dedicated
// service TempDir on startup (left behind if a prior instance was SIGKILLed).
func sweepOrphanJobDirs(tempDir string) {
	ents, err := os.ReadDir(tempDir)
	if err != nil {
		return
	}
	for _, e := range ents {
		if e.IsDir() && strings.HasPrefix(e.Name(), "a2cc-job-") {
			_ = os.RemoveAll(filepath.Join(tempDir, e.Name()))
		}
	}
}

// defaultScratchMaxAge bounds how long an abandoned scratch directory may
// linger before a stale sweep removes it.
const defaultScratchMaxAge = time.Hour

// defaultScratchDir returns the service-owned scratch sibling of cacheDir.
func defaultScratchDir(cacheDir string) string {
	return filepath.Join(filepath.Dir(cacheDir), "a2cc-jobs")
}

// sweepStaleJobDirs removes a2cc-job-* directories older than olderThan.
// Fresh directories (concurrent builds, just-finished jobs) are never touched,
// so this is safe on a scratch dir shared with live service instances.
func sweepStaleJobDirs(tempDir string, olderThan time.Duration) {
	ents, err := os.ReadDir(tempDir)
	if err != nil {
		return
	}
	cutoff := time.Now().Add(-olderThan)
	for _, e := range ents {
		if !e.IsDir() || !strings.HasPrefix(e.Name(), "a2cc-job-") {
			continue
		}
		fi, err := e.Info()
		if err != nil {
			continue
		}
		if fi.ModTime().Before(cutoff) {
			_ = os.RemoveAll(filepath.Join(tempDir, e.Name()))
		}
	}
}

func (s *Service) SDKHash() string { return s.sdkHash }

func (s *Service) MaxJobs() int         { return s.cfg.MaxJobs }
func (s *Service) MaxQueue() int        { return s.maxQueue }
func (s *Service) MaxConns() int        { return s.maxConns }
func (s *Service) MaxCacheBytes() int64 { return s.cache.MaxBytes() }
func (s *Service) MaxCacheEntries() int { return s.cache.MaxEntries() }

func (s *Service) Stats() Stats {
	cs := s.cache.Stats()
	return Stats{
		Requests:       s.reqs.Load(),
		CacheHits:      s.hits.Load(),
		Compiles:       s.compiles.Load(),
		Failures:       s.fails.Load(),
		Rejected:       s.rejected.Load(),
		Busy:           s.busy.Load(),
		Deduplicated:   s.dedups.Load(),
		Cancelled:      s.cancelled.Load(),
		ActiveJobs:     int(s.activeJobs.Load()),
		QueuedJobs:     int(s.queuedJobs.Load()),
		ActiveConns:    int(s.activeConns.Load()),
		CacheEntries:   cs.Entries,
		CacheBytes:     cs.Bytes,
		CacheEvictions: cs.Evictions,
		CacheCorrupt:   cs.CorruptSwept,
	}
}

func computeSDKHash(root string) (string, error) {
	h := sha256.New()
	var paths []string
	incDir := filepath.Join(root, "sdk", "maux", "include")
	err := filepath.Walk(incDir, func(path string, info os.FileInfo, err error) error {
		if err != nil {
			return err
		}
		if !info.IsDir() {
			paths = append(paths, path)
		}
		return nil
	})
	if err != nil {
		return "", fmt.Errorf("ccsvc: walk sdk include: %w", err)
	}
	for _, extra := range []string{
		filepath.Join(root, "sdk", "maux", "llvm-mos", "link.ld"),
		filepath.Join(root, "sdk", "maux", "cc65", "maux.cfg"),
		filepath.Join(root, "build", "sdk", "maux", "maux.lib"),
		filepath.Join(root, "build", "sdk", "maux", "libmaux.a"),
		filepath.Join(root, "build", "sdk", "maux", "crt0.o"),
	} {
		if _, err := os.Stat(extra); err == nil {
			paths = append(paths, extra)
		}
	}
	sort.Strings(paths)
	for _, p := range paths {
		rel, _ := filepath.Rel(root, p)
		b, err := os.ReadFile(p)
		if err != nil {
			return "", err
		}
		fmt.Fprintf(h, "%s:%d\n", filepath.ToSlash(rel), len(b))
		h.Write(b)
	}
	return hex.EncodeToString(h.Sum(nil))[:16], nil
}

func (s *Service) compilerVersion(ctx context.Context, compiler string) (string, *Response) {
	if version, ok := s.versions.Load(compiler); ok {
		return version.(string), nil
	}
	name, bin := toolchainName(compiler), "/toolchain/bin/mos-common-clang"
	spec := sandboxSpec{}
	if compiler == "cc65" {
		bin = "/toolchain/bin/cl65"
		spec.Env = map[string]string{"CC65_HOME": "/toolchain/share/cc65"}
	}
	spec.ToolchainDir = filepath.Join(s.cfg.Root, "toolchains", ".install", name)
	probeCtx, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()
	out, code := s.sandbox.Run(probeCtx, spec, bin, []string{"--version"})
	if code != 0 {
		return "", &Response{ExitCode: byte(code),
			Diagnostics: "a2cc: compiler version probe failed\n" + s.sanitizeDiagnostics(out, ""),
			Meta:        map[string]string{"error": processFailureKind(probeCtx.Err(), out, code)}}
	}
	line, _, _ := strings.Cut(out, "\n")
	version := reLLVMSource.ReplaceAllString(strings.TrimSpace(line), "($1)")
	if version == "" {
		return "", &Response{ExitCode: 125, Diagnostics: "a2cc: empty compiler version\n",
			Meta: map[string]string{"error": "toolchain"}}
	}
	actual, _ := s.versions.LoadOrStore(compiler, version)
	return actual.(string), nil
}

// ValidateRequestMeta normalizes defaults and enforces the security allowlist
// for every metadata field. It deliberately skips file checks so the stream
// server can validate (and admit or reject) a request from its REQ_META head
// before buffering any source payload.
func ValidateRequestMeta(req *Request) error {
	if len(req.RawFlags) > 0 {
		return fmt.Errorf("disallowed/unknown option(s): %s", strings.Join(req.RawFlags, ", "))
	}
	if req.Compiler == "" {
		req.Compiler = "llvm-mos"
	}
	if req.Compiler != "llvm-mos" && req.Compiler != "cc65" {
		return fmt.Errorf("unsupported compiler %q (allowed: llvm-mos, cc65)", req.Compiler)
	}
	if !allowedOpts[req.Opt] {
		return fmt.Errorf("disallowed optimization flag %q", req.Opt)
	}
	if req.Opt == "" {
		if req.Compiler == "cc65" {
			req.Opt = "-O2"
		} else {
			req.Opt = "-Os"
		}
	}
	if req.CPU == "" {
		req.CPU = "65c02"
	}
	if req.CPU != "65c02" && req.CPU != "65sc02" {
		return fmt.Errorf("unsupported cpu %q (allowed: 65c02, 65sc02)", req.CPU)
	}
	if req.ABI == "" {
		req.ABI = "maux-1.0"
	}
	if req.ABI != "maux-1.0" {
		return fmt.Errorf("unsupported abi %q (allowed: maux-1.0)", req.ABI)
	}
	if req.SDK == "" {
		req.SDK = "maux-sdk-1"
	}
	if req.SDK != "maux-sdk-1" {
		return fmt.Errorf("unsupported sdk %q (allowed: maux-sdk-1)", req.SDK)
	}
	if req.Out == "" {
		req.Out = "a.out"
	}
	if !reOutName.MatchString(req.Out) || strings.Contains(req.Out, "..") {
		return fmt.Errorf("invalid output name %q", req.Out)
	}
	if req.Compress == "" {
		req.Compress = "zx02"
	}
	if req.Compress != "zx02" && req.Compress != "none" {
		return fmt.Errorf("unsupported compress mode %q", req.Compress)
	}
	if !allowedStds[req.Std] {
		return fmt.Errorf("disallowed C standard %q", req.Std)
	}
	if len(req.Warnings) > 8 {
		return errors.New("too many warning flags")
	}
	for _, w := range req.Warnings {
		if !allowedWarns[w] {
			return fmt.Errorf("disallowed warning flag %q", w)
		}
	}
	if len(req.Defines) > 16 {
		return errors.New("too many -D defines (max 16)")
	}
	for _, d := range req.Defines {
		if !reDefine.MatchString(d) {
			return fmt.Errorf("disallowed -D define %q", d)
		}
	}
	if req.SharedDir != "" {
		if !reSharedDir.MatchString(req.SharedDir) || strings.Contains(req.SharedDir, "..") || strings.HasPrefix(req.SharedDir, "/") {
			return fmt.Errorf("invalid shared_dir %q", req.SharedDir)
		}
	}
	return nil
}

// ValidateRequest normalizes defaults and enforces the security allowlist,
// including per-file checks. It re-runs ValidateRequestMeta so direct Build
// callers get identical enforcement (idempotent: meta defaults are stable).
func ValidateRequest(req *Request) error {
	if err := ValidateRequestMeta(req); err != nil {
		return err
	}
	if len(req.Files) == 0 {
		return errors.New("no source files provided")
	}
	if len(req.Files) > MaxFiles {
		return fmt.Errorf("too many source files (%d > %d)", len(req.Files), MaxFiles)
	}
	seen := make(map[string]bool, len(req.Files))
	hasCompileUnit := false
	for i := range req.Files {
		f := &req.Files[i]
		name := filepath.ToSlash(strings.TrimSpace(f.Name))
		if !reFileName.MatchString(name) || strings.HasPrefix(name, "/") || strings.Contains(name, "..") {
			return fmt.Errorf("invalid source filename %q", f.Name)
		}
		clean := filepath.ToSlash(filepath.Clean(name))
		if clean == "." || strings.HasPrefix(clean, "../") || strings.HasPrefix(clean, "/") {
			return fmt.Errorf("path escapes workspace: %q", f.Name)
		}
		ext := filepath.Ext(clean)
		if !allowedExts[ext] {
			return fmt.Errorf("disallowed file extension %q in %q", ext, clean)
		}
		if seen[clean] {
			return fmt.Errorf("duplicate source file %q", clean)
		}
		seen[clean] = true
		f.Name = clean
		if ext == ".c" || ext == ".s" || ext == ".S" {
			hasCompileUnit = true
		}
		// Reject absolute or parent-escaping #include directives so user code
		// cannot read arbitrary host files via compiler error messages!
		for _, m := range reInclude.FindAllSubmatch(f.Content, -1) {
			inc := strings.TrimSpace(string(m[1]))
			if strings.HasPrefix(inc, "/") || strings.Contains(inc, "..") || strings.Contains(inc, "\\") {
				return fmt.Errorf("%s: disallowed #include path %q", clean, inc)
			}
		}
	}
	if !hasCompileUnit {
		return errors.New("request contains no .c/.s/.S translation unit")
	}
	return nil
}

func (s *Service) computeBuildID(req *Request, compilerVersion, compilerDigest string) (string, []SourceFile) {
	files := make([]SourceFile, len(req.Files))
	for i, f := range req.Files {
		sum := sha256.Sum256(f.Content)
		files[i] = SourceFile{
			Name:   f.Name,
			SHA256: hex.EncodeToString(sum[:]),
			Size:   len(f.Content),
		}
	}
	sort.Slice(files, func(i, j int) bool { return files[i].Name < files[j].Name })
	warns := append([]string(nil), req.Warnings...)
	sort.Strings(warns)
	defs := append([]string(nil), req.Defines...)
	sort.Strings(defs)

	key := struct {
		Proto    string       `json:"proto"`
		Recipe   string       `json:"recipe,omitempty"`
		Cache    string       `json:"cache"`
		Compiler string       `json:"compiler"`
		CompVer  string       `json:"comp_ver"`
		CompBin  string       `json:"comp_bin"`
		SDKHash  string       `json:"sdk_hash"`
		CPU      string       `json:"cpu"`
		ABI      string       `json:"abi"`
		Opt      string       `json:"opt"`
		Std      string       `json:"std"`
		NoStdio  bool         `json:"nostdio"`
		Warnings []string     `json:"warnings"`
		Defines  []string     `json:"defines"`
		WantAsm  bool         `json:"want_asm"`
		WantMap  bool         `json:"want_map"`
		Sources  []SourceFile `json:"sources"`
	}{
		Proto:    "a2cc-v1",
		Cache:    "successful-artifacts-v1",
		Compiler: req.Compiler,
		CompVer:  compilerVersion,
		CompBin:  compilerDigest,
		SDKHash:  s.sdkHash,
		CPU:      req.CPU,
		ABI:      req.ABI,
		Opt:      req.Opt,
		Std:      req.Std,
		NoStdio:  req.NoStdio,
		Warnings: warns,
		Defines:  defs,
		WantAsm:  req.WantAsm,
		WantMap:  req.WantMap,
		Sources:  files,
	}
	// Invalidate old LLVM cache entries when the link recipe changes.
	if req.Compiler == "llvm-mos" {
		key.Recipe = "rc4-sdk-group-v1"
	}
	b, _ := json.Marshal(key)
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])[:16], files
}

// cloneResponseForRequest produces an independent per-caller Response copy so
// deduplicated waiters can apply their own compression and shared-dir publish
// without mutating shared maps or headers.
func cloneResponseForRequest(src *Response, req *Request, joined bool) *Response {
	if src == nil {
		return &Response{
			ExitCode:    125,
			Diagnostics: "a2cc: empty build result\n",
			Meta:        map[string]string{"error": "infrastructure"},
		}
	}
	meta := make(map[string]string, len(src.Meta)+1)
	for k, v := range src.Meta {
		meta[k] = v
	}
	if joined {
		meta["dedup"] = "joined"
	}
	cp := *src
	cp.Meta = meta
	if cp.ExitCode == 0 && len(cp.Binary) > 0 {
		if req.Compress == "zx02" {
			cp.CompressUsed = CompressZX024K
		} else {
			cp.CompressUsed = CompressNone
		}
	}
	return &cp
}

func cloneRequest(req *Request) *Request {
	if req == nil {
		return &Request{}
	}
	cp := *req
	cp.Warnings = append([]string(nil), req.Warnings...)
	cp.Defines = append([]string(nil), req.Defines...)
	cp.RawFlags = append([]string(nil), req.RawFlags...)
	if len(req.Files) > 0 {
		cp.Files = make([]SourceFile, len(req.Files))
		copy(cp.Files, req.Files)
	}
	return &cp
}

// Build validates, checks cache, deduplicates simultaneous identical BuildIDs,
// enforces bounded compile concurrency and queue depth, compiles if needed,
// and returns a Response.
func (s *Service) Build(ctx context.Context, req *Request) *Response {
	return s.build(ctx, req, nil)
}

// build implements Build. When slot is non-nil the caller pre-acquired compile-
// queue capacity (see readAdmittedRequest); the slot is then either transferred
// to the in-flight leader (released by runInflight) or released on every other
// path — validation failure, cache hit, or singleflight join (the leader holds
// its own slot, so a joiner must not retain one).
func (s *Service) build(ctx context.Context, req *Request, slot *queueSlot) *Response {
	s.reqs.Add(1)
	req = cloneRequest(req)
	if err := ValidateRequest(req); err != nil {
		slot.done()
		s.rejected.Add(1)
		return &Response{
			ExitCode:    2,
			Diagnostics: "a2cc: rejected: " + err.Error() + "\n",
			Meta:        map[string]string{"error": "rejected"},
		}
	}

	version, failure := s.compilerVersion(ctx, req.Compiler)
	if failure != nil {
		slot.done()
		s.fails.Add(1)
		return failure
	}
	bindigest, failure := s.compilerDigest(req.Compiler)
	if failure != nil {
		slot.done()
		s.fails.Add(1)
		return failure
	}
	buildID, srcSummary := s.computeBuildID(req, version, bindigest)

	// Fast path: content-addressed cache hits bypass the compile queue completely.
	if resp, metaBytes, ok := s.cache.Get(buildID, req); ok {
		slot.done()
		s.hits.Add(1)
		s.maybePublishShared(req, resp, metaBytes)
		return resp
	}

	// Singleflight admission: join an already-in-flight identical BuildID
	// without consuming an extra queue or worker slot; otherwise admit into
	// the bounded compile queue (MaxJobs + maxQueue).
	s.inflightMu.Lock()
	// Re-check cache under inflightMu in case a just-finished leader published
	// and removed itself from s.inflight moments ago.
	if fb, exists := s.inflight[buildID]; exists {
		fb.waiters++
		s.inflightMu.Unlock()
		s.dedups.Add(1)
		slot.done()
		return s.awaitInflight(ctx, fb, req, buildID, true)
	}
	if resp, metaBytes, ok := s.cache.Get(buildID, req); ok {
		s.inflightMu.Unlock()
		slot.done()
		s.hits.Add(1)
		s.maybePublishShared(req, resp, metaBytes)
		return resp
	}
	if slot == nil {
		select {
		case s.queueSem <- struct{}{}:
			// Admitted into active+queued capacity.
		default:
			s.inflightMu.Unlock()
			s.busy.Add(1)
			return busyQueueResponse(s, buildID)
		}
	}
	buildCtx, buildCancel := context.WithCancel(s.baseCtx)
	fb := &inflightBuild{
		done:    make(chan struct{}),
		waiters: 1,
		cancel:  buildCancel,
	}
	s.inflight[buildID] = fb
	s.wg.Add(1)
	s.inflightMu.Unlock()

	go s.runInflight(buildCtx, fb, req, buildID, version, bindigest, srcSummary)
	return s.awaitInflight(ctx, fb, req, buildID, false)
}

func (s *Service) awaitInflight(ctx context.Context, fb *inflightBuild, req *Request, buildID string, joined bool) *Response {
	select {
	case <-fb.done:
		resp := cloneResponseForRequest(fb.resp, req, joined)
		if resp.ExitCode != 0 {
			s.fails.Add(1)
		} else {
			s.maybePublishShared(req, resp, fb.metaBytes)
		}
		return resp
	case <-ctx.Done():
		s.inflightMu.Lock()
		fb.waiters--
		shouldCancel := fb.waiters == 0
		if shouldCancel && s.inflight[buildID] == fb {
			delete(s.inflight, buildID)
		}
		s.inflightMu.Unlock()
		if shouldCancel {
			fb.cancel()
		}
		s.cancelled.Add(1)
		s.fails.Add(1)
		return &Response{
			ExitCode:    124,
			BuildID:     buildID,
			Diagnostics: "a2cc: request cancelled\n",
			Meta:        map[string]string{"error": processFailureKind(ctx.Err(), "", 124)},
		}
	}
}

func (s *Service) runInflight(buildCtx context.Context, fb *inflightBuild, req *Request, buildID, version, bindigest string, srcSummary []SourceFile) {
	defer s.wg.Done()
	defer func() { <-s.queueSem }()
	defer fb.cancel()

	var resp *Response
	var metaBytes []byte
	defer func() {
		s.inflightMu.Lock()
		fb.resp = resp
		fb.metaBytes = metaBytes
		if s.inflight[buildID] == fb {
			delete(s.inflight, buildID)
		}
		close(fb.done)
		s.inflightMu.Unlock()
	}()

	// Wait for an active compile worker slot. Bound the wait by QueueTimeout so
	// an admitted leader that cannot reach a worker returns through the timeout
	// response path instead of blocking until every waiter cancels. The compile
	// Timeout stays separate: the allowance is checked and the timer stopped the
	// instant a slot is acquired, so compile always receives the full per-job
	// Timeout. A slot that becomes ready at or after the allowance is released
	// rather than used, so no compile starts past its queue deadline.
	queueUntil := time.Now().Add(s.cfg.QueueTimeout)
	queueTimer := time.NewTimer(time.Until(queueUntil))
	defer queueTimer.Stop()
	s.queuedJobs.Add(1)
	select {
	case s.sem <- struct{}{}:
		s.queuedJobs.Add(-1)
		if queueAllowanceExpired(time.Now(), queueUntil) {
			<-s.sem
			resp = queueTimeoutResponse(buildID)
			return
		}
	case <-queueTimer.C:
		s.queuedJobs.Add(-1)
		resp = queueTimeoutResponse(buildID)
		return
	case <-buildCtx.Done():
		s.queuedJobs.Add(-1)
		resp = &Response{
			ExitCode:    124,
			BuildID:     buildID,
			Diagnostics: "a2cc: request cancelled while waiting for worker\n",
			Meta:        map[string]string{"error": processFailureKind(buildCtx.Err(), "", 124)},
		}
		return
	}
	s.activeJobs.Add(1)
	defer func() {
		s.activeJobs.Add(-1)
		<-s.sem
	}()

	// Re-check cache after acquiring worker.
	if cached, mb, ok := s.cache.Get(buildID, req); ok {
		s.hits.Add(1)
		resp = cached
		metaBytes = mb
		return
	}

	s.compiles.Add(1)
	resp, metaBytes = s.compile(buildCtx, req, buildID, version, bindigest, srcSummary)
}

// queueAllowanceExpired reports whether a worker slot acquired at instant now
// is at or past its queue deadline. When true the caller must release the slot
// and return the timeout response rather than start a compile, so a slot that
// becomes ready in the same instant the allowance expires never launches work.
func queueAllowanceExpired(now, deadline time.Time) bool { return !now.Before(deadline) }

// busyQueueResponse reports compile-queue saturation. buildID is empty when the
// request was rejected before its identity could be established (pre-decode
// admission); clients must key retry behavior on ExitCode 75, not BuildID.
func busyQueueResponse(s *Service, buildID string) *Response {
	return &Response{
		ExitCode:    75, // EX_TEMPFAIL
		BuildID:     buildID,
		Diagnostics: "a2cc: server busy (compile queue full); retry later\n",
		Meta: map[string]string{
			"error":     "busy",
			"max_jobs":  strconv.Itoa(s.cfg.MaxJobs),
			"max_queue": strconv.Itoa(s.maxQueue),
		},
	}
}

// readAdmittedRequest implements pre-decode admission for stream transports.
// It reads only the stream header plus REQ_META, validates metadata, and
// reserves compile-queue capacity BEFORE any source payload is buffered or
// decoded — so a saturated server rejects with a clean busy response after
// consuming only ~KBs, and an oversized request dies with a protocol error and
// zero scratch writes. On success the returned queueSlot is held; the caller
// must hand it to build, which transfers it to the in-flight leader or
// releases it on every other path.
//
// A held slot spans the file-body read, so a trickling client can occupy queue
// capacity up to ReadTimeout; that is the intended backpressure tradeoff, and
// the timeout bounds it.
func (s *Service) readAdmittedRequest(r io.Reader) (*Request, *queueSlot, *Response) {
	lr := io.LimitReader(r, MaxRequestBytes+1)
	req, err := readRequestMeta(lr)
	if err != nil {
		s.rejected.Add(1)
		return nil, nil, &Response{
			ExitCode:    2,
			Diagnostics: "a2cc: protocol error: " + err.Error() + "\n",
			Meta:        map[string]string{"error": "protocol"},
		}
	}
	if err := ValidateRequestMeta(req); err != nil {
		s.rejected.Add(1)
		return nil, nil, &Response{
			ExitCode:    2,
			Diagnostics: "a2cc: rejected: " + err.Error() + "\n",
			Meta:        map[string]string{"error": "rejected"},
		}
	}
	slot := &queueSlot{sem: s.queueSem}
	select {
	case s.queueSem <- struct{}{}:
	default:
		s.busy.Add(1)
		return nil, nil, busyQueueResponse(s, "")
	}
	if err := readRequestBody(lr, req, MaxRequestBytes); err != nil {
		slot.done()
		s.rejected.Add(1)
		return nil, nil, &Response{
			ExitCode:    2,
			Diagnostics: "a2cc: protocol error: " + err.Error() + "\n",
			Meta:        map[string]string{"error": "protocol"},
		}
	}
	return req, slot, nil
}

// queueTimeoutResponse is returned when a build cannot obtain a worker within
// Config.QueueTimeout. It reuses the compile-timeout policy (ExitCode 124,
// error "timeout") and is never cached because ExitCode != 0.
func queueTimeoutResponse(buildID string) *Response {
	return &Response{
		ExitCode:    124,
		BuildID:     buildID,
		Diagnostics: "a2cc: request timed out waiting for worker\n",
		Meta:        map[string]string{"error": processFailureKind(context.DeadlineExceeded, "", 124)},
	}
}

func readOptionalText(dir, name string) string {
	data, _ := os.ReadFile(filepath.Join(dir, name))
	return string(data)
}

func (s *Service) sanitizeDiagnostics(out, jobDir string) string {
	if jobDir != "" {
		out = strings.ReplaceAll(out, jobDir+"/", "")
		out = strings.ReplaceAll(out, jobDir, ".")
	}
	out = strings.ReplaceAll(out, "/work/", "")
	return strings.ReplaceAll(out, s.cfg.Root+"/", "")
}

func (s *Service) compile(ctx context.Context, req *Request, buildID, version, bindigest string, srcSummary []SourceFile) (*Response, []byte) {
	jobDir, err := os.MkdirTemp(s.cfg.TempDir, "a2cc-job-*")
	if err != nil {
		return &Response{ExitCode: 1, BuildID: buildID, Diagnostics: "a2cc: mktemp failed\n", Meta: map[string]string{"error": "infrastructure"}}, nil
	}
	defer func() {
		_ = os.RemoveAll(jobDir)
		// Reap scratch abandoned by SIGKILLed instances after every build so
		// leftovers cannot accumulate between restarts; fresh job dirs
		// (including concurrent builds) are protected by the age filter.
		if s.cfg.ScratchMaxAge >= 0 {
			sweepStaleJobDirs(s.cfg.TempDir, s.cfg.ScratchMaxAge)
		}
	}()
	_ = os.Chmod(jobDir, 0o700)

	var compileUnits []string
	for _, f := range req.Files {
		dst := filepath.Join(jobDir, filepath.FromSlash(f.Name))
		if err := os.MkdirAll(filepath.Dir(dst), 0o700); err != nil {
			return &Response{ExitCode: 1, BuildID: buildID, Diagnostics: "a2cc: mkdir failed\n", Meta: map[string]string{"error": "infrastructure"}}, nil
		}
		if err := os.WriteFile(dst, f.Content, 0o600); err != nil {
			return &Response{ExitCode: 1, BuildID: buildID, Diagnostics: "a2cc: write source failed\n", Meta: map[string]string{"error": "infrastructure"}}, nil
		}
		ext := filepath.Ext(f.Name)
		if ext == ".c" || ext == ".s" || ext == ".S" {
			compileUnits = append(compileUnits, f.Name)
		}
	}
	sort.Strings(compileUnits)

	t0 := time.Now()
	tctx, cancel := context.WithTimeout(ctx, s.cfg.Timeout)
	defer cancel()

	outBin := filepath.Join(jobDir, "output.bin")
	outMap := filepath.Join(jobDir, "output.map")
	outAsm := filepath.Join(jobDir, "output.s")
	sdkDir := filepath.Join(s.cfg.Root, "sdk", "maux")
	libDir := filepath.Join(s.cfg.Root, "build", "sdk", "maux")

	var spec sandboxSpec
	var toolBin string
	var args []string

	if req.Compiler == "llvm-mos" {
		spec = sandboxSpec{
			ToolchainDir: filepath.Join(s.cfg.Root, "toolchains", ".install", "llvm-mos-repaired"),
			SDKInclude:   filepath.Join(sdkDir, "include"),
			SDKTarget:    filepath.Join(sdkDir, "llvm-mos"),
			SDKLib:       libDir,
			WorkDir:      jobDir,
		}
		toolBin = "/toolchain/bin/mos-common-clang"
		undef := "--threads=1,--undefined=__do_init_stack,--undefined=__do_zero_bss,--undefined=__do_copy_zp_data"
		args = append(args,
			"-T", "/sdk/target/link.ld",
			"-Wl,"+undef,
			"-Wl,--gc-sections",
			"-Wl,-Map=/work/output.map",
			"/sdk/lib/crt0.o",
			"-mcpu=mos65c02",
			"-I", "/sdk/include/llvm",
			"-I", "/sdk/include",
			"-I", "/work",
			req.Opt,
		)
		if req.Std != "" {
			args = append(args, "-std="+req.Std)
		}
		for _, w := range req.Warnings {
			args = append(args, "-"+w)
		}
		for _, d := range req.Defines {
			args = append(args, "-D"+d)
		}
		args = append(args, "-o", "/work/output.bin")
		args = append(args, compileUnits...)
		args = append(args,
			"-Wl,--start-group", "/sdk/lib/libmaux.a", "-lc", "-Wl,--end-group",
			"-linit-stack", "-lzero-bss", "-lcopy-zp-data", "-lexit-custom",
		)
	} else {
		spec = sandboxSpec{
			ToolchainDir: filepath.Join(s.cfg.Root, "toolchains", ".install", "cc65"),
			SDKInclude:   filepath.Join(sdkDir, "include"),
			SDKTarget:    filepath.Join(sdkDir, "cc65"),
			SDKLib:       libDir,
			WorkDir:      jobDir,
			Env:          map[string]string{"CC65_HOME": "/toolchain/share/cc65"},
		}
		toolBin = "/toolchain/bin/cl65"
		cc65Opt := "-Oirs"
		switch req.Opt {
		case "-O0":
			cc65Opt = ""
		case "-O1":
			cc65Opt = "-O"
		}
		args = append(args,
			"-t", "none",
			"--cpu", "65SC02",
			"-C", "/sdk/target/maux.cfg",
			"-I", "/sdk/include",
			"-I", "/work",
			"-g",
			"-Wl", "--dbgfile,/work/output.dbg",
			"-m", "/work/output.map",
		)
		if cc65Opt != "" {
			args = append(args, cc65Opt)
		}
		if req.Std == "c89" || req.Std == "c99" {
			args = append(args, "--standard", req.Std)
		}
		for _, d := range req.Defines {
			args = append(args, "-D", d)
		}
		args = append(args, "-o", "/work/output.bin")
		args = append(args, compileUnits...)
		args = append(args, "/sdk/lib/maux.lib")
	}

	diagOut, exitCode := s.sandbox.Run(tctx, spec, toolBin, args)
	compileMS := time.Since(t0).Milliseconds()

	resp := &Response{
		ExitCode:    byte(exitCode),
		CacheHit:    false,
		BuildID:     buildID,
		Diagnostics: s.sanitizeDiagnostics(diagOut, jobDir),
		Meta: map[string]string{
			"compiler":     req.Compiler,
			"compiler_ver": version,
			"sdk_hash":     s.sdkHash,
			"compile_ms":   strconv.FormatInt(compileMS, 10),
			"cache":        "miss",
			"sandbox":      "bwrap+prlimit",
		},
	}
	if exitCode != 0 {
		resp.Meta["error"] = processFailureKind(tctx.Err(), diagOut, exitCode)
		return resp, nil
	}

	binBytes, err := readRegularFile(outBin, MaxBinBytes)
	if err != nil {
		resp.ExitCode = 1
		resp.Meta["error"] = "artifact"
		resp.Diagnostics += fmt.Sprintf("a2cc: output binary unreadable: %v\n", err)
		return resp, nil
	}
	if len(binBytes) == 0 {
		resp.ExitCode = 1
		resp.Meta["error"] = "artifact"
		resp.Diagnostics += "a2cc: output binary is empty\n"
		return resp, nil
	}
	resp.Binary = binBytes
	resp.RawSize = uint32(len(binBytes))
	resp.CRC32 = crc32.ChecksumIEEE(binBytes)
	resp.SHA256 = sha256.Sum256(binBytes)
	if req.Compress == "zx02" {
		resp.CompressUsed = CompressZX024K
	}
	var zxSize int
	for off := 0; off < len(binBytes); off += zx02.BlockSize {
		end := min(off+zx02.BlockSize, len(binBytes))
		blk := zx02.EncodeBlock(binBytes[off:end])
		zxSize += len(zx02.MarshalBlock(blk))
	}
	const maxAuxArtifact = 4 << 20
	if req.WantAsm && s.emitAsm(tctx, spec, req, compileUnits[0]) {
		if b, err := readRegularFile(outAsm, maxAuxArtifact); err == nil {
			resp.AsmText = string(b)
		}
	}
	if req.WantMap {
		if b, err := readRegularFile(outMap, maxAuxArtifact); err == nil {
			resp.MapText = string(b)
		}
	}

	// Exit statuses and diagnostic text cannot establish that a failure
	// is deterministic. Cache only successful, complete artifact sets.
	var metaBytes []byte
	if (!req.WantMap || resp.MapText != "") && (!req.WantAsm || resp.AsmText != "") {
		metaBytes = s.cache.Put(buildID, jobDir, req, s.sdkHash, bindigest, srcSummary, resp, zxSize, compileMS)
	}
	return resp, metaBytes
}

func (s *Service) emitAsm(ctx context.Context, spec sandboxSpec, req *Request, firstUnit string) bool {
	if req.Compiler == "llvm-mos" {
		args := []string{"-S", "-mcpu=mos65c02", "-I", "/sdk/include/llvm", "-I", "/sdk/include", "-I", "/work", req.Opt}
		for _, d := range req.Defines {
			args = append(args, "-D"+d)
		}
		args = append(args, "-o", "/work/output.s", firstUnit)
		_, code := s.sandbox.Run(ctx, spec, "/toolchain/bin/mos-common-clang", args)
		return code == 0
	} else {
		args := []string{"-t", "none", "--cpu", "65SC02", "-I", "/sdk/include", "-I", "/work"}
		if req.Opt != "-O0" {
			args = append(args, "-Oirs")
		}
		for _, d := range req.Defines {
			args = append(args, "-D", d)
		}
		args = append(args, "-o", "/work/output.s", firstUnit)
		_, code := s.sandbox.Run(ctx, spec, "/toolchain/bin/cc65", args)
		return code == 0
	}
}

type limitedBuffer struct {
	buf       bytes.Buffer
	max       int
	truncated bool
}

func (l *limitedBuffer) Write(p []byte) (int, error) {
	rem := l.max - l.buf.Len()
	if rem > 0 {
		if len(p) > rem {
			l.buf.Write(p[:rem])
			l.truncated = true
		} else {
			l.buf.Write(p)
		}
	} else {
		l.truncated = true
	}
	return len(p), nil
}

func (l *limitedBuffer) String() string {
	if l.truncated {
		return l.buf.String() + "\n...[diagnostics truncated]\n"
	}
	return l.buf.String()
}

func (s *Service) maybePublishShared(req *Request, resp *Response, metaBytes []byte) {
	if s.cfg.SharedRoot == "" || req.SharedDir == "" || resp.ExitCode != 0 || len(resp.Binary) == 0 {
		return
	}
	targetDir := filepath.Clean(filepath.Join(s.cfg.SharedRoot, filepath.FromSlash(req.SharedDir)))
	if targetDir != s.cfg.SharedRoot && !strings.HasPrefix(targetDir, s.cfg.SharedRoot+string(os.PathSeparator)) {
		return
	}
	if err := os.MkdirAll(targetDir, 0o755); err != nil {
		return
	}
	dest := filepath.Join(targetDir, req.Out)
	if err := writeFileAtomic(targetDir, dest, resp.Binary, 0o755); err != nil {
		return
	}
	// Write provenance sidecar from in-memory metaBytes (immune to concurrent cache eviction).
	if len(metaBytes) == 0 {
		metaBytes, _ = os.ReadFile(filepath.Join(s.cfg.CacheDir, resp.BuildID, "meta.json"))
	}
	if len(metaBytes) > 0 {
		_ = writeFileAtomic(targetDir, dest+".a2meta.json", metaBytes, 0o644)
	}
	rel, _ := filepath.Rel(s.cfg.SharedRoot, dest)
	resp.Meta["shared_path"] = filepath.ToSlash(rel)
}

func writeFileAtomic(dir, dest string, data []byte, mode os.FileMode) error {
	f, err := os.CreateTemp(dir, ".a2cc-pub-*")
	if err != nil {
		return err
	}
	tmp := f.Name()
	if _, err := f.Write(data); err != nil {
		_ = f.Close()
		_ = os.Remove(tmp)
		return err
	}
	if err := f.Chmod(mode); err != nil {
		_ = f.Close()
		_ = os.Remove(tmp)
		return err
	}
	if err := f.Close(); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	if err := os.Rename(tmp, dest); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return nil
}

// HandleStream processes one A2CC v1 request/response exchange on any transport.
func (s *Service) HandleStream(ctx context.Context, r io.Reader, w io.Writer) error {
	return s.handleStreamConn(ctx, r, w, nil)
}

func (s *Service) handleStreamConn(ctx context.Context, r io.Reader, w io.Writer, conn net.Conn) error {
	if conn != nil {
		_ = conn.SetReadDeadline(time.Now().Add(s.cfg.ReadTimeout))
	}
	// Pre-decode admission: meta validation plus queue reservation happen
	// before any source payload is buffered. errResp is already counted.
	req, slot, errResp := s.readAdmittedRequest(r)
	if errResp != nil {
		if conn != nil {
			_ = conn.SetWriteDeadline(time.Now().Add(15 * time.Second))
		}
		return WriteResponse(w, errResp, false)
	}
	if conn != nil {
		// Clear read deadline now that the request has been completely received;
		// set a write deadline covering the bounded queue wait plus the compile
		// Timeout. The response is re-armed with its own interval after Build.
		_ = conn.SetReadDeadline(time.Time{})
		_ = conn.SetWriteDeadline(time.Now().Add(s.cfg.QueueTimeout + s.cfg.Timeout))
	}

	reqCtx, cancel := context.WithCancel(ctx)
	defer cancel()
	stopWatch := func() {}
	if conn != nil {
		stopWatch = watchPeerDisconnect(conn, cancel)
	}
	resp := s.build(reqCtx, req, slot)
	stopWatch()
	if conn != nil {
		// Build may have consumed the whole initial window (bounded queue wait +
		// full compile). Re-arm a fresh bounded interval so a result that lands
		// near the boundary still has time to be written.
		_ = conn.SetWriteDeadline(time.Now().Add(responseWriteTimeout))
	}
	if reqCtx.Err() != nil && resp.ExitCode == 124 {
		// Peer already aborted or server shutting down; best-effort write if still open.
		_ = WriteResponse(w, resp, false)
		return nil
	}
	sendBin := resp.ExitCode == 0 && resp.Meta["shared_path"] == ""
	if !sendBin {
		resp.CompressUsed = CompressNone
	}
	return WriteResponse(w, resp, sendBin)
}

// Serve accepts TCP connections on l and serves A2CC v1 requests until ctx ends,
// enforcing bounded concurrent connections and waiting for in-flight jobs to
// release resources on shutdown.
func (s *Service) Serve(ctx context.Context, l net.Listener) error {
	go func() {
		<-ctx.Done()
		_ = l.Close()
		s.baseCancel()
	}()
	var connWG sync.WaitGroup
	defer func() {
		connWG.Wait()
		s.wg.Wait()
	}()
	for {
		c, err := l.Accept()
		if err != nil {
			if ctx.Err() != nil {
				return nil
			}
			return err
		}
		select {
		case s.connSem <- struct{}{}:
			s.activeConns.Add(1)
		default:
			// Connection limit saturated: send immediate protocol-valid busy response
			// using a bounded, tracked reject worker pool to prevent goroutine/FD exhaustion.
			s.busy.Add(1)
			select {
			case s.rejectSem <- struct{}{}:
				connWG.Add(1)
				go func(conn net.Conn) {
					defer connWG.Done()
					defer func() { <-s.rejectSem }()
					defer conn.Close()
					_ = conn.SetWriteDeadline(time.Now().Add(2 * time.Second))
					_ = WriteResponse(conn, &Response{
						ExitCode:    75,
						Diagnostics: "a2cc: server busy (connection limit reached); retry later\n",
						Meta: map[string]string{
							"error":     "busy",
							"max_conns": strconv.Itoa(s.maxConns),
						},
					}, false)
					if tc, ok := conn.(*net.TCPConn); ok {
						_ = tc.CloseWrite()
					}
				}(c)
			default:
				_ = c.Close()
			}
			continue
		}
		connWG.Add(1)
		go func(conn net.Conn) {
			defer connWG.Done()
			defer func() {
				s.activeConns.Add(-1)
				<-s.connSem
				_ = conn.Close()
			}()
			_ = s.handleStreamConn(ctx, conn, conn, conn)
			if tc, ok := conn.(*net.TCPConn); ok {
				_ = tc.CloseWrite()
			}
		}(c)
	}
}

// LoadBuildMeta loads provenance metadata for a cached build ID.
func LoadBuildMeta(cacheDir, buildID string) (*BuildMeta, error) {
	if !regexp.MustCompile(`^[0-9a-f]{8,64}$`).MatchString(buildID) {
		return nil, fmt.Errorf("invalid build id %q", buildID)
	}
	b, err := os.ReadFile(filepath.Join(cacheDir, buildID, "meta.json"))
	if err != nil {
		return nil, err
	}
	var m BuildMeta
	if err := json.Unmarshal(b, &m); err != nil {
		return nil, err
	}
	return &m, nil
}

// ListBuildMetas returns all cached builds sorted by creation time descending.
func ListBuildMetas(cacheDir string) ([]BuildMeta, error) {
	ents, err := os.ReadDir(cacheDir)
	if err != nil {
		if os.IsNotExist(err) {
			return nil, nil
		}
		return nil, err
	}
	var out []BuildMeta
	for _, e := range ents {
		if !e.IsDir() || strings.HasPrefix(e.Name(), ".") {
			continue
		}
		if m, err := LoadBuildMeta(cacheDir, e.Name()); err == nil {
			out = append(out, *m)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt > out[j].CreatedAt })
	return out, nil
}
