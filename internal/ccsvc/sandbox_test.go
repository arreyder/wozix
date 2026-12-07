package ccsvc

import (
	"bytes"
	"context"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"
)

func TestSandboxFailClosed(t *testing.T) {
	root := testRoot(t)
	cases := []struct {
		name string
		lim  SandboxLimits
	}{
		{"missing_bwrap", SandboxLimits{BwrapPath: "/nonexistent/bwrap"}},
		{"missing_prlimit", SandboxLimits{PrlimitPath: "/nonexistent/prlimit"}},
		{"broken_bwrap_probe", SandboxLimits{BwrapPath: "/bin/false"}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			svc, err := New(Config{
				Root:     root,
				CacheDir: t.TempDir(),
				Sandbox:  tc.lim,
			})
			if err == nil || svc != nil {
				t.Fatalf("expected fail-closed error for %s, got svc=%v err=%v", tc.name, svc, err)
			}
			if !strings.Contains(err.Error(), "fail-closed") {
				t.Fatalf("expected fail-closed message, got: %v", err)
			}
		})
	}
}

func TestSandboxCacheRecoversFromMissingMount(t *testing.T) {
	root := testRoot(t)
	for _, warm := range []bool{true, false} {
		name := "before_version_probe"
		if warm {
			name = "after_version_probe"
		}
		t.Run(name, func(t *testing.T) {
			scratch := t.TempDir()
			toolchain := filepath.Join("toolchains", ".install", "cc65")
			mount := filepath.Join(scratch, toolchain)
			for _, path := range []string{filepath.Dir(mount), filepath.Join(scratch, "build")} {
				if err := os.MkdirAll(path, 0o700); err != nil {
					t.Fatal(err)
				}
			}
			for _, item := range []string{"sdk", "build/sdk", toolchain} {
				if err := os.Symlink(filepath.Join(root, item), filepath.Join(scratch, item)); err != nil {
					t.Fatal(err)
				}
			}
			svc, err := New(Config{Root: scratch})
			if err != nil {
				t.Fatal(err)
			}
			ctx := context.Background()
			build := func(src string) *Response {
				return svc.Build(ctx, &Request{Compiler: "cc65", Out: "hello",
					Files: []SourceFile{{Name: "hello.c", Content: []byte(src)}}})
			}
			if warm {
				if r := build("int main(void) { return 0; }"); r.ExitCode != 0 {
					t.Fatalf("warming compiler probe: %s", r.Diagnostics)
				}
			}
			if err := os.Remove(mount); err != nil {
				t.Fatal(err)
			}
			failed := build(helloSrc)
			if err := os.Symlink(filepath.Join(root, toolchain), mount); err != nil {
				t.Fatal(err)
			}
			recovered := build(helloSrc)
			if recovered.ExitCode != 0 || recovered.CacheHit || len(recovered.Binary) == 0 {
				t.Fatalf("restored mount must build the same request: exit=%d cache=%v: %s",
					recovered.ExitCode, recovered.CacheHit, recovered.Diagnostics)
			}
			// A missing toolchain mount must fail closed. On the cold path the
			// sandboxed version probe reports "sandbox"; once the probe is warm
			// (A2-429), the host-side compiler identity digest lstats the
			// toolchain first and reports "toolchain". Either is a fail-closed
			// exit-125 with no cache hit; assert the class, not one label.
			kind := failed.Meta["error"]
			if failed.ExitCode == 0 || failed.CacheHit || (kind != "sandbox" && kind != "toolchain") {
				t.Fatalf("missing mount was not reported as a fail-closed sandbox/toolchain failure: %+v", failed)
			}
			if strings.Contains(failed.Diagnostics, scratch) {
				t.Fatalf("host path appeared in client diagnostics: %s", failed.Diagnostics)
			}
			// When the failure is caught before computeBuildID (A2-429's warm
			// host-side identity digest), the failed response has no BuildID;
			// only compare when the failed attempt reached build-ID computation.
			if warm && failed.BuildID != "" && failed.BuildID != recovered.BuildID {
				t.Fatalf("recovery changed the known BuildID: %q != %q", failed.BuildID, recovered.BuildID)
			}
			cached := build(helloSrc)
			if !cached.CacheHit || cached.BuildID != recovered.BuildID || !bytes.Equal(cached.Binary, recovered.Binary) {
				t.Fatalf("successful retry was not cached")
			}
		})
	}
}

func TestProcessFailureKind(t *testing.T) {
	for _, tc := range []struct {
		kind, output string
		code         int
		ctxErr       error
	}{
		{"sandbox", "bwrap: Can't find source path", 1, nil},
		{"sandbox", "prlimit: failed to set limits", 1, nil},
		{"sandbox", "", 125, nil},
		{"timeout", "compile timed out", 124, context.DeadlineExceeded},
		{"cancelled", "compile cancelled", 124, context.Canceled},
		{"resource", "ld.lld: error: cannot allocate memory", 1, nil},
		{"resource", "", 128 + int(syscall.SIGXFSZ), nil},
		{"terminated", "", 128 + int(syscall.SIGKILL), nil},
		{"compiler", "bad.c:1:2: error: undeclared identifier", 1, nil},
		{"compiler", "bad.c:1: Error: Identifier expected", 1, nil},
		{"toolchain", "unexpected compiler driver output", 1, nil},
	} {
		if got := processFailureKind(tc.ctxErr, tc.output, tc.code); got != tc.kind {
			t.Errorf("exit %d, %q: got %q, want %q", tc.code, tc.output, got, tc.kind)
		}
	}
}

func TestSandboxCacheRecoversFromTimeoutAndFileLimit(t *testing.T) {
	svc, err := New(Config{Root: testRoot(t), CacheDir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	build := func(name, src string) *Response {
		return svc.Build(context.Background(), &Request{Compiler: "cc65", Out: name,
			Files: []SourceFile{{Name: "main.c", Content: []byte(src)}}})
	}
	if r := build("warm", "int main(void) { return 0; }"); r.ExitCode != 0 {
		t.Fatalf("warming compiler probe: %s", r.Diagnostics)
	}
	for _, tc := range []struct {
		name         string
		shortTimeout bool
	}{
		{"timeout", true},
		{"filelimit", false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			source := helloSrc + "\n/* " + tc.name + " */\n"
			timeout, limit := svc.cfg.Timeout, svc.sandbox.limits.MaxFileBytes
			if tc.shortTimeout {
				svc.cfg.Timeout = 0
			} else {
				svc.sandbox.limits.MaxFileBytes = 128
			}
			failed := build(tc.name, source)
			svc.cfg.Timeout, svc.sandbox.limits.MaxFileBytes = timeout, limit
			if failed.ExitCode == 0 || (tc.shortTimeout && failed.Meta["error"] != "timeout") {
				t.Fatalf("expected forced %s failure, got exit=%d, metadata=%v", tc.name, failed.ExitCode, failed.Meta)
			}
			assertNoCachedFailure(t, svc, failed)
			recovered := build(tc.name, source)
			if recovered.ExitCode != 0 || recovered.CacheHit || recovered.BuildID != failed.BuildID {
				t.Fatalf("retry after lifting %s did not build: %+v", tc.name, recovered)
			}
			if cached := build(tc.name, source); !cached.CacheHit || !bytes.Equal(cached.Binary, recovered.Binary) {
				t.Fatal("successful retry was not cached")
			}
		})
	}
}

func TestRepairedLLVMOverlayIsSelfContained(t *testing.T) {
	install := filepath.Join(testRoot(t), "toolchains", ".install", "llvm-mos-repaired")
	root, err := filepath.EvalSymlinks(install)
	if err != nil {
		t.Fatal(err)
	}
	err = filepath.WalkDir(root, func(path string, ent os.DirEntry, err error) error {
		if err != nil || ent.Type()&os.ModeSymlink == 0 {
			return err
		}
		target, err := os.Readlink(path)
		if err != nil {
			return err
		}
		if filepath.IsAbs(target) {
			return fmt.Errorf("absolute symlink in repaired overlay: %s -> %s", path, target)
		}
		resolved, err := filepath.EvalSymlinks(path)
		if err != nil {
			return err
		}
		if rel, err := filepath.Rel(root, resolved); err != nil || !filepath.IsLocal(rel) {
			return fmt.Errorf("symlink escapes repaired overlay: %s -> %s", path, resolved)
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
}

func TestSandboxBlocksDirectiveAndAssemblerBypasses(t *testing.T) {
	root := testRoot(t)
	// Create a harmless canary file outside the sandbox; none of the bypass
	// techniques below may read or disclose its token.
	secretDir := t.TempDir()
	const canaryToken = "HARMLESS_CANARY_TOKEN_77419"
	canaryPath := filepath.Join(secretDir, "canary.h")
	if err := os.WriteFile(canaryPath, []byte("#error "+canaryToken+"\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	canaryDataPath := filepath.Join(secretDir, "canary.bin")
	if err := os.WriteFile(canaryDataPath, []byte(canaryToken+"\n"), 0o600); err != nil {
		t.Fatal(err)
	}

	tempParent := t.TempDir()
	svc, err := New(Config{
		Root:     root,
		CacheDir: t.TempDir(),
		TempDir:  tempParent,
		Timeout:  15 * time.Second,
	})
	if err != nil {
		t.Fatal(err)
	}

	attacks := []struct {
		name     string
		compiler string
		files    []SourceFile
	}{
		{
			name:     "llvm_computed_include_abs",
			compiler: "llvm-mos",
			files: []SourceFile{{
				Name: "a.c",
				Content: []byte(fmt.Sprintf(
					"#define P %q\n#include P\nint main(void){return 0;}\n", canaryPath)),
			}},
		},
		{
			name:     "cc65_computed_include_abs",
			compiler: "cc65",
			files: []SourceFile{{
				Name: "a.c",
				Content: []byte(fmt.Sprintf(
					"#define P %q\n#include P\nint main(void){return 0;}\n", canaryPath)),
			}},
		},
		{
			name:     "llvm_line_spliced_include",
			compiler: "llvm-mos",
			files: []SourceFile{{
				Name: "a.c",
				Content: []byte(fmt.Sprintf(
					"#inc\\\nlude %q\nint main(void){return 0;}\n", canaryPath)),
			}},
		},
		{
			name:     "cc65_line_spliced_include",
			compiler: "cc65",
			files: []SourceFile{{
				Name: "a.c",
				Content: []byte(fmt.Sprintf(
					"#inc\\\nlude %q\nint main(void){return 0;}\n", canaryPath)),
			}},
		},
		{
			name:     "llvm_computed_traversal",
			compiler: "llvm-mos",
			files: []SourceFile{{
				Name: "a.c",
				Content: []byte(fmt.Sprintf(
					"#define P \"../../../../../../..%s\"\n#include P\nint main(void){return 0;}\n", canaryPath)),
			}},
		},
		{
			name:     "llvm_asm_incbin_canary",
			compiler: "llvm-mos",
			files: []SourceFile{
				{Name: "main.c", Content: []byte("int main(void){return 0;}\n")},
				{Name: "leak.S", Content: []byte(fmt.Sprintf(".section .rodata\n.incbin %q\n", canaryDataPath))},
			},
		},
		{
			name:     "llvm_inline_asm_incbin",
			compiler: "llvm-mos",
			files: []SourceFile{{
				Name: "a.c",
				Content: []byte(fmt.Sprintf(
					"__asm__(\".incbin \\\"%s\\\"\");\nint main(void){return 0;}\n", canaryDataPath)),
			}},
		},
		{
			name:     "llvm_asm_include_etc_passwd",
			compiler: "llvm-mos",
			files: []SourceFile{
				{Name: "main.c", Content: []byte("int main(void){return 0;}\n")},
				{Name: "leak.S", Content: []byte(".include \"/etc/passwd\"\n")},
			},
		},
		{
			name:     "cc65_asm_incbin_canary",
			compiler: "cc65",
			files: []SourceFile{
				{Name: "main.c", Content: []byte("int main(void){return 0;}\n")},
				{Name: "leak.s", Content: []byte(fmt.Sprintf(".rodata\n.incbin %q\n", canaryDataPath))},
			},
		},
		{
			name:     "cc65_asm_include_canary",
			compiler: "cc65",
			files: []SourceFile{
				{Name: "main.c", Content: []byte("int main(void){return 0;}\n")},
				{Name: "leak.s", Content: []byte(fmt.Sprintf(".include %q\n", canaryDataPath))},
			},
		},
	}

	for _, tc := range attacks {
		t.Run(tc.name, func(t *testing.T) {
			resp := svc.Build(context.Background(), &Request{
				Compiler: tc.compiler,
				Out:      "x",
				Files:    tc.files,
			})
			if resp.ExitCode == 0 {
				t.Fatalf("%s unexpectedly compiled cleanly (bin=%d B)", tc.name, len(resp.Binary))
			}
			if strings.Contains(resp.Diagnostics, canaryToken) {
				t.Fatalf("%s leaked canary token in diagnostics: %s", tc.name, resp.Diagnostics)
			}
			if bytes.Contains(resp.Binary, []byte(canaryToken)) {
				t.Fatalf("%s leaked canary token in binary", tc.name)
			}
			if strings.Contains(resp.Diagnostics, "root:x:0:0") {
				t.Fatalf("%s leaked /etc/passwd in diagnostics", tc.name)
			}
		})
	}

	// Verify zero leftover ephemeral job directories after failures.
	ents, err := os.ReadDir(tempParent)
	if err != nil {
		t.Fatal(err)
	}
	if len(ents) != 0 {
		t.Fatalf("expected 0 leftover job dirs in %s, found %d", tempParent, len(ents))
	}
}

func TestSandboxSymlinkIsolation(t *testing.T) {
	root := testRoot(t)
	canaryDir := t.TempDir()
	const canaryToken = "SYMLINK_CANARY_55123"
	canaryPath := filepath.Join(canaryDir, "secret.h")
	if err := os.WriteFile(canaryPath, []byte("#error "+canaryToken+"\n"), 0o600); err != nil {
		t.Fatal(err)
	}

	// 1. Host-side readRegularFile must refuse symlinks (prevents symlinked output.bin attack).
	linkPath := filepath.Join(t.TempDir(), "output.bin")
	if err := os.Symlink(canaryPath, linkPath); err != nil {
		t.Fatal(err)
	}
	if _, err := readRegularFile(linkPath, MaxBinBytes); err == nil {
		t.Fatalf("readRegularFile unexpectedly followed symlink")
	}

	// 2. Inside-sandbox symlink pointing to host canary must fail to resolve.
	svc, err := New(Config{Root: root, CacheDir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	workDir := t.TempDir()
	if err := os.Symlink(canaryPath, filepath.Join(workDir, "escape.h")); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(workDir, "a.c"), []byte("#include \"escape.h\"\nint main(void){return 0;}\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	spec := sandboxSpec{
		ToolchainDir: filepath.Join(root, "toolchains", ".install", "llvm-mos"),
		SDKInclude:   filepath.Join(root, "sdk", "maux", "include"),
		SDKTarget:    filepath.Join(root, "sdk", "maux", "llvm-mos"),
		SDKLib:       filepath.Join(root, "build", "sdk", "maux"),
		WorkDir:      workDir,
	}
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	out, code := svc.sandbox.Run(ctx, spec, "/toolchain/bin/mos-common-clang",
		[]string{"-c", "-mcpu=mos65c02", "-I", "/work", "-o", "/work/a.o", "a.c"})
	if code == 0 {
		t.Fatalf("compiler unexpectedly succeeded through symlink escape")
	}
	if strings.Contains(out, canaryToken) {
		t.Fatalf("symlink escape leaked canary token: %s", out)
	}
}

func TestSandboxOSBoundariesEnvFDNetworkReadOnly(t *testing.T) {
	root := testRoot(t)
	svc, err := New(Config{Root: root, CacheDir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}

	// Set a sensitive host env var and open a host canary FD.
	const secretEnv = "HOST_CREDENTIAL_CANARY_9988"
	t.Setenv("A2CC_TEST_SECRET", secretEnv)
	canaryFile := filepath.Join(t.TempDir(), "host_fd_secret")
	if err := os.WriteFile(canaryFile, []byte("secret"), 0o600); err != nil {
		t.Fatal(err)
	}
	openFD, err := os.Open(canaryFile)
	if err != nil {
		t.Fatal(err)
	}
	defer openFD.Close()

	// Start a host TCP listener to prove sandboxed processes cannot reach host loopback.
	ln, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	hostPort := ln.Addr().(*net.TCPAddr).Port

	workDir := t.TempDir()
	spec := sandboxSpec{
		ToolchainDir: filepath.Join(root, "toolchains", ".install", "cc65"),
		SDKInclude:   filepath.Join(root, "sdk", "maux", "include"),
		SDKTarget:    filepath.Join(root, "sdk", "maux", "cc65"),
		SDKLib:       filepath.Join(root, "build", "sdk", "maux"),
		WorkDir:      workDir,
		ExtraROBind: [][2]string{
			{"/bin/sh", "/bin/sh"},
			{"/usr/bin/env", "/usr/bin/env"},
			{"/usr/bin/python3", "/usr/bin/python3"},
		},
	}

	script := fmt.Sprintf(`
import os, socket, sys

# 1. Sensitive host env must not exist.
assert "A2CC_TEST_SECRET" not in os.environ, f"env leaked: {os.environ}"
assert os.environ.get("HOME") == "/work", f"unexpected HOME: {os.environ.get('HOME')}"

# 2. Host home, /etc/passwd, and repo root must not exist.
for forbidden in ["/etc/passwd", "/home", "/root", %q]:
    assert not os.path.exists(forbidden), f"forbidden path visible: {forbidden}"

# 3. Toolchain and SDK headers must be read-only.
for ro in ["/toolchain/ro_probe", "/sdk/include/ro_probe", "/sdk/lib/ro_probe"]:
    try:
        open(ro, "w").close()
        raise AssertionError(f"wrote to read-only path {ro}")
    except OSError:
        pass

# 4. /work must be writable.
with open("/work/ok.txt", "w") as f:
    f.write("ok")

# 5. Host FD must not be inherited.
fds = sorted(int(x) for x in os.listdir("/proc/self/fd"))
assert %d not in fds, f"host fd %d leaked into sandbox: {fds}"

# 6. Host loopback TCP listener must be unreachable (isolated netns).
s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.settimeout(1.0)
try:
    s.connect(("127.0.0.1", %d))
    raise AssertionError("connected to host loopback from sandbox!")
except OSError:
    pass
finally:
    s.close()

print("SANDBOX_BOUNDARIES_OK")
`, root, openFD.Fd(), openFD.Fd(), hostPort)

	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	out, code := svc.sandbox.Run(ctx, spec, "/usr/bin/python3", []string{"-I", "-c", script})
	if code != 0 || !strings.Contains(out, "SANDBOX_BOUNDARIES_OK") {
		t.Fatalf("sandbox boundary verification failed (code=%d): %s", code, out)
	}
	if strings.Contains(out, secretEnv) {
		t.Fatalf("secret env leaked in output")
	}
}

func TestSandboxResourceLimitsTimeoutAndCleanup(t *testing.T) {
	root := testRoot(t)
	tempParent := t.TempDir()

	// 1. CPU / timeout bomb: exponential macro expansion with tight 2s timeout + 1s CPU limit.
	svc, err := New(Config{
		Root:     root,
		CacheDir: t.TempDir(),
		TempDir:  tempParent,
		Timeout:  2 * time.Second,
		Sandbox: SandboxLimits{
			CPUSeconds:   1,
			MemoryBytes:  512 << 20,
			MaxFileBytes: 4 << 20,
			MaxProcs:     32,
			MaxOpenFiles: 64,
		},
	})
	if err != nil {
		t.Fatal(err)
	}

	macroBomb := `
#define A(x) x x x x x x x x
#define B(x) A(A(A(A(x))))
#define C(x) B(B(B(x)))
int main(void) { int z = 0; C(z++;) return z; }
`
	t0 := time.Now()
	resp := svc.Build(context.Background(), &Request{
		Compiler: "llvm-mos",
		Out:      "bomb",
		Files:    []SourceFile{{Name: "bomb.c", Content: []byte(macroBomb)}},
	})
	elapsed := time.Since(t0)
	if resp.ExitCode == 0 {
		t.Fatalf("macro bomb unexpectedly succeeded")
	}
	assertNoCachedFailure(t, svc, resp)
	if elapsed > 10*time.Second {
		t.Fatalf("macro bomb took too long to abort: %v", elapsed)
	}
	t.Logf("macro bomb stopped cleanly in %v (exit=%d)", elapsed, resp.ExitCode)

	// 2. Output-size / file-size bomb via huge assembly .fill/.res -> bounded by RLIMIT_FSIZE / MaxBinBytes.
	asmBomb := ".section .rodata\n.fill 20000000, 1, 0xAA\n"
	resp2 := svc.Build(context.Background(), &Request{
		Compiler: "llvm-mos",
		Out:      "asmbomb",
		Files: []SourceFile{
			{Name: "main.c", Content: []byte("int main(void){return 0;}\n")},
			{Name: "huge.S", Content: []byte(asmBomb)},
		},
	})
	if resp2.ExitCode == 0 {
		t.Fatalf("20 MB assembly bomb unexpectedly succeeded")
	}
	assertNoCachedFailure(t, svc, resp2)
	t.Logf("20 MB asm bomb rejected cleanly (exit=%d)", resp2.ExitCode)

	// 3. Process-count limit (RLIMIT_NPROC) inside user namespace stops fork storm cleanly.
	rProc, err := newSandboxRunner(normalizeSandboxLimits(SandboxLimits{
		CPUSeconds:  2,
		MemoryBytes: 256 << 20,
		MaxProcs:    8,
	}, 3*time.Second))
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	out, code := rProc.Run(ctx, sandboxSpec{
		WorkDir:     t.TempDir(),
		ExtraROBind: [][2]string{{"/usr/bin/python3", "/usr/bin/python3"}},
	}, "/usr/bin/python3", []string{"-I", "-c", `
import os
pids = []
hit_limit = False
try:
    for _ in range(64):
        p = os.fork()
        if p == 0:
            os.pause()
            os._exit(0)
        pids.append(p)
except OSError:
    hit_limit = True
for p in pids:
    try: os.kill(p, 9); os.waitpid(p, 0)
    except OSError: pass
assert hit_limit and len(pids) <= 16, f"expected RLIMIT_NPROC hit, forked {len(pids)}"
print(f"NPROC_ENFORCED_AT_{len(pids)}")
`})
	if code != 0 || !strings.Contains(out, "NPROC_ENFORCED_AT_") {
		t.Fatalf("RLIMIT_NPROC check failed (code=%d): %s", code, out)
	}
	t.Logf("RLIMIT_NPROC check: %s", strings.TrimSpace(out))

	// 4. Verify reliable cleanup of ephemeral job directories after success, error, and timeout.
	goodResp := svc.Build(context.Background(), &Request{
		Compiler: "cc65",
		Out:      "ok",
		Files:    []SourceFile{{Name: "ok.c", Content: []byte(helloSrc)}},
	})
	if goodResp.ExitCode != 0 {
		t.Fatalf("expected valid compile to succeed after bombs: %s", goodResp.Diagnostics)
	}
	ents, err := os.ReadDir(tempParent)
	if err != nil {
		t.Fatal(err)
	}
	if len(ents) != 0 {
		t.Fatalf("expected 0 leftover job dirs after bomb/timeout/success, found %d", len(ents))
	}
}
