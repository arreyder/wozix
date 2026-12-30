package ccsvc

import (
	"bytes"
	"context"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// A2-1580: the LLVM path links libmaux.a and the cc65 path links
// /sdk/lib/maux.lib.  Checking only libmaux.a let a fresh worktree that had
// built the LLVM half (the image build does) fail inside the sandbox with a
// bare `ld65: Error: Input file '/sdk/lib/maux.lib' not found` instead of
// saying what to build.  `make maux-sdk` builds both.
func sdkLibsMissing(root string) []string {
	var missing []string
	for _, name := range []string{"libmaux.a", "maux.lib"} {
		if _, err := os.Stat(filepath.Join(root, "build", "sdk", "maux", name)); err != nil {
			missing = append(missing, name)
		}
	}
	return missing
}

func testRoot(t *testing.T) string {
	t.Helper()
	root, err := filepath.Abs(filepath.Join("..", ".."))
	if err != nil {
		t.Fatal(err)
	}
	if missing := sdkLibsMissing(root); len(missing) > 0 {
		t.Skipf("maux SDK not built yet (missing build/sdk/maux/%s; run make maux-sdk)",
			strings.Join(missing, ", "))
	}
	return root
}

// TestSDKLibsMissing pins the guard's detection and the exact names it names.
func TestSDKLibsMissing(t *testing.T) {
	root := t.TempDir()
	if missing := sdkLibsMissing(root); len(missing) != 2 ||
		missing[0] != "libmaux.a" || missing[1] != "maux.lib" {
		t.Fatalf("empty root: got %v, want [libmaux.a maux.lib]", missing)
	}
	dir := filepath.Join(root, "build", "sdk", "maux")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "libmaux.a"), []byte("x"), 0o644); err != nil {
		t.Fatal(err)
	}
	if missing := sdkLibsMissing(root); len(missing) != 1 || missing[0] != "maux.lib" {
		t.Fatalf("libmaux.a only: got %v, want [maux.lib]", missing)
	}
	if err := os.WriteFile(filepath.Join(dir, "maux.lib"), []byte("x"), 0o644); err != nil {
		t.Fatal(err)
	}
	if missing := sdkLibsMissing(root); len(missing) != 0 {
		t.Fatalf("both libs: got %v, want none", missing)
	}
}

const helloSrc = `#include <stdio.h>
int main(void) {
    printf("Hello, world!\n");
    return 0;
}
`

// The SDK uses minimal stdio unless file stdio is actually referenced.
func TestLLVMStdioLinkRecipe(t *testing.T) {
	root := testRoot(t)
	svc, err := New(Config{Root: root, CacheDir: t.TempDir(), Timeout: 30 * time.Second})
	if err != nil {
		t.Fatal(err)
	}
	defer svc.Close()
	cases := []struct {
		name, source       string
		noStdio, wantFopen bool
	}{
		{"printf", `#include <stdio.h>
int main(void) { return printf("hello %d\n", 42) < 0; }`, false, false},
		{"file", `#include <stdio.h>
FILE *(*volatile open_file)(const char *, const char *) = fopen;
int main(void) { FILE *f = open_file("x", "r"); if (!f) return 1; return fclose(f); }`, false, true},
		{"nostdio", `#include <unistd.h>
int main(void) { return write(1, "hello\n", 6) != 6; }`, true, false},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			r := svc.Build(context.Background(), &Request{Compiler: "llvm-mos", Opt: "-Os", Out: "test", Compress: "none", NoStdio: tc.noStdio, WantMap: true, Files: []SourceFile{{Name: "test.c", Content: []byte(tc.source)}}})
			if r.ExitCode != 0 {
				t.Fatalf("compile failed: %s", r.Diagnostics)
			}
			hasFopen := false
			for _, line := range strings.Split(r.MapText, "\n") {
				fields := strings.Fields(line)
				if len(fields) > 0 && fields[len(fields)-1] == "fopen" {
					hasFopen = true
				}
			}
			if hasFopen != tc.wantFopen {
				t.Fatalf("fopen in map = %v, want %v", hasFopen, tc.wantFopen)
			}
		})
	}
}

func TestCompileLLVMAndCC65AndCache(t *testing.T) {
	root := testRoot(t)
	cacheDir := t.TempDir()
	svc, err := New(Config{Root: root, CacheDir: cacheDir, Timeout: 30 * time.Second})
	if err != nil {
		t.Fatal(err)
	}

	for _, compiler := range []string{"llvm-mos", "cc65"} {
		t.Run(compiler, func(t *testing.T) {
			req := &Request{
				Compiler: compiler,
				Opt:      "-O2",
				Out:      "hello",
				Compress: "zx02",
				WantMap:  true,
				WantAsm:  true,
				Files:    []SourceFile{{Name: "hello.c", Content: []byte(helloSrc)}},
			}
			// Round-trip over the A2CC v1 binary wire format.
			var reqBuf, respBuf bytes.Buffer
			if err := WriteRequest(&reqBuf, req); err != nil {
				t.Fatal(err)
			}
			if err := svc.HandleStream(context.Background(), &reqBuf, &respBuf); err != nil {
				t.Fatal(err)
			}
			resp, err := ReadResponse(&respBuf)
			if err != nil {
				t.Fatal(err)
			}
			if resp.ExitCode != 0 {
				t.Fatalf("compile failed (exit %d): %s", resp.ExitCode, resp.Diagnostics)
			}
			if resp.CacheHit {
				t.Fatalf("expected cache miss on first build")
			}
			if strings.Contains(resp.Meta["compiler_ver"], " (/") {
				t.Fatalf("compiler version included its host build path: %s", resp.Meta["compiler_ver"])
			}
			if resp.CompressUsed != CompressZX024K {
				t.Fatalf("expected zx02-4k compression")
			}
			if len(resp.Binary) < 1000 || resp.WireBytes >= len(resp.Binary) {
				t.Fatalf("unexpected binary/wire sizes: raw=%d wire=%d", len(resp.Binary), resp.WireBytes)
			}
			if resp.MapText == "" || resp.AsmText == "" {
				t.Fatalf("expected non-empty map (%d B) and asm (%d B)", len(resp.MapText), len(resp.AsmText))
			}
			t.Logf("%s: build_id=%s raw=%d B wire=%d B (%.1f%%) map=%d B asm=%d B",
				compiler, resp.BuildID, len(resp.Binary), resp.WireBytes,
				100*float64(resp.WireBytes)/float64(len(resp.Binary)), len(resp.MapText), len(resp.AsmText))

			// Second identical request must be an exact cache hit with same BuildID.
			reqBuf.Reset()
			respBuf.Reset()
			if err := WriteRequest(&reqBuf, req); err != nil {
				t.Fatal(err)
			}
			if err := svc.HandleStream(context.Background(), &reqBuf, &respBuf); err != nil {
				t.Fatal(err)
			}
			resp2, err := ReadResponse(&respBuf)
			if err != nil {
				t.Fatal(err)
			}
			if !resp2.CacheHit || resp2.BuildID != resp.BuildID {
				t.Fatalf("expected cache hit with build_id %s, got hit=%v id=%s", resp.BuildID, resp2.CacheHit, resp2.BuildID)
			}
			if !bytes.Equal(resp2.Binary, resp.Binary) {
				t.Fatalf("cached binary differs from initial build")
			}
			// Verify persistent metadata & symbol files in cache.
			meta, err := LoadBuildMeta(cacheDir, resp.BuildID)
			if err != nil {
				t.Fatalf("LoadBuildMeta: %v", err)
			}
			if meta.SymbolFile == "" {
				t.Fatalf("expected symbol file recorded in meta.json")
			}
		})
	}
}

func TestMultiFileAndDiagnostics(t *testing.T) {
	root := testRoot(t)
	svc, err := New(Config{Root: root, CacheDir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}

	// 1. Multi-file + local header succeeds.
	okReq := &Request{
		Compiler: "llvm-mos",
		Opt:      "-Os",
		Out:      "multi",
		Files: []SourceFile{
			{Name: "main.c", Content: []byte("#include <stdio.h>\n#include \"add.h\"\nint main(void){printf(\"%d\\n\", add(20,22)); return 0;}\n")},
			{Name: "add.h", Content: []byte("int add(int a, int b);\n")},
			{Name: "add.c", Content: []byte("#include \"add.h\"\nint add(int a, int b){return a+b;}\n")},
		},
	}
	resp := svc.Build(context.Background(), okReq)
	if resp.ExitCode != 0 {
		t.Fatalf("multi-file build failed: %s", resp.Diagnostics)
	}

	// 2. Syntax error returns nonzero exit + diagnostics + no binary.
	badReq := &Request{
		Compiler: "llvm-mos",
		Out:      "broken",
		Files:    []SourceFile{{Name: "broken.c", Content: []byte("int main(void) { return undeclared_var }\n")}},
	}
	badResp := svc.Build(context.Background(), badReq)
	if badResp.ExitCode == 0 {
		t.Fatalf("expected nonzero exit for broken.c")
	}
	if len(badResp.Binary) != 0 {
		t.Fatalf("expected empty binary on compile failure")
	}
	if !strings.Contains(badResp.Diagnostics, "broken.c") {
		t.Fatalf("expected filename in diagnostics, got: %q", badResp.Diagnostics)
	}
	if badResp.Meta["error"] != "compiler" {
		t.Fatalf("expected compiler diagnostics, got: %+v", badResp.Meta)
	}
	assertNoCachedFailure(t, svc, badResp)
	repeat := svc.Build(context.Background(), badReq)
	if repeat.ExitCode == 0 || repeat.BuildID != badResp.BuildID || repeat.CacheHit {
		t.Fatalf("repeated compiler error should be rebuilt: %+v", repeat)
	}
}

func assertNoCachedFailure(t *testing.T, svc *Service, resp *Response) {
	t.Helper()
	if resp.CacheHit {
		t.Fatal("failed response was served from cache")
	}
	if _, err := os.Stat(filepath.Join(svc.cfg.CacheDir, resp.BuildID)); !os.IsNotExist(err) {
		t.Fatalf("failed response left a cache entry: %v", err)
	}
}

func TestSecurityRejection(t *testing.T) {
	root := testRoot(t)
	svc, err := New(Config{Root: root, CacheDir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}

	attacks := []struct {
		name string
		req  Request
	}{
		{"path_traversal_file", Request{
			Compiler: "llvm-mos", Out: "x",
			Files: []SourceFile{{Name: "../../etc/passwd.c", Content: []byte("int main(){return 0;}\n")}},
		}},
		{"abs_include", Request{
			Compiler: "llvm-mos", Out: "x",
			Files: []SourceFile{{Name: "a.c", Content: []byte("#include \"/etc/passwd\"\nint main(){return 0;}\n")}},
		}},
		{"parent_include", Request{
			Compiler: "llvm-mos", Out: "x",
			Files: []SourceFile{{Name: "a.c", Content: []byte("#include \"../../secret.h\"\nint main(){return 0;}\n")}},
		}},
		{"bad_compiler", Request{
			Compiler: "/bin/sh", Out: "x",
			Files: []SourceFile{{Name: "a.c", Content: []byte("int main(){return 0;}\n")}},
		}},
		{"bad_opt_injection", Request{
			Compiler: "llvm-mos", Opt: "-O2;id", Out: "x",
			Files: []SourceFile{{Name: "a.c", Content: []byte("int main(){return 0;}\n")}},
		}},
		{"bad_define", Request{
			Compiler: "llvm-mos", Out: "x", Defines: []string{"FOO=1 -Wl,--evil"},
			Files: []SourceFile{{Name: "a.c", Content: []byte("int main(){return 0;}\n")}},
		}},
		{"unknown_flag", Request{
			Compiler: "llvm-mos", Out: "x", RawFlags: []string{"-specs=/etc/passwd"},
			Files: []SourceFile{{Name: "a.c", Content: []byte("int main(){return 0;}\n")}},
		}},
		{"bad_out_path", Request{
			Compiler: "llvm-mos", Out: "../pwn",
			Files: []SourceFile{{Name: "a.c", Content: []byte("int main(){return 0;}\n")}},
		}},
		{"disallowed_ext", Request{
			Compiler: "llvm-mos", Out: "x",
			Files: []SourceFile{{Name: "a.sh", Content: []byte("#!/bin/sh\nid\n")}},
		}},
	}

	for _, tc := range attacks {
		t.Run(tc.name, func(t *testing.T) {
			r := svc.Build(context.Background(), &tc.req)
			if r.ExitCode == 0 {
				t.Fatalf("security case %s unexpectedly succeeded", tc.name)
			}
			if !strings.Contains(r.Diagnostics, "rejected") {
				t.Fatalf("expected rejection diagnostic, got %q", r.Diagnostics)
			}
		})
	}
	if svc.Stats().Compiles != 0 {
		t.Fatalf("rejected requests should never invoke compiler (compiles=%d)", svc.Stats().Compiles)
	}
}

func TestSharedFilesystemAndTCP(t *testing.T) {
	root := testRoot(t)
	sharedRoot := t.TempDir()
	svc, err := New(Config{Root: root, CacheDir: t.TempDir(), SharedRoot: sharedRoot})
	if err != nil {
		t.Fatal(err)
	}

	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go svc.Serve(ctx, l)

	conn, err := net.Dial("tcp4", l.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()

	req := &Request{
		Compiler:  "cc65",
		Opt:       "-O2",
		Out:       "hello",
		SharedDir: "proj",
		Files:     []SourceFile{{Name: "hello.c", Content: []byte(helloSrc)}},
	}
	if err := WriteRequest(conn, req); err != nil {
		t.Fatal(err)
	}
	_ = conn.(*net.TCPConn).CloseWrite()

	resp, err := ReadResponse(conn)
	if err != nil {
		t.Fatal(err)
	}
	if resp.ExitCode != 0 {
		t.Fatalf("shared TCP build failed: %s", resp.Diagnostics)
	}
	if resp.Meta["shared_path"] != "proj/hello" {
		t.Fatalf("expected shared_path=proj/hello, got %q", resp.Meta["shared_path"])
	}
	if resp.WireBytes != 0 {
		t.Fatalf("expected 0 wire binary bytes in shared publish mode, got %d", resp.WireBytes)
	}
	if st, err := os.Stat(filepath.Join(sharedRoot, "proj", "hello")); err != nil || st.Size() != int64(resp.RawSize) {
		t.Fatalf("shared binary missing or size mismatch: err=%v", err)
	}
	if _, err := os.Stat(filepath.Join(sharedRoot, "proj", "hello.a2meta.json")); err != nil {
		t.Fatalf("shared metadata sidecar missing: %v", err)
	}
}
