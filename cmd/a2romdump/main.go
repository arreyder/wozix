// Command a2romdump dumps Apple IIe ROMs over a Super Serial Card.
//
//	a2romdump script  [-org 0800] BIN              print monitor input lines
//	a2romdump typein  -port DEV [-baud 9600] BIN   type BIN into the monitor (IN#2 active)
//	a2romdump capture -port DEV [-baud 9600] -o FILE   record until the "E" line
//	a2romdump assemble [-out roms/dumps] FILE      verify, stitch, identify
//
// Procedure and safety notes: docs/hardware/rom-dump.md.
package main

import (
	"bufio"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"go.bug.st/serial"

	"apple2-lab/internal/romdump"
	"apple2-lab/internal/romset"
)

func main() {
	if len(os.Args) < 2 {
		usage()
	}
	cmd := os.Args[1]
	fs := flag.NewFlagSet(cmd, flag.ExitOnError)
	port := fs.String("port", "", "serial device, e.g. /dev/ttyUSB0")
	baud := fs.Int("baud", 9600, "baud rate (must match the dumper's RATE)")
	org := fs.String("org", "0800", "load address (hex)")
	out := fs.String("o", "", "output file (capture)")
	outDir := fs.String("out", "roms/dumps", "directory for identified images (assemble)")
	timeout := fs.Duration("timeout", 5*time.Minute, "overall timeout (capture)")
	fs.Parse(os.Args[2:])

	switch cmd {
	case "script":
		code := mustRead(fs.Arg(0))
		for _, l := range romdump.MonitorScript(code, mustHex(*org), true) {
			fmt.Println(l)
		}
	case "typein":
		p := mustOpen(*port, *baud)
		defer p.Close()
		code := mustRead(fs.Arg(0))
		check(typein(p, romdump.MonitorScript(code, mustHex(*org), true)))
	case "capture":
		if *out == "" {
			fatal(errors.New("-o FILE required"))
		}
		p := mustOpen(*port, *baud)
		defer p.Close()
		check(capture(p, *out, *timeout))
	case "assemble":
		f, err := os.Open(fs.Arg(0))
		check(err)
		defer f.Close()
		check(assemble(f, *outDir))
	default:
		usage()
	}
}

// typein sends each line, then waits for the monitor's '*' prompt (echo
// comes back through the SSC firmware while IN#2/PR#2 are active).
func typein(p serial.Port, lines []string) error {
	p.SetReadTimeout(200 * time.Millisecond)
	buf := make([]byte, 256)
	for i, l := range lines {
		if _, err := p.Write([]byte(l + "\r")); err != nil {
			return err
		}
		if i == len(lines)-1 {
			break // the G line starts the dumper; no prompt follows
		}
		deadline := time.Now().Add(5 * time.Second)
		var echo strings.Builder
		for !strings.Contains(echo.String(), "*") {
			if time.Now().After(deadline) {
				return fmt.Errorf("no monitor prompt after %q (got %q)", l, echo.String())
			}
			n, _ := p.Read(buf)
			for _, b := range buf[:n] {
				echo.WriteByte(b & 0x7F)
			}
		}
		fmt.Fprintf(os.Stderr, "\r%d/%d lines", i+1, len(lines)-1)
	}
	fmt.Fprintln(os.Stderr, "\nstarted; now run: a2romdump capture")
	return nil
}

func capture(p serial.Port, out string, timeout time.Duration) error {
	f, err := os.Create(out)
	if err != nil {
		return err
	}
	defer f.Close()
	p.SetReadTimeout(time.Second)
	r := bufio.NewReader(&deadlineReader{p: p, until: time.Now().Add(timeout)})
	lines := 0
	for {
		s, err := r.ReadString('\n')
		f.WriteString(s)
		if strings.TrimSpace(s) == "E" {
			fmt.Fprintf(os.Stderr, "\ncomplete: %d lines -> %s\n", lines, out)
			return nil
		}
		if err != nil {
			return fmt.Errorf("after %d lines: %w", lines, err)
		}
		lines++
		if lines%64 == 0 {
			fmt.Fprintf(os.Stderr, "\r%d lines", lines)
		}
	}
}

type deadlineReader struct {
	p     serial.Port
	until time.Time
}

func (d *deadlineReader) Read(b []byte) (int, error) {
	for {
		if time.Now().After(d.until) {
			return 0, errors.New("capture timeout")
		}
		n, err := d.p.Read(b)
		if n > 0 || err != nil {
			return n, err
		}
	}
}

type report struct {
	Dump     *romdump.Dump `json:"dump"`
	Images   []imageResult `json:"images"`
	Warnings []string      `json:"warnings"`
}

type imageResult struct {
	Role    string   `json:"role"`
	Matches []string `json:"matches"` // MAME names whose CRC32+SHA1 match
	Written string   `json:"written"`
	Partial string   `json:"partial,omitempty"`
}

func assemble(r io.Reader, outDir string) error {
	m, err := romset.Load(filepath.Join(envOr("A2_ROM_ROOT", "roms"), "manifest.json"))
	if err != nil {
		return err
	}
	d, err := romdump.Parse(r)
	if err != nil {
		return err
	}
	imgs, warn := romdump.Stitch(d)
	rep := report{Dump: d, Warnings: warn}
	cand := filepath.Join(outDir, "candidates")
	if err := os.MkdirAll(cand, 0o755); err != nil {
		return err
	}
	for _, im := range imgs {
		res := imageResult{Role: im.Name, Partial: im.Partial}
		for _, x := range m.Identify(im.Data) {
			if x.Offset == 0 {
				for _, rr := range m.ROMs {
					if rr.Name == x.Name && rr.Size == len(im.Data) {
						res.Matches = append(res.Matches, x.Name)
					}
				}
			}
		}
		path := filepath.Join(cand, im.Name+".bin")
		if len(res.Matches) > 0 {
			path = filepath.Join(outDir, res.Matches[0])
		}
		if err := os.WriteFile(path, im.Data, 0o644); err != nil {
			return err
		}
		res.Written = path
		rep.Images = append(rep.Images, res)
		status := "NO MATCH (kept as candidate)"
		if len(res.Matches) > 0 {
			status = "verified " + strings.Join(res.Matches, ",")
		}
		fmt.Printf("%-8s %5d bytes  %s\n", im.Name, len(im.Data), status)
	}
	for _, w := range warn {
		fmt.Println("warning:", w)
	}
	b, _ := json.MarshalIndent(rep, "", "  ")
	return os.WriteFile(filepath.Join(outDir, "dump-report.json"), b, 0o644)
}

func mustOpen(dev string, baud int) serial.Port {
	if dev == "" {
		fatal(errors.New("-port required"))
	}
	p, err := serial.Open(dev, &serial.Mode{BaudRate: baud, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit})
	check(err)
	return p
}

func mustRead(p string) []byte {
	if p == "" {
		usage()
	}
	b, err := os.ReadFile(p)
	check(err)
	return b
}

func mustHex(s string) int {
	n, err := strconv.ParseUint(s, 16, 16)
	check(err)
	return int(n)
}

func envOr(k, d string) string {
	if v := os.Getenv(k); v != "" {
		return v
	}
	return d
}

func usage() {
	fmt.Fprintln(os.Stderr, "usage: a2romdump script|typein|capture|assemble ... (see docs/hardware/rom-dump.md)")
	os.Exit(2)
}

func check(err error) {
	if err != nil {
		fatal(err)
	}
}

func fatal(err error) { fmt.Fprintln(os.Stderr, "a2romdump:", err); os.Exit(1) }
