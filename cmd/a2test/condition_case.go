package main

import (
	"bytes"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"

	"apple2-lab/internal/emu"
)

// The reproduction runner builds these opt-in disks in a private directory.
func conditionCases() []emuCase {
	dir := os.Getenv("A2_CMPZERO_RUN")
	if dir == "" {
		dir = "build/compiler-cmpzero"
	}
	var cases []emuCase
	for _, variant := range []struct {
		name, disk string
		compiler   byte
	}{
		{"llvm-o2", "mos-O2.po", 3},
		{"llvm-os", "mos-Os.po", 3},
		{"cc65", "cc65-Oirs.po", 2},
	} {
		cases = append(cases, emuCase{
			Name: "compiler-cmpzero-" + variant.name, Frames: 900,
			Disk: filepath.Join(dir, variant.disk),
			Post: func(r *emu.Result) []string {
				data, err := hex.DecodeString(r.MailboxHex)
				if err != nil || len(data) < 32 || string(data[:4]) != "A2LB" ||
					data[4] != 2 || data[7] != variant.compiler {
					return []string{"missing completed compiler probe mailbox"}
				}
				want := []byte{
					0, 0, 1, 1, 0, 0, 1, 1,
					1, 0, 0, 0, 1, 0, 0, 0,
					0, 1, 0, 0, 0, 1, 0, 0,
				}
				if got := data[8:32]; !bytes.Equal(got, want) {
					return []string{fmt.Sprintf("compiler probe observations %x, want %x", got, want)}
				}
				return nil
			},
		})
	}
	return cases
}
