// Command a2upload reads and writes main RAM through the Applesoft prompt.
package main

import (
	"flag"
	"fmt"
	"os"
	"strings"
	"time"

	"go.bug.st/serial"

	"apple2-lab/internal/applesoft"
)

func main() {
	device := flag.String("port", "", "SSC serial device, preferably /dev/serial/by-id/...")
	pace := flag.Duration("pace", applesoft.DefaultPace, "delay between transmitted BASIC characters")
	baud := flag.Int("baud", 9600, "SSC baud rate (8N1)")
	address := flag.Uint("addr", 0x6000, "binary load address (decimal or 0x-prefixed)")
	probe := flag.String("probe", "", "run one BASIC PRINT expression")
	enter := flag.Bool("enter", false, "CALL the binary after checking it in RAM")
	reuse := flag.Bool("reuse", false, "with -enter, verify the first 32 bytes of an installed image and CALL it")
	backup := flag.String("backup", "", "save pre-upload RAM to a new file")
	flag.Parse()
	if *device == "" || *pace < 0 || *address < 0x0200 || *address >= 0xc000 || *baud <= 0 ||
		flag.NArg() > 1 || (*probe != "" && (flag.NArg() != 0 || *enter || *backup != "")) ||
		(*reuse && (!*enter || *backup != "")) || (flag.NArg() == 0 && *probe == "") {
		flag.Usage()
		os.Exit(2)
	}
	var image []byte
	var err error
	if flag.NArg() == 1 {
		image, err = os.ReadFile(flag.Arg(0))
		check(err)
		if len(image) == 0 || len(image) > 0xc000-int(*address) {
			check(fmt.Errorf("binary does not fit in main RAM"))
		}
	}

	port, err := serial.Open(*device, &serial.Mode{
		BaudRate: *baud, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit,
	})
	check(err)
	defer port.Close()
	check(port.SetReadTimeout(100 * time.Millisecond))
	c := applesoft.New(port, *pace)
	start := time.Now()
	if *probe != "" {
		if strings.ContainsAny(*probe, ":?\r\n") {
			check(fmt.Errorf("probe must be a single PRINT expression"))
		}
		out, err := c.Line("PRINT " + *probe)
		check(err)
		fmt.Printf("%s (%s)\n", out, time.Since(start).Round(time.Millisecond))
		return
	}
	out, err := c.Line("PRINT 2+2")
	check(err)
	if out != "4" {
		check(fmt.Errorf("expected Applesoft prompt and result 4, got %q", out))
	}
	if *reuse {
		if len(image) < applesoft.EntryBytes {
			check(fmt.Errorf("installed images must have at least %d bytes for the entry check", applesoft.EntryBytes))
		}
		check(c.Verify(uint16(*address), image[:applesoft.EntryBytes]))
	} else {
		lo, hi, err := c.FreeRange()
		check(err)
		// Peek may allocate its FOR variable. Leave space for BASIC state
		// to grow during the immediate commands.
		if int(*address) < lo+256 || int(*address)+len(image) > hi {
			check(fmt.Errorf("image overlaps live BASIC storage (free range $%04X-$%04X)", lo, hi-1))
		}
		if *backup != "" {
			data, err := c.Peek(uint16(*address), len(image))
			check(err)
			f, err := os.OpenFile(*backup, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0o600)
			check(err)
			_, err = f.Write(data)
			closeErr := f.Close()
			check(err)
			check(closeErr)
			fmt.Fprintf(os.Stderr, "Saved %d original bytes to %s\n", len(data), *backup)
		}
		start = time.Now()
		check(c.Upload(uint16(*address), image))
		fmt.Printf("Verified %d bytes at $%04X in %s\n", len(image), *address, time.Since(start).Round(time.Millisecond))
	}
	if *enter {
		check(c.Enter(uint16(*address)))
		fmt.Printf("Sent CALL %d from Applesoft\n", *address)
	}
}

func check(err error) {
	if err != nil {
		fmt.Fprintln(os.Stderr, "a2upload:", err)
		os.Exit(1)
	}
}
