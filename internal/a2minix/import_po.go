package a2minix

import (
	"fmt"
	"io"
	"os"
	"path"
	"sort"
	"strings"

	"apple2-lab/internal/prodos"
)

// POImportOptions configures ImportPO. A zero Inodes/Zones auto-sizes the
// Minix image from the ProDOS volume's contents. Verbose (nil = quiet)
// receives one line per file and one line per dropped metadata item, per
// docs/architecture/minix-v2-phase4-pmli-map.md sections 2-3.
type POImportOptions struct {
	Inodes uint16
	Zones  uint32
	// FreePct reserves free space for a writable root: the auto-sized image
	// keeps at least FreePct% of its zones and inodes unallocated. 0 means
	// DefaultFreePct (25); it is ignored for whichever of Inodes/Zones is
	// given explicitly. Negative or >= 100 is an error.
	FreePct int
	Verbose io.Writer
	// Lowercase folds every destination path to lowercase (A2-729):
	// ProDOS names are uppercase (BIN/HTTPGET), a Minix root wants
	// /bin/httpget. Default false keeps names verbatim. Folding fails
	// closed: two entries that fold to the same path are an error
	// before anything is written.
	Lowercase bool
}

// DefaultFreePct is the free-space reservation ImportPO applies when
// POImportOptions.FreePct is left at its zero value (A2-577).
const DefaultFreePct = 25

// poModeFor maps a ProDOS entry to a Minix v2 mode: directories 0755; BIN $06
// carries the exec bit; SYS $FF does NOT (A2-729, closing the A2-575
// contract gap). In maux's P13 loader the Minix x-bit means "load at $0800",
// which is the BIN $06 userland convention. A ProDOS SYS $FF launcher loads
// at $2000 instead, so marking it exec would make P13 cold-spawn load a
// $2000 SYS image at $0800 and crash. SYS files import as plain 0644.
func poModeFor(e prodos.Entry) uint16 {
	if e.StorageType == prodos.StorageSubdir {
		return 0o40755
	}
	switch e.FileType {
	case 0x06:
		return 0o100755
	default:
		return 0o100644
	}
}

// poFoldDest folds a ProDOS-relative path to its Minix destination when
// lowercase normalization is on (A2-729); otherwise the path is verbatim.
func poFoldDest(p string, lowercase bool) string {
	if lowercase {
		return strings.ToLower(p)
	}
	return p
}

// poCheckFoldCollisions fails closed when two entries would fold to the
// same Minix path (e.g. BIN/MID.BIN renamed "big.bin" beside BIN/BIG.BIN).
// Runs before Mkfs, so a rejected import writes nothing.
func poCheckFoldCollisions(entries []prodos.Entry) error {
	seen := make(map[string]string, len(entries))
	for _, e := range entries {
		folded := poFoldDest(e.Path, true)
		if prev, ok := seen[folded]; ok {
			return fmt.Errorf("a2minix: --lowercase collision: %s and %s both fold to /%s", prev, e.Path, folded)
		}
		seen[folded] = e.Path
	}
	return nil
}

// poMinixName validates a Minix component derived from a ProDOS name. Names
// are copied verbatim (case preserved, no folding); components longer than the
// Minix v2 limit are rejected rather than silently truncated. ProDOS caps
// names at 15, so this is defensive.
func poMinixName(name string) error {
	if name == "" {
		return fmt.Errorf("a2minix: empty file name")
	}
	if len(name) > NameLen {
		return fmt.Errorf("a2minix: name %q is %d chars (Minix v2 max %d)", name, len(name), NameLen)
	}
	return nil
}

func poMtime(e prodos.Entry) uint32 {
	if e.Modified.IsZero() {
		return 0
	}
	return uint32(e.Modified.Unix())
}

// poFileZoneNeed mirrors writeInodeData's allocation for a file of size bytes
// (direct + single- + double-indirect blocks).
func poFileZoneNeed(size uint32) uint64 {
	if size == 0 {
		return 0
	}
	blocks := uint64((size + BlockSize - 1) / BlockSize)
	z := blocks
	if blocks > 7 {
		z++ // single-indirect index block
	}
	if blocks > 7+256 {
		z += 1 + (blocks-7-256+255)/256 // double-indirect master + index blocks
	}
	return z
}

// poGeometry derives the Minix geometry: inode count and 1 KiB zone count.
// When auto-sizing it also reserves freePct% of both, so the mounted volume
// has room to grow (A2-577).
func poGeometry(entries []prodos.Entry, opts POImportOptions) (uint16, uint32, error) {
	freePct := opts.FreePct
	if freePct == 0 {
		freePct = DefaultFreePct
	}
	if freePct < 0 || freePct >= 100 {
		return 0, 0, fmt.Errorf("a2minix: free-pct %d out of range (1..99)", freePct)
	}
	keep := uint64(100 - freePct) // percent of the image that may be used

	files := 0
	dirs := map[string]bool{"/": true}
	children := map[string]int{"/": 0}
	var dataZones uint64

	for _, e := range entries {
		parent := path.Dir("/" + e.Path)
		children[parent]++
		switch e.StorageType {
		case prodos.StorageSubdir:
			dirs["/"+e.Path] = true
		case prodos.StorageSeedling, prodos.StorageSapling, prodos.StorageTree:
			files++
			dataZones += poFileZoneNeed(e.EOF)
		default:
			return 0, 0, fmt.Errorf("a2minix: %s: unsupported ProDOS storage type %d", e.Path, e.StorageType)
		}
	}
	for d := range dirs {
		n := children[d]
		z := uint64((n+2)*DirEntSize+BlockSize-1) / BlockSize
		if z == 0 {
			z = 1
		}
		dataZones += z
	}

	inodes := opts.Inodes
	if inodes == 0 {
		need := uint64(files + len(dirs) + 8)
		if need < 32 {
			need = 32
		}
		// Reserve freePct% of the inodes too.
		need = (need*100 + keep - 1) / keep
		if need > 0xffff {
			return 0, 0, fmt.Errorf("a2minix: too many inodes (%d)", need)
		}
		inodes = uint16((need + 15) / 16 * 16)
	}

	zones := opts.Zones
	if zones == 0 {
		zones = 64
		for i := 0; i < 64; i++ {
			g, err := computeGeometry(zones, inodes)
			if err != nil {
				zones = zones*2 + 64
				continue
			}
			used := uint64(g.firstdata) + dataZones
			// zones must be at least used/keep (so free >= freePct%).
			minTotal := (used*100 + keep - 1) / keep
			if uint64(zones) >= minTotal {
				break
			}
			zones = uint32(minTotal) + 16
		}
	}
	if _, err := computeGeometry(zones, inodes); err != nil {
		return 0, 0, err
	}
	return inodes, zones, nil
}

// ImportPO converts the ProDOS volume at poPath into a fresh Minix v2 image at
// imagePath. The directory tree and file bytes are reproduced exactly.
func ImportPO(poPath, imagePath string, opts POImportOptions) error {
	data, err := os.ReadFile(poPath)
	if err != nil {
		return err
	}
	im := &prodos.Image{Data: data}
	entries, err := im.Walk()
	if err != nil {
		return err
	}
	if opts.Lowercase {
		if err := poCheckFoldCollisions(entries); err != nil {
			return err
		}
		for i := range entries {
			entries[i].Path = poFoldDest(entries[i].Path, true)
			entries[i].Name = path.Base(entries[i].Path)
		}
	}
	inodes, zones, err := poGeometry(entries, opts)
	if err != nil {
		return err
	}
	if err := Mkfs(imagePath, MkfsOptions{Inodes: inodes, Zones: zones}); err != nil {
		return err
	}
	fs, err := Open(imagePath)
	if err != nil {
		return err
	}
	fail := func(e error) error {
		fs.Close()
		return e
	}

	// Deterministic order; a directory path always sorts before its children,
	// so parents exist before they are populated.
	sort.Slice(entries, func(i, j int) bool { return entries[i].Path < entries[j].Path })

	for _, e := range entries {
		if e.StorageType != prodos.StorageSubdir {
			continue
		}
		if err := poMinixName(e.Name); err != nil {
			return fail(err)
		}
		if err := fs.MkdirAt("/"+e.Path, 0o755, poMtime(e), e.AuxType); err != nil {
			return fail(err)
		}
		if opts.Verbose != nil {
			fmt.Fprintf(opts.Verbose, "import-po: /%s DIR mode=040755\n", e.Path)
		}
	}
	for _, e := range entries {
		if e.StorageType == prodos.StorageSubdir {
			continue
		}
		if err := poMinixName(e.Name); err != nil {
			return fail(err)
		}
		content, err := im.ReadFile(e)
		if err != nil {
			return fail(fmt.Errorf("a2minix: /%s: %w", e.Path, err))
		}
		mode := poModeFor(e)
		if err := fs.WriteFileAt("/"+e.Path, content, mode, poMtime(e), e.AuxType); err != nil {
			return fail(err)
		}
		if opts.Verbose != nil {
			fmt.Fprintf(opts.Verbose, "import-po: /%s %s mode=0%o size=%d\n",
				e.Path, prodos.FileTypeName(e.FileType), mode&0o7777, len(content))
			fmt.Fprintf(opts.Verbose, "import-po: /%s: stored aux $%04X (gid)\n", e.Path, e.AuxType)
			switch e.FileType {
			case 0x04, 0x06, 0xFF:
			default:
				fmt.Fprintf(opts.Verbose, "import-po: /%s: dropped file type $%02X\n", e.Path, e.FileType)
			}
		}
	}
	if err := fs.Fsck(); err != nil {
		return fail(err)
	}
	return fs.Close()
}
