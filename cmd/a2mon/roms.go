package main

import (
	"bytes"
	"crypto/sha256"
	"errors"
	"fmt"
	"hash/crc32"
	"os"
	"path/filepath"
	"strings"

	"apple2-lab/internal/a2mon"
	"apple2-lab/internal/romdump"
	"apple2-lab/internal/romset"
	"apple2-lab/internal/serialtrace"
)

type romRecord struct {
	Name       string         `json:"name"`
	Size       int            `json:"size"`
	SHA256     string         `json:"sha256"`
	CRC32      string         `json:"crc32"`
	Repeatable bool           `json:"repeatable"`
	Known      []romset.Match `json:"known,omitempty"`
	Partial    string         `json:"partial,omitempty"`
}

func captureROMs(c *a2mon.Client, h *a2mon.Hello, helperPath, out string) (failure error) {
	const (
		helper       = 0x5a00
		buffer       = 0xa800
		internalSize = 0xf00
	)
	if !h.Diskless || h.Load >= buffer || h.End > buffer {
		return errors.New("ROM capture requires a diskless monitor below $A800")
	}
	rel, err := filepath.Rel("roms", out)
	if err != nil || rel == "." || strings.HasPrefix(rel, "..") {
		return errors.New("ROM output needs a new subdirectory under the ignored roms tree")
	}
	if err = os.Mkdir(out, 0o700); err != nil {
		return err
	}
	image, err := os.ReadFile(helperPath)
	if err != nil {
		return err
	}
	if len(image) == 0 || len(image) > 256 {
		return errors.New("unexpected ROM helper size")
	}
	origCode, err := c.Peek(helper, len(image), false)
	if err != nil {
		return err
	}
	origData, err := c.Peek(buffer, internalSize, false)
	if err != nil {
		return err
	}
	defer func() {
		for _, block := range []struct {
			addr uint16
			b    []byte
		}{{helper, origCode}, {buffer, origData}} {
			err := c.Poke(block.addr, block.b, false)
			if err == nil {
				err = verifyBytes(c, block.addr, block.b)
			}
			failure = errors.Join(failure, err)
		}
	}()
	if err := c.Poke(helper, image, false); err != nil {
		return err
	}
	if err := verifyBytes(c, helper, image); err != nil {
		return err
	}
	manifest, err := romset.Load("roms/manifest.json")
	if err != nil {
		return err
	}
	d := &romdump.Dump{SerialSlot: h.Slot, Regions: map[string]*romdump.Region{}, Ended: true}
	var records []romRecord
	describe := func(name string, b []byte, match bool, partial string) {
		records = append(records, romRecord{Name: name, Size: len(b), SHA256: fmt.Sprintf("%x", sha256.Sum256(b)),
			CRC32: fmt.Sprintf("%08x", crc32.ChecksumIEEE(b)), Repeatable: match, Known: manifest.Identify(b), Partial: partial})
	}
	var differ []string
	snapshot := func(tag string, addr uint16, n int, critical bool, read func() ([]byte, error)) error {
		results := make([][]byte, 2)
		for i := range results {
			transcript.Emit(serialtrace.Event{Kind: "operation", Operation: "Preserve ROM " + tag, Address: fmt.Sprintf("$%04X", addr), N: n,
				Text: fmt.Sprintf("Read %d of 2", i+1)})
			b, e := read()
			if e != nil {
				return e
			}
			results[i] = b
			if err := os.WriteFile(filepath.Join(out, fmt.Sprintf("%s-pass%d.bin", tag, i+1)), b, 0o600); err != nil {
				return err
			}
		}
		match := bytes.Equal(results[0], results[1])
		describe(tag, results[0], match, "")
		result := "repeatable"
		if !match {
			result = "different reads"
		}
		transcript.Emit(serialtrace.Event{Kind: "operation", Operation: "Verify ROM " + tag, N: n, Result: result})
		if !match {
			differ = append(differ, tag)
			if critical {
				return fmt.Errorf("required ROM region %s differs between snapshots", tag)
			}
			return nil
		}
		have := make([]bool, n)
		for i := range have {
			have[i] = true
		}
		d.Regions[tag] = &romdump.Region{Tag: tag, Addr: int(addr), Len: n, Data: results[0], Have: have}
		d.Order = append(d.Order, tag)
		return nil
	}
	loadRegion := func(selector byte, offset uint16, n int) ([]byte, error) {
		reg, err := c.Call(helper, a2mon.Regs{A: selector})
		if err != nil {
			return nil, err
		}
		if reg.A != 0 {
			return nil, fmt.Errorf("ROM helper refused slot %d or active RAM mapping", selector)
		}
		return c.Peek(buffer+offset, n, false)
	}
	if err := snapshot("IC", 0xc100, internalSize, true, func() ([]byte, error) { return loadRegion(0, 0, internalSize) }); err != nil {
		return err
	}
	if err := snapshot("LC", 0xd000, 0x3000, true, func() ([]byte, error) { return c.Peek(0xd000, 0x3000, false) }); err != nil {
		return err
	}
	for slot := byte(1); slot <= 7; slot++ {
		critical := int(slot) == h.Slot
		if err := snapshot(fmt.Sprintf("S%d", slot), 0xc000+uint16(slot)*0x100, 0x100, critical,
			func() ([]byte, error) { return loadRegion(slot, 0, 0x100) }); err != nil {
			return err
		}
		window := 0x7ff
		if critical {
			// The SSC's expansion ROM ends at CEFF. Later addresses can
			// expose the floating bus even while the slot ROM is selected.
			window = 0x700
		}
		if err := snapshot(fmt.Sprintf("X%d", slot), 0xc800, window, critical,
			func() ([]byte, error) { return loadRegion(slot, 0x100, window) }); err != nil {
			return err
		}
		if critical {
			if err := snapshot(fmt.Sprintf("X%d-tail", slot), 0xcf00, 0xff, false,
				func() ([]byte, error) { return loadRegion(slot, 0x800, 0xff) }); err != nil {
				return err
			}
		}
	}
	images, warnings := romdump.Stitch(d)
	for _, im := range images {
		if err := os.WriteFile(filepath.Join(out, im.Name+".bin"), im.Data, 0o600); err != nil {
			return err
		}
		describe(im.Name, im.Data, true, im.Partial)
	}
	report := map[string]any{"hello": h, "regions_and_images": records, "unstable_regions": differ, "warnings": warnings}
	if err := writeResult(filepath.Join(out, "report.json"), report); err != nil {
		return err
	}
	// The spectator carries semantic events for this command. ROM bytes
	// are captured only in the ignored archive directory.
	for _, r := range records {
		if len(r.Known) != 0 {
			fmt.Printf("%s: %s\n", r.Name, r.Known[0].Name)
		}
	}
	fmt.Printf("ROM capture saved in %s\n", out)
	return nil
}
