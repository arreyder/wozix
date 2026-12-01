package ccsvc

import (
	"bytes"
	"context"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"strings"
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
