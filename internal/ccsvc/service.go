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
	"os/exec"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"

	"apple2-lab/internal/zx02"
)

// Config configures the Linux-hosted cross-compilation service.
type Config struct {
	Root       string        // apple2-lab worktree root (contains sdk/maux, toolchains/.install, build/sdk/maux)
	CacheDir   string        // persistent content-addressed build cache directory
	SharedRoot string        // optional root directory for shared-filesystem direct publish
	Timeout    time.Duration // per-job compile timeout (default 30s)
	MaxJobs    int           // max concurrent compilations (default 4)
}

// BuildMeta is the persistent provenance record stored at <cache>/<build_id>/meta.json.
type BuildMeta struct {
	BuildID         string       `json:"build_id"`
	ProtocolVersion int          `json:"protocol_version"`
	Compiler        string       `json:"compiler"`
	CompilerVersion string       `json:"compiler_version"`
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

// Stats tracks service-level request and cache counters.
type Stats struct {
	Requests  int64 `json:"requests"`
	CacheHits int64 `json:"cache_hits"`
	Compiles  int64 `json:"compiles"`
	Failures  int64 `json:"failures"`
	Rejected  int64 `json:"rejected"`
}

// Service executes validated cross-compilations using pinned cc65 and LLVM-MOS
// toolchains and caches artifacts by content hash.
type Service struct {
	cfg      Config
	sem      chan struct{}
	sdkHash  string
	verOnce  sync.Once
	llvmVer  string
	cc65Ver  string
	reqs     atomic.Int64
	hits     atomic.Int64
	compiles atomic.Int64
	fails    atomic.Int64
	rejected atomic.Int64
}

var (
	reFileName   = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_./-]{0,63}$`)
	reOutName    = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_.-]{0,14}$`)
	reDefine     = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]{0,47}(=[A-Za-z0-9_./+-]{0,64})?$`)
	reSharedDir  = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_./-]{0,63}$`)
	reInclude    = regexp.MustCompile(`(?m)^\s*#\s*include\s*["<]([^">]+)[">]`)
	allowedExts  = map[string]bool{".c": true, ".h": true, ".s": true, ".S": true, ".inc": true}
	allowedOpts  = map[string]bool{"": true, "-O0": true, "-O1": true, "-O2": true, "-O3": true, "-Os": true, "-Oz": true}
	allowedStds  = map[string]bool{"": true, "c89": true, "c99": true, "c11": true}
	allowedWarns = map[string]bool{"Wall": true, "Wextra": true, "Wno-unused-parameter": true}
)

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
	if err := os.MkdirAll(cfg.CacheDir, 0o755); err != nil {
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
	if cfg.MaxJobs <= 0 {
		cfg.MaxJobs = 4
	}
	sdkHash, err := computeSDKHash(cfg.Root)
	if err != nil {
		return nil, err
	}
	return &Service{
		cfg:     cfg,
		sem:     make(chan struct{}, cfg.MaxJobs),
		sdkHash: sdkHash,
	}, nil
}

func (s *Service) SDKHash() string { return s.sdkHash }

func (s *Service) Stats() Stats {
	return Stats{
		Requests:  s.reqs.Load(),
		CacheHits: s.hits.Load(),
		Compiles:  s.compiles.Load(),
		Failures:  s.fails.Load(),
		Rejected:  s.rejected.Load(),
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

func (s *Service) compilerVersion(compiler string) string {
	s.verOnce.Do(func() {
		llvmBin := filepath.Join(s.cfg.Root, "toolchains", ".install", "llvm-mos-repaired", "bin", "mos-common-clang")
		if out, err := exec.Command(llvmBin, "--version").CombinedOutput(); err == nil {
			s.llvmVer = strings.TrimSpace(strings.Split(string(out), "\n")[0])
		}
		cc65Bin := filepath.Join(s.cfg.Root, "toolchains", ".install", "cc65", "bin", "cl65")
		if out, err := exec.Command(cc65Bin, "--version").CombinedOutput(); err == nil {
			s.cc65Ver = strings.TrimSpace(strings.Split(string(out), "\n")[0])
		}
	})
	if compiler == "cc65" {
		if s.cc65Ver != "" {
			return s.cc65Ver
		}
		return "cc65-unknown"
	}
	if s.llvmVer != "" {
		return s.llvmVer
	}
	return "llvm-mos-unknown"
}

// ValidateRequest normalizes defaults and enforces the security allowlist.
func ValidateRequest(req *Request) error {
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

func (s *Service) computeBuildID(req *Request) (string, []SourceFile) {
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
		Proto      string       `json:"proto"`
		Compiler   string       `json:"compiler"`
		CompVer    string       `json:"comp_ver"`
		SDKHash    string       `json:"sdk_hash"`
		CPU        string       `json:"cpu"`
		ABI        string       `json:"abi"`
		Opt        string       `json:"opt"`
		Std        string       `json:"std"`
		NoStdio    bool         `json:"nostdio"`
		Warnings   []string     `json:"warnings"`
		Defines    []string     `json:"defines"`
		WantAsm    bool         `json:"want_asm"`
		WantMap    bool         `json:"want_map"`
		Sources    []SourceFile `json:"sources"`
	}{
		Proto:    "a2cc-v1",
		Compiler: req.Compiler,
		CompVer:  s.compilerVersion(req.Compiler),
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
	b, _ := json.Marshal(key)
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])[:16], files
}

// Build validates, checks cache, compiles if needed, and returns a Response.
func (s *Service) Build(ctx context.Context, req *Request) *Response {
	s.reqs.Add(1)
	if err := ValidateRequest(req); err != nil {
		s.rejected.Add(1)
		return &Response{
			ExitCode:    2,
			Diagnostics: "a2cc: rejected: " + err.Error() + "\n",
			Meta:        map[string]string{"error": "rejected"},
		}
	}

	buildID, srcSummary := s.computeBuildID(req)
	cacheEntry := filepath.Join(s.cfg.CacheDir, buildID)

	// Check content-addressed cache first.
	if resp, ok := s.loadFromCache(cacheEntry, req); ok {
		s.hits.Add(1)
		s.maybePublishShared(req, resp)
		return resp
	}

	// Acquire compile worker slot.
	select {
	case s.sem <- struct{}{}:
		defer func() { <-s.sem }()
	case <-ctx.Done():
		s.fails.Add(1)
		return &Response{
			ExitCode:    124,
			BuildID:     buildID,
			Diagnostics: "a2cc: request cancelled while waiting for worker\n",
			Meta:        map[string]string{},
		}
	}

	// Re-check cache after acquiring worker (coalesces duplicate concurrent builds).
	if resp, ok := s.loadFromCache(cacheEntry, req); ok {
		s.hits.Add(1)
		s.maybePublishShared(req, resp)
		return resp
	}

	s.compiles.Add(1)
	resp := s.compile(ctx, req, buildID, srcSummary, cacheEntry)
	if resp.ExitCode != 0 {
		s.fails.Add(1)
	} else {
		s.maybePublishShared(req, resp)
	}
	return resp
}

func (s *Service) loadFromCache(entryDir string, req *Request) (*Response, bool) {
	metaBytes, err := os.ReadFile(filepath.Join(entryDir, "meta.json"))
	if err != nil {
		return nil, false
	}
	var meta BuildMeta
	if err := json.Unmarshal(metaBytes, &meta); err != nil {
		return nil, false
	}
	diagBytes, _ := os.ReadFile(filepath.Join(entryDir, "diag.txt"))
	resp := &Response{
		ExitCode:    byte(meta.ExitCode),
		CacheHit:    true,
		BuildID:     meta.BuildID,
		Diagnostics: string(diagBytes),
		Meta: map[string]string{
			"compiler":     meta.Compiler,
			"compiler_ver": meta.CompilerVersion,
			"sdk_hash":     meta.SDKHash,
			"compile_ms":   strconv.FormatInt(meta.CompileMS, 10),
			"cache":        "hit",
		},
	}
	if meta.ExitCode == 0 {
		binBytes, err := os.ReadFile(filepath.Join(entryDir, "output.bin"))
		if err != nil {
			return nil, false
		}
		resp.Binary = binBytes
		resp.RawSize = uint32(len(binBytes))
		resp.CRC32 = crc32.ChecksumIEEE(binBytes)
		resp.SHA256 = sha256.Sum256(binBytes)
		if req.Compress == "zx02" {
			resp.CompressUsed = CompressZX024K
		}
		if req.WantMap {
			if b, err := os.ReadFile(filepath.Join(entryDir, "output.map")); err == nil {
				resp.MapText = string(b)
			}
		}
		if req.WantAsm {
			if b, err := os.ReadFile(filepath.Join(entryDir, "output.s")); err == nil {
				resp.AsmText = string(b)
			}
		}
	}
	return resp, true
}

func (s *Service) compile(ctx context.Context, req *Request, buildID string, srcSummary []SourceFile, cacheEntry string) *Response {
	jobDir, err := os.MkdirTemp("", "a2cc-job-*")
	if err != nil {
		return &Response{ExitCode: 1, BuildID: buildID, Diagnostics: "a2cc: mktemp failed\n", Meta: map[string]string{}}
	}
	defer os.RemoveAll(jobDir)

	var compileUnits []string
	for _, f := range req.Files {
		dst := filepath.Join(jobDir, filepath.FromSlash(f.Name))
		if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
			return &Response{ExitCode: 1, BuildID: buildID, Diagnostics: "a2cc: mkdir failed\n", Meta: map[string]string{}}
		}
		if err := os.WriteFile(dst, f.Content, 0o600); err != nil {
			return &Response{ExitCode: 1, BuildID: buildID, Diagnostics: "a2cc: write source failed\n", Meta: map[string]string{}}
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
	outDbg := filepath.Join(jobDir, "output.dbg")
	outAsm := filepath.Join(jobDir, "output.s")
	sdkDir := filepath.Join(s.cfg.Root, "sdk", "maux")
	libDir := filepath.Join(s.cfg.Root, "build", "sdk", "maux")

	var cmdPath string
	var args []string
	var env []string

	if req.Compiler == "llvm-mos" {
		llvmBinDir := filepath.Join(s.cfg.Root, "toolchains", ".install", "llvm-mos-repaired", "bin")
		cmdPath = filepath.Join(llvmBinDir, "mos-common-clang")
		undef := "--undefined=__do_init_stack,--undefined=__do_zero_bss,--undefined=__do_copy_zp_data,--undefined=fopen"
		if req.NoStdio {
			undef = "--undefined=__do_init_stack,--undefined=__do_zero_bss,--undefined=__do_copy_zp_data"
		}
		args = append(args,
			"-T", filepath.Join(sdkDir, "llvm-mos", "link.ld"),
			"-Wl,"+undef,
			"-Wl,--gc-sections",
			"-Wl,-Map="+outMap,
			filepath.Join(libDir, "crt0.o"),
			"-mcpu=mos65c02",
			"-I", filepath.Join(sdkDir, "include", "llvm"),
			"-I", filepath.Join(sdkDir, "include"),
			"-I", jobDir,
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
		args = append(args, "-o", outBin)
		args = append(args, compileUnits...)
		args = append(args,
			filepath.Join(libDir, "libmaux.a"),
			"-linit-stack", "-lzero-bss", "-lcopy-zp-data", "-lexit-custom",
		)
		env = []string{
			"PATH=" + llvmBinDir + ":/usr/bin:/bin",
			"HOME=" + jobDir,
			"TMPDIR=" + jobDir,
		}
	} else {
		cc65Root := filepath.Join(s.cfg.Root, "toolchains", ".install", "cc65")
		cc65BinDir := filepath.Join(cc65Root, "bin")
		cmdPath = filepath.Join(cc65BinDir, "cl65")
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
			"-C", filepath.Join(sdkDir, "cc65", "maux.cfg"),
			"-I", filepath.Join(sdkDir, "include"),
			"-I", jobDir,
			"-g",
			"-Wl", "--dbgfile,"+outDbg,
			"-m", outMap,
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
		args = append(args, "-o", outBin)
		args = append(args, compileUnits...)
		args = append(args, filepath.Join(libDir, "maux.lib"))
		env = []string{
			"PATH=" + cc65BinDir + ":/usr/bin:/bin",
			"CC65_HOME=" + cc65Root,
			"HOME=" + jobDir,
			"TMPDIR=" + jobDir,
		}
	}

	diagOut, exitCode := runBounded(tctx, jobDir, env, cmdPath, args)
	// Sanitize ephemeral jobDir paths from compiler diagnostics.
	diagOut = strings.ReplaceAll(diagOut, jobDir+"/", "")
	diagOut = strings.ReplaceAll(diagOut, jobDir, ".")
	compileMS := time.Since(t0).Milliseconds()

	resp := &Response{
		ExitCode:    byte(exitCode),
		CacheHit:    false,
		BuildID:     buildID,
		Diagnostics: diagOut,
		Meta: map[string]string{
			"compiler":     req.Compiler,
			"compiler_ver": s.compilerVersion(req.Compiler),
			"sdk_hash":     s.sdkHash,
			"compile_ms":   strconv.FormatInt(compileMS, 10),
			"cache":        "miss",
		},
	}

	var binBytes []byte
	var zxSize int
	if exitCode == 0 {
		var err error
		binBytes, err = os.ReadFile(outBin)
		if err != nil {
			resp.ExitCode = 1
			resp.Diagnostics += "a2cc: compiler exited 0 but output binary is missing\n"
			return resp
		}
		if len(binBytes) == 0 || len(binBytes) > MaxBinBytes {
			resp.ExitCode = 1
			resp.Diagnostics += fmt.Sprintf("a2cc: output binary size %d exceeds maux limit %d B\n", len(binBytes), MaxBinBytes)
			return resp
		}
		resp.Binary = binBytes
		resp.RawSize = uint32(len(binBytes))
		resp.CRC32 = crc32.ChecksumIEEE(binBytes)
		resp.SHA256 = sha256.Sum256(binBytes)
		if req.Compress == "zx02" {
			resp.CompressUsed = CompressZX024K
		}
		for off := 0; off < len(binBytes); off += zx02.BlockSize {
			end := min(off+zx02.BlockSize, len(binBytes))
			blk := zx02.EncodeBlock(binBytes[off:end])
			zxSize += len(zx02.MarshalBlock(blk))
		}
		if req.WantAsm {
			s.emitAsm(tctx, jobDir, env, req, compileUnits[0], outAsm)
			if b, err := os.ReadFile(outAsm); err == nil {
				resp.AsmText = string(b)
			}
		}
		if req.WantMap {
			if b, err := os.ReadFile(outMap); err == nil {
				resp.MapText = string(b)
			}
		}
	}

	// Persist build provenance & artifacts into content-addressed cache atomically.
	s.storeCache(cacheEntry, jobDir, req, buildID, srcSummary, resp, zxSize, compileMS)
	return resp
}

func (s *Service) emitAsm(ctx context.Context, jobDir string, env []string, req *Request, firstUnit, outAsm string) {
	sdkDir := filepath.Join(s.cfg.Root, "sdk", "maux")
	if req.Compiler == "llvm-mos" {
		bin := filepath.Join(s.cfg.Root, "toolchains", ".install", "llvm-mos-repaired", "bin", "mos-common-clang")
		args := []string{"-S", "-mcpu=mos65c02", "-I", filepath.Join(sdkDir, "include", "llvm"), "-I", filepath.Join(sdkDir, "include"), "-I", jobDir, req.Opt}
		for _, d := range req.Defines {
			args = append(args, "-D"+d)
		}
		args = append(args, "-o", outAsm, firstUnit)
		runBounded(ctx, jobDir, env, bin, args)
	} else {
		bin := filepath.Join(s.cfg.Root, "toolchains", ".install", "cc65", "bin", "cc65")
		args := []string{"-t", "none", "--cpu", "65SC02", "-I", filepath.Join(sdkDir, "include"), "-I", jobDir}
		if req.Opt != "-O0" {
			args = append(args, "-Oirs")
		}
		for _, d := range req.Defines {
			args = append(args, "-D", d)
		}
		args = append(args, "-o", outAsm, firstUnit)
		runBounded(ctx, jobDir, env, bin, args)
	}
}

func runBounded(ctx context.Context, dir string, env []string, bin string, args []string) (string, int) {
	cmd := exec.CommandContext(ctx, bin, args...)
	cmd.Dir = dir
	cmd.Env = env
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	var out limitedBuffer
	out.max = MaxDiagBytes * 2
	cmd.Stdout = &out
	cmd.Stderr = &out
	if err := cmd.Start(); err != nil {
		return fmt.Sprintf("a2cc: exec %s: %v\n", filepath.Base(bin), err), 127
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()
	select {
	case err := <-done:
		if err == nil {
			return out.String(), 0
		}
		var ee *exec.ExitError
		if errors.As(err, &ee) {
			return out.String(), ee.ExitCode()
		}
		return out.String() + "\n" + err.Error() + "\n", 1
	case <-ctx.Done():
		_ = syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL)
		<-done
		return out.String() + "\na2cc: compile timed out\n", 124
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

func (s *Service) storeCache(cacheEntry, jobDir string, req *Request, buildID string, srcSummary []SourceFile, resp *Response, zxSize int, compileMS int64) {
	tmpDir, err := os.MkdirTemp(s.cfg.CacheDir, ".tmp-"+buildID+"-*")
	if err != nil {
		return
	}
	defer os.RemoveAll(tmpDir)

	meta := BuildMeta{
		BuildID:         buildID,
		ProtocolVersion: ProtoVersion,
		Compiler:        req.Compiler,
		CompilerVersion: s.compilerVersion(req.Compiler),
		SDKHash:         s.sdkHash,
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

	_ = os.WriteFile(filepath.Join(tmpDir, "diag.txt"), []byte(resp.Diagnostics), 0o644)
	if resp.ExitCode == 0 && len(resp.Binary) > 0 {
		_ = os.WriteFile(filepath.Join(tmpDir, "output.bin"), resp.Binary, 0o644)
		for _, pair := range [][2]string{
			{"output.bin.elf", "symbol"},
			{"output.dbg", "symbol"},
			{"output.map", "map"},
			{"output.s", "asm"},
		} {
			src := filepath.Join(jobDir, pair[0])
			if b, err := os.ReadFile(src); err == nil {
				_ = os.WriteFile(filepath.Join(tmpDir, pair[0]), b, 0o644)
				switch pair[1] {
				case "symbol":
					meta.SymbolFile = pair[0]
				case "map":
					meta.MapFile = pair[0]
				case "asm":
					meta.AsmFile = pair[0]
				}
			}
		}
	}
	mb, _ := json.MarshalIndent(meta, "", "  ")
	_ = os.WriteFile(filepath.Join(tmpDir, "meta.json"), append(mb, '\n'), 0o644)
	if err := os.Rename(tmpDir, cacheEntry); err != nil {
		// Another worker populated cacheEntry concurrently; ignore.
	}
}

func (s *Service) maybePublishShared(req *Request, resp *Response) {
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
	tmp := dest + ".tmp." + resp.BuildID
	if err := os.WriteFile(tmp, resp.Binary, 0o755); err != nil {
		return
	}
	if err := os.Rename(tmp, dest); err != nil {
		_ = os.Remove(tmp)
		return
	}
	// Write provenance sidecar for host/profiling inspection.
	if metaBytes, err := os.ReadFile(filepath.Join(s.cfg.CacheDir, resp.BuildID, "meta.json")); err == nil {
		_ = os.WriteFile(dest+".a2meta.json", metaBytes, 0o644)
	}
	rel, _ := filepath.Rel(s.cfg.SharedRoot, dest)
	resp.Meta["shared_path"] = filepath.ToSlash(rel)
}

// HandleStream processes one A2CC v1 request/response exchange on any transport.
func (s *Service) HandleStream(ctx context.Context, r io.Reader, w io.Writer) error {
	req, err := ReadRequest(r)
	if err != nil {
		s.rejected.Add(1)
		resp := &Response{
			ExitCode:    2,
			Diagnostics: "a2cc: protocol error: " + err.Error() + "\n",
			Meta:        map[string]string{"error": "protocol"},
		}
		return WriteResponse(w, resp, false)
	}
	resp := s.Build(ctx, req)
	sendBin := resp.ExitCode == 0 && resp.Meta["shared_path"] == ""
	if !sendBin {
		resp.CompressUsed = CompressNone
	}
	return WriteResponse(w, resp, sendBin)
}

// Serve accepts TCP connections on l and serves A2CC v1 requests until ctx ends.
func (s *Service) Serve(ctx context.Context, l net.Listener) error {
	go func() {
		<-ctx.Done()
		_ = l.Close()
	}()
	for {
		c, err := l.Accept()
		if err != nil {
			if ctx.Err() != nil {
				return nil
			}
			return err
		}
		go func(conn net.Conn) {
			defer conn.Close()
			_ = conn.SetDeadline(time.Now().Add(s.cfg.Timeout + 90*time.Second))
			_ = s.HandleStream(ctx, conn, conn)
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
