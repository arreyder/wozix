//go:build !linux

package main

import (
	"errors"
	"time"
)

var errLinuxOnly = errors.New("adapter latency control needs Linux ftdi_sio")

func ftdiLatency(device, action string) error { return errLinuxOnly }
func acquireLock(path string) (func(), error) { return func() {}, nil }
func restoreLatency(device string) error      { return nil }
func usbIRQName(device string) string         { return "" }
func applyLatency(device, mode string) (func() error, error) {
	if mode == "" || mode == "keep" {
		return func() error { return nil }, nil
	}
	return nil, errLinuxOnly
}

type hostSample struct{ at time.Time }

type hostCost struct {
	Seconds float64 `json:"seconds"`
}

func sampleHost(pci string) hostSample { return hostSample{at: time.Now()} }

func (a hostSample) to(b hostSample) hostCost { return hostCost{Seconds: b.at.Sub(a.at).Seconds()} }
