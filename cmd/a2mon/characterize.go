package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"path/filepath"
	"slices"
	"time"

	"apple2-lab/internal/a2mon"
	"apple2-lab/internal/serialtrace"
)

type measurement struct {
	Operation string  `json:"operation"`
	Size      int     `json:"payload_bytes_per_exchange"`
	Exchanges int     `json:"exchanges"`
	Seconds   float64 `json:"seconds"`
	Upload    float64 `json:"upload_bytes_per_second"`
	Download  float64 `json:"download_bytes_per_second"`
	Aggregate float64 `json:"aggregate_bytes_per_second"`
	P50       float64 `json:"p50_ms"`
	P95       float64 `json:"p95_ms"`
	P99       float64 `json:"p99_ms"`
	Max       float64 `json:"max_ms"`
}

func binaryPattern(n, offset int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(i + offset)
	}
	return b
}

func summarize(op string, size int, samples []time.Duration, elapsed time.Duration) measurement {
	m := measurement{Operation: op, Size: size, Exchanges: len(samples), Seconds: elapsed.Seconds()}
	rate := float64(size*len(samples)) / elapsed.Seconds()
	if op != "read" {
		m.Upload = rate
	}
	if op != "write" {
		m.Download = rate
	}
	m.Aggregate = m.Upload + m.Download
	slices.Sort(samples)
	percentile := func(f float64) float64 {
		i := int(math.Ceil(f*float64(len(samples)))) - 1
		return float64(samples[i]) / float64(time.Millisecond)
	}
	m.P50, m.P95, m.P99, m.Max = percentile(0.5), percentile(0.95), percentile(0.99), percentile(1)
	return m
}

func characterize(c *a2mon.Client, h *a2mon.Hello, scratch uint16, count int, enabled bool, bulk int) (_ []measurement, failure error) {
	reserve := max(256, bulk)
	if !h.Dashboard {
		return nil, errors.New("benchmark needs the A2TOP image")
	}
	if scratch < 0x0200 || int(scratch)+reserve > 0xc000 || (int(scratch)+reserve > int(h.Load) && scratch < h.End) {
		return nil, fmt.Errorf("scratch must be a free %d-byte RAM range outside the monitor", reserve)
	}
	old, err := c.Peek(scratch, reserve, false)
	if err != nil {
		return nil, err
	}
	defer func() {
		err := c.Poke(scratch, old, false)
		if err == nil {
			err = verifyBytes(c, scratch, old)
		}
		failure = errors.Join(failure, err)
	}()
	mode := byte(a2mon.TopOff)
	if enabled {
		mode = a2mon.TopOn
	}
	if _, err := c.Dashboard(mode); err != nil {
		return nil, err
	}
	var results []measurement
	sizes := []int{1, 16, 64, 247}
	ops := []string{"write", "read", "echo"}
	if bulk != 0 {
		sizes, ops = []int{bulk}, []string{"write", "read"}
	}
	for _, size := range sizes {
		for _, op := range ops {
			data := binaryPattern(size, 0)
			if op == "read" {
				if err := c.Poke(scratch, data, false); err != nil {
					return nil, err
				}
			}
			transcript.Emit(serialtrace.Event{Kind: "operation", Operation: "Benchmark " + op, N: size, Text: "Timed framed exchanges"})
			start := time.Now()
			samples := make([]time.Duration, 0, count)
			for i := 0; i < count; i++ {
				if op == "write" || op == "echo" {
					data = binaryPattern(size, i*17)
				}
				t := time.Now()
				var err error
				switch op {
				case "write":
					err = c.Poke(scratch, data, false)
				case "read":
					err = verifyBytes(c, scratch, data)
				case "echo":
					var reply []byte
					reply, err = c.Echo(data)
					if err == nil && !bytes.Equal(data, reply) {
						err = errors.New("echo payload mismatch")
					}
				}
				if err != nil {
					return nil, fmt.Errorf("%s %d bytes exchange %d: %w", op, size, i+1, err)
				}
				samples = append(samples, time.Since(t))
			}
			m := summarize(op, size, samples, time.Since(start))
			if op == "write" {
				if err := verifyBytes(c, scratch, data); err != nil {
					return nil, err
				}
			}
			results = append(results, m)
			if _, err := c.SetProgress(a2mon.Progress{Address: scratch, Done: uint16(size), Total: uint16(size), UpBPS: uint16(m.Upload), DownBPS: uint16(m.Download)}); err != nil {
				return nil, err
			}
			fmt.Printf("%-5s %3d B   up %6.1f B/s  down %6.1f B/s  p50 %6.2f ms  p95 %6.2f ms\n", op, size, m.Upload, m.Download, m.P50, m.P95)
		}
	}
	return results, nil
}

func nativeLoad(c *a2mon.Client, h *a2mon.Hello, addr uint16, path, backup string) error {
	image, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	if len(image) == 0 || addr < 0x0200 || len(image) > 0xc000-int(addr) || (int(addr)+len(image) > int(h.Load) && addr < h.End) {
		return errors.New("image must fit in free main RAM outside the running monitor")
	}
	if backup != "" {
		old, err := c.Peek(addr, len(image), false)
		if err != nil {
			return err
		}
		f, err := os.OpenFile(backup, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
		if err != nil {
			return err
		}
		_, err = f.Write(old)
		if err = errors.Join(err, f.Close()); err != nil {
			return err
		}
	}
	e := serialtrace.Event{Kind: "progress", Operation: "Native upload", Address: fmt.Sprintf("$%04X", addr), Total: len(image)}
	t := time.Now()
	for offset := 0; offset < len(image); {
		end := min(offset+a2mon.MaxPayload-3, len(image))
		if err := c.Poke(addr+uint16(offset), image[offset:end], false); err != nil {
			return err
		}
		offset = end
		e.N = offset
		transcript.Emit(e)
		if h.Dashboard {
			up := min(0xffff, int(float64(offset)/time.Since(t).Seconds()))
			if _, err := c.SetProgress(a2mon.Progress{Address: addr, Done: uint16(offset), Total: uint16(len(image)), UpBPS: uint16(up)}); err != nil {
				return err
			}
		}
	}
	if err := verifyBytes(c, addr, image); err != nil {
		return err
	}
	e.Operation = "Verify native upload"
	e.Result = "ok"
	e.Duration = time.Since(t)
	transcript.Emit(e)
	fmt.Printf("Verified %d bytes at $%04X in %s\n", len(image), addr, time.Since(t).Round(time.Millisecond))
	return nil
}

// saveMemory keeps one frame of target bytes in memory. A successful
// snapshot is published without overwriting an earlier snapshot.
func saveMemory(c *a2mon.Client, addr uint16, n int, path string) error {
	end := int(addr) + n
	if n < 1 || n > 0x10000-int(addr) || (addr < 0xd000 && end > 0xc000) {
		return errors.New("snapshot range must fit in memory and exclude $C000-$CFFF")
	}
	f, err := os.CreateTemp(filepath.Dir(path), ".a2snapshot-*")
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	defer f.Close()
	digest := sha256.New()
	w := io.MultiWriter(f, digest)
	for offset := 0; offset < n; {
		size := min(a2mon.MaxPeek, n-offset)
		data, err := c.Peek(addr+uint16(offset), size, false)
		if err != nil {
			return err
		}
		if _, err = w.Write(data); err != nil {
			return err
		}
		offset += size
		transcript.Emit(serialtrace.Event{Kind: "progress", Operation: "Snapshot memory", Address: fmt.Sprintf("$%04X", addr), N: offset, Total: n})
	}
	if err := f.Close(); err != nil {
		return err
	}
	if err := os.Link(f.Name(), path); err != nil {
		return err
	}
	fmt.Printf("Saved %d bytes from $%04X, SHA-256 %x\n", n, addr, digest.Sum(nil))
	return nil
}

func writeResult(path string, v any) error {
	if path == "" {
		return nil
	}
	b, err := json.MarshalIndent(v, "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(path, append(b, '\n'), 0o644)
}

func readTextPage(c *a2mon.Client) (string, error) {
	page, err := c.Peek(0x0400, 1024, false)
	if err != nil {
		return "", err
	}
	var out bytes.Buffer
	for y := range 24 {
		offset := (y&7)*0x80 + (y/8)*0x28
		for _, b := range page[offset : offset+40] {
			b &= 0x7f
			if b < 0x20 {
				b += 0x40
			}
			out.WriteByte(b)
		}
		out.WriteByte('\n')
	}
	return out.String(), nil
}

func echoSoak(c *a2mon.Client, h *a2mon.Hello, count int, scratch uint16, vary bool) (failure error) {
	if scratch != 0 {
		if scratch < 0x0200 || int(scratch)+256 > 0xc000 || (int(scratch)+256 > int(h.Load) && scratch < h.End) {
			return errors.New("soak scratch must be a free 256-byte RAM range outside the monitor")
		}
		old, err := c.Peek(scratch, 256, false)
		if err != nil {
			return err
		}
		defer func() {
			restore := c.Poke(scratch, old, false)
			if restore == nil {
				restore = verifyBytes(c, scratch, old)
			}
			failure = errors.Join(failure, restore)
		}()
	}
	start := time.Now()
	tx, rx := sha256.New(), sha256.New()
	sizes := []int{249}
	if vary {
		sizes = []int{1, 7, 16, 32, 64, 127, 193, 247, 249}
	}
	var coverage [256]bool
	total := 0
	for i := range count {
		p := binaryPattern(sizes[i%len(sizes)], i*31)
		for _, b := range p {
			coverage[b] = true
		}
		total += len(p)
		r, err := c.Echo(p)
		if err != nil || !bytes.Equal(r, p) {
			return fmt.Errorf("echo %d: %v, sample %s", i+1, err, hex.EncodeToString(r[:min(8, len(r))]))
		}
		tx.Write(p)
		rx.Write(r)
		if scratch != 0 && i%16 == 15 {
			p := binaryPattern(256, i)
			if err := c.Poke(scratch, p, false); err != nil {
				return err
			}
			if err := verifyBytes(c, scratch, p); err != nil {
				return err
			}
			program := []byte{0xa9, 0x5a, 0x60}
			if err := c.Poke(scratch, program, false); err != nil {
				return err
			}
			if err := verifyBytes(c, scratch, program); err != nil {
				return err
			}
			regs, err := c.Call(scratch, a2mon.Regs{})
			if err != nil || regs.A != 0x5a {
				return fmt.Errorf("soak CALL: %+v, %v", regs, err)
			}
		}
	}
	if !bytes.Equal(tx.Sum(nil), rx.Sum(nil)) {
		return errors.New("soak checksums differ")
	}
	distinct := 0
	for _, seen := range coverage {
		if seen {
			distinct++
		}
	}
	fmt.Printf("%d exact echoes, %d bytes per direction, %d distinct byte values, %s, SHA-256 %x\n",
		count, total, distinct, time.Since(start).Round(time.Millisecond), tx.Sum(nil))
	return nil
}

func inspectVBL(c *a2mon.Client, enabled bool) error {
	mode := byte(a2mon.TopOff)
	if enabled {
		mode = a2mon.TopOn
	}
	if _, err := c.Dashboard(mode); err != nil {
		return err
	}
	firstAt := time.Now()
	first, err := c.Dashboard(a2mon.TopSnapshot)
	if err != nil {
		return err
	}
	time.Sleep(2 * time.Second)
	lastAt := time.Now()
	last, err := c.Dashboard(a2mon.TopSnapshot)
	if err != nil {
		return err
	}
	t := lastAt.Sub(firstAt).Seconds()
	fmt.Printf("%d VBL edges in %.3f host seconds (%.2f observed edges/sec), %d fields drawn\n",
		last.VBL-first.VBL, t, float64(last.VBL-first.VBL)/t, last.Draws-first.Draws)
	return nil
}

func faultCheck(c *a2mon.Client, wire io.Writer, leavePartial bool) error {
	before, err := c.Status()
	if err != nil {
		return err
	}
	top, err := c.Dashboard(a2mon.TopSnapshot)
	if err != nil {
		return err
	}
	bad := a2mon.Encode(0xf1, a2mon.CmdEcho, []byte{11, 0x7f, 19})
	bad[len(bad)-1] ^= 1
	partial := []byte{0x7e, 0xf2, a2mon.CmdEcho, 4, 0xaa}
	for _, p := range [][]byte{{0x7e, 0xf0, a2mon.CmdEcho, 0xff}, bad, partial} {
		if _, err := wire.Write(p); err != nil {
			return err
		}
		time.Sleep(20 * time.Millisecond)
	}
	got, err := c.Echo([]byte{0x00, 0x7d, 0x7e, 0xa5, 0xff})
	if err != nil || !bytes.Equal(got, []byte{0x00, 0x7d, 0x7e, 0xa5, 0xff}) {
		return fmt.Errorf("frame resynchronization: % X, %v", got, err)
	}
	after, err := c.Status()
	if err != nil {
		return err
	}
	stats, err := c.Dashboard(a2mon.TopSnapshot)
	if err != nil {
		return err
	}
	if uint16(after.FramesBad-before.FramesBad) != 2 || stats.CRC-top.CRC != 1 || stats.UART != top.UART {
		return fmt.Errorf("expected one length and one CRC failure: legacy %+v to %+v, A2TOP %+v to %+v", before, after, top, stats)
	}
	fmt.Printf("Rejected overlength and bad CRC, resynchronized after truncated request. CRC=%d UART=%d overruns=%d\n", stats.CRC, stats.UART, stats.Overruns)
	transcript.Emit(serialtrace.Event{Kind: "recovery", Operation: "Resynchronize frame", Result: "ok"})
	if leavePartial {
		transcript.Emit(serialtrace.Event{Kind: "operation", Operation: "Wait for watchdog", Text: "Truncated frame, closing host serial device"})
		_, err = wire.Write(partial)
		time.Sleep(20 * time.Millisecond)
	}
	return err
}
