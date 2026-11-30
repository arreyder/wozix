// Command a2screen prints the exact text of an Apple IIe screenshot.
//
//	a2screen [-cols 40|80] [-font roms/mame/apple2ee/342-0265-a.chr] SNAP.png...
//
// Text is decoded by glyph matching against the video ROM (internal/screen);
// cells that match no glyph (graphics, MouseText) print as '?'.
package main

import (
	"flag"
	"fmt"
	"os"
	"strings"

	"apple2-lab/internal/screen"
)

func main() {
	cols := flag.Int("cols", 80, "40 or 80 columns")
	font := flag.String("font", "roms/mame/apple2ee/342-0265-a.chr", "video ROM")
	trim := flag.Bool("trim", true, "drop trailing blank lines")
	flag.Parse()
	f, err := screen.LoadFont(*font)
	if err != nil {
		fmt.Fprintln(os.Stderr, "a2screen:", err)
		os.Exit(1)
	}
	for _, p := range flag.Args() {
		lines, err := f.DecodeFile(p, *cols)
		if err != nil {
			fmt.Fprintln(os.Stderr, "a2screen:", err)
			os.Exit(1)
		}
		if *trim {
			for len(lines) > 0 && lines[len(lines)-1] == "" {
				lines = lines[:len(lines)-1]
			}
		}
		fmt.Println(strings.Join(lines, "\n"))
	}
}
