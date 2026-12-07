package ccsvc

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
)

// Compiler binary allowlists, relative to <toolchain>/bin. These are the
// executables whose bytes can change build output: the exact driver the
// service execs plus the sub-tools it shells out to. Symlinked entries are
// resolved with filepath.EvalSymlinks and deduplicated by target, so a
// symlink swap or target replacement changes the digest deterministically.
func toolchainBinaries(compiler, binDir string) []string {
	var names []string
	switch compiler {
	case "llvm-mos":
		names = []string{"mos-common-clang", "ld.lld"}
	case "cc65":
		names = []string{"cl65", "cc65", "ca65", "ld65"}
	default:
		return nil
	}
	paths := make([]string, 0, len(names))
	for _, n := range names {
		paths = append(paths, filepath.Join(binDir, n))
	}
	return paths
}

func toolchainName(compiler string) string {
	if compiler == "cc65" {
		return "cc65"
	}
	return "llvm-mos-repaired"
}

// compilerDigestMemo is a validated (resolved path, size, mtime) snapshot
// paired with the digest computed from those exact bytes.
type compilerDigestMemo struct {
	resolved []string
	sizes    []int64
	mtimes   []int64
	digest   string
}

type compilerFileID struct {
	resolved string
	size     int64
	mtime    int64
}

func digestMemoValid(memo compilerDigestMemo, ids []compilerFileID) bool {
	if len(memo.resolved) != len(ids) {
		return false
	}
	for i := range ids {
		if memo.resolved[i] != ids[i].resolved || memo.sizes[i] != ids[i].size || memo.mtimes[i] != ids[i].mtime {
			return false
		}
	}
	return true
}

// compilerDigest returns the hex SHA-256 over the resolved compiler binary
// bytes, memoized while (resolved path, size, mtime) is unchanged per binary.
// Reads follow symlinks, so replacing a binary in place (new size/mtime) or
// repointing a symlink always re-hashes.
//
// Invalidation invariant: a replacement that keeps byte size AND mtime AND
// path identical is not detected — but then the bytes must still be re-read
// to prove a change, and real patches/replacements always move size or mtime
// (or the symlink target). Concurrent re-hashes are benign: hashing is
// deterministic and last-writer-wins stores the same digest.
//
// A missing, unreadable, or non-regular binary fails closed: no digest, no
// cache lookup, no build — the caller must surface the failure response.
func (s *Service) compilerDigest(compiler string) (string, *Response) {
	fail := func(err error) (string, *Response) {
		// Client-facing diagnostics must not leak the absolute host root; the
		// lstat/EvalSymlinks errors carry <root>/toolchains/... so sanitize
		// them the same way the sandboxed version probe does.
		return "", &Response{ExitCode: 125,
			Diagnostics: "a2cc: compiler identity unavailable: " + s.sanitizeDiagnostics(err.Error(), "") + "\n",
			Meta:        map[string]string{"error": "toolchain"}}
	}
	binDir := filepath.Join(s.cfg.Root, "toolchains", ".install", toolchainName(compiler), "bin")
	paths := toolchainBinaries(compiler, binDir)
	if len(paths) == 0 {
		return fail(fmt.Errorf("unknown compiler %q", compiler))
	}
	ids := make([]compilerFileID, 0, len(paths))
	seen := make(map[string]bool, len(paths))
	for _, p := range paths {
		rp, err := filepath.EvalSymlinks(p)
		if err != nil {
			return fail(err)
		}
		if seen[rp] {
			continue
		}
		seen[rp] = true
		fi, err := os.Stat(rp)
		if err != nil {
			return fail(err)
		}
		if !fi.Mode().IsRegular() {
			return fail(fmt.Errorf("not a regular file: %s", p))
		}
		ids = append(ids, compilerFileID{rp, fi.Size(), fi.ModTime().UnixNano()})
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i].resolved < ids[j].resolved })
	if m, ok := s.digests.Load(compiler); ok {
		if memo, ok := m.(compilerDigestMemo); ok && digestMemoValid(memo, ids) {
			return memo.digest, nil
		}
	}
	// Content-addressed: per-file byte digests, sorted and combined, so
	// renames and symlink repointing with identical bytes keep the key while
	// any byte change alters it.
	var parts []string
	for _, id := range ids {
		b, err := os.ReadFile(id.resolved)
		if err != nil {
			return fail(err)
		}
		sum := sha256.Sum256(b)
		parts = append(parts, hex.EncodeToString(sum[:]))
	}
	sort.Strings(parts)
	h := sha256.New()
	for _, p := range parts {
		io.WriteString(h, p)
		h.Write([]byte{0})
	}
	digest := hex.EncodeToString(h.Sum(nil))
	memo := compilerDigestMemo{digest: digest}
	for _, id := range ids {
		memo.resolved = append(memo.resolved, id.resolved)
		memo.sizes = append(memo.sizes, id.size)
		memo.mtimes = append(memo.mtimes, id.mtime)
	}
	s.digests.Store(compiler, memo)
	return digest, nil
}
