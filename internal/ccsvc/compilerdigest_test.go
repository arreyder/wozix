package ccsvc

import (
	"crypto/sha256"
	"os"
	"path/filepath"
	"sync"
	"testing"
)

// fakeToolchain creates <root>/toolchains/.install/<name>/bin with the given
// name->content files (plus symlinks for names mapped to "link:<target>").
func fakeToolchain(t *testing.T, root, name string, files map[string]string) string {
	t.Helper()
	bin := filepath.Join(root, "toolchains", ".install", name, "bin")
	if err := os.MkdirAll(bin, 0o755); err != nil {
		t.Fatal(err)
	}
	for n, c := range files {
		p := filepath.Join(bin, n)
		if len(c) > 5 && c[:5] == "link:" {
			if err := os.Symlink(c[5:], p); err != nil {
				t.Fatal(err)
			}
			continue
		}
		if err := os.WriteFile(p, []byte(c), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	return bin
}

func digestSvc(root string) *Service {
	return &Service{cfg: Config{Root: root}, sdkHash: "testsdk"}
}

func mustDigest(t *testing.T, svc *Service, compiler string) string {
	t.Helper()
	d, fail := svc.compilerDigest(compiler)
	if fail != nil {
		t.Fatalf("compilerDigest(%s): %+v", compiler, fail)
	}
	if d == "" {
		t.Fatalf("compilerDigest(%s) empty", compiler)
	}
	return d
}

// TestComputeBuildIDBindsCompilerBytes: identical requests and identical
// --version strings but different compiler binary bytes must produce distinct
// cache keys (no stale hit after a local patch like the cmpzero repair);
// identical bytes must hit deterministically.
func TestComputeBuildIDBindsCompilerBytes(t *testing.T) {
	mkroot := func(files map[string]string) *Service {
		root := t.TempDir()
		fakeToolchain(t, root, "cc65", files)
		return digestSvc(root)
	}
	base := map[string]string{
		"cl65": "driver-v1", "cc65": "compiler-v1", "ca65": "assembler-v1", "ld65": "linker-v1",
	}
	svcA := mkroot(base)
	dA := mustDigest(t, svcA, "cc65")

	// Same bytes, fresh service: identical digest (content-addressed).
	svcA2 := mkroot(base)
	if d := mustDigest(t, svcA2, "cc65"); d != dA {
		t.Fatalf("identical bytes gave different digests:\n%s\n%s", dA, d)
	}

	// Same --version string, one byte patched: distinct digest and build ID.
	patched := map[string]string{
		"cl65": "driver-v1", "cc65": "compiler-v1-PATCHED", "ca65": "assembler-v1", "ld65": "linker-v1",
	}
	svcB := mkroot(patched)
	dB := mustDigest(t, svcB, "cc65")
	if dB == dA {
		t.Fatal("patched compiler binary produced the same digest (stale-hit risk)")
	}

	req := &Request{Compiler: "cc65", Opt: "-O2", Out: "a.out", Files: []SourceFile{{Name: "a.c", Content: []byte("int x;")}}}
	idA, _ := svcA.computeBuildID(req, "cc65 2.19", dA)
	idB, _ := svcB.computeBuildID(req, "cc65 2.19", dB)
	if idA == idB {
		t.Fatal("same version + different binary bytes produced the same cache key")
	}
	idA2, _ := svcA2.computeBuildID(req, "cc65 2.19", dA)
	if idA2 != idA {
		t.Fatal("identical inputs produced different cache keys (nondeterministic)")
	}
}

// TestCompilerDigestDetectsSymlinkSwap: repointing a driver symlink to
// different bytes changes the digest; pointing at identical bytes does not.
func TestCompilerDigestDetectsSymlinkSwap(t *testing.T) {
	root := t.TempDir()
	bin := filepath.Join(root, "toolchains", ".install", "llvm-mos-repaired", "bin")
	if err := os.MkdirAll(bin, 0o755); err != nil {
		t.Fatal(err)
	}
	write := func(name, content string) {
		if err := os.WriteFile(filepath.Join(bin, name), []byte(content), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	// Mirror the shipped llvm-mos-repaired layout: clang is the real driver,
	// mos-common-clang -> clang is the symlink the service execs, plus ld.lld.
	// There is no mos-clang in that toolchain.
	write("clang", "mos-driver-bytes-v1")
	write("clang-v2", "mos-driver-bytes-v2!")
	write("ld.lld", "linker-bytes")
	if err := os.Symlink("clang", filepath.Join(bin, "mos-common-clang")); err != nil {
		t.Fatal(err)
	}
	svc := digestSvc(root)
	d1 := mustDigest(t, svc, "llvm-mos")

	if err := os.Remove(filepath.Join(bin, "mos-common-clang")); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink("clang-v2", filepath.Join(bin, "mos-common-clang")); err != nil {
		t.Fatal(err)
	}
	if d2 := mustDigest(t, svc, "llvm-mos"); d2 == d1 {
		t.Fatal("symlink swap to different bytes kept the digest")
	}

	// Same-size, same-content target under another name: digest stable.
	write("clang-v1-copy", "mos-driver-bytes-v1")
	if err := os.Remove(filepath.Join(bin, "mos-common-clang")); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink("clang-v1-copy", filepath.Join(bin, "mos-common-clang")); err != nil {
		t.Fatal(err)
	}
	if d3 := mustDigest(t, svc, "llvm-mos"); d3 != d1 {
		t.Fatal("identical bytes under a new name changed the digest")
	}
}

// TestCompilerDigestInvalidatesOnReplace: in-place replacement with new
// size/mtime re-hashes; the memo never serves bytes it did not read.
func TestCompilerDigestInvalidatesOnReplace(t *testing.T) {
	root := t.TempDir()
	fakeToolchain(t, root, "cc65", map[string]string{
		"cl65": "driver", "cc65": "compiler", "ca65": "assembler", "ld65": "linker",
	})
	svc := digestSvc(root)
	d1 := mustDigest(t, svc, "cc65")

	p := filepath.Join(root, "toolchains", ".install", "cc65", "bin", "cc65")
	if err := os.WriteFile(p, []byte("compiler-much-longer-patched-bytes"), 0o755); err != nil {
		t.Fatal(err)
	}
	d2 := mustDigest(t, svc, "cc65")
	if d2 == d1 {
		t.Fatal("replaced binary kept the old digest (stale memo)")
	}
	// Memoized second call without changes is stable.
	if d3 := mustDigest(t, svc, "cc65"); d3 != d2 {
		t.Fatal("memoized digest unstable")
	}
}

// TestCompilerDigestFailClosed: missing, dangling, or non-regular compiler
// binaries refuse a digest (fail closed: no key, no cache lookup, no build).
func TestCompilerDigestFailClosed(t *testing.T) {
	root := t.TempDir()
	svc := digestSvc(root)
	if _, fail := svc.compilerDigest("bogus-compiler"); fail == nil {
		t.Fatal("unknown compiler produced a digest")
	} else if fail.ExitCode != 125 || fail.Meta["error"] != "toolchain" {
		t.Fatalf("wrong failure shape: %+v", fail)
	}

	fakeToolchain(t, root, "cc65", map[string]string{"cl65": "driver"})
	svc2 := digestSvc(root)
	if _, fail := svc2.compilerDigest("cc65"); fail == nil {
		t.Fatal("missing sub-tool produced a digest")
	}

	bin := filepath.Join(root, "toolchains", ".install", "cc65", "bin")
	for _, n := range []string{"cc65", "ca65", "ld65"} {
		if err := os.Mkdir(filepath.Join(bin, n), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	if _, fail := svc2.compilerDigest("cc65"); fail == nil {
		t.Fatal("directory-as-binary produced a digest")
	}

	if err := os.RemoveAll(bin); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(bin, 0o755); err != nil {
		t.Fatal(err)
	}
	for _, n := range []string{"cl65", "cc65", "ca65", "ld65"} {
		if err := os.Symlink(filepath.Join(bin, "gone"), filepath.Join(bin, n)); err != nil {
			t.Fatal(err)
		}
	}
	if _, fail := svc2.compilerDigest("cc65"); fail == nil {
		t.Fatal("dangling symlinks produced a digest")
	}
}

// TestCompilerDigestConcurrentMemo is a race-detector smoke test: parallel
// digest calls (including across a swap) must never corrupt the memo.
func TestCompilerDigestConcurrentMemo(t *testing.T) {
	root := t.TempDir()
	fakeToolchain(t, root, "cc65", map[string]string{
		"cl65": "driver", "cc65": "compiler", "ca65": "assembler", "ld65": "linker",
	})
	svc := digestSvc(root)
	var wg sync.WaitGroup
	for i := 0; i < 16; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for j := 0; j < 25; j++ {
				if _, fail := svc.compilerDigest("cc65"); fail != nil {
					t.Errorf("concurrent digest failed: %+v", fail)
					return
				}
			}
		}()
	}
	wg.Wait()
}

// TestCacheMetaRecordsCompilerDigest: Put persists compiler_bindigest and
// LoadBuildMeta reads it back (provenance for which bytes built an artifact).
func TestCacheMetaRecordsCompilerDigest(t *testing.T) {
	dir := t.TempDir()
	c, err := newBuildCache(dir, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	bin := []byte{1, 2, 3, 4}
	sum := sha256.Sum256(bin)
	resp := &Response{ExitCode: 0, Binary: bin, RawSize: uint32(len(bin)), SHA256: sum}
	req := &Request{Compiler: "llvm-mos", Opt: "-Os", Out: "seed"}
	jobDir := t.TempDir()
	if mb := c.Put("feedface01", jobDir, req, "sdkhash", "bindigest-abc", nil, resp, 0, 1); mb == nil {
		t.Fatal("Put failed")
	}
	m, err := LoadBuildMeta(dir, "feedface01")
	if err != nil {
		t.Fatal(err)
	}
	if m.CompilerBin != "bindigest-abc" {
		t.Fatalf("meta compiler_bindigest = %q", m.CompilerBin)
	}
}
