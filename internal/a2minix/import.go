package a2minix

import (
	"fmt"
	"io"
	"os"
	"strconv"
	"strings"
)

// Manifest format (one file per line, `#` comments and blank lines ignored):
//
//	<host_path> <dest_path> <octal_mode> [aux_type]
//
// dest parent directories are created automatically. The optional aux_type
// field is the ProDOS aux type (spec 1.4); it is stored verbatim in the inode
// gid (A2-590), where the loader reads it as the load address (0 = $0800).
const ManifestDoc = "<host_path> <dest_path> <octal_mode> [aux_type]"

// Import reads manifestPath and populates the image, then runs Fsck. verbose
// (nil to suppress) receives one line per imported file and per dropped
// aux-type.
func (fs *FS) Import(manifestPath string, verbose io.Writer) error {
	raw, err := os.ReadFile(manifestPath)
	if err != nil {
		return err
	}
	for lineno, line := range strings.Split(string(raw), "\n") {
		if i := strings.IndexByte(line, '#'); i >= 0 {
			line = line[:i]
		}
		fields := strings.Fields(line)
		if len(fields) == 0 {
			continue
		}
		if len(fields) < 3 || len(fields) > 4 {
			return fmt.Errorf("a2minix: %s:%d: want %s", manifestPath, lineno+1, ManifestDoc)
		}
		host, dest, modeStr := fields[0], fields[1], fields[2]
		aux := ""
		if len(fields) == 4 {
			aux = fields[3]
		}
		mode, err := strconv.ParseUint(strings.TrimPrefix(strings.TrimPrefix(modeStr, "0o"), "0O"), 8, 16)
		if err != nil {
			return fmt.Errorf("a2minix: %s:%d: bad octal mode %q", manifestPath, lineno+1, modeStr)
		}
		content, err := os.ReadFile(host)
		if err != nil {
			return fmt.Errorf("a2minix: %s:%d: %w", manifestPath, lineno+1, err)
		}
		if err := fs.ensureDirs(dest); err != nil {
			return fmt.Errorf("a2minix: %s:%d: %w", manifestPath, lineno+1, err)
		}
		// A2-593 §4.1 / A2-595: an executable with no aux_type has no load
		// address, so importing it silently would leave gid 0 and the loader
		// would guess $0800. Fail closed and name the line instead.
		if aux == "" && mode&0o111 != 0 {
			return fmt.Errorf("a2minix: %s:%d: mode %04o has an x-bit but no aux_type "+
				"(give the load address, e.g. $2000; %s)", manifestPath, lineno+1, mode, ManifestDoc)
		}
		gid, err := parseAux(aux)
		if err != nil {
			return fmt.Errorf("a2minix: %s:%d: %w", manifestPath, lineno+1, err)
		}
		if err := fs.WriteFileAt(dest, content, uint16(mode), 0, gid); err != nil {
			return fmt.Errorf("a2minix: %s:%d: %w", manifestPath, lineno+1, err)
		}
		if verbose != nil {
			fmt.Fprintf(verbose, "import: %s (%d bytes, mode %04o, aux $%04X)\n",
				dest, len(content), mode, gid)
		}
	}
	return fs.Fsck()
}

// parseAux parses a manifest aux_type field: $hex, 0xhex or decimal, empty = 0.
func parseAux(s string) (uint16, error) {
	if s == "" {
		return 0, nil
	}
	v, err := strconv.ParseUint(strings.TrimPrefix(strings.TrimPrefix(s, "$"), "0x"), 16, 16)
	if err != nil {
		if d, derr := strconv.ParseUint(s, 10, 16); derr == nil {
			return uint16(d), nil
		}
		return 0, fmt.Errorf("bad aux_type %q", s)
	}
	return uint16(v), nil
}

func (fs *FS) ensureDirs(dest string) error {
	parts := strings.Split(strings.Trim(dest, "/"), "/")
	if len(parts) < 2 {
		return nil
	}
	path := ""
	for _, p := range parts[:len(parts)-1] {
		path += "/" + p
		if _, _, err := fs.resolve(path); err != nil {
			if err := fs.Mkdir(path, 0o755); err != nil {
				return err
			}
		}
	}
	return nil
}
