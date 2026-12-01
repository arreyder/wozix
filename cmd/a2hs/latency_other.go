//go:build !linux

package main

import "errors"

func ftdiLatency(device, action string) error {
	return errors.New("latency control needs Linux ftdi_sio")
}
