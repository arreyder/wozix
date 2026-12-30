// Command a2zbench measures compression for the Apple IIe transport:
// ratio on a corpus of real project artifacts, and NMOS 6502 decoder cost
// in sim65 (cycle counter around the decoder call only), with byte-exact
// verification. docs/research/compression-6502.md.
//
//	a2zbench corpus -o build/zbench/corpus [-main ../apple2-lab] [-phys DIR]
//	a2zbench run -corpus build/zbench/corpus -o build/zbench/report.json \
//	    -lzsa PATH -zx02 PATH [-tscrunch PATH]
package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"

	"apple2-lab/internal/prodos"
)

const maxItem = 16384

type item struct {
	Name   string `json:"name"`
	Kind   string `json:"kind"`
	Source string `json:"source"`
	Bytes  int    `json:"bytes"`
	SHA256 string `json:"sha256"`
}

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: a2zbench corpus|run ...")
		os.Exit(2)
	}
	switch os.Args[1] {
	case "corpus":
		check(corpus(os.Args[2:]))
	case "run":
		check(run(os.Args[2:]))
	case "summary":
		check(summary(os.Args[2:]))
	case "fuzz":
		check(fuzz(os.Args[2:]))
	case "delta":
		check(delta(os.Args[2:]))
	default:
		check(fmt.Errorf("unknown command %q", os.Args[1]))
	}
}

func check(err error) {
	if err != nil {
		fmt.Fprintln(os.Stderr, "a2zbench:", err)
		os.Exit(1)
	}
}

// ---------------------------------------------------------------- corpus

func corpus(args []string) error {
	fs := flag.NewFlagSet("corpus", flag.ExitOnError)
	out := fs.String("o", "build/zbench/corpus", "output directory")
	mainTree := fs.String("main", "../apple2-lab", "main checkout (read-only: disk images, SDK, captures)")
	phys := fs.String("phys", "build/reports/hs-write-1ms", "physical RAM captures from scripts/hs-physical.sh")
	fs.Parse(args)
	if err := os.MkdirAll(*out, 0o755); err != nil {
		return err
	}
	disk := func(img, path string) func() ([]byte, string, error) {
		return func() ([]byte, string, error) {
			full := filepath.Join(*mainTree, "build/disks", img)
			b, err := os.ReadFile(full)
			if err != nil {
				return nil, "", err
			}
			im := &prodos.Image{Data: b}
			es, err := im.Walk()
			if err != nil {
				return nil, "", err
			}
			for _, e := range es {
				if strings.EqualFold(e.Path, path) {
					d, err := im.ReadFile(e)
					return d, img + ":" + path, err
				}
			}
			return nil, "", fmt.Errorf("%s not in %s", path, img)
		}
	}
	file := func(path string, off int) func() ([]byte, string, error) {
		return func() ([]byte, string, error) {
			b, err := os.ReadFile(path)
			if err != nil {
				return nil, "", err
			}
			if off > len(b) {
				return nil, "", fmt.Errorf("%s shorter than offset %d", path, off)
			}
			return b[off:], fmt.Sprintf("%s@%d", path, off), nil
		}
	}
	cat := func(fns ...func() ([]byte, string, error)) func() ([]byte, string, error) {
		return func() ([]byte, string, error) {
			var all []byte
			var srcs []string
			for _, f := range fns {
				b, s, err := f()
				if err != nil {
					return nil, "", err
				}
				all = append(all, b...)
				srcs = append(srcs, s)
			}
			return all, strings.Join(srcs, " + "), nil
		}
	}
	random := func() ([]byte, string, error) {
		b := make([]byte, maxItem)
		rand.New(rand.NewSource(6502)).Read(b)
		return b, "math/rand seed 6502", nil
	}
	defs := []struct {
		name, kind string
		get        func() ([]byte, string, error)
	}{
		{"maux-kernel", "maux kernel binary", disk("maux-patched.po", "MAUX.SYSTEM")},
		{"maux-kseg", "maux kernel segment", disk("maux-patched.po", "KSEG")},
		{"maux-sh", "shell binary", disk("maux-patched.po", "BIN/SH")},
		{"maux-utils", "native utilities", cat(disk("maux-ports.po", "BIN/LS"), disk("maux-ports.po", "BIN/GREP"), disk("maux-ports.po", "BIN/SORT"), disk("maux-ports.po", "BIN/CP"))},
		{"maux-libc", "C library (cc65 maux.lib)", file(filepath.Join(*mainTree, "build/sdk/maux/maux.lib"), 0)},
		{"a2mon-hs", "A2MON binary", file("build/bin/firmware/a2mon-top-hs-s3.bin", 0)},
		{"a2mon-nmos", "A2MON binary", file("build/bin/firmware/a2mon-nmos-s3.bin", 0)},
		{"src-asm", "source code", file("firmware/a2mon/a2mon.s", 0)},
		{"doc-text", "text", file("docs/hardware/stock-iie-serial.md", 0)},
		{"fs-blocks", "filesystem blocks (dev.po 0-31)", file(filepath.Join(*mainTree, "build/disks/dev.po"), 0)},
		{"mem-hires", "memory snapshot $2000-$5FFF (physical)", file(filepath.Join(*phys, "original-2000-5FFF.bin"), 0)},
		{"mem-high", "memory snapshot $9000-$AEFF (physical)", file(filepath.Join(*phys, "original-9000-AEFF.bin"), 0)},
		{"screen-text", "screen memory (physical text page, A2TOP backup)", file(filepath.Join(*phys, "ram-7000.bin"), 0xD00)},
		{"net-pcap", "network payloads (native IPv4 TUN capture)", file(filepath.Join(*mainTree, "build/reports/native-ipv4-tun.wJljFk/tun-ipv4.pcap"), 0)},
		{"random", "incompressible", random},
	}
	var items []item
	for _, d := range defs {
		b, src, err := d.get()
		if err != nil {
			fmt.Fprintf(os.Stderr, "skip %s: %v\n", d.name, err)
			continue
		}
		if d.name == "screen-text" && len(b) > 1024 {
			b = b[:1024]
		}
		if len(b) > maxItem {
			b = b[:maxItem]
			src += fmt.Sprintf(" (first %d bytes)", maxItem)
		}
		if err := os.WriteFile(filepath.Join(*out, d.name+".bin"), b, 0o644); err != nil {
			return err
		}
		sum := sha256.Sum256(b)
		items = append(items, item{Name: d.name, Kind: d.kind, Source: src, Bytes: len(b), SHA256: hex.EncodeToString(sum[:])})
		fmt.Printf("%-12s %6d  %s\n", d.name, len(b), src)
	}
	j, _ := json.MarshalIndent(items, "", "  ")
	return os.WriteFile(filepath.Join(*out, "manifest.json"), j, 0o644)
}

// ---------------------------------------------------------------- codecs

type codec struct {
	Name    string
	Format  string // compressed format shared by decoders
	Decoder string // decoder source (ported or original), "" = host-only
	Entry   string
	Glue    string // "lzsa", "zx02", "rle", "zrle"
}

var codecs = []codec{
	{"lzsa1-fast", "lzsa1", "decompress_fast_v1", "DECOMPRESS_LZSA1_FAST", "lzsa"},
	{"lzsa1-small", "lzsa1", "decompress_small_v1", "DECOMPRESS_LZSA1", "lzsa"},
	{"lzsa2-fast", "lzsa2", "decompress_fast_v2", "DECOMPRESS_LZSA2_FAST", "lzsa"},
	{"lzsa2-small", "lzsa2", "decompress_small_v2", "DECOMPRESS_LZSA2", "lzsa"},
	{"zx02-fast", "zx02", "zx02-fast", "full_decomp", "zx02"},
	{"zx02-optim", "zx02", "zx02-optim", "full_decomp", "zx02"},
	{"zx02-small", "zx02", "zx02-small", "full_decomp", "zx02"},
	{"zx02-bounded", "zx02", "zx02b", "", "zx02b"},
	{"rle", "rle", "rle", "", "rle"},
	{"zrle", "zrle", "rle", "", "zrle"},
	{"tscrunch", "tscrunch", "", "", ""},
}

type result struct {
	Item          string  `json:"item"`
	Codec         string  `json:"codec"`
	In            int     `json:"uncompressed"`
	Out           int     `json:"compressed"`
	Ratio         float64 `json:"ratio"` // compressed / uncompressed
	Cycles        int64   `json:"decode_cycles,omitempty"`
	CyclesPerOut  float64 `json:"cycles_per_output_byte,omitempty"`
	CyclesPerIn   float64 `json:"cycles_per_compressed_byte,omitempty"`
	Verified      bool    `json:"verified"`
	DecoderBytes  int     `json:"decoder_bytes,omitempty"`
	DecoderStatus string  `json:"decoder_status,omitempty"`
}

func run(args []string) error {
	fs := flag.NewFlagSet("run", flag.ExitOnError)
	dir := fs.String("corpus", "build/zbench/corpus", "corpus directory (manifest.json)")
	out := fs.String("o", "build/zbench/report.json", "report")
	lzsa := fs.String("lzsa", "", "lzsa compressor")
	zx02 := fs.String("zx02", "", "zx02 compressor")
	tscrunch := fs.String("tscrunch", "", "tscrunch compressor (ratio only: decoder not ported)")
	cc := fs.String("cc65", "toolchains/.install/cc65/bin", "cc65 bin directory")
	fs.Parse(args)
	var items []item
	b, err := os.ReadFile(filepath.Join(*dir, "manifest.json"))
	if err != nil {
		return err
	}
	if err := json.Unmarshal(b, &items); err != nil {
		return err
	}
	work := filepath.Join(filepath.Dir(*out), "work")
	os.MkdirAll(work, 0o755)
	// Build one harness per decoder, plus the null baseline.
	bins := map[string]string{}
	sizes := map[string]int{}
	for _, c := range append([]codec{{Name: "null", Glue: "null"}}, codecs...) {
		if c.Glue == "" {
			continue
		}
		bin, size, err := buildHarness(c, work, *cc)
		if err != nil {
			return fmt.Errorf("%s: %w", c.Name, err)
		}
		bins[c.Name], sizes[c.Name] = bin, size
	}
	base := map[string]int64{}
	var results []result
	for _, it := range items {
		raw, err := os.ReadFile(filepath.Join(*dir, it.Name+".bin"))
		if err != nil {
			return err
		}
		nullCycles, _, err := sim(bins["null"], filepath.Join(*dir, it.Name+".bin"), len(raw), *cc)
		if err != nil {
			return err
		}
		base[it.Name] = nullCycles
		comp := map[string][]byte{}
		for _, c := range codecs {
			z, ok := comp[c.Format]
			if !ok {
				z, err = compress(c.Format, raw, work, *lzsa, *zx02, *tscrunch)
				if err != nil {
					fmt.Fprintf(os.Stderr, "%s/%s: %v\n", it.Name, c.Format, err)
					continue
				}
				comp[c.Format] = z
			}
			r := result{Item: it.Name, Codec: c.Name, In: len(raw), Out: len(z), Ratio: float64(len(z)) / float64(len(raw))}
			if c.Glue != "" {
				zf := filepath.Join(work, it.Name+"."+c.Format)
				os.WriteFile(zf, z, 0o644)
				cyc, got, err := sim(bins[c.Name], zf, len(raw), *cc)
				if err != nil {
					r.DecoderStatus = err.Error()
				} else {
					r.Cycles = cyc - nullCycles
					r.Verified = bytes.Equal(got, raw)
					r.CyclesPerOut = float64(r.Cycles) / float64(len(raw))
					r.CyclesPerIn = float64(r.Cycles) / float64(len(z))
				}
				r.DecoderBytes = sizes[c.Name]
			} else {
				r.Verified = false
				r.DecoderStatus = "host only (decoder not ported)"
			}
			results = append(results, r)
			fmt.Printf("%-12s %-12s %6d -> %6d (%5.1f%%) %9d cyc %6.1f c/B verified=%v %s\n",
				it.Name, c.Name, r.In, r.Out, 100*r.Ratio, r.Cycles, r.CyclesPerOut, r.Verified, r.DecoderStatus)
		}
	}
	rep := map[string]any{"corpus": items, "results": results, "harness_baseline_cycles": base, "decoder_bytes": sizes}
	j, _ := json.MarshalIndent(rep, "", "  ")
	return os.WriteFile(*out, j, 0o644)
}

func compress(format string, raw []byte, work, lzsa, zx02, tscrunch string) ([]byte, error) {
	switch format {
	case "rle":
		return encodeRLE(raw, false), nil
	case "zrle":
		return encodeRLE(raw, true), nil
	}
	in := filepath.Join(work, "in.bin")
	outf := filepath.Join(work, "out."+format)
	if err := os.WriteFile(in, raw, 0o644); err != nil {
		return nil, err
	}
	os.Remove(outf)
	var cmd *exec.Cmd
	switch format {
	case "lzsa1", "lzsa2":
		if lzsa == "" {
			return nil, errors.New("-lzsa not given")
		}
		cmd = exec.Command(lzsa, "-r", "-f"+format[4:], in, outf)
	case "zx02":
		if zx02 == "" {
			return nil, errors.New("-zx02 not given")
		}
		cmd = exec.Command(zx02, "-f", in, outf)
	case "tscrunch":
		if tscrunch == "" {
			return nil, errors.New("-tscrunch not given")
		}
		cmd = exec.Command(tscrunch, "-q", in, outf)
	default:
		return nil, fmt.Errorf("format %s", format)
	}
	if o, err := cmd.CombinedOutput(); err != nil {
		return nil, fmt.Errorf("%v: %s", err, o)
	}
	return os.ReadFile(outf)
}

// encodeRLE: tokens $00-$7F = n+1 literals; $80-$FF = run (RLE: c-$7D
// copies of the next byte, 3..130; ZRLE: c-$7F zeros, 1..128).
func encodeRLE(b []byte, zeros bool) []byte {
	var out, lit []byte
	flush := func() {
		for len(lit) > 0 {
			n := min(len(lit), 128)
			out = append(out, byte(n-1))
			out = append(out, lit[:n]...)
			lit = lit[n:]
		}
	}
	for i := 0; i < len(b); {
		j := i
		for j < len(b) && b[j] == b[i] {
			j++
		}
		run := j - i
		switch {
		case zeros && b[i] == 0 && run >= 2:
			flush()
			for run > 0 {
				n := min(run, 128)
				out = append(out, byte(0x7F+n))
				run -= n
				i += n
			}
		case !zeros && run >= 3:
			flush()
			for run >= 3 {
				n := min(run, 130)
				out = append(out, byte(0x7D+n), b[i])
				run -= n
				i += n
			}
			lit = append(lit, b[i:i+run]...)
			i += run
		default:
			lit = append(lit, b[i:j]...)
			i = j
		}
	}
	flush()
	return out
}

var reCycles = regexp.MustCompile(`cycles=(\d+)`)

func sim(bin, file string, n int, cc string) (int64, []byte, error) {
	cmd := exec.Command(filepath.Join(cc, "sim65"), "--cpu", "6502", bin, file, strconv.Itoa(n))
	var stdout, stderr bytes.Buffer
	cmd.Stdout, cmd.Stderr = &stdout, &stderr
	err := cmd.Run()
	m := reCycles.FindStringSubmatch(stderr.String())
	if err != nil || m == nil {
		return 0, nil, fmt.Errorf("sim65: %v %s", err, strings.TrimSpace(stderr.String()))
	}
	c, _ := strconv.ParseInt(m[1], 10, 64)
	return c, stdout.Bytes(), nil
}

// buildHarness assembles harness.c + glue (+ decoder in segment DECCODE)
// and returns the binary and the decoder's code size.
func buildHarness(c codec, work, cc string) (string, int, error) {
	dir := "benchmarks/zbench"
	glue := filepath.Join(work, "glue-"+c.Name+".s")
	var src []string
	switch c.Glue {
	case "zx02b":
		g, err := os.ReadFile(filepath.Join(dir, "glue_zx02b.s"))
		if err != nil {
			return "", 0, err
		}
		os.WriteFile(glue, g, 0o644)
		d, _ := os.ReadFile("firmware/zcodec/zx02b.s")
		os.WriteFile(filepath.Join(work, "zx02b.s"), d, 0o644)
		src = []string{glue}
	case "null", "rle", "zrle":
		g, err := os.ReadFile(filepath.Join(dir, "glue_"+c.Glue+".s"))
		if err != nil {
			return "", 0, err
		}
		os.WriteFile(glue, g, 0o644)
		src = []string{glue}
		if c.Glue != "null" {
			wrapped := filepath.Join(work, "rle-dec.s")
			r, _ := os.ReadFile("firmware/zcodec/rle.s")
			os.WriteFile(wrapped, append([]byte("        .segment \"DECCODE\"\n"), bytes.Replace(r, []byte("        .code\n"), []byte("        .segment \"DECCODE\"\n"), 1)...), 0o644)
			src = append(src, wrapped)
		}
	case "lzsa", "zx02":
		ported, _ := filepath.Abs(filepath.Join(work, c.Decoder+".s"))
		dialect := map[string]string{"lzsa": "acme", "zx02": "mads"}[c.Glue]
		orig := filepath.Join("third_party/decoders", c.Glue, c.Decoder+".asm")
		if o, err := exec.Command("python3", "-I", filepath.Join(dir, "port.py"), orig, ported, dialect).CombinedOutput(); err != nil {
			return "", 0, fmt.Errorf("port: %v %s", err, o)
		}
		var g string
		if c.Glue == "lzsa" {
			g = fmt.Sprintf(`        .export _dec_run, _dec_src, _dec_dst, _dec_end, _dec_out, _dec_status
        .bss
_dec_src: .res 2
_dec_dst: .res 2
_dec_end: .res 2
_dec_out: .res 2
_dec_status: .res 1
        .code
_dec_run:
        lda _dec_src
        sta LZSA_SRC_LO
        lda _dec_src+1
        sta LZSA_SRC_HI
        lda _dec_dst
        sta LZSA_DST_LO
        lda _dec_dst+1
        sta LZSA_DST_HI
        jsr %s
        lda LZSA_DST_LO
        sta _dec_out
        lda LZSA_DST_HI
        sta _dec_out+1
        lda #0
        sta _dec_status
        rts
        .segment "DECCODE"
        .include "%s"
`, c.Entry, filepath.Base(ported))
		} else {
			g = fmt.Sprintf(`        .export _dec_run, _dec_src, _dec_dst, _dec_end, _dec_out, _dec_status
        .bss
_dec_src: .res 2
_dec_dst: .res 2
_dec_end: .res 2
_dec_out: .res 2
_dec_status: .res 1
        .code
_dec_run:
        lda _dec_src
        sta zx0_ini_block + (ZX0_src - ZP)
        lda _dec_src+1
        sta zx0_ini_block + (ZX0_src - ZP) + 1
        lda _dec_dst
        sta zx0_ini_block + (ZX0_dst - ZP)
        lda _dec_dst+1
        sta zx0_ini_block + (ZX0_dst - ZP) + 1
        jsr %s
        lda ZX0_dst
        sta _dec_out
        lda ZX0_dst+1
        sta _dec_out+1
        lda #0
        sta _dec_status
        rts
        .segment "DECCODE"
comp_data = 0
out_addr = 0
        .include "%s"
`, c.Entry, filepath.Base(ported))
		}
		os.WriteFile(glue, []byte(g), 0o644)
		src = []string{glue}
	}
	bin := filepath.Join(work, "h-"+c.Name)
	mapf := bin + ".map"
	args := append([]string{"-t", "sim6502", "-C", filepath.Join(dir, "zbench.cfg"), "-O", "-o", bin, "-m", mapf, "--asm-include-dir", work,
		filepath.Join(dir, "harness.c")}, src...)
	if o, err := exec.Command(filepath.Join(cc, "cl65"), args...).CombinedOutput(); err != nil {
		return "", 0, fmt.Errorf("cl65: %v %s", err, o)
	}
	m, _ := os.ReadFile(mapf)
	size := 0
	if mm := regexp.MustCompile(`(?m)^DECCODE\s+\S+\s+\S+\s+([0-9A-F]+)`).FindSubmatch(m); mm != nil {
		v, _ := strconv.ParseInt(string(mm[1]), 16, 32)
		size = int(v)
	}
	return bin, size, nil
}

var _ = sort.Strings

// ---------------------------------------------------------------- summary

// Link capacities: protocol-adjusted payload rates measured on the
// physical card (streamed READ, docs/research/ssc-115200.md); 9600 is
// half of 19200 (same framing, wire-bound).
var links = []struct {
	Name     string
	Baud     int
	PayloadB float64 // payload bytes/s over the protocol
}{
	{"9600", 9600, 924},
	{"19200", 19200, 1849},
	{"115200", 115200, 10966},
}

const cpuHz = 1020484.0 // NTSC IIe average (14.31818 MHz * 65 / 912)
const rxCycles = 60.0   // engine cycles to receive one byte (direct loop 59)

func summary(args []string) error {
	fs := flag.NewFlagSet("summary", flag.ExitOnError)
	in := fs.String("i", "build/zbench/report.json", "report from run")
	out := fs.String("o", "build/zbench/summary.md", "markdown")
	fs.Parse(args)
	b, err := os.ReadFile(*in)
	if err != nil {
		return err
	}
	var rep struct {
		Results []result       `json:"results"`
		Corpus  []item         `json:"corpus"`
		Sizes   map[string]int `json:"decoder_bytes"`
	}
	if err := json.Unmarshal(b, &rep); err != nil {
		return err
	}
	type agg struct {
		in, out     int
		cycles      int64
		worstCPB    float64
		worstItem   string
		allVerified bool
		host        bool
	}
	by := map[string]*agg{}
	var names []string
	for _, r := range rep.Results {
		a := by[r.Codec]
		if a == nil {
			a = &agg{allVerified: true}
			by[r.Codec] = a
			names = append(names, r.Codec)
		}
		a.in += r.In
		a.out += r.Out
		a.cycles += r.Cycles
		if r.DecoderStatus != "" {
			a.host = true
			a.allVerified = false
		} else if !r.Verified {
			a.allVerified = false
		}
		if r.CyclesPerOut > a.worstCPB {
			a.worstCPB, a.worstItem = r.CyclesPerOut, r.Item
		}
	}
	var w strings.Builder
	fmt.Fprintf(&w, "| codec | decoder bytes | corpus ratio | mean cycles/output byte | worst cycles/output byte (item) | verified |\n|---|---:|---:|---:|---:|---|\n")
	for _, n := range names {
		a := by[n]
		cpb := "—"
		worst := "—"
		if !a.host {
			cpb = fmt.Sprintf("%.1f", float64(a.cycles)/float64(a.in))
			worst = fmt.Sprintf("%.1f (%s)", a.worstCPB, a.worstItem)
		}
		v := "all"
		if a.host {
			v = "host only"
		} else if !a.allVerified {
			v = "FAILED"
		}
		fmt.Fprintf(&w, "| %s | %d | %.1f%% | %s | %s | %s |\n", n, rep.Sizes[n], 100*float64(a.out)/float64(a.in), cpb, worst, v)
	}
	// Per-item ratio table.
	fmt.Fprintf(&w, "\n| item | bytes |")
	for _, n := range names {
		fmt.Fprintf(&w, " %s |", n)
	}
	fmt.Fprintf(&w, "\n|---|---:|%s\n", strings.Repeat("---:|", len(names)))
	for _, it := range rep.Corpus {
		fmt.Fprintf(&w, "| %s | %d |", it.Name, it.Bytes)
		for _, n := range names {
			for _, r := range rep.Results {
				if r.Item == it.Name && r.Codec == n {
					fmt.Fprintf(&w, " %.0f%% |", 100*r.Ratio)
				}
			}
		}
		fmt.Fprintln(&w)
	}
	// Effective throughput model per link (whole corpus as one workload).
	fmt.Fprintf(&w, "\nModelled effective payload rate, uncompressed bytes/s for the whole corpus (A: receive then decode; B: decode between received bytes, ideal overlap; CPU %% = share of B's time the 6502 spends receiving+decoding):\n\n| codec |")
	for _, l := range links {
		fmt.Fprintf(&w, " %s A | %s B | %s CPU |", l.Name, l.Name, l.Name)
	}
	fmt.Fprintf(&w, "\n|---|%s\n", strings.Repeat("---:|---:|---:|", len(links)))
	fmt.Fprintf(&w, "| raw |")
	tot := 0
	for _, it := range rep.Corpus {
		tot += it.Bytes
	}
	for _, l := range links {
		t := float64(tot) / l.PayloadB
		fmt.Fprintf(&w, " %.0f | %.0f | %.0f%% |", float64(tot)/t, float64(tot)/t, 100*rxCycles*float64(tot)/cpuHz/t)
	}
	fmt.Fprintln(&w)
	for _, n := range names {
		a := by[n]
		if a.host {
			continue
		}
		fmt.Fprintf(&w, "| %s |", n)
		for _, l := range links {
			wire := float64(a.out) / l.PayloadB
			dec := float64(a.cycles) / cpuHz
			cpu := (float64(a.cycles) + rxCycles*float64(a.out)) / cpuHz
			ta := wire + dec
			tb := max(wire, cpu)
			fmt.Fprintf(&w, " %.0f | %.0f | %.0f%% |", float64(a.in)/ta, float64(a.in)/tb, 100*cpu/tb)
		}
		fmt.Fprintln(&w)
	}
	fmt.Print(w.String())
	return os.WriteFile(*out, []byte(w.String()), 0o644)
}

// fuzz mutates valid ZX02 streams and runs the bounded decoder: every run
// must finish or refuse, and the harness canaries (outside the destination
// pages) must survive. A run that exceeds a cycle cap counts as a hang.
func fuzz(args []string) error {
	fs := flag.NewFlagSet("fuzz", flag.ExitOnError)
	dir := fs.String("corpus", "build/zbench/corpus", "corpus")
	n := fs.Int("n", 300, "mutations")
	which := fs.String("codec", "zx02-bounded", "decoder to fuzz (zx02-optim shows the canaries catch an unbounded decoder)")
	zx02 := fs.String("zx02", "", "zx02 compressor")
	cc := fs.String("cc65", "toolchains/.install/cc65/bin", "cc65 bin directory")
	fs.Parse(args)
	work := "build/zbench/work"
	os.MkdirAll(work, 0o755)
	var cd codec
	for _, c := range codecs {
		if c.Name == *which {
			cd = c
		}
	}
	if cd.Glue == "" {
		return fmt.Errorf("no decoder %q", *which)
	}
	bin, _, err := buildHarness(cd, work, *cc)
	if err != nil {
		return err
	}
	rng := rand.New(rand.NewSource(1))
	counts := map[string]int{}
	for _, name := range []string{"maux-kernel", "src-asm", "net-pcap", "mem-high"} {
		raw, err := os.ReadFile(filepath.Join(*dir, name+".bin"))
		if err != nil {
			return err
		}
		z, err := compress("zx02", raw, work, "", *zx02, "")
		if err != nil {
			return err
		}
		for i := 0; i < *n; i++ {
			m := append([]byte(nil), z...)
			for k := 0; k <= rng.Intn(3); k++ {
				m[rng.Intn(len(m))] ^= byte(1 << rng.Intn(8))
			}
			f := filepath.Join(work, "fuzz.zx02")
			os.WriteFile(f, m, 0o644)
			cmd := exec.Command(filepath.Join(*cc, "sim65"), "--cpu", "6502", "-x", "200000000", bin, f, strconv.Itoa(len(raw)))
			var stderr bytes.Buffer
			cmd.Stderr = &stderr
			err := cmd.Run()
			code := 0
			if ee, ok := err.(*exec.ExitError); ok {
				code = ee.ExitCode()
			}
			switch {
			case strings.Contains(stderr.String(), "canary"):
				counts["CANARY BROKEN"]++
				fmt.Printf("%s mutation %d: %s\n", name, i, strings.TrimSpace(stderr.String()))
			case code == 4:
				counts["refused"]++
			case code == 0:
				counts["completed (wrong data is caught by the CRC)"]++
			default:
				counts[fmt.Sprintf("other exit %d", code)]++
				if counts[fmt.Sprintf("other exit %d", code)] < 3 {
					fmt.Printf("%s mutation %d: exit %d %s\n", name, i, code, strings.TrimSpace(stderr.String()))
				}
			}
		}
	}
	j, _ := json.MarshalIndent(counts, "", "  ")
	fmt.Println(string(j))
	if counts["CANARY BROKEN"] > 0 && *which == "zx02-bounded" {
		return errors.New("bounded decoder wrote outside its destination")
	}
	return nil
}

// ---------------------------------------------------------------- delta

// delta compares ways to update a program image already on the target
// with its next build (benchmarks/zbench/delta-builds.sh). Times use the
// measured link payload rates, the bounded ZX02 decoder (59 cycles per
// output byte), block CRCs on the Apple at 32 cycles per byte, and one
// final VERIFY of the whole image (32 cycles per byte) for every method.
func delta(args []string) error {
	fs := flag.NewFlagSet("delta", flag.ExitOnError)
	dir := fs.String("dir", "build/zbench/delta", "ordered builds (NN-name.sys/.bin)")
	zx02 := fs.String("zx02", "", "zx02 compressor")
	out := fs.String("o", "build/zbench/delta.md", "markdown")
	fs.Parse(args)
	ents, err := os.ReadDir(*dir)
	if err != nil {
		return err
	}
	var names []string
	for _, e := range ents {
		names = append(names, e.Name())
	}
	sort.Strings(names)
	work := "build/zbench/work"
	os.MkdirAll(work, 0o755)
	zsize := func(b []byte, pre []byte) (int, error) {
		in := filepath.Join(work, "d.in")
		o := filepath.Join(work, "d.zx02")
		os.WriteFile(in, append(append([]byte(nil), pre...), b...), 0o644)
		os.Remove(o)
		args := []string{"-f"}
		if len(pre) > 0 {
			args = append(args, "-p", strconv.Itoa(len(pre)))
		}
		if o2, err := exec.Command(*zx02, append(args, in, o)...).CombinedOutput(); err != nil {
			return 0, fmt.Errorf("%v %s", err, o2)
		}
		st, err := os.Stat(o)
		if err != nil {
			return 0, err
		}
		return int(st.Size()), nil
	}
	const block = 256
	var w strings.Builder
	fmt.Fprintf(&w, "| old -> new | bytes | changed bytes | changed blocks | full zx02 | changed blocks zx02 | dictionary zx02 |")
	for _, l := range links {
		fmt.Fprintf(&w, " %s full raw | full zx02 | cached delta | discovered delta |", l.Name)
	}
	fmt.Fprintf(&w, "\n|---|---:|---:|---:|---:|---:|---:|%s\n", strings.Repeat("---:|---:|---:|---:|", len(links)))
	for i := 1; i < len(names); i++ {
		if names[i][0] != names[i-1][0] {
			continue // series: h (A2MON.SYSTEM history), s (high-speed image), m (micro edits)
		}
		old, err := os.ReadFile(filepath.Join(*dir, names[i-1]))
		if err != nil {
			return err
		}
		nw, err := os.ReadFile(filepath.Join(*dir, names[i]))
		if err != nil {
			return err
		}
		changed := 0
		var blocks []int
		for b := 0; b < len(nw); b += block {
			e := min(b+block, len(nw))
			diff := false
			for k := b; k < e; k++ {
				if k >= len(old) || old[k] != nw[k] {
					changed++
					diff = true
				}
			}
			if diff {
				blocks = append(blocks, b)
			}
		}
		full, err := zsize(nw, nil)
		if err != nil {
			return err
		}
		zch := 0
		chBytes := 0
		for _, b := range blocks { // contiguous runs of changed blocks compress together
			e := min(b+block, len(nw))
			chBytes += e - b
		}
		for j := 0; j < len(blocks); {
			k := j
			for k+1 < len(blocks) && blocks[k+1] == blocks[k]+block {
				k++
			}
			s, e := blocks[j], min(blocks[k]+block, len(nw))
			z, err := zsize(nw[s:e], nil)
			if err != nil {
				return err
			}
			zch += min(z, e-s) + 8 // + per-run command overhead
			j = k + 1
		}
		dict, err := zsize(nw, old)
		if err != nil {
			return err
		}
		fmt.Fprintf(&w, "| %s -> %s | %d | %d | %d | %d | %d | %d |", strings.TrimSuffix(names[i-1], filepath.Ext(names[i-1])),
			strings.TrimSuffix(names[i], filepath.Ext(names[i])), len(nw), changed, len(blocks), full, zch, dict)
		verify := 32 * float64(len(nw)) / cpuHz
		for _, l := range links {
			raw := float64(len(nw))/l.PayloadB + verify
			fz := float64(full)/l.PayloadB + 59*float64(len(nw))/cpuHz + verify
			cached := float64(zch)/l.PayloadB + 59*float64(chBytes)/cpuHz + verify
			nblk := (len(old) + block - 1) / block
			disc := 32*float64(len(old))/cpuHz + float64(2*nblk+16)/l.PayloadB + cached
			fmt.Fprintf(&w, " %.2fs | %.2fs | %.2fs | %.2fs |", raw, fz, cached, disc)
		}
		fmt.Fprintln(&w)
	}
	fmt.Print(w.String())
	return os.WriteFile(*out, []byte(w.String()), 0o644)
}
