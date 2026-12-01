package zx02

import (
	"bytes"
	"math/rand"
	"os"
	"path/filepath"
	"testing"
)

func TestRoundTripPatterns(t *testing.T) {
	cases := []struct {
		name string
		data []byte
	}{
		{"single", []byte{0x42}},
		{"two", []byte{1, 2}},
		{"zeros4k", make([]byte, 4096)},
		{"repeat", bytes.Repeat([]byte("Hello, Apple IIe maux!\n"), 170)},
		{"ascending", func() []byte {
			b := make([]byte, 2048)
			for i := range b {
				b[i] = byte(i)
			}
			return b
		}()},
		{"incompressible_random", func() []byte {
			rng := rand.New(rand.NewSource(12345))
			b := make([]byte, 4096)
			rng.Read(b)
			return b
		}()},
		{"mixed_code_like", func() []byte {
			rng := rand.New(rand.NewSource(99))
			var b bytes.Buffer
			for i := 0; i < 40; i++ {
				b.Write([]byte{0xA9, byte(i), 0x8D, 0x00, 0x08, 0x20, 0x00, 0xFF})
				chunk := make([]byte, 64)
				rng.Read(chunk)
				b.Write(chunk)
				b.Write(bytes.Repeat([]byte{0x00}, 24))
			}
			return b.Bytes()
		}()},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			blk := EncodeBlock(tc.data)
			wire := MarshalBlock(blk)
			got, err := DecodeBlock(wire)
			if err != nil {
				t.Fatalf("DecodeBlock failed: %v", err)
			}
			if !bytes.Equal(got, tc.data) {
				t.Fatalf("round-trip mismatch (got %d B, want %d B)", len(got), len(tc.data))
			}
			t.Logf("%s: raw=%d wire=%d flag=%d (%.1f%%)", tc.name, len(tc.data), len(blk.Payload), blk.Flags, 100*float64(len(blk.Payload))/float64(len(tc.data)))
		})
	}
}

func TestRealSDKBinaryCompression(t *testing.T) {
	// Compress build/sdk/maux/maux.lib in 4 KiB blocks if present.
	path := filepath.Join("..", "..", "build", "sdk", "maux", "maux.lib")
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Skip("maux.lib not built yet")
	}
	if len(raw) > 32768 {
		raw = raw[:32768]
	}
	var totalWire int
	var recon bytes.Buffer
	for off := 0; off < len(raw); off += BlockSize {
		end := min(off+BlockSize, len(raw))
		blk := EncodeBlock(raw[off:end])
		totalWire += len(blk.Payload)
		dec, err := DecodeBlock(MarshalBlock(blk))
		if err != nil {
			t.Fatalf("block %d decode error: %v", off/BlockSize, err)
		}
		recon.Write(dec)
	}
	if !bytes.Equal(recon.Bytes(), raw) {
		t.Fatalf("reconstructed maux.lib mismatch")
	}
	ratio := 100 * float64(totalWire) / float64(len(raw))
	t.Logf("maux.lib (%d B) -> zx02-4k (%d B, %.1f%%)", len(raw), totalWire, ratio)
	if ratio > 75.0 {
		t.Fatalf("unexpectedly poor compression ratio: %.1f%%", ratio)
	}
}

func TestDecodeRejectsCorruptStreams(t *testing.T) {
	// Fuzz 500 mutated streams: Decode must never panic or exceed maxOut.
	seed := Compress(bytes.Repeat([]byte("printf(\"Hello, world!\\n\");\n"), 60))
	rng := rand.New(rand.NewSource(777))
	for i := 0; i < 500; i++ {
		m := append([]byte(nil), seed...)
		flips := 1 + rng.Intn(4)
		for j := 0; j < flips; j++ {
			m[rng.Intn(len(m))] ^= byte(1 << uint(rng.Intn(8)))
		}
		if rng.Intn(3) == 0 {
			m = m[:rng.Intn(len(m))]
		}
		out, err := Decode(m, BlockSize)
		if err == nil && len(out) > BlockSize {
			t.Fatalf("mutated stream exceeded maxOut: %d > %d", len(out), BlockSize)
		}
	}
}
