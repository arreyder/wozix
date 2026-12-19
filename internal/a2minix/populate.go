package a2minix

import (
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"syscall"
)

// PopulateOptions controls Populate (A2-1191). The defaults stage a
// deterministic tree: every node gets uid UID (0), mtime/ctime Mtime (0) and
// the host's mode bits; a regular file's gid is Aux, or ExecAux when it has
// an execute bit (the gid carries the ProDOS aux type / load address,
// A2-590).
type PopulateOptions struct {
	Dest       string // image directory to populate; "" or "/" is the root
	Mode       uint16 // when ModeSet, every regular file gets this mode
	ModeSet    bool
	ExecAux    uint16 // gid/aux for files with any execute bit
	ExecAuxSet bool
	Aux        uint16 // gid/aux for the rest
	AuxSet     bool
	UID        uint16 // uid for every node
	Mtime      uint32 // mtime/ctime for every node
	Replace    bool   // replace existing files/symlinks (directories are reused)
	Verbose    io.Writer
}

// popNode is one staged node: the tree is collected, validated and sorted
// before the first write, so a refused tree cannot leave half a stage behind.
type popNode struct {
	rel  string // slash-relative path under the staged dir
	host string // host path to read (files/symlinks)
	kind byte   // 'd', 'f' or 'l'
	mode uint16 // host permission bits (files and dirs)
	link string // symlink target
}

// Populate walks a staged host directory tree and writes it into the image in
// one pass: the nodes are visited in lexicographic image-path order, which
// fixes inode and block allocation regardless of the host's directory order,
// file creation times or ownership. Existing directories are reused (so
// populating "/" merges with an already-created skeleton); an existing file
// or symlink at a node's path is refused unless Replace is set. Symlinks are
// staged as Minix symlinks; any other non-regular file (FIFO, device, socket)
// is refused by name. The image is fsck'd once at the end.
func (fs *FS) Populate(dir string, opts PopulateOptions) (int, error) {
	dest, err := populateDest(opts.Dest)
	if err != nil {
		return 0, err
	}
	info, err := os.Stat(dir)
	if err != nil {
		return 0, fmt.Errorf("a2minix: populate: %w", err)
	}
	if !info.IsDir() {
		return 0, fmt.Errorf("a2minix: populate: %s is not a directory", dir)
	}
	nodes, err := collectPopulate(dir)
	if err != nil {
		return 0, err
	}
	imagePath := func(rel string) string {
		if dest == "/" {
			return "/" + rel
		}
		return dest + "/" + rel
	}
	// Preflight: names, collisions and the A2-593 rule (an executable with no
	// aux has no load address) all fail before any write. A missing
	// destination directory is created below, after this pass.
	for _, n := range nodes {
		p := imagePath(n.rel)
		if !nameOK(pathBase(n.rel)) {
			return 0, fmt.Errorf("a2minix: populate: %s: image name %q is not valid (1..%d characters)",
				n.host, pathBase(n.rel), NameLen)
		}
		mode := n.mode
		if opts.ModeSet {
			mode = opts.Mode
		}
		if n.kind == 'f' && mode&0o111 != 0 && !opts.ExecAuxSet && !opts.AuxSet {
			return 0, fmt.Errorf("a2minix: populate: %s: mode %04o has an x-bit but no aux "+
				"(pass --exec-aux for the load address, or --aux to allow 0)", n.host, mode)
		}
		_, in, err := fs.resolve(p)
		if err != nil {
			continue // does not exist yet: the normal case
		}
		existingDir := in.isDir()
		switch {
		case n.kind == 'd' && existingDir:
			// Reuse the directory; its mode is deliberately left alone.
		case n.kind == 'd':
			return 0, fmt.Errorf("a2minix: populate: %s: cannot replace a file with a directory", p)
		case existingDir:
			return 0, fmt.Errorf("a2minix: populate: %s is a directory (cannot replace)", p)
		case opts.Replace:
			// Replaced below.
		default:
			return 0, fmt.Errorf("a2minix: populate: %s already exists (pass --replace)", p)
		}
	}
	// The staged tree is sound; create the destination chain (0755), then
	// write every node in path order. A parent directory always precedes
	// its children, and every write uses the image handle opened once.
	prefix := ""
	if parts, _ := splitPath(dest); len(parts) > 0 {
		for _, part := range parts {
			prefix += "/" + part
			_, in, err := fs.resolve(prefix)
			if err == nil {
				if !in.isDir() {
					return 0, fmt.Errorf("a2minix: populate: destination %q is not a directory", prefix)
				}
				continue
			}
			if err := fs.Mkdir(prefix, 0o755); err != nil {
				return 0, fmt.Errorf("a2minix: populate: %s: %w", prefix, err)
			}
		}
	}
	for _, n := range nodes {
		p := imagePath(n.rel)
		switch n.kind {
		case 'd':
			if _, _, err := fs.resolve(p); err == nil {
				continue // reused above
			}
			if err := fs.MkdirAt(p, n.mode, opts.Mtime, 0); err != nil {
				return 0, fmt.Errorf("a2minix: populate: %s: %w", p, err)
			}
			if err := fs.popMeta(p, opts); err != nil {
				return 0, err
			}
			if opts.Verbose != nil {
				fmt.Fprintf(opts.Verbose, "populate: %s (dir, mode %04o)\n", p, n.mode)
			}
		case 'l':
			if err := fs.popReplace(p, opts.Replace); err != nil {
				return 0, err
			}
			if err := fs.Symlink(p, n.link); err != nil {
				return 0, fmt.Errorf("a2minix: populate: %s: %w", p, err)
			}
			if err := fs.popMeta(p, opts); err != nil {
				return 0, err
			}
			if opts.Verbose != nil {
				fmt.Fprintf(opts.Verbose, "populate: %s (symlink -> %s)\n", p, n.link)
			}
		default: // 'f'
			if err := fs.popReplace(p, opts.Replace); err != nil {
				return 0, err
			}
			data, err := os.ReadFile(n.host)
			if err != nil {
				return 0, fmt.Errorf("a2minix: populate: %w", err)
			}
			mode := n.mode
			if opts.ModeSet {
				mode = opts.Mode
			}
			gid := opts.Aux
			if mode&0o111 != 0 && opts.ExecAuxSet {
				gid = opts.ExecAux
			}
			if err := fs.WriteFileAt(p, data, mode, opts.Mtime, gid); err != nil {
				return 0, fmt.Errorf("a2minix: populate: %s: %w", p, err)
			}
			if err := fs.popMeta(p, opts); err != nil {
				return 0, err
			}
			if opts.Verbose != nil {
				fmt.Fprintf(opts.Verbose, "populate: %s (%d bytes, mode %04o, aux $%04X, from %s)\n",
					p, len(data), mode, gid, n.host)
			}
		}
	}
	if err := fs.Fsck(); err != nil {
		return 0, err
	}
	return len(nodes), nil
}

// popReplace removes an existing file/symlink at p when Replace is set; the
// preflight already proved it exists and is not a directory.
func (fs *FS) popReplace(p string, replace bool) error {
	if !replace {
		return nil
	}
	if _, _, err := fs.resolve(p); err != nil {
		return nil // nothing there
	}
	if err := fs.Remove(p); err != nil {
		return fmt.Errorf("a2minix: populate: %s: %w", p, err)
	}
	return nil
}

// popMeta applies the uid/mtime the write ops default to 0/0.
func (fs *FS) popMeta(p string, opts PopulateOptions) error {
	if opts.UID == 0 && opts.Mtime == 0 {
		return nil
	}
	ino, in, err := fs.resolve(p)
	if err != nil {
		return fmt.Errorf("a2minix: populate: %s: %w", p, err)
	}
	in.Uid = opts.UID
	in.Mtime, in.Ctime = opts.Mtime, opts.Mtime
	if err := fs.writeInode(ino, in); err != nil {
		return fmt.Errorf("a2minix: populate: %s: %w", p, err)
	}
	return fs.flushMeta()
}

// populateDest normalizes and validates the destination directory: absolute,
// no trailing slash, no empty/./.. components. "/" stays "/".
func populateDest(d string) (string, error) {
	if d == "" {
		return "/", nil
	}
	if !strings.HasPrefix(d, "/") {
		return "", fmt.Errorf("a2minix: populate: --dest must be absolute (got %q)", d)
	}
	parts, err := splitPath(d)
	if err != nil {
		return "", fmt.Errorf("a2minix: populate: --dest %q: %w", d, err)
	}
	if len(parts) == 0 {
		return "/", nil
	}
	return "/" + strings.Join(parts, "/"), nil
}

// collectPopulate walks dir and returns the nodes path-sorted by their image
//-relative name. Sort order fixes allocation order: a parent directory sorts
// before every child because it is a prefix, so the write loop never needs to
// create an intermediate directory itself.
func collectPopulate(dir string) ([]popNode, error) {
	var out []popNode
	err := filepath.WalkDir(dir, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if p == dir {
			return nil
		}
		rel, err := filepath.Rel(dir, p)
		if err != nil {
			return err
		}
		rel = filepath.ToSlash(rel)
		info, err := d.Info()
		if err != nil {
			return err
		}
		switch {
		case d.IsDir():
			out = append(out, popNode{rel: rel, host: p, kind: 'd', mode: hostMode(info)})
		case info.Mode()&fs.ModeSymlink != 0:
			target, err := os.Readlink(p)
			if err != nil {
				return err
			}
			out = append(out, popNode{rel: rel, host: p, kind: 'l', link: target})
		case info.Mode().IsRegular():
			out = append(out, popNode{rel: rel, host: p, kind: 'f', mode: hostMode(info)})
		default:
			return fmt.Errorf("a2minix: populate: %s: unsupported file type %s "+
				"(regular files, directories and symlinks only)", p, info.Mode().Type())
		}
		return nil
	})
	if err != nil {
		return nil, err
	}
	sort.Slice(out, func(a, b int) bool { return out[a].rel < out[b].rel })
	return out, nil
}

// hostMode returns the POSIX permission bits including setuid/setgid/sticky,
// which fs.FileMode does not carry whole on all platforms.
func hostMode(info fs.FileInfo) uint16 {
	if st, ok := info.Sys().(*syscall.Stat_t); ok {
		return uint16(st.Mode & 0o7777)
	}
	return uint16(info.Mode().Perm())
}

// pathBase is the last slash-separated component (the image name).
func pathBase(p string) string {
	if i := strings.LastIndexByte(p, '/'); i >= 0 {
		return p[i+1:]
	}
	return p
}
