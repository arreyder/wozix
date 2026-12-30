// Command a2disk inspects and normalizes ProDOS block images.
//
//	a2disk ls [-json] IMAGE        list files (recursive)
//	a2disk normalize IMAGE...      fix all timestamps for reproducibility
//	                               (SOURCE_DATE_EPOCH, default 2026-01-01)
//	a2disk sha256 IMAGE...         print sha256 (for publish manifests)
package main

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"strconv"
	"time"

	"apple2-lab/internal/prodos"
)

func main() {
	if len(os.Args) < 3 {
		fmt.Fprintln(os.Stderr, "usage: a2disk ls [-json] IMAGE | normalize IMAGE... | sha256 IMAGE...")
		os.Exit(2)
	}
	cmd := os.Args[1]
	fs := flag.NewFlagSet(cmd, flag.ExitOnError)
	asJSON := fs.Bool("json", false, "JSON output")
	fs.Parse(os.Args[2:])
	for _, p := range fs.Args() {
		data, err := os.ReadFile(p)
		check(err)
		im := &prodos.Image{Data: data}
		switch cmd {
		case "ls":
			vol, err := im.VolumeName()
			check(err)
			es, err := im.Walk()
			check(err)
			if *asJSON {
				tb, _ := im.TotalBlocks()
				json.NewEncoder(os.Stdout).Encode(map[string]any{"image": p, "volume": vol, "total_blocks": tb, "entries": es})
			} else {
				fmt.Print(prodos.Format(vol, es))
			}
		case "normalize":
			_, err := im.Normalize(epoch())
			check(err)
			check(os.WriteFile(p, im.Data, 0o644))
		case "sha256":
			s := sha256.Sum256(data)
			fmt.Printf("%s  %s\n", hex.EncodeToString(s[:]), p)
		default:
			fmt.Fprintln(os.Stderr, "unknown command", cmd)
			os.Exit(2)
		}
	}
}

func epoch() time.Time {
	if v := os.Getenv("SOURCE_DATE_EPOCH"); v != "" {
		if n, err := strconv.ParseInt(v, 10, 64); err == nil {
			return time.Unix(n, 0).UTC()
		}
	}
	return time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
}

func check(err error) {
	if err != nil {
		fmt.Fprintln(os.Stderr, "a2disk:", err)
		os.Exit(1)
	}
}
