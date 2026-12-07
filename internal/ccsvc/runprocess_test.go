package ccsvc

import (
	"context"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
)

// TestRunProcessKillsGrandchildrenOnCancel proves the N18 G1/G2 disconnect
// guarantee at the process layer: cancelling the context SIGKILLs the whole
// process group, so grandchildren (mos-clang/cc65 children in production)
// never leak as orphans.
func TestRunProcessKillsGrandchildrenOnCancel(t *testing.T) {
	dir := t.TempDir()
	script := "sleep 30 & echo $! > " + dir + "/c1.pid; sleep 30 & echo $! > " + dir + "/c2.pid; wait"

	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan [2]any, 1)
	go func() {
		out, code := runProcess(ctx, "/bin/sh", []string{"-c", script}, 1<<20)
		done <- [2]any{out, code}
	}()

	// Wait for both grandchildren to exist before cancelling.
	var c1, c2 int
	deadline := time.Now().Add(10 * time.Second)
	for {
		c1 = readPID(t, dir, "c1.pid")
		c2 = readPID(t, dir, "c2.pid")
		if c1 > 0 && c2 > 0 {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("grandchildren never spawned")
		}
		time.Sleep(20 * time.Millisecond)
	}
	cancel()
	select {
	case r := <-done:
		out, code := r[0].(string), r[1].(int)
		if code != 124 || !strings.Contains(out, "cancelled") {
			t.Fatalf("want 124/cancelled, got %d %q", code, out)
		}
	case <-time.After(10 * time.Second):
		t.Fatal("runProcess did not return after cancel")
	}

	// Both grandchildren must be reaped (kill(pid,0) -> ESRCH), not orphaned.
	for _, pid := range []int{c1, c2} {
		if err := waitForGone(5*time.Second, pid); err != nil {
			t.Fatalf("grandchild pid %d survived group SIGKILL: %v", pid, err)
		}
	}
}

// TestRunProcessNaturalExit verifies exitOutcome mapping without a sandbox.
func TestRunProcessNaturalExit(t *testing.T) {
	ctx := context.Background()
	if _, code := runProcess(ctx, "/bin/true", nil, 1024); code != 0 {
		t.Fatalf("true exited %d", code)
	}
	if _, code := runProcess(ctx, "/bin/false", nil, 1024); code != 1 {
		t.Fatalf("false exited %d, want 1", code)
	}
	if out, code := runProcess(ctx, "/no/such/binary", nil, 1024); code != 125 || !strings.Contains(out, "exec failed") {
		t.Fatalf("missing binary: code=%d out=%q", code, out)
	}
}

func readPID(t *testing.T, dir, name string) int {
	t.Helper()
	b, err := os.ReadFile(filepath.Join(dir, name))
	if err != nil {
		return -1
	}
	pid, err := strconv.Atoi(strings.TrimSpace(string(b)))
	if err != nil {
		return -1
	}
	return pid
}

func waitForGone(d time.Duration, pid int) error {
	deadline := time.Now().Add(d)
	for {
		// Signal 0 on a zombie succeeds; also accept prompt reaping.
		if err := syscall.Kill(pid, 0); err != nil {
			return nil
		}
		if isZombie(pid) {
			time.Sleep(20 * time.Millisecond)
			if time.Now().After(deadline) {
				return errStillAlive
			}
			continue
		}
		if time.Now().After(deadline) {
			return errStillAlive
		}
		time.Sleep(20 * time.Millisecond)
	}
}

var errStillAlive = errorString("process still alive")

type errorString string

func (e errorString) Error() string { return string(e) }

func isZombie(pid int) bool {
	b, err := os.ReadFile("/proc/" + strconv.Itoa(pid) + "/stat")
	if err != nil {
		return false
	}
	// stat: pid (comm) state ... — state is the first field after ") ".
	s := string(b)
	i := strings.LastIndex(s, ") ")
	if i < 0 || i+3 > len(s) {
		return false
	}
	return s[i+2] == 'Z'
}
