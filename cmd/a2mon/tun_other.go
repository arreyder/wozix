//go:build !linux

package main

import (
	"errors"
	"time"

	"apple2-lab/internal/a2mon"
)

func bridgeTUN(*a2mon.Client, string, string, bool, time.Duration, bool, uint16, int, int) (any, error) {
	return nil, errors.New("TUN mode requires Linux")
}
