package main

import (
	"bytes"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

func buildCLI(t *testing.T) string {
	t.Helper()
	bin := filepath.Join(t.TempDir(), "a2minix")
	// A2-1529: the flag is explicit in argv, like every other Go
	// build site; -buildvcs=false is required in multi-VCS worktrees.
	cmd := exec.Command("go", "build", "-buildvcs=false", "-o", bin, ".")
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("go build cmd/a2minix: %v\n%s", err, out)
	}
	return bin
}

func run(t *testing.T, bin string, args ...string) (int, string, string) {
	t.Helper()
	cmd := exec.Command(bin, args...)
	var stdout, stderr bytes.Buffer
	cmd.Stdout = &stdout
	cmd.Stderr = &stderr
	err := cmd.Run()
	code := 0
	if err != nil {
		if ee, ok := err.(*exec.ExitError); ok {
			code = ee.ExitCode()
		} else {
			t.Fatalf("run %v: %v", args, err)
		}
	}
	return code, stdout.String(), stderr.String()
}

func findFsck(t *testing.T) string {
	t.Helper()
	if p, err := exec.LookPath("fsck.minix"); err == nil {
		return p
	}
	for _, d := range []string{"/sbin", "/usr/sbin"} {
		p := filepath.Join(d, "fsck.minix")
		if st, err := os.Stat(p); err == nil && !st.IsDir() {
			return p
		}
	}
	t.Fatal("fsck.minix not found (must not skip)")
	return ""
}

func TestCLIEndToEnd(t *testing.T) {
	bin := buildCLI(t)
	dir := t.TempDir()
	img := filepath.Join(dir, "cli.img")

	if code, _, errs := run(t, bin, "mkfs", "-2", "-n", "30", "-i", "352", "-z", "1024", img); code != 0 {
		t.Fatalf("mkfs rc=%d err=%s", code, errs)
	}
	// mkfs must reject a missing -2 / wrong -n.
	if code, _, _ := run(t, bin, "mkfs", "-n", "30", "-i", "352", img); code == 0 {
		t.Error("mkfs without -2 should fail")
	}
	if code, _, _ := run(t, bin, "mkfs", "-2", "-n", "14", "-i", "352", img); code == 0 {
		t.Error("mkfs with -n 14 should fail")
	}

	payload := []byte("the quick brown fox\n")
	host := filepath.Join(dir, "prog")
	os.WriteFile(host, payload, 0o644)
	big := filepath.Join(dir, "big")
	bigData := bytes.Repeat([]byte("NAVY"), 5000) // ~20 KiB, single-indirect
	os.WriteFile(big, bigData, 0o644)
	manifest := filepath.Join(dir, "manifest")
	os.WriteFile(manifest, []byte(fmt.Sprintf("%s /bin/prog 0755 0x2000\n%s /usr/share/big 0644\n", host, big)), 0o644)

	code, out, errs := run(t, bin, "import", "-v", manifest, img)
	if code != 0 {
		t.Fatalf("import rc=%d err=%s", code, errs)
	}
	if !strings.Contains(out, "aux $2000") {
		t.Errorf("import -v missing stored-aux log:\n%s", out)
	}

	code, out, _ = run(t, bin, "cat", img, "/bin/prog")
	if code != 0 || out != string(payload) {
		t.Fatalf("cat /bin/prog rc=%d out=%q", code, out)
	}
	code, out, _ = run(t, bin, "cat", img, "/usr/share/big")
	if code != 0 || !bytes.Equal([]byte(out), bigData) {
		t.Fatalf("cat big rc=%d len=%d want=%d", code, len(out), len(bigData))
	}

	code, out, _ = run(t, bin, "ls", "-l", img, "/usr/share")
	if code != 0 || !strings.Contains(out, "big") {
		t.Fatalf("ls -l rc=%d out=%q", code, out)
	}
	code, out, _ = run(t, bin, "stat", img, "/bin/prog")
	if code != 0 || !strings.Contains(out, "type: file") || !strings.Contains(out, "size: 20") {
		t.Fatalf("stat rc=%d out=%q", code, out)
	}

	code, out, errs = run(t, bin, "fsck", img)
	if code != 0 || !strings.Contains(out, "clean") {
		t.Fatalf("a2minix fsck rc=%d out=%q err=%s", code, out, errs)
	}

	// real fsck.minix must agree.
	fout, err := exec.Command(findFsck(t), "-f", img).CombinedOutput()
	if err != nil {
		t.Fatalf("fsck.minix rejected CLI image: %v\n%s", err, fout)
	}
}

// TestCLIImportPOFreePct (A2-577): the --free-pct flag is validated and a
// larger reservation yields a strictly larger image.
func TestCLIImportPOFreePct(t *testing.T) {
	bin := buildCLI(t)
	dir := t.TempDir()
	po := filepath.Join(dir, "test.po")
	script := filepath.Join("..", "..", "scripts", "mkprodos_test_image.py")
	if out, err := exec.Command("python3", script, po).CombinedOutput(); err != nil {
		t.Fatalf("mkprodos_test_image.py: %v\n%s", err, out)
	}

	// Out-of-range values are rejected before any image is written.
	for _, bad := range []string{"0", "100", "-5", "abc"} {
		img := filepath.Join(dir, "bad"+bad+".img")
		code, _, errs := run(t, bin, "import-po", "--free-pct", bad, po, img)
		if code == 0 {
			t.Errorf("--free-pct %s should fail", bad)
		}
		if !strings.Contains(errs, "out of range") {
			t.Errorf("--free-pct %s: stderr %q", bad, errs)
		}
		if _, err := os.Stat(img); err == nil {
			t.Errorf("--free-pct %s wrote an image despite failing", bad)
		}
	}

	size := func(pct string) int64 {
		img := filepath.Join(dir, "fp"+pct+".img")
		if code, _, errs := run(t, bin, "import-po", "--free-pct="+pct, po, img); code != 0 {
			t.Fatalf("import-po --free-pct=%s rc=%d err=%s", pct, code, errs)
		}
		if code, out, _ := run(t, bin, "fsck", img); code != 0 || !strings.Contains(out, "clean") {
			t.Fatalf("fsck rc=%d out=%q", code, out)
		}
		st, err := os.Stat(img)
		if err != nil {
			t.Fatal(err)
		}
		return st.Size()
	}
	if a, b := size("10"), size("40"); b <= a {
		t.Errorf("free-pct 40 image (%d B) not larger than 10 (%d B)", b, a)
	}
}

// TestCLIPopulate (A2-1191): a staged tree into an image in one call, with
// --exec-aux, and the fail-closed no-aux refusal.
func TestCLIPopulate(t *testing.T) {
	bin := buildCLI(t)
	dir := t.TempDir()
	tree := filepath.Join(dir, "tree")
	if err := os.MkdirAll(filepath.Join(tree, "bin"), 0o755); err != nil {
		t.Fatal(err)
	}
	for name, data := range map[string]string{"bin/tool": "TOOL", "rc": "rc\n"} {
		p := filepath.Join(tree, filepath.FromSlash(name))
		if err := os.WriteFile(p, []byte(data), 0o644); err != nil {
			t.Fatal(err)
		}
		if err := os.Chmod(p, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	var shas []string
	for i := 0; i < 2; i++ {
		img := filepath.Join(dir, fmt.Sprintf("pop%d.img", i))
		if code, _, errs := run(t, bin, "mkfs", "-2", "-n", "30", "-i", "64", "-z", "256", img); code != 0 {
			t.Fatalf("mkfs rc=%d err=%s", code, errs)
		}
		code, out, errs := run(t, bin, "populate", "-v", img, tree,
			"--dest", "/stage", "--mode", "0755", "--exec-aux", "0x2000")
		if code != 0 {
			t.Fatalf("populate rc=%d err=%s", code, errs)
		}
		if !strings.Contains(out, "aux $2000") {
			t.Errorf("populate -v missing the stored-aux log:\n%s", out)
		}
		code, out, _ = run(t, bin, "stat", img, "/stage/bin/tool")
		if code != 0 || !strings.Contains(out, "type: file") || !strings.Contains(out, "aux: $2000") {
			t.Fatalf("stat /stage/bin/tool rc=%d out=%q", code, out)
		}
		sha, err := os.ReadFile(img)
		if err != nil {
			t.Fatal(err)
		}
		shas = append(shas, fmt.Sprintf("%x", sha))
	}
	if shas[0] == shas[1] {
		t.Logf("populate byte-stable: %s", shas[0][:16])
	} else {
		t.Fatal("populate produced different images for the same tree")
	}
	img := filepath.Join(dir, "refuse.img")
	if code, _, _ := run(t, bin, "mkfs", "-2", "-n", "30", "-i", "64", "-z", "256", img); code != 0 {
		t.Fatal("mkfs")
	}
	if code, _, errs := run(t, bin, "populate", img, tree); code == 0 || !strings.Contains(errs, "x-bit but no aux") {
		t.Fatalf("populate without aux: rc=%d err=%q, want the no-aux refusal", code, errs)
	}
}
