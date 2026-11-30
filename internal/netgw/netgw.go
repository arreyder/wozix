// Package netgw is the host side of apple2-lab's serial network gateway:
// an Apple II program sends FujiNet network-device commands over a serial
// line, and the host carries out the network work (HTTP, HTTPS: everything
// the 65C02 should not do itself).
//
// The command set, the 4-byte status block and the status codes are those
// of the FujiNet firmware's network device (FujiNetWIFI/fujinet-firmware
// lib/device/NDevice, lib/network-protocol/status_error_codes.h, read at
// 6912b45, 2026-11-30): OPEN 'O' (mode, translation, devicespec), STATUS
// 'S' (avail lo/hi, connected, error), READ 'R' (count), WRITE 'W' (data),
// CLOSE 'C'. A native program written against this protocol can later use a
// real FujiNet over SmartPort with the same commands. This package is a
// protocol-level stand-in, NOT a FujiNet: no TNFS/FTP/SSH/JSON, HTTP(S)
// GET only, and behaviour beyond the cases the tests pin is not claimed.
//
// Wire: A2MON framing (internal/a2mon Encode/Decoder: $7E, escapes,
// CRC-16). Request Cmd = the command byte; reply Cmd = command|$80, payload
// = status code, then data. A repeated sequence number gets the cached
// reply without re-executing (the client retries on timeouts).
package netgw

import (
	"bytes"
	"context"
	"io"
	"net/http"
	"strings"
	"time"

	"apple2-lab/internal/a2mon"
)

// FujiNet network status codes (status_error_codes.h).
const (
	StSuccess        = 1
	StInvalidCommand = 132
	StEOF            = 136
	StGeneral        = 144
	StNotImplemented = 146
	StInvalidDevspec = 165
	StFileNotFound   = 170
	StConnRefused    = 200
	StNotConnected   = 207
)

// Commands (fujiCommandID.h NET_*).
const (
	CmdOpen   = 'O'
	CmdStatus = 'S'
	CmdRead   = 'R'
	CmdWrite  = 'W'
	CmdClose  = 'C'
)

// MaxRead is the largest READ reply body: status byte + data <= 250.
const MaxRead = a2mon.MaxPayload - 1

// Device is one network channel (FujiNet's N1:).
type Device struct {
	Client  *http.Client
	Log     func(format string, a ...any)
	body    []byte // response being read
	pos     int
	open    bool
	err     byte // last error, for STATUS
	posted  bytes.Buffer
	lastSeq byte
	haveSeq bool
	cached  []byte
}

func (d *Device) logf(f string, a ...any) {
	if d.Log != nil {
		d.Log(f, a...)
	}
}

// Handle executes one request frame and returns the reply frame bytes.
func (d *Device) Handle(f *a2mon.Frame) []byte {
	if d.haveSeq && f.Seq == d.lastSeq {
		return d.cached
	}
	st, data := d.exec(f.Cmd, f.Payload)
	reply := a2mon.Encode(f.Seq, f.Cmd|0x80, append([]byte{st}, data...))
	d.lastSeq, d.haveSeq, d.cached = f.Seq, true, reply
	return reply
}

func (d *Device) exec(cmd byte, p []byte) (byte, []byte) {
	switch cmd {
	case CmdOpen:
		if len(p) < 3 {
			return StInvalidCommand, nil
		}
		return d.openURL(p[0], string(bytes.TrimRight(p[2:], "\x00\r\n"))), nil
	case CmdStatus:
		avail := len(d.body) - d.pos
		if !d.open {
			avail = 0
		}
		if avail > 0xFFFF {
			avail = 0xFFFF
		}
		conn, e := byte(0), d.err
		if d.open {
			conn = 1
			if avail == 0 && e == StSuccess {
				e = StEOF // NDevice: a drained response reports END_OF_FILE
			}
		}
		return StSuccess, []byte{byte(avail), byte(avail >> 8), conn, e}
	case CmdRead:
		if len(p) != 2 {
			return StInvalidCommand, nil
		}
		n := int(p[0]) | int(p[1])<<8
		if !d.open {
			return StNotConnected, nil
		}
		if n == 0 || d.pos >= len(d.body) { // NDevice: reading a drained stream fails
			return StEOF, nil
		}
		n = min(n, MaxRead, len(d.body)-d.pos)
		out := d.body[d.pos : d.pos+n]
		d.pos += n
		return StSuccess, out
	case CmdWrite:
		if !d.open {
			return StNotConnected, nil
		}
		d.posted.Write(p)
		return StSuccess, nil
	case CmdClose:
		d.open, d.body, d.pos = false, nil, 0
		d.posted.Reset()
		return StSuccess, nil
	}
	return StNotImplemented, nil
}

// openURL fetches the whole response at OPEN (the firmware defers the
// request to the first STATUS; the difference is invisible to a client
// that opens and then polls STATUS, which is how fujinet-lib uses it).
func (d *Device) openURL(mode byte, spec string) byte {
	d.open, d.body, d.pos, d.err = false, nil, 0, StSuccess
	u := spec
	if i := strings.Index(u, ":"); i >= 0 && strings.HasPrefix(strings.ToUpper(u), "N") && i <= 2 {
		u = u[i+1:] // "N:" or "N1:" prefix, as FujiNet devicespecs carry
	}
	lu := strings.ToLower(u)
	if !strings.HasPrefix(lu, "http://") && !strings.HasPrefix(lu, "https://") {
		d.logf("open %q: only HTTP(S) is implemented", spec)
		return StInvalidDevspec
	}
	if mode != 4 && mode != 12 {
		return StNotImplemented // GET (4) only; 12 (read/write) treated as GET
	}
	c := d.Client
	if c == nil {
		c = &http.Client{Timeout: 30 * time.Second}
	}
	req, err := http.NewRequestWithContext(context.Background(), http.MethodGet, u, nil)
	if err != nil {
		return StInvalidDevspec
	}
	resp, err := c.Do(req)
	if err != nil {
		d.logf("open %q: %v", u, err)
		return StConnRefused
	}
	defer resp.Body.Close()
	b, err := io.ReadAll(io.LimitReader(resp.Body, 16<<20))
	if err != nil {
		return StGeneral
	}
	d.logf("open %q: HTTP %d, %d bytes", u, resp.StatusCode, len(b))
	if resp.StatusCode == http.StatusNotFound {
		return StFileNotFound
	}
	if resp.StatusCode >= 400 {
		return StGeneral
	}
	d.open, d.body = true, b
	return StSuccess
}

// Serve runs the device on a byte stream until it fails.
func (d *Device) Serve(rw io.ReadWriter) error {
	var dec a2mon.Decoder
	buf := make([]byte, 512)
	for {
		n, err := rw.Read(buf)
		for _, b := range buf[:n] {
			if f := dec.Feed(b); f != nil {
				if _, werr := rw.Write(d.Handle(f)); werr != nil {
					return werr
				}
			}
		}
		if err != nil {
			return err
		}
	}
}
