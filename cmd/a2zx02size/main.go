// Command a2zx02size measures whole-file ZX02 and 4 KiB streaming-block ZX02
// transfer sizes for Apple II / maux binaries using apple2-lab's internal/zx02
// encoder (matching a2cc remote compilation transfers).
package main

import (
	"encoding/json"
	"fmt"
	"os"

	"apple2-lab/internal/zx02"
)

type entry struct {
	Path        string `json:"path"`
	RawBytes    int    `json:"raw_bytes"`
	ZX02Bytes   int    `json:"zx02_bytes"`
	StreamBytes int    `json:"stream_bytes"`
}

func streamSize(src []byte) int {
	if len(src) == 0 {
		return 0
	}
	total := 0
	for off := 0; off < len(src); off += zx02.BlockSize {
		end := off + zx02.BlockSize
		if end > len(src) {
			end = len(src)
		}
		blk := zx02.EncodeBlock(src[off:end])
		total += len(zx02.MarshalBlock(blk))
	}
	return total
}

func main() {
	out := make([]entry, 0, len(os.Args)-1)
	for _, p := range os.Args[1:] {
		data, err := os.ReadFile(p)
		if err != nil {
			fmt.Fprintf(os.Stderr, "a2zx02size: %v\n", err)
			os.Exit(1)
		}
		out = append(out, entry{
			Path:        p,
			RawBytes:    len(data),
			ZX02Bytes:   len(zx02.Compress(data)),
			StreamBytes: streamSize(data),
		})
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err := enc.Encode(out); err != nil {
		fmt.Fprintf(os.Stderr, "a2zx02size: %v\n", err)
		os.Exit(1)
	}
}
