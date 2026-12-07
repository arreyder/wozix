package ccsvc

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// SandboxLimits bounds CPU, memory, file size, process count, open files, and
// scratch tmpfs size for every compiler invocation inside the OS sandbox.
type SandboxLimits struct {
	BwrapPath    string // path to bubblewrap binary (default: looked up in PATH / /usr/bin/bwrap)
	PrlimitPath  string // path to prlimit binary (default: looked up in PATH / /usr/bin/prlimit)
	CPUSeconds   int    // RLIMIT_CPU in seconds (default 20)
	MemoryBytes  int64  // RLIMIT_AS in bytes (default 768 MiB)
	MaxFileBytes int64  // RLIMIT_FSIZE in bytes (default 16 MiB)
	MaxProcs     int    // RLIMIT_NPROC inside user namespace (default 32)
	MaxOpenFiles int    // RLIMIT_NOFILE (default 64)
	TmpfsBytes   int64  // /tmp tmpfs size cap inside sandbox (default 32 MiB)
}

func normalizeSandboxLimits(lim SandboxLimits, timeout time.Duration) SandboxLimits {
	if lim.BwrapPath == "" {
		if p, err := exec.LookPath("bwrap"); err == nil {
			lim.BwrapPath = p
		} else {
			lim.BwrapPath = "/usr/bin/bwrap"
		}
	}
	if lim.PrlimitPath == "" {
		if p, err := exec.LookPath("prlimit"); err == nil {
			lim.PrlimitPath = p
		} else {
			lim.PrlimitPath = "/usr/bin/prlimit"
		}
	}
	if lim.CPUSeconds <= 0 {
		lim.CPUSeconds = 20
	}
	if timeout > 0 {
		secs := int(timeout.Seconds())
		if secs < 1 {
			secs = 1
		}
		if lim.CPUSeconds > secs {
			lim.CPUSeconds = secs
		}
	}
	if lim.MemoryBytes <= 0 {
		lim.MemoryBytes = 768 << 20 // 768 MiB RLIMIT_AS (covers llvm-mos + ld.lld --threads=1)
	}
	if lim.MaxFileBytes <= 0 {
		lim.MaxFileBytes = 16 << 20 // 16 MiB RLIMIT_FSIZE
	}
	if lim.MaxProcs <= 0 {
		lim.MaxProcs = 32
	}
	if lim.MaxOpenFiles <= 0 {
		lim.MaxOpenFiles = 64
	}
	if lim.TmpfsBytes <= 0 {
		lim.TmpfsBytes = 32 << 20 // 32 MiB /tmp
	}
	return lim
}

type sandboxSpec struct {
	ToolchainDir string            // host path -> /toolchain (ro)
	SDKInclude   string            // host path -> /sdk/include (ro)
	SDKTarget    string            // host path -> /sdk/target (ro)
	SDKLib       string            // host path -> /sdk/lib (ro)
	WorkDir      string            // host path -> /work (rw, ephemeral 0700)
	Env          map[string]string // explicit allowlisted env vars inside sandbox
	ExtraROBind  [][2]string       // optional extra read-only binds (used by sandbox unit tests)
}

// sandboxRunner wraps compiler invocations in Linux namespaces via bubblewrap
// (mount, PID, UTS, IPC, network, user, cgroup) + kernel rlimits via prlimit.
// It fails closed if isolation cannot be established.
type sandboxRunner struct {
	limits SandboxLimits
}

func newSandboxRunner(lim SandboxLimits) (*sandboxRunner, error) {
	if err := checkExecutable(lim.BwrapPath, "bwrap"); err != nil {
		return nil, fmt.Errorf("ccsvc: sandbox unavailable (fail-closed): %w", err)
	}
	if err := checkExecutable(lim.PrlimitPath, "prlimit"); err != nil {
		return nil, fmt.Errorf("ccsvc: sandbox unavailable (fail-closed): %w", err)
	}
	r := &sandboxRunner{limits: lim}
	if err := r.probe(); err != nil {
		return nil, fmt.Errorf("ccsvc: sandbox self-test failed (fail-closed): %w", err)
	}
	return r, nil
}

func checkExecutable(path, name string) error {
	fi, err := os.Stat(path)
	if err != nil {
		return fmt.Errorf("%s not found at %q: %w", name, path, err)
	}
	if fi.IsDir() || fi.Mode().Perm()&0o111 == 0 {
		return fmt.Errorf("%s at %q is not executable", name, path)
	}
	return nil
}

// probe executes a minimal sandboxed prlimit --version check to prove that
// unprivileged user/mount/net/PID namespaces and rlimits work on this host.
func (r *sandboxRunner) probe() error {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	args := r.buildArgs(sandboxSpec{}, "/usr/bin/prlimit", []string{"--version"})
	out, code := runProcess(ctx, r.limits.BwrapPath, args, 8192)
	if code != 0 {
		return fmt.Errorf("bwrap+prlimit probe exited %d: %s", code, strings.TrimSpace(out))
	}
	return nil
}

func appendRuntimeLibMounts(args []string) []string {
	// Mount ONLY shared-library runtime directories needed by the cross-compiler
	// binaries and prlimit. Do NOT mount /usr/bin, /usr/include, /etc, /home, /var, or /root.
	for _, p := range []string{"/usr/lib", "/usr/lib64"} {
		if fi, err := os.Lstat(p); err == nil {
			if fi.Mode()&os.ModeSymlink != 0 {
				if tgt, err := os.Readlink(p); err == nil {
					args = append(args, "--symlink", tgt, p)
				}
			} else if fi.IsDir() {
				args = append(args, "--ro-bind", p, p)
			}
		}
	}
	for _, p := range []string{"/lib", "/lib64"} {
		if fi, err := os.Lstat(p); err == nil {
			if fi.Mode()&os.ModeSymlink != 0 {
				if tgt, err := os.Readlink(p); err == nil {
					args = append(args, "--symlink", tgt, p)
				}
			} else if fi.IsDir() {
				args = append(args, "--ro-bind", p, p)
			}
		}
	}
	return args
}

func (r *sandboxRunner) buildArgs(spec sandboxSpec, toolBin string, toolArgs []string) []string {
	lim := r.limits
	args := make([]string, 0, 64+len(toolArgs))

	args = appendRuntimeLibMounts(args)
	args = append(args, "--ro-bind", lim.PrlimitPath, "/usr/bin/prlimit")

	if spec.ToolchainDir != "" {
		args = append(args, "--ro-bind", spec.ToolchainDir, "/toolchain")
	}
	if spec.SDKInclude != "" {
		args = append(args, "--ro-bind", spec.SDKInclude, "/sdk/include")
	}
	if spec.SDKTarget != "" {
		args = append(args, "--ro-bind", spec.SDKTarget, "/sdk/target")
	}
	if spec.SDKLib != "" {
		args = append(args, "--ro-bind", spec.SDKLib, "/sdk/lib")
	}
	for _, pair := range spec.ExtraROBind {
		args = append(args, "--ro-bind", pair[0], pair[1])
	}
	if spec.WorkDir != "" {
		args = append(args, "--bind", spec.WorkDir, "/work", "--chdir", "/work")
	}

	args = append(args,
		"--size", strconv.FormatInt(lim.TmpfsBytes, 10),
		"--tmpfs", "/tmp",
		"--proc", "/proc",
		"--dev", "/dev",
		"--unshare-all", // user, mount, PID, IPC, UTS, net (no network!), cgroup
		"--new-session",
		"--die-with-parent",
		"--cap-drop", "ALL",
		"--clearenv",
		"--setenv", "PATH", "/toolchain/bin",
		"--setenv", "HOME", "/work",
		"--setenv", "TMPDIR", "/tmp",
		"--setenv", "LC_ALL", "C",
	)
	for k, v := range spec.Env {
		args = append(args, "--setenv", k, v)
	}

	args = append(args,
		"--",
		"/usr/bin/prlimit",
		"--cpu="+strconv.Itoa(lim.CPUSeconds),
		"--as="+strconv.FormatInt(lim.MemoryBytes, 10),
		"--fsize="+strconv.FormatInt(lim.MaxFileBytes, 10),
		"--nproc="+strconv.Itoa(lim.MaxProcs),
		"--nofile="+strconv.Itoa(lim.MaxOpenFiles),
		"--core=0",
		"--",
		toolBin,
	)
	args = append(args, toolArgs...)
	return args
}

// Run executes toolBin inside the bubblewrap + prlimit sandbox with bounded
// output and hard timeout enforcement.
func (r *sandboxRunner) Run(ctx context.Context, spec sandboxSpec, toolBin string, toolArgs []string) (string, int) {
	if r == nil {
		return "a2cc: sandbox not initialized (fail-closed)\n", 125
	}
	args := r.buildArgs(spec, toolBin, toolArgs)
	return runProcess(ctx, r.limits.BwrapPath, args, MaxDiagBytes*2)
}

func runProcess(ctx context.Context, bin string, args []string, maxOut int) (string, int) {
	if err := ctx.Err(); err != nil {
		return "a2cc: " + err.Error() + "\n", 124
	}
	cmd := exec.Command(bin, args...)
	// Pass an empty host environment and zero inherited extra FDs to bwrap.
	cmd.Env = []string{}
	cmd.Stdin = nil
	cmd.ExtraFiles = nil
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}

	var out limitedBuffer
	out.max = maxOut
	cmd.Stdout = &out
	cmd.Stderr = &out

	if err := cmd.Start(); err != nil {
		return fmt.Sprintf("a2cc: sandbox exec failed: %v\n", err), 125
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()

	select {
	case err := <-done:
		return exitOutcome(out.String(), err)
	case <-ctx.Done():
		// If the process exited concurrently with cancellation, report its
		// natural result instead of signaling a possibly recycled process
		// group ID.
		select {
		case err := <-done:
			return exitOutcome(out.String(), err)
		default:
		}
		// Kill entire process group (and bwrap's PID namespace kills all children).
		_ = syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL)
		<-done
		if errors.Is(ctx.Err(), context.DeadlineExceeded) {
			return out.String() + "\na2cc: compile timed out\n", 124
		}
		return out.String() + "\na2cc: compile cancelled\n", 124
	}
}

// exitOutcome maps a reaped process result to Run's (output, exit code).
func exitOutcome(out string, err error) (string, int) {
	if err == nil {
		return out, 0
	}
	var ee *exec.ExitError
	if errors.As(err, &ee) {
		if status, ok := ee.Sys().(syscall.WaitStatus); ok && status.Signaled() {
			return out, 128 + int(status.Signal())
		}
		return out, ee.ExitCode()
	}
	return out + "\n" + err.Error() + "\n", 125
}

var sourceDiagnostic = regexp.MustCompile(`(?mi)^[^\n]+:[0-9]+:(?:[0-9]+:)?\s*(?:fatal )?error:`)

// processFailureKind labels diagnostics for the caller. Compiler diagnostics
// and process exit codes are insufficient evidence for negative caching.
func processFailureKind(ctxErr error, output string, code int) string {
	if code == 124 {
		if errors.Is(ctxErr, context.Canceled) {
			return "cancelled"
		}
		return "timeout"
	}
	if code == 128+int(syscall.SIGXCPU) || code == 128+int(syscall.SIGXFSZ) {
		return "resource"
	}
	lower := strings.ToLower(strings.TrimSpace(output))
	for _, message := range []string{"out of memory", "cannot allocate memory", "no space left on device",
		"resource temporarily unavailable", "too many open files", "file size limit exceeded"} {
		if strings.Contains(lower, message) {
			return "resource"
		}
	}
	if strings.HasPrefix(lower, "bwrap:") || strings.HasPrefix(lower, "prlimit:") ||
		code == 125 || code == 126 || code == 127 {
		return "sandbox"
	}
	if code > 128 {
		return "terminated"
	}
	if sourceDiagnostic.MatchString(output) {
		return "compiler"
	}
	return "toolchain"
}

// readRegularFile refuses symlinks, non-regular files, and files exceeding
// maxBytes when reading build outputs back from the ephemeral job directory.
func readRegularFile(path string, maxBytes int64) ([]byte, error) {
	fi, err := os.Lstat(path)
	if err != nil {
		return nil, err
	}
	if !fi.Mode().IsRegular() {
		return nil, fmt.Errorf("refusing non-regular output file %q (mode %v)", filepath.Base(path), fi.Mode())
	}
	if maxBytes > 0 && fi.Size() > maxBytes {
		return nil, fmt.Errorf("output file %q exceeds size limit (%d > %d)", filepath.Base(path), fi.Size(), maxBytes)
	}
	f, err := os.OpenFile(path, os.O_RDONLY|syscall.O_NOFOLLOW, 0)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	var buf bytes.Buffer
	var r io.Reader = f
	if maxBytes > 0 {
		r = io.LimitReader(f, maxBytes+1)
	}
	if _, err := buf.ReadFrom(r); err != nil {
		return nil, err
	}
	if maxBytes > 0 && int64(buf.Len()) > maxBytes {
		return nil, fmt.Errorf("output file %q grew past size limit %d", filepath.Base(path), maxBytes)
	}
	return buf.Bytes(), nil
}
