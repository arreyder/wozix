// Command a2lsm-oracle is the Go differential oracle for the HOST-only
// Pebble-lite a2lsm KV reference (tools/a2lsm.py). It mirrors the Python
// reference CLI's put/get/del/scan/stats surface and on-disk format.
package main

import (
	"os"

	"apple2-lab/internal/a2lsm"
)

func main() {
	os.Exit(a2lsm.RunCLI(os.Args[1:], os.Stdout, os.Stderr))
}
