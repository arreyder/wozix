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
// field is the ProDOS aux type (spec 1.4); Minix v2 has no aux storage, so when
// -v is set Import logs the drop rather than silently discarding it.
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
		if err := fs.WriteFile(dest, content, uint16(mode)); err != nil {
			return fmt.Errorf("a2minix: %s:%d: %w", manifestPath, lineno+1, err)
		}
		if verbose != nil {
			fmt.Fprintf(verbose, "import: %s (%d bytes, mode %04o)\n", dest, len(content), mode)
			if aux != "" {
				fmt.Fprintf(verbose, "import: %s: dropped ProDOS aux-type %s (Minix v2 has no aux metadata)\n", dest, aux)
			}
		}
	}
	return fs.Fsck()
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
