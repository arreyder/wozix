// Command a2rom acquires and verifies ROM images for the MAME configuration.
//
//	a2rom install [-offline] [-json]   fetch/extract/verify, write roms/mame/<set>/
//	a2rom status  [-json]              same as install -offline (no network)
//	a2rom identify FILE...             find known ROMs inside arbitrary files
//
// Exit status is 0 only when every ROM required by the default emulator
// profile is ok or an accepted placeholder.
package main

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"slices"

	"apple2-lab/internal/romset"
)

// Sets required by the default emulator profile (see emulator/mame/profiles).
var requiredSets = []string{"apple2ee", "votrsc01a", "a2sd"}

func main() {
	if len(os.Args) < 2 {
		usage()
	}
	root := envOr("A2_ROM_ROOT", "roms")
	m, err := romset.Load(filepath.Join(root, "manifest.json"))
	if err != nil {
		fatal(err)
	}
	cmd, args := os.Args[1], os.Args[2:]
	fs := flag.NewFlagSet(cmd, flag.ExitOnError)
	offline := fs.Bool("offline", cmd == "status", "use cache and dumps only")
	asJSON := fs.Bool("json", false, "machine-readable output")
	fs.Parse(args)

	switch cmd {
	case "install", "status":
		logf := func(f string, a ...any) { fmt.Fprintf(os.Stderr, f+"\n", a...) }
		if *asJSON {
			logf = nil
		}
		res := m.Install(context.Background(), romset.Options{Root: root, Offline: *offline, Log: logf})
		ready := true
		for _, r := range res {
			if needed(r.Sets) && r.Status != romset.StatusOK && r.Status != romset.StatusPlaceholder {
				ready = false
			}
		}
		if *asJSON {
			json.NewEncoder(os.Stdout).Encode(map[string]any{"profile_ready": ready, "required_sets": requiredSets, "roms": res})
		} else {
			fmt.Printf("default emulator profile ready: %v\n", ready)
		}
		if !ready {
			os.Exit(1)
		}
	case "identify":
		for _, p := range fs.Args() {
			b, err := os.ReadFile(p)
			if err != nil {
				fatal(err)
			}
			ms := m.Identify(b)
			if len(ms) == 0 {
				fmt.Printf("%s: no known ROM\n", p)
			}
			for _, x := range ms {
				fmt.Printf("%s: %s at offset 0x%x\n", p, x.Name, x.Offset)
			}
		}
	default:
		usage()
	}
}

func needed(sets []string) bool {
	for _, s := range sets {
		if slices.Contains(requiredSets, s) {
			return true
		}
	}
	return false
}

func envOr(k, d string) string {
	if v := os.Getenv(k); v != "" {
		return v
	}
	return d
}

func usage() {
	fmt.Fprintln(os.Stderr, "usage: a2rom install|status [-offline] [-json] | identify FILE...")
	os.Exit(2)
}

func fatal(err error) { fmt.Fprintln(os.Stderr, "a2rom:", err); os.Exit(1) }
