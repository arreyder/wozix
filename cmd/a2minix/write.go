package main

import (
	"fmt"
	"os"
	"strconv"
	"strings"

	"apple2-lab/internal/a2minix"
)

// splitFlags pulls positional arguments apart from `--k v` / `--k=v` flags.
func splitFlags(args []string, flags map[string]*string) ([]string, error) {
	var pos []string
	for i := 0; i < len(args); i++ {
		a := args[i]
		if !strings.HasPrefix(a, "--") {
			pos = append(pos, a)
			continue
		}
		name := strings.TrimPrefix(a, "--")
		val := ""
		if eq := strings.IndexByte(name, '='); eq >= 0 {
			name, val = name[:eq], name[eq+1:]
		} else if i+1 < len(args) && !strings.HasPrefix(args[i+1], "--") {
			i++
			val = args[i]
		}
		p, ok := flags[name]
		if !ok {
			return nil, fmt.Errorf("unknown flag --%s", name)
		}
		*p = val
	}
	return pos, nil
}

func parseMode(s string, dflt uint16) (uint16, error) {
	if s == "" {
		return dflt, nil
	}
	s = strings.TrimPrefix(strings.TrimPrefix(s, "0o"), "0O")
	n, err := strconv.ParseUint(s, 8, 16)
	if err != nil || n > 0o7777 {
		return 0, fmt.Errorf("bad octal mode %q", s)
	}
	return uint16(n), nil
}

func parseID(s string, dflt uint16) (uint16, error) {
	if s == "" {
		return dflt, nil
	}
	if strings.HasPrefix(s, "$") || strings.HasPrefix(s, "0x") || strings.HasPrefix(s, "0X") {
		n, err := strconv.ParseUint(strings.TrimPrefix(strings.TrimPrefix(s, "$"), "0x"), 16, 16)
		if err != nil {
			return 0, fmt.Errorf("bad hex id %q", s)
		}
		return uint16(n), nil
	}
	n, err := strconv.ParseUint(s, 10, 16)
	if err != nil {
		return 0, fmt.Errorf("bad decimal id %q", s)
	}
	return uint16(n), nil
}

// withFS runs fn against an opened image, then requires fsck to stay clean.
func withFS(image string, fn func(*a2minix.FS) error) {
	fs := openImage(image)
	defer fs.Close()
	if err := fn(fs); err != nil {
		die("%v", err)
	}
	if err := fs.Fsck(); err != nil {
		fmt.Fprintf(os.Stderr, "a2minix: post-op fsck: %v\n", err)
		os.Exit(1)
	}
}

func cmdExport(args []string) {
	var manifest string
	pos, err := splitFlags(args, map[string]*string{"manifest": &manifest})
	if err != nil {
		die("%v", err)
	}
	if len(pos) != 2 {
		die("export needs <image> <dir> [--manifest out]")
	}
	fs := openImageRO(pos[0])
	entries, err := fs.Tree()
	if err != nil {
		fs.Close()
		die("%v", err)
	}
	var mw *os.File
	if manifest != "" {
		f, err := os.Create(manifest)
		if err != nil {
			fs.Close()
			die("%v", err)
		}
		mw = f
	}
	if _, err := fs.Export(pos[1], mw); err != nil {
		fs.Close()
		die("%v", err)
	}
	if mw != nil {
		mw.Close()
	}
	if err := fs.Fsck(); err != nil {
		fs.Close()
		die("post-export fsck: %v", err)
	}
	fs.Close()
	fmt.Printf("export: %d entries -> %s\n", len(entries), pos[1])
	if manifest != "" {
		fmt.Printf("export: manifest -> %s\n", manifest)
	}
}

func cmdDiff(args []string) {
	if len(args) != 2 {
		die("diff needs <imageA> <imageB|manifest>")
	}
	ea, err := a2minix.ImageEntries(args[0])
	if err != nil {
		die("%v", err)
	}
	var eb []a2minix.Entry
	if a2minix.IsImage(args[1]) {
		eb, err = a2minix.ImageEntries(args[1])
	} else {
		eb, err = a2minix.ManifestEntries(args[1])
	}
	if err != nil {
		die("%v", err)
	}
	lines := a2minix.Diff(ea, eb)
	for _, l := range lines {
		fmt.Println(l)
	}
	fmt.Printf("diff: %d difference(s), %d entries each side\n", len(lines), len(ea))
	if len(lines) != 0 {
		os.Exit(1)
	}
}

func cmdPut(args []string) {
	var mode, uid, gid string
	pos, err := splitFlags(args, map[string]*string{"mode": &mode, "uid": &uid, "gid": &gid})
	if err != nil {
		die("%v", err)
	}
	if len(pos) != 3 {
		die("put needs <image> <hostfile> <path> [--mode M] [--uid U] [--gid G]")
	}
	m, err := parseMode(mode, 0o644)
	if err != nil {
		die("%v", err)
	}
	u, err := parseID(uid, 0)
	if err != nil {
		die("%v", err)
	}
	g, err := parseID(gid, 0)
	if err != nil {
		die("%v", err)
	}
	data, err := os.ReadFile(pos[1])
	if err != nil {
		die("%v", err)
	}
	withFS(pos[0], func(fs *a2minix.FS) error { return fs.Put(pos[2], data, m, u, g) })
}

func cmdMkdir(args []string) {
	var mode string
	pos, err := splitFlags(args, map[string]*string{"mode": &mode})
	if err != nil {
		die("%v", err)
	}
	if len(pos) != 2 {
		die("mkdir needs <image> <path> [--mode M]")
	}
	m, err := parseMode(mode, 0o755)
	if err != nil {
		die("%v", err)
	}
	withFS(pos[0], func(fs *a2minix.FS) error { return fs.Mkdir(pos[1], m) })
}

func cmdRm(args []string) {
	if len(args) != 2 {
		die("rm needs <image> <path>")
	}
	withFS(args[0], func(fs *a2minix.FS) error { return fs.Remove(args[1]) })
}

func cmdRmdir(args []string) {
	if len(args) != 2 {
		die("rmdir needs <image> <path>")
	}
	withFS(args[0], func(fs *a2minix.FS) error { return fs.Rmdir(args[1]) })
}

func cmdChmod(args []string) {
	if len(args) != 3 {
		die("chmod needs <image> <path> <mode>")
	}
	m, err := parseMode(args[2], 0)
	if err != nil {
		die("%v", err)
	}
	withFS(args[0], func(fs *a2minix.FS) error { return fs.Chmod(args[1], m) })
}

func cmdChown(args []string) {
	if len(args) != 4 {
		die("chown needs <image> <path> <uid> <gid>")
	}
	u, err := parseID(args[2], 0)
	if err != nil {
		die("%v", err)
	}
	g, err := parseID(args[3], 0)
	if err != nil {
		die("%v", err)
	}
	withFS(args[0], func(fs *a2minix.FS) error { return fs.Chown(args[1], u, g) })
}

func cmdLn(args []string) {
	sym := false
	var rest []string
	for _, a := range args {
		if a == "-s" {
			sym = true
			continue
		}
		rest = append(rest, a)
	}
	if len(rest) != 3 {
		die("ln needs [-s] <image> <target> <path>")
	}
	if sym {
		withFS(rest[0], func(fs *a2minix.FS) error { return fs.Symlink(rest[2], rest[1]) })
		return
	}
	withFS(rest[0], func(fs *a2minix.FS) error { return fs.Link(rest[1], rest[2]) })
}

func cmdTruncate(args []string) {
	if len(args) != 3 {
		die("truncate needs <image> <path> <size>")
	}
	n, err := strconv.ParseUint(args[2], 10, 32)
	if err != nil {
		die("bad size %q", args[2])
	}
	withFS(args[0], func(fs *a2minix.FS) error { return fs.Truncate(args[1], uint32(n)) })
}
