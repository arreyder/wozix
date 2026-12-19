//go:build !linux

package main

import (
	"errors"
	"os"
)

// openTUN is Linux-only (IFF_TUN|IFF_NO_PI via /dev/net/tun). The zero-root
// peer mode is the portable default; -tun reports this cleanly elsewhere.
func openTUN(name string) (*os.File, error) {
	return nil, errors.New("a2slipd: -tun needs Linux TUN support")
}
