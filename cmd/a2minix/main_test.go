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
	cmd := exec.Command("go", "build", "-o", bin, ".")
	cmd.Env = append(os.Environ(), "GOFLAGS=-buildvcs=false")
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
	if !strings.Contains(out, "dropped ProDOS aux-type 0x2000") {
		t.Errorf("import -v missing aux drop log:\n%s", out)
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
