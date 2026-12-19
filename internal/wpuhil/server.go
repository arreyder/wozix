package wpuhil

import (
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"syscall"
)

// Tap RPC (docs/architecture/mame-rp2350-hil-bridge.md §3.2): fixed 4-byte
// request {op, off, val, seq} -> 4-byte response {st, val, seq, 0}.
const (
	OpRead  = 'R'
	OpWrite = 'W'
	OpHello = 'H'
	OpTick  = 'T'

	ProtoVersion = 1

	RpcOK    = 0
	RpcFault = 1
)

// Serve answers tap requests on one stream until EOF.
func Serve(rf *RegFile, rd io.Reader, wr io.Writer) error {
	var req [4]byte
	for {
		if _, err := io.ReadFull(rd, req[:]); err != nil {
			if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
				return nil
			}
			return err
		}
		rsp := [4]byte{RpcOK, 0, req[3], 0}
		switch req[0] {
		case OpRead:
			rsp[1] = rf.Read(req[1])
		case OpWrite:
			rf.Write(req[1], req[2])
		case OpHello:
			if req[2] != ProtoVersion {
				rsp[0] = RpcFault
			}
			rsp[1] = ProtoVersion
		case OpTick:
		default:
			rsp[0] = RpcFault
		}
		if _, err := wr.Write(rsp[:]); err != nil {
			return err
		}
	}
}

// ServeUnix listens on a UNIX stream socket and serves one client at a time.
func ServeUnix(rf *RegFile, path string, stop <-chan struct{}) error {
	_ = os.Remove(path)
	ln, err := net.Listen("unix", path)
	if err != nil {
		return err
	}
	defer os.Remove(path)
	go func() { <-stop; ln.Close() }()
	for {
		c, err := ln.Accept()
		if err != nil {
			select {
			case <-stop:
				return nil
			default:
				return err
			}
		}
		_ = Serve(rf, c, c)
		c.Close()
	}
}

// FifoPaths are the request/response named pipes inside the shared directory.
// MAME's Lua has no socket API, so the tap uses these (plain io.open).
func FifoPaths(dir string) (req, rsp string) {
	return filepath.Join(dir, "req.fifo"), filepath.Join(dir, "rsp.fifo")
}

// MakeFifos creates the pipe pair (mode 0666 so a container uid can open them).
func MakeFifos(dir string) error {
	rq, rs := FifoPaths(dir)
	for _, p := range []string{rq, rs} {
		_ = os.Remove(p)
		if err := syscall.Mkfifo(p, 0o666); err != nil {
			return fmt.Errorf("mkfifo %s: %w", p, err)
		}
		_ = os.Chmod(p, 0o666)
	}
	return nil
}

// ServeFifos serves sessions over the FIFO pair until stop closes. Each
// session ends when the writer of req.fifo closes it (MAME exit).
func ServeFifos(rf *RegFile, dir string, stop <-chan struct{}) error {
	rq, rs := FifoPaths(dir)
	for {
		select {
		case <-stop:
			return nil
		default:
		}
		in, err := os.OpenFile(rq, os.O_RDONLY, 0) // blocks until a writer opens
		if err != nil {
			return err
		}
		out, err := os.OpenFile(rs, os.O_WRONLY, 0)
		if err != nil {
			in.Close()
			return err
		}
		err = Serve(rf, in, out)
		in.Close()
		out.Close()
		if err != nil && !errors.Is(err, syscall.EPIPE) {
			return err
		}
	}
}
