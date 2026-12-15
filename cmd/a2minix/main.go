// Command a2minix is the M7+ host-side Minix v2 image tool (spec §4.1):
//
//	a2minix mkfs   -2 -n 30 -i <inodes> [-z <zones>] <image>
//	a2minix import [-v] <manifest> <image>
//	a2minix ls     [-l] <image> <path>
//	a2minix cat    <image> <path>
//	a2minix stat   <image> <path>
//	a2minix fsck   <image>
package main

import (
	"fmt"
	"os"
	"strconv"
	"strings"

	"apple2-lab/internal/a2minix"
)

func usage() {
	fmt.Fprint(os.Stderr, `usage:
  a2minix mkfs   -2 -n 30 -i <inodes> [-z <zones>] <image>
  a2minix import [-v] <manifest> <image>
  a2minix populate <image> <dir> [--dest D] [--mode M] [--exec-aux H] [--aux H] [--uid U] [--mtime N] [--replace] [-v]
                                  deterministic single-pass staging of a host tree
  a2minix import-po [-v] [--lowercase] [--free-pct <n>] [-i <inodes>] [-z <zones>] <volume.po> <image.minix>
  a2minix ls     [-l] <image> <path>
  a2minix cat    <image> <path>
  a2minix stat   <image> <path>
  a2minix fsck   <image>
  a2minix export <image> <dir> [--manifest out]      extract the tree (+ import-format manifest)
  a2minix diff   <imageA> <imageB|manifest>         tree diff; exit 1 on any difference
  a2minix put    <image> <hostfile> <path> [--mode M] [--uid U] [--gid G]
  a2minix mkdir  <image> <path> [--mode M]
  a2minix rm     <image> <path>
  a2minix rmdir  <image> <path>
  a2minix chmod  <image> <path> <mode>
  a2minix chown  <image> <path> <uid> <gid>
  a2minix ln     [-s] <image> <target> <path>
  a2minix truncate <image> <path> <size>
Every write op verifies the image with fsck before it exits.
`)
}

func die(format string, a ...any) {
	fmt.Fprintf(os.Stderr, "a2minix: "+format+"\n", a...)
	os.Exit(1)
}

func main() {
	if len(os.Args) < 2 {
		usage()
		os.Exit(2)
	}
	switch os.Args[1] {
	case "mkfs":
		cmdMkfs(os.Args[2:])
	case "import":
		cmdImport(os.Args[2:])
	case "populate":
		cmdPopulate(os.Args[2:])
	case "import-po":
		cmdImportPO(os.Args[2:])
	case "ls":
		cmdLs(os.Args[2:])
	case "cat":
		cmdCat(os.Args[2:])
	case "stat":
		cmdStat(os.Args[2:])
	case "fsck":
		cmdFsck(os.Args[2:])
	case "export":
		cmdExport(os.Args[2:])
	case "diff":
		cmdDiff(os.Args[2:])
	case "put":
		cmdPut(os.Args[2:])
	case "mkdir":
		cmdMkdir(os.Args[2:])
	case "rm":
		cmdRm(os.Args[2:])
	case "rmdir":
		cmdRmdir(os.Args[2:])
	case "chmod":
		cmdChmod(os.Args[2:])
	case "chown":
		cmdChown(os.Args[2:])
	case "ln":
		cmdLn(os.Args[2:])
	case "truncate":
		cmdTruncate(os.Args[2:])
	case "-h", "--help", "help":
		usage()
	default:
		usage()
		os.Exit(2)
	}
}

func cmdMkfs(args []string) {
	var opts a2minix.MkfsOptions
	version2 := false
	nameLen := 0
	var image string
	for i := 0; i < len(args); i++ {
		a := args[i]
		switch {
		case a == "-2":
			version2 = true
		case a == "-n":
			i++
			if i >= len(args) {
				die("-n needs a value")
			}
			n, err := strconv.Atoi(args[i])
			if err != nil {
				die("-n %q not a number", args[i])
			}
			nameLen = n
		case a == "-i":
			i++
			if i >= len(args) {
				die("-i needs a value")
			}
			n, err := strconv.Atoi(args[i])
			if err != nil || n < 2 || n > 0xffff {
				die("-i %q out of range", args[i])
			}
			opts.Inodes = uint16(n)
		case a == "-z":
			i++
			if i >= len(args) {
				die("-z needs a value")
			}
			n, err := strconv.Atoi(args[i])
			if err != nil || n < 16 {
				die("-z %q out of range", args[i])
			}
			opts.Zones = uint32(n)
		case strings.HasPrefix(a, "-"):
			die("unknown flag %q", a)
		default:
			if image != "" {
				die("unexpected argument %q", a)
			}
			image = a
		}
	}
	if image == "" {
		usage()
		os.Exit(2)
	}
	if !version2 {
		die("mkfs requires -2 (Minix v2)")
	}
	if nameLen != 30 {
		die("mkfs requires -n 30")
	}
	if opts.Inodes == 0 {
		die("mkfs requires -i <inodes>")
	}
	if err := a2minix.Mkfs(image, opts); err != nil {
		die("%v", err)
	}
}

func cmdImport(args []string) {
	verbose := false
	var rest []string
	for _, a := range args {
		if a == "-v" || a == "--verbose" {
			verbose = true
		} else {
			rest = append(rest, a)
		}
	}
	if len(rest) != 2 {
		die("import needs <manifest> <image>")
	}
	fs, err := a2minix.Open(rest[1])
	if err != nil {
		die("%v", err)
	}
	var w *os.File
	if verbose {
		w = os.Stdout
	}
	if err := fs.Import(rest[0], w); err != nil {
		fs.Close()
		die("%v", err)
	}
	if err := fs.Close(); err != nil {
		die("%v", err)
	}
}

func openImage(p string) *a2minix.FS {
	fs, err := a2minix.Open(p)
	if err != nil {
		die("%v", err)
	}
	return fs
}

// openImageRO is openImage for inspection commands (fsck, ls, cat, stat,
// export, diff via ImageEntries): the image file is never written.
func openImageRO(p string) *a2minix.FS {
	fs, err := a2minix.OpenRO(p)
	if err != nil {
		die("%v", err)
	}
	return fs
}

func cmdImportPO(args []string) {
	verbose := false
	var opts a2minix.POImportOptions
	var rest []string
	for i := 0; i < len(args); i++ {
		a := args[i]
		switch a {
		case "-v", "--verbose":
			verbose = true
		case "--lowercase":
			opts.Lowercase = true
		case "-i":
			i++
			if i >= len(args) {
				die("-i needs a value")
			}
			n, err := strconv.Atoi(args[i])
			if err != nil || n < 2 || n > 0xffff {
				die("-i %q out of range", args[i])
			}
			opts.Inodes = uint16(n)
		case "-z":
			i++
			if i >= len(args) {
				die("-z needs a value")
			}
			n, err := strconv.Atoi(args[i])
			if err != nil || n < 16 {
				die("-z %q out of range", args[i])
			}
			opts.Zones = uint32(n)
		case "--free-pct":
			i++
			if i >= len(args) {
				die("--free-pct needs a value")
			}
			opts.FreePct = parseFreePct(args[i])
		default:
			if v, ok := strings.CutPrefix(a, "--free-pct="); ok {
				opts.FreePct = parseFreePct(v)
				continue
			}
			if strings.HasPrefix(a, "-") {
				die("unknown flag %q", a)
			}
			rest = append(rest, a)
		}
	}
	if len(rest) != 2 {
		die("import-po needs <volume.po> <image.minix>")
	}
	if verbose {
		opts.Verbose = os.Stdout
	}
	if err := a2minix.ImportPO(rest[0], rest[1], opts); err != nil {
		die("%v", err)
	}
}

// parseFreePct validates the --free-pct value: the percentage of zones and
// inodes kept free for a writable root (A2-577).
func parseFreePct(s string) int {
	n, err := strconv.Atoi(s)
	if err != nil || n < 1 || n > 99 {
		die("--free-pct %q out of range (1..99)", s)
	}
	return n
}

func cmdLs(args []string) {
	long := false
	var rest []string
	for _, a := range args {
		if a == "-l" || a == "--long" {
			long = true
		} else {
			rest = append(rest, a)
		}
	}
	if len(rest) != 2 {
		die("ls needs <image> <path>")
	}
	fs := openImageRO(rest[0])
	defer fs.Close()
	entries, err := fs.Ls(rest[1])
	if err != nil {
		die("%v", err)
	}
	for _, e := range entries {
		if long {
			info, err := fs.Stat(strings.TrimRight(rest[1], "/") + "/" + e.Name)
			if err != nil {
				die("%v", err)
			}
			kind := "-"
			if info.IsDir {
				kind = "d"
			}
			fmt.Printf("%s%04o %3d %8d %s\n", kind, info.Mode&0o7777, info.Nlinks, info.Size, e.Name)
		} else {
			name := e.Name
			if e.IsDir {
				name += "/"
			}
			fmt.Println(name)
		}
	}
}

func cmdCat(args []string) {
	if len(args) != 2 {
		die("cat needs <image> <path>")
	}
	fs := openImageRO(args[0])
	defer fs.Close()
	data, err := fs.Cat(args[1])
	if err != nil {
		die("%v", err)
	}
	os.Stdout.Write(data)
}

func cmdStat(args []string) {
	if len(args) != 2 {
		die("stat needs <image> <path>")
	}
	fs := openImageRO(args[0])
	defer fs.Close()
	info, err := fs.Stat(args[1])
	if err != nil {
		die("%v", err)
	}
	kind := "file"
	if info.IsDir {
		kind = "directory"
	}
	fmt.Printf("  inode: %d  type: %s  mode: %04o\n", info.Ino, kind, info.Mode&0o7777)
	// gid carries the ProDOS aux type / load address (A2-590), verbatim,
	// including 0 (A2-593: no 0 -> $0800 substitution).
	fmt.Printf("  links: %d  uid: %d  gid: %d  aux: $%04X  size: %d\n",
		info.Nlinks, info.Uid, info.Gid, info.Gid, info.Size)
	fmt.Printf("  atime: %d  mtime: %d  ctime: %d\n", info.Atime, info.Mtime, info.Ctime)
}

func cmdFsck(args []string) {
	repair := false
	var rest []string
	for _, a := range args {
		if a == "-repair" {
			repair = true
		} else {
			rest = append(rest, a)
		}
	}
	if len(rest) != 1 {
		die("fsck [-repair] needs <image>")
	}
	if repair {
		// Safe auto-repair (A2-710): read/write open; fail-closed classes
		// refuse before any write. Default fsck stays OpenRO below.
		fs := openImage(rest[0])
		defer fs.Close()
		repaired, err := fs.Repair()
		if err != nil {
			fmt.Fprintf(os.Stderr, "%v\n", err)
			os.Exit(1)
		}
		if repaired {
			fmt.Println("repaired")
		} else {
			fmt.Println("clean")
		}
		return
	}
	fs := openImageRO(rest[0])
	defer fs.Close()
	if err := fs.Fsck(); err != nil {
		fmt.Fprintf(os.Stderr, "%v\n", err)
		os.Exit(1)
	}
	fmt.Println("clean")
}
